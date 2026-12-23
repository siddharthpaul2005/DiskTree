// Phase 2 release gate: one "test drive" with known junk, duplicates and
// fake app folders. Run on its own with:  disktree_tests "[gate]"
//
// It checks three things, end to end through the engine:
//   1. Findings are exact: the advice lists precisely the expected items,
//      with exact sizes and risks, and the duplicate finder reports exactly
//      the expected group (a hard link is not a duplicate).
//   2. Nothing changes without confirmation: dry runs leave every file
//      byte-identical, and protected folders are refused.
//   3. Undo works: after a real cleanup, undo restores every file
//      byte-identical, for recycling, duplicate removal and moves.

#include <catch2/catch_test_macros.hpp>

#include "disktree/intel/actions.hpp"
#include "disktree/intel/classifier.hpp"
#include "disktree/platform/drives.hpp"
#include "disktree/service/engine.hpp"
#include "temp_tree.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <thread>

using namespace disktree;
using namespace disktree::intel;
using namespace disktree::service;
using json = nlohmann::json;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

constexpr uint64_t MiB = 1 << 20;

std::string u8(const fs::path& p) {
    auto s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

void age(const fs::path& p, int days) {
    fs::last_write_time(p, fs::file_time_type::clock::now() - std::chrono::hours(24 * days));
}

// Every file gets its own content, so only the intended copies are duplicates
void put(const fs::path& p, uint64_t size, char fill) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    std::string s(size, fill);
    f.write(s.data(), std::streamsize(s.size()));
}

// path -> size and content hash of every file, "dir" for every folder
using Fingerprint = std::map<std::string, std::string>;

