#include "disktree/service/mcp_server.hpp"
#include "disktree/platform/disk_health.hpp"

#include <algorithm>
#include <istream>
#include <ostream>
#include <thread>

#include "disktree/version.hpp"

namespace disktree::service {

using json = nlohmann::json;
using namespace std::chrono_literals;

namespace {

// Versions of the protocol this server understands, oldest first
const char* const kVersions[] = {"2024-11-05", "2025-03-26", "2025-06-18"};

constexpr const char* kInstructions =
    "DiskTree reads the user's disks and explains where the space goes. Start with `scan` "
    "(a folder, or the whole PC), then use the other tools. Every tool only reads: nothing here "
    "removes, moves or changes files. When the user wants to free space, suggest items from "
    "`cleanup_suggestions` and always tell them what `what_breaks` says for each one; they "
    "remove things themselves in the DiskTree app, which asks them to confirm anything that "
    "breaks something. Sizes are bytes.";

json text_result(const json& data) {
    return {{"content", json::array({{{"type", "text"}, {"text", data.dump(1)}}})}};
}

json error_result(const std::string& message) {
    return {{"content", json::array({{{"type", "text"}, {"text", message}}})}, {"isError", true}};
}

json rpc_error(const json& id, int code, const std::string& message) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

json tool(const char* name, const char* title, const char* description, json properties = json::object(),
          json required = json::array()) {
    return {{"name", name},
            {"title", title},
            {"description", description},
            {"inputSchema", {{"type", "object"}, {"properties", std::move(properties)},
                             {"required", std::move(required)}}},
            {"annotations", {{"title", title}, {"readOnlyHint", true}, {"destructiveHint", false},
                             {"idempotentHint", true}, {"openWorldHint", false}}}};
}

std::string str_arg(const json& a, const char* k, const std::string& def = {}) {
    auto it = a.find(k);
    return it != a.end() && it->is_string() ? it->get<std::string>() : def;
}

size_t num_arg(const json& a, const char* k, size_t def, size_t lo, size_t hi) {
    auto it = a.find(k);
    if (it == a.end() || !it->is_number()) return def;
    double v = it->get<double>();
    if (!(v >= double(lo))) return lo;
    return std::min(hi, size_t(v));
}

// A suggestion without the fields only the app's screen needs
json brief_suggestion(const json& s) {
    json j = {{"path", s.value("path", "")}, {"size", s.value("size", 0ull)},
              {"group", s.value("group", "")}, {"risk", s.value("risk", "")},
              {"why", s.value("reason", "")}};
    if (s.contains("owner") && !s["owner"].get<std::string>().empty()) j["owner"] = s["owner"];
    if (s.contains("impact")) {
        const auto& im = s["impact"];
        j["if_removed"] = {{"severity", im.value("severity", "")}, {"what_happens", im.value("headline", "")}};
        if (!im.value("recover", "").empty()) j["if_removed"]["how_to_get_it_back"] = im["recover"];
    }
    return j;
}

}  // namespace

McpServer::McpServer(Engine& engine) : _engine(engine) {}

json McpServer::tool_list() {
    json path_prop = {{"type", "string"}, {"description", "Full path, for example C:\\Users\\me\\Downloads"}};
    return json::array({
        tool("scan", "Scan a folder or the whole PC",
             "Scans a folder, or every fixed drive when whole_pc is true, so the other tools have "
             "something to answer from. A whole PC usually takes under a minute. If it is still "
             "running when this returns, call scan_status.",
             {{"path", path_prop},
              {"whole_pc", {{"type", "boolean"}, {"description", "Scan every fixed drive"}}}}),
        tool("scan_status", "Scan progress", "Whether a scan is running, its progress, and the finished scan's totals."),
        tool("overview", "Where the space goes",
             "The scanned folder's totals, its biggest folders, and space by type of file and by role "
             "(your files, apps, caches, rebuildable build output, leftovers, system)."),
        tool("apps_and_projects", "Apps and projects",
             "The knowledge graph: which apps keep which folders and how much space each app uses, "
             "and which code projects have build output and how big it is."),
        tool("find", "Find by name",
             "Finds apps, projects, folders and files whose name or path contains the text, biggest first.",
             {{"query", {{"type", "string"}, {"description", "Part of a name or path"}}},
              {"limit", {{"type", "integer"}, {"description", "At most this many of each kind (default 20)"}}}},
             json::array({"query"})),
        tool("folder", "Look inside a folder",
             "What a folder is (its role, owner and why DiskTree thinks so) and its biggest contents.",
             {{"path", path_prop}}, json::array({"path"})),
        tool("what_breaks", "What removing it would do",
             "What happens if a folder or file is removed: what stops working, whether it can be "
             "rebuilt or reinstalled, and how to get it back. Always check this before suggesting "
             "that the user remove something.",
             {{"path", path_prop},
              {"duplicate_of", {{"type", "string"}, {"description", "An identical copy that stays, if this is a duplicate"}}}},
             json::array({"path"})),
        tool("cleanup_suggestions", "Cleanup suggestions",
             "What DiskTree suggests removing, biggest first, each with its risk and what happens if "
             "it is removed. The user removes things in the DiskTree app, not through this tool.",
             {{"limit", {{"type", "integer"}, {"description", "At most this many (default 30)"}}}}),
        tool("largest_files", "Largest files", "The biggest files in the scan.",
             {{"limit", {{"type", "integer"}, {"description", "How many (default 25)"}}}}),
        tool("growth", "How the drives fill up",
             "Free space over time for each drive, when it will be full at the current rate, and "
             "what grew since the last snapshot from a day or more ago."),
        tool("duplicates", "Duplicate files",
             "Finds files with identical content (1 MB or bigger by default) and how much space the "
             "extra copies take. Copies that something depends on are marked.",
             {{"min_size_mb", {{"type", "number"}, {"description", "Smallest file to compare, in MB (default 1)"}}},
              {"limit", {{"type", "integer"}, {"description", "At most this many groups (default 20)"}}}}),
        tool("disk_health", "Disk health",
             "Each physical disk's health: what Windows reports, and for NVMe drives the temperature, "
             "how much of its rated life is used, spare capacity, data written and errors, with "
             "DiskTree's verdict (good, watch, replace) and reasons. Needs no scan."),
    });
}

std::optional<json> McpServer::handle(const json& msg) {
    if (!msg.is_object() || msg.value("jsonrpc", "") != "2.0" || !msg.contains("method") ||
        !msg["method"].is_string())
        return msg.is_object() && msg.contains("id") ? std::optional(rpc_error(msg["id"], -32600, "Invalid request"))
                                                       : std::nullopt;
    const std::string method = msg["method"];
    const bool is_request = msg.contains("id");
    const json id = is_request ? msg["id"] : json();
    const json params = msg.value("params", json::object());

    if (!is_request) return std::nullopt;   // notifications/initialized, cancelled, ...

    auto reply = [&](json result) { return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}}; };

    if (method == "initialize") {
        std::string asked = params.value("protocolVersion", "");
        std::string version = kVersions[std::size(kVersions) - 1];
        for (const char* v : kVersions)
            if (asked == v) version = v;
        return reply({{"protocolVersion", version},
                      {"capabilities", {{"tools", {{"listChanged", false}}}}},
                      {"serverInfo", {{"name", "disktree"}, {"title", "DiskTree"}, {"version", DISKTREE_VERSION}}},
                      {"instructions", kInstructions}});
    }
    if (method == "ping") return reply(json::object());
    if (method == "tools/list") return reply({{"tools", tool_list()}});
    if (method == "tools/call") {
        if (!params.contains("name") || !params["name"].is_string())
            return rpc_error(id, -32602, "tools/call needs a tool name");
        std::string name = params["name"];
        json args = params.value("arguments", json::object());
        if (!args.is_object()) args = json::object();
        bool known = false;
        for (const auto& t : tool_list()) known |= t["name"] == name;
        if (!known) return rpc_error(id, -32602, "Unknown tool: " + name);
        try {
            return reply(call_tool(name, args));
        } catch (const NoScanError&) {
            return reply(error_result("Nothing has been scanned yet. Call scan first, with a folder or whole_pc."));
        } catch (const std::exception& e) {
            return reply(error_result(e.what()));
        }
    }
    if (method == "resources/list") return reply({{"resources", json::array()}});
    if (method == "prompts/list") return reply({{"prompts", json::array()}});
    return rpc_error(id, -32601, "Method not found: " + method);
}