Fingerprint fingerprint(const fs::path& root) {
    Fingerprint fp;
    for (auto it = fs::recursive_directory_iterator(root); it != fs::recursive_directory_iterator(); ++it) {
        std::string rel = u8(fs::relative(it->path(), root));
        if (it->is_symlink()) { fp[rel] = "link"; it.disable_recursion_pending(); continue; }
        if (it->is_directory()) { fp[rel] = "dir"; continue; }
        std::ifstream f(it->path(), std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        fp[rel] = std::to_string(it->file_size()) + ":" + std::to_string(std::hash<std::string>{}(ss.str()));
    }
    return fp;
}

// Entries of `fp` that aren't at or under any of `gone`
Fingerprint without(const Fingerprint& fp, const std::vector<std::string>& gone) {
    Fingerprint out;
    for (const auto& [k, v] : fp) {
        bool under = false;
        for (const auto& g : gone)
            if (k == g || (k.size() > g.size() && k.compare(0, g.size(), g) == 0 && (k[g.size()] == '\\' || k[g.size()] == '/')))
                under = true;
        if (!under) out[k] = v;
    }
    return out;
}

// Readable difference between two fingerprints, for failure messages
std::string diff(const Fingerprint& a, const Fingerprint& b) {
    std::string out;
    for (const auto& [k, v] : a)
        if (auto it = b.find(k); it == b.end()) out += "  only before: " + k + "\n";
        else if (it->second != v) out += "  changed: " + k + "\n";
    for (const auto& [k, v] : b)
        if (!a.contains(k)) out += "  only after: " + k + "\n";
    return out;
}

struct TestDrive {
    test::TempTree t, db;
    std::shared_ptr<Environment> env = std::make_shared<Environment>();
    std::unique_ptr<Engine> engine;
    fs::path root, profile, local;

    TestDrive() {
        root    = t.path();
        profile = root / "Users" / "me";
        local   = profile / "AppData" / "Local";
        auto& d = env->dirs;
        d.windows       = u8(root / "Windows");
        d.program_files = u8(root / "Program Files");
        d.program_data  = u8(root / "ProgramData");
        d.profile       = u8(profile);
        d.appdata       = u8(profile / "AppData" / "Roaming");
        d.local_appdata = u8(local);
        d.temp          = u8(local / "Temp");
        d.documents     = u8(profile / "Documents");
        d.downloads     = u8(profile / "Downloads");
        env->apps.push_back({"Foo App", "Foo Corp", u8(root / "Program Files" / "FooApp")});

        // Windows and apps: never offered
        put(root / "Windows/System32/kernel.dll", 3 * MiB, 'A');
        put(root / "Program Files/FooApp/foo.exe", 2 * MiB, 'B');           // installed
        put(root / "Program Files/GhostApp/ghost.dll", 3 * MiB, 'C');       // uninstalled
        age(root / "Program Files/GhostApp/ghost.dll", 400);

        // Junk
        put(local / "Temp/junk1.tmp", 4 * MiB, 'D');
        put(local / "Temp/junk2.tmp", 1 * MiB, 'E');
        put(local / "Google/Chrome/User Data/Default/Cache/data_1", 5 * MiB, 'F');
        put(profile / "idle/package.json", 10, 'G');                        // idle project
        put(profile / "idle/node_modules/lib/index.js", 6 * MiB, 'H');
        age(profile / "idle/package.json", 90);
        age(profile / "idle/node_modules/lib/index.js", 90);
        put(profile / "active/Cargo.toml", 10, 'I');                        // project in use
        put(profile / "active/target/debug/app.exe", 3 * MiB, 'J');
        put(profile / "Downloads/setup.exe", 2 * MiB, 'K');
        age(profile / "Downloads/setup.exe", 200);
        put(profile / "Downloads/old.zip", 1 * MiB, 'L');
        age(profile / "Downloads/old.zip", 200);
        put(profile / "Downloads/new.msi", 2 * MiB, 'M');                   // too recent

        // Your files
        put(profile / "Documents/report.pdf", 2 * MiB, 'N');
        put(profile / "Pictures/holiday.jpg", 2 * MiB, 'P');
        put(profile / "Pictures/backup/holiday (copy).jpg", 2 * MiB, 'P');  // real duplicate
        fs::create_hard_link(profile / "Pictures/holiday.jpg",
                             profile / "Pictures/holiday-link.jpg");         // same file, two names
        put(profile / "Pictures/other.jpg", 2 * MiB, 'Q');                  // same size, other content
        put(profile / "Videos/Edits/cut.mp4", 3 * MiB, 'R');                // moved to another drive

        Engine::Options o{db.path() / "gate.db"};
        o.environment = env;
        engine = std::make_unique<Engine>(o);
        rescan();
    }

    void rescan() {
        Engine::ScanRequest r;
        r.path = u8(root);
        r.threads = 4;
        r.default_excludes = false;
        engine->start_scan(r);
        REQUIRE(engine->wait_idle(30s));
        REQUIRE(engine->status()["state"] == "done");
    }

    std::string p(const fs::path& rel) const { return u8(root / rel); }

    json run_job() const {
        REQUIRE(engine->wait_job(30s));
        json job = engine->action_job();
        REQUIRE(job["state"] == "done");
        return job["result"];
    }
};

std::set<std::string> advice_keys(const json& a) {
    std::set<std::string> s;
    for (const auto& it : a["items"])
        s.insert(it["group"].get<std::string>() + "|" + it["name"].get<std::string>() + "|" +
                 it["risk"].get<std::string>() + "|" + std::to_string(it["size"].get<uint64_t>()));
    return s;
}

const json* item(const json& a, const std::string& name) {
    for (const auto& it : a["items"])
        if (it["name"] == name) return &it;
    return nullptr;
}

json find_duplicates(Engine& e) {
    e.start_duplicates(MiB);
    json d;
    for (int i = 0; i < 500; ++i) {
        d = e.duplicates(50);
        if (d["state"] != "running") break;
        std::this_thread::sleep_for(20ms);
    }
    return d;
}

} // namespace

#ifdef _WIN32
TEST_CASE("gate: findings are exact", "[gate]") {
    TestDrive td;

    // Fake app folders are told apart
    CHECK(td.engine->classify(td.p("Program Files/FooApp"))["role"] == "app");
    CHECK(td.engine->classify(td.p("Program Files/FooApp"))["owner"] == "Foo App");
    CHECK(td.engine->classify(td.p("Program Files/GhostApp"))["role"] == "leftover");
    CHECK(td.engine->classify(td.p("Windows/System32"))["role"] == "system");
    CHECK(td.engine->classify(td.p("Users/me/Documents"))["role"] == "user");
    CHECK(td.engine->classify(td.p("Users/me/Pictures"))["role"] == "user");

    // Exactly these suggestions, nothing more, nothing less
    json a = td.engine->advice();
    std::set<std::string> expected = {
        "caches|Temp|safe|"          + std::to_string(5 * MiB),
        "caches|Cache|safe|"         + std::to_string(5 * MiB),
        "dev|node_modules|safe|"     + std::to_string(6 * MiB),
        "dev|target|review|"         + std::to_string(3 * MiB),
        "downloads|setup.exe|safe|"  + std::to_string(2 * MiB),
        "downloads|old.zip|review|"  + std::to_string(1 * MiB),
    };
    // the leftover's risk is the classifier's call; check it separately
    auto got = advice_keys(a);
    const json* ghost = item(a, "GhostApp");
    REQUIRE(ghost);
    CHECK((*ghost)["group"] == "leftovers");
    CHECK((*ghost)["size"] == 3 * MiB);
    CHECK((*ghost)["risk"] != "safe");   // a whole program folder is never pre-selected
    got.erase("leftovers|GhostApp|" + (*ghost)["risk"].get<std::string>() + "|" + std::to_string(3 * MiB));
    CHECK(got == expected);
    CHECK(a["total"] == 25 * MiB);

    for (const auto& it : a["items"]) {
        CHECK_FALSE(it["reason"].get<std::string>().empty());   // every item says why
        if (it["name"] == "Temp") CHECK(it["keep_folder"] == true);
    }

    // Duplicates: one group, the copy; the hard link is the same file, not a copy
    json d = find_duplicates(*td.engine);
    REQUIRE(d["state"] == "done");
    REQUIRE(d["count"] == 1);
    json g = d["groups"][0];
    CHECK(g["size"] == 2 * MiB);
    CHECK(g["wasted"] == 2 * MiB);
    REQUIRE(g["files"].size() == 2);
    std::set<std::string> names;
    for (const auto& f : g["files"]) {
        std::string path = f.is_string() ? f.get<std::string>() : f["path"].get<std::string>();
        names.insert(fs::path(path).filename().string());
    }
    CHECK(names.contains("holiday (copy).jpg"));
    CHECK_FALSE(names.contains("other.jpg"));
}

TEST_CASE("gate: nothing changes without confirmation", "[gate]") {
    TestDrive td;
    const Fingerprint before = fingerprint(td.root);
    json a = td.engine->advice();

    std::vector<Engine::RecycleItem> all;
    for (const auto& it : a["items"]) all.push_back({it["path"], it.value("keep_folder", false)});
    size_t offered = all.size();
    // a confused or malicious request: Windows, an app, your documents, the profile
    for (const char* rel : {"Windows/System32", "Program Files/FooApp", "Users/me/Documents", "Users/me", "Users"})
        all.push_back({td.p(rel), false});

    json plan = td.engine->recycle(all, true, "");
    for (const auto& it : plan["items"])
        if (!it["ok"].get<bool>()) UNSCOPED_INFO("blocked: " << it["path"].get<std::string>() << " -- " << it["problem"].get<std::string>());
    CHECK(plan["count"] == offered);
    CHECK(plan["blocked"] == 5);   // the leftover is allowed, the installed app is not
    CHECK(fingerprint(td.root) == before);

    // a protected folder is refused for real, too
    CHECK_THROWS_AS(td.engine->recycle({{td.p("Users/me/Documents"), false}}, false, ""), BadRequestError);
    CHECK(fingerprint(td.root) == before);

    // a move plan changes nothing either
    json mv = td.engine->move_folder(td.p("Users/me/Videos/Edits"), u8(td.root / "Users"), true);
    CHECK(fingerprint(td.root) == before);

    // nothing was recorded as done
    for (const auto& act : td.engine->list_actions(50)) CHECK(act["state"] != "done");
}