json McpServer::call_tool(const std::string& name, const json& a) {
    if (name == "scan") {
        Engine::ScanRequest req;
        req.whole_pc = a.value("whole_pc", false);
        req.path = str_arg(a, "path");
        if (!req.whole_pc && req.path.empty())
            return error_result("Give a folder path, or set whole_pc to true.");
        if (_engine.status().value("running", false))
            return error_result("A scan is already running. Call scan_status to see its progress.");
        _engine.start_scan(req);
        bool done = _engine.wait_idle(wait_budget);
        json s = _engine.status();
        if (!done) return text_result({{"state", "still scanning"}, {"progress", s}, {"next", "Call scan_status in a few seconds."}});
        if (s.value("state", "") == "error") return error_result("The scan failed: " + s.value("error", ""));
        return text_result({{"state", "done"}, {"result", s.value("result", json::object())}});
    }
    if (name == "scan_status") return text_result(_engine.status());
    if (name == "overview") {
        json s = _engine.status();
        json cats = _engine.categories();
        json top = _engine.top_dirs(15);
        return text_result({{"scan", s.value("result", json::object())},
                            {"biggest_folders", top},
                            {"by_role", cats.value("roles", json::array())},
                            {"by_type", cats.value("categories", json::array())}});
    }
    if (name == "apps_and_projects") {
        json g = _engine.graph_overview();
        return text_result({{"counts", g["counts"]}, {"apps", g["owners"]}, {"projects", g["projects"]},
                            {"biggest_labelled_folders", g["folders"]},
                            {"sizes_may_be_out_of_date", g["stale"]}});
    }
    if (name == "find") {
        std::string q = str_arg(a, "query");
        if (q.empty()) return error_result("Give some text to look for.");
        size_t n = num_arg(a, "limit", 20, 1, 100);
        json graph = _engine.graph_search(q, "", n);
        json files = _engine.search(q, n);
        return text_result({{"apps_projects_folders", graph["nodes"]}, {"matches_by_name", files}});
    }
    if (name == "folder") {
        std::string p = str_arg(a, "path");
        if (p.empty()) return error_result("Give the folder's path.");
        json what = _engine.classify(p);
        json inside = _engine.node(p, 1, 25, 0.002);
        return text_result({{"what_it_is", what}, {"contents", inside}});
    }
    if (name == "what_breaks") {
        std::string p = str_arg(a, "path");
        if (p.empty()) return error_result("Give the path.");
        return text_result(_engine.impact(p, str_arg(a, "duplicate_of")));
    }
    if (name == "cleanup_suggestions") {
        json adv = _engine.advice();
        size_t n = num_arg(a, "limit", 30, 1, 200);
        json items = json::array();
        std::vector<json> all(adv["items"].begin(), adv["items"].end());
        std::stable_sort(all.begin(), all.end(), [](const json& x, const json& y) {
            return x.value("size", 0ull) > y.value("size", 0ull);
        });
        for (size_t i = 0; i < all.size() && i < n; ++i) items.push_back(brief_suggestion(all[i]));
        json groups = json::array();
        for (const auto& g : adv["groups"])
            groups.push_back({{"group", g["id"]}, {"title", g["title"]}, {"size", g["size"]},
                              {"safe_size", g["safe_size"]}, {"count", g["count"]}});
        return text_result({{"total", adv["total"]}, {"safe_total", adv["safe_total"]}, {"groups", groups},
                            {"suggestions", items}, {"shown", items.size()}, {"of", all.size()},
                            {"note", "Nothing is removed by this tool. The user removes items in the DiskTree app."}});
    }
    if (name == "largest_files") return text_result(_engine.top_files(num_arg(a, "limit", 25, 1, 200)));
    if (name == "growth") {
        std::string scan_path;
        json st = _engine.status();
        if (auto r = st.find("result"); r != st.end() && r->is_object()) scan_path = r->value("scan_path", "");
        json h = _engine.history(scan_path);
        json out = {{"drives", json::array()}};
        for (const auto& d : h["drives"]) {
            json dj = d;
            // The raw samples are many; keep the first and last few
            if (dj.contains("points") && dj["points"].size() > 12) {
                json pts = json::array();
                const auto& p = dj["points"];
                for (size_t i = 0; i < 4; ++i) pts.push_back(p[i]);
                for (size_t i = p.size() - 8; i < p.size(); ++i) pts.push_back(p[i]);
                dj["points"] = pts;
                dj["points_note"] = "First 4 and last 8 of " + std::to_string(p.size()) + " samples";
            }
            out["drives"].push_back(std::move(dj));
        }
        if (h.contains("baseline") && h["baseline"].is_number_integer()) {
            try { out["grew_since_snapshot"] = _engine.diff(h["baseline"].get<int64_t>(), 15); }
            catch (const std::exception&) { /* the snapshot no longer matches */ }
        }
        return text_result(out);
    }
    if (name == "disk_health") return text_result({{"disks", disk_health_json()}});
    if (name == "duplicates") {
        double mb = 1.0;
        if (auto it = a.find("min_size_mb"); it != a.end() && it->is_number()) mb = std::max(0.01, it->get<double>());
        size_t n = num_arg(a, "limit", 20, 1, 200);
        json cur = _engine.duplicates(n);
        if (cur.value("state", "") != "running") _engine.start_duplicates(uint64_t(mb * 1024 * 1024));
        auto until = std::chrono::steady_clock::now() + wait_budget;
        while (std::chrono::steady_clock::now() < until) {
            cur = _engine.duplicates(n);
            if (cur.value("state", "") != "running") break;
            std::this_thread::sleep_for(100ms);
        }
        if (cur.value("state", "") == "running")
            return text_result({{"state", "still comparing"}, {"progress", cur}, {"next", "Call duplicates again in a few seconds."}});
        return text_result(cur);
    }
    return error_result("Unknown tool: " + name);
}