TEST_CASE("gate: undo restores everything", "[gate][actions]") {
    TestDrive td;
    const Fingerprint before = fingerprint(td.root);
    json a = td.engine->advice();

    // What the Clean up screen pre-selects: the safe items
    std::vector<Engine::RecycleItem> safe;
    for (const auto& it : a["items"])
        if (it["risk"] == "safe") safe.push_back({it["path"], it.value("keep_folder", false)});
    REQUIRE(safe.size() == 4);

    json started = td.engine->recycle(safe, false, "gate cleanup");
    REQUIRE(started["started"] == true);
    json r = td.run_job();
    CHECK(r["state"] == "done");
    CHECK(r["bytes"] == 18 * MiB);

    // Only the selected items are gone; the Temp folder itself stays
    Fingerprint after = fingerprint(td.root);
    Fingerprint want = without(before, {
        "Users\\me\\AppData\\Local\\Temp\\junk1.tmp",
        "Users\\me\\AppData\\Local\\Temp\\junk2.tmp",
        "Users\\me\\AppData\\Local\\Google\\Chrome\\User Data\\Default\\Cache\\data_1",
        "Users\\me\\idle\\node_modules",
        "Users\\me\\Downloads\\setup.exe"});
    INFO(diff(want, after));
    CHECK(after == want);
    CHECK(fs::exists(td.local / "Temp"));                // caches are emptied, the folders stay

    json acts = td.engine->list_actions(10);
    REQUIRE(acts.size() == 1);
    REQUIRE(acts[0]["undoable"] == true);
    td.engine->undo_action(acts[0]["id"]);
    CHECK(td.run_job()["state"] == "done");
    CHECK(fingerprint(td.root) == before);

    // The uninstalled program's leftover folder can be removed too, and undone
    td.rescan();
    REQUIRE(td.engine->recycle({{td.p("Program Files/GhostApp"), false}}, false, "")["started"] == true);
    CHECK(td.run_job()["bytes"] == 3 * MiB);
    CHECK_FALSE(fs::exists(td.root / "Program Files/GhostApp"));
    CHECK(fs::exists(td.root / "Program Files/FooApp/foo.exe"));   // the installed one stays
    td.engine->undo_action(td.engine->list_actions(10)[0]["id"]);
    CHECK(td.run_job()["state"] == "done");
    CHECK(fingerprint(td.root) == before);

    // Removing a duplicate copy, then undo
    td.rescan();
    json d = find_duplicates(*td.engine);
    REQUIRE(d["count"] == 1);
    std::string copy = td.p("Users/me/Pictures/backup/holiday (copy).jpg");
    REQUIRE(td.engine->recycle({{copy, false}}, false, "Removed 1 duplicate copy")["started"] == true);
    CHECK(td.run_job()["bytes"] == 2 * MiB);
    CHECK_FALSE(fs::exists(copy));
    CHECK(fs::exists(td.profile / "Pictures/holiday.jpg"));   // the original stays
    td.engine->undo_action(td.engine->list_actions(10)[0]["id"]);
    CHECK(td.run_job()["state"] == "done");
    CHECK(fingerprint(td.root) == before);
}

TEST_CASE("gate: a moved folder works through its link and undo brings it back", "[gate][actions]") {
    TestDrive td;
    std::string here = u8(td.root.root_path());
    std::string other;
    for (const auto& d : platform::list_drives())
        if (d.ready && d.type == "fixed" && _stricmp(d.root.c_str(), here.c_str()) != 0 &&
            d.free_bytes > (1ull << 30)) { other = d.root; break; }
    if (other.empty()) { SUCCEED("only one fixed drive: skipping the move"); return; }

    fs::path dest = fs::path(other) / ("disktree_gate_" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    if (!fs::create_directories(dest, ec)) { SUCCEED("can't write to " + other); return; }
    struct Cleanup { fs::path p; ~Cleanup() { std::error_code e; fs::remove_all(p, e); } } cleanup{dest};

    const Fingerprint before = fingerprint(td.root);
    fs::path src = td.profile / "Videos" / "Edits";

    json plan = td.engine->move_folder(u8(src), u8(dest), true);
    CHECK(fingerprint(td.root) == before);

    REQUIRE(td.engine->move_folder(u8(src), u8(dest), false)["started"] == true);
    CHECK(td.run_job()["state"] == "done");
    CHECK(is_link_to(u8(src), u8(dest / "Edits")));       // a link now stands at the old path
    CHECK(fs::exists(dest / "Edits" / "cut.mp4"));
    CHECK(fs::file_size(src / "cut.mp4") == 3 * MiB);   // still reachable at the old path

    td.engine->undo_action(td.engine->list_actions(10)[0]["id"]);
    CHECK(td.run_job()["state"] == "done");
    CHECK(fingerprint(td.root) == before);
    CHECK_FALSE(fs::exists(dest / "Edits"));
}
#endif