json disk_health_json() {
    json arr = json::array();
    for (const auto& d : platform::disk_health()) {
        json j = {{"number", d.number}, {"model", d.model}, {"bus", d.bus}, {"media", d.media},
                  {"size", d.size}, {"status", d.status}, {"drives", d.drives},
                  {"verdict", d.verdict}, {"notes", d.notes}, {"nvme", nullptr}};
        if (d.nvme) {
            const auto& n = *d.nvme;
            j["nvme"] = {{"temperature_c", n.temperature_c}, {"life_used_pct", n.life_used_pct},
                         {"spare_pct", n.spare_pct}, {"spare_threshold", n.spare_threshold},
                         {"bytes_read", n.bytes_read}, {"bytes_written", n.bytes_written},
                         {"power_on_hours", n.power_on_hours}, {"power_cycles", n.power_cycles},
                         {"unsafe_shutdowns", n.unsafe_shutdowns}, {"media_errors", n.media_errors},
                         {"critical_warning", n.critical_warning}};
        }
        arr.push_back(std::move(j));
    }
    return arr;
}

int run_mcp_server(Engine& engine, std::istream& in, std::ostream& out) {
    McpServer server(engine);
    std::string line;
    auto send = [&](const json& j) {
        out << j.dump() << '\n';
        out.flush();
    };
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.find_first_not_of(" \t") == std::string::npos) continue;
        json msg = json::parse(line, nullptr, false);
        if (msg.is_discarded()) {
            send(rpc_error(nullptr, -32700, "Parse error"));
            continue;
        }
        if (msg.is_array()) {   // a batch (older protocol versions)
            json replies = json::array();
            for (const auto& m : msg)
                if (auto r = server.handle(m)) replies.push_back(std::move(*r));
            if (!replies.empty()) send(replies);
            continue;
        }
        if (auto r = server.handle(msg)) send(*r);
    }
    return 0;
}

}  // namespace disktree::service
