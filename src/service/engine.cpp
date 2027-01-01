#include "disktree/service/engine.hpp"
#include "disktree/core/arena.hpp"
#include "disktree/intel/actions.hpp"
#include "disktree/intel/advisor.hpp"
#include "disktree/intel/history.hpp"
#include "disktree/intel/impact.hpp"
#include "disktree/platform/drives.hpp"
#include "disktree/version.hpp"

#include <map>
#include <algorithm>
#include <cctype>
#include <queue>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace disktree::service {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

fs::path u8path(const std::string& s) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

json file_json(const FileNode* f) {
    return {{"type", "file"}, {"name", std::string(f->name)}, {"path", f->path},
            {"size", f->size}, {"ext", std::string(f->extension)},
            {"modified", f->modified}, {"pct", f->pct_of_parent}};
}

json dir_summary(const DirNode* d) {
    return {{"type", "dir"}, {"name", std::string(d->name)}, {"path", d->path},
            {"size", d->size}, {"files", d->file_count}, {"dirs", d->dir_count},
            {"modified", d->newest_mtime}, {"pct", d->pct_of_parent},
            {"denied", d->scan_failed}};
}

// One directory + children down to `depth` levels (see Engine::node)
json dir_tree(const DirNode* d, int depth, size_t max_children, uint64_t min_size) {
    json j = dir_summary(d);
    if (depth <= 0) {
        j["has_children"] = !d->child_dirs.empty() || !d->child_files.empty();
        return j;
    }

    // Merge dirs and files (each already sorted by size desc)
    json children = json::array();
    size_t di = 0, fi = 0;
    uint64_t other_size = 0;
    uint64_t other_count = 0;
    while (di < d->child_dirs.size() || fi < d->child_files.size()) {
        bool take_dir = fi >= d->child_files.size() ||
                        (di < d->child_dirs.size() &&
                         d->child_dirs[di]->size >= d->child_files[fi]->size);
        uint64_t size = take_dir ? d->child_dirs[di]->size : d->child_files[fi]->size;
        bool keep = children.size() < max_children && size >= min_size && size > 0;
        if (keep) {
            if (take_dir) children.push_back(dir_tree(d->child_dirs[di], depth - 1,
                                                      max_children, min_size));
            else          children.push_back(file_json(d->child_files[fi]));
        } else {
            other_size += size;
            ++other_count;
        }
        take_dir ? ++di : ++fi;
    }
    if (other_count) {
        children.push_back({{"type", "other"},
                            {"name", std::to_string(other_count) + " smaller items"},
                            {"path", d->path}, {"size", other_size},
                            {"count", other_count},
                            {"pct", d->size ? double(other_size) / double(d->size) : 0.0}});
    }
    j["children"] = std::move(children);
    return j;
}

json delta_json(const FileDelta& d) {
    return {{"path", d.path}, {"before", d.size_before}, {"after", d.size_after},
            {"delta", d.delta()}};
}

json info_json(const SnapshotInfo& i) {
    return {{"id", i.id}, {"scan_path", i.scan_path}, {"label", i.label},
            {"created_at", i.created_at}, {"total_size", i.total_size},
            {"total_files", i.total_files}, {"total_dirs", i.total_dirs}};
}

} // namespace

Engine::Engine(Options opts)
    : _opts(std::move(opts)),
      _store(std::make_unique<SnapshotStore>(_opts.db_path.empty()
                                                 ? SnapshotStore::default_path()
                                                 : _opts.db_path))
{
    auto access = platform::enable_full_read_access();
    _elevated  = access.elevated;
    _full_read = access.full_read;
    _intel     = std::make_unique<intel::IntelStore>(_store->path());

    if (_opts.sample_usage) {
        _sampler = std::thread([this] {
            std::unique_lock lock(_sampler_mtx);
            while (!_stopping) {
                lock.unlock();
                try { record_usage(false); } catch (...) {}
                lock.lock();
                _sampler_cv.wait_for(lock, std::chrono::minutes(15), [this] { return _stopping; });
            }
        });
    }
}

Engine::~Engine() {
    _cancel     = true;
    _dup_cancel = true;
    _job_cancel = true;
    {
        std::lock_guard lock(_sampler_mtx);
        _stopping = true;
    }
    _sampler_cv.notify_all();
    if (_worker.joinable())     _worker.join();
    if (_dup_worker.joinable()) _dup_worker.join();
    if (_job_worker.joinable()) _job_worker.join();
    if (_sampler.joinable())    _sampler.join();
}

json Engine::health() const {
    return {{"name", "disktree"}, {"version", DISKTREE_VERSION},
            {"db", _store->path().string()},
            {"elevated", _elevated}, {"full_read", _full_read}};
}

json Engine::drives() const {
    json arr = json::array();
    for (const auto& d : platform::list_drives()) {
        arr.push_back({{"root", d.root}, {"label", d.label}, {"filesystem", d.filesystem},
                       {"type", d.type}, {"total", d.total_bytes}, {"free", d.free_bytes},
                       {"used", d.total_bytes >= d.free_bytes ? d.total_bytes - d.free_bytes : 0},
                       {"ready", d.ready}});
    }
    return arr;
}

json Engine::places() const {
    json arr = json::array();
    for (const auto& p : platform::list_places())
        arr.push_back({{"id", p.id}, {"name", p.name}, {"path", p.path}});
    return arr;
}

// Fixed drives that can be read right now (no USB sticks, DVDs or network shares)
// Used/free space of the drives a scan covers completely: the drive itself
// for a scan of a drive root, every fixed drive for the whole PC.
// null when the scan is of an ordinary folder.
static json volume_usage(const std::vector<std::string>& roots) {
    if (roots.empty()) return nullptr;
    uint64_t total = 0, free = 0, mft = 0;
    bool mft_known = true;
    json names = json::array();
    for (const auto& d : platform::list_drives()) {
        bool match = std::any_of(roots.begin(), roots.end(),
                                 [&](const std::string& r) { return lower(r) == lower(d.root); });
        if (!match || !d.ready) continue;
        total += d.total_bytes;
        free  += d.free_bytes;
        names.push_back(d.root);
        if (auto m = platform::file_table_bytes(d.root)) mft += *m;
        else mft_known = false;
    }
    if (names.empty()) return nullptr;
    json v = {{"total", total}, {"free", free}, {"used", total - std::min(total, free)},
              {"drives", names}};
    // Only with administrator rights; the UI then splits it out of "hidden"
    v["file_table"] = mft_known ? json(mft) : json(nullptr);
    return v;
}

static std::vector<std::string> whole_pc_roots() {
    std::vector<std::string> roots;
    for (const auto& d : platform::list_drives())
        if (d.ready && d.type == "fixed") roots.push_back(d.root);
    return roots;
}

void Engine::start_scan(const ScanRequest& req_in) {
    ScanRequest req = req_in;
    if (req.whole_pc) {
        if (whole_pc_roots().empty()) throw BadRequestError("No readable fixed drives found");
        req.path = kWholePc;
    } else {
        if (req.path.empty()) throw BadRequestError("No path given");
        std::error_code ec;
        fs::path p = u8path(req.path);
        if (!fs::exists(p, ec))       throw BadRequestError("Path does not exist: " + req.path);
        if (!fs::is_directory(p, ec)) throw BadRequestError("Not a folder: " + req.path);
    }

    std::lock_guard lock(_state_mtx);
    if (_state == "scanning" || _state == "building")
        throw BadRequestError("A scan is already running");
    if (_worker.joinable()) _worker.join();   // previous scan has finished

    _cancel    = false;
    _state     = "scanning";
    _error.clear();
    _scan_path = req.path;
    _started   = std::chrono::steady_clock::now();
    _progress  = std::make_shared<utils::ProgressTracker>();
    _worker    = std::thread([this, req] { run_scan(req); });
}

void Engine::cancel_scan() {
    _cancel = true;
}

void Engine::run_scan(ScanRequest req) {
    std::shared_ptr<utils::ProgressTracker> progress;
    {
        std::lock_guard lock(_state_mtx);
        progress = _progress;
    }
    auto finish = [this](const std::string& state, const std::string& error = "") {
        std::lock_guard lock(_state_mtx);
        _state        = state;
        _error        = error;
        _last_elapsed = std::chrono::duration<double>(
                            std::chrono::steady_clock::now() - _started).count();
        _state_cv.notify_all();
    };

    try {
        Scanner::Config cfg;
        if (req.default_excludes) cfg.exclude_patterns = Scanner::default_excludes();
        cfg.exclude_patterns.insert(cfg.exclude_patterns.end(),
                                    req.excludes.begin(), req.excludes.end());
        cfg.n_threads = req.threads;
        cfg.cancel    = &_cancel;

        Scanner scanner(*progress);
        auto cur = std::make_shared<Current>();
        if (req.whole_pc) {
            // Scan each fixed drive, then hang them all under one "This PC" node
            auto t0 = std::chrono::steady_clock::now();
            for (const auto& root : whole_pc_roots()) {
                cur->parts.push_back(scanner.scan(u8path(root), cfg));
                if (cur->parts.back().cancelled) { finish("cancelled"); return; }
            }
            ScanResult& r = cur->result;
            r.arena = std::make_unique<ScanArena>();
            DirNode* top = r.arena->alloc_dir();
            top->path   = kWholePc;
            top->name   = top->path;
            top->depth  = 0;
            top->parent = nullptr;
            for (auto& part : cur->parts) {
                part.root->parent = top;
                top->child_dirs.push_back(part.root);
                r.skipped.insert(r.skipped.end(), part.skipped.begin(), part.skipped.end());
                r.total_allocated += part.total_allocated;
            }
            r.root        = top;
            r.scan_path   = u8path(kWholePc);
            r.scanned_at  = std::chrono::system_clock::now();
            r.elapsed_sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            r.platform    = cur->parts.empty() ? "" : cur->parts.front().platform;
            r.method      = !cur->parts.empty() && std::all_of(cur->parts.begin(), cur->parts.end(),
                                [](const ScanResult& x) { return x.method == "mft"; }) ? "mft" : "walk";
        } else {
            cur->result = scanner.scan(u8path(req.path), cfg);
            if (cur->result.cancelled) { finish("cancelled"); return; }
        }

        {
            // `complete`: the scan covered whole drive(s), so drive used minus
            // what it found is space no listing can show
            std::vector<std::string> roots;
            bool complete = true;
            if (req.whole_pc) {
                for (const auto& part : cur->parts) roots.push_back(part.root->path);
            } else {
                fs::path p = cur->result.scan_path;
                complete = p.has_root_path() && p.relative_path().empty();
                if (p.has_root_path()) {
                    auto u8 = p.root_path().u8string();
                    roots.emplace_back(reinterpret_cast<const char*>(u8.data()), u8.size());
                }
            }
            cur->volume = volume_usage(roots);
            if (!cur->volume.is_null()) cur->volume["complete"] = complete;
        }

        { std::lock_guard lock(_state_mtx); _state = "building"; }
        Builder{}.build(cur->result);
        cur->index.build(cur->result);

        cur->by_path.reserve(cur->index.total_dirs() + 1);
        cur->by_path.emplace(normalise_scan_path(cur->result.root->path), cur->result.root);
        for (const DirNode* d : cur->index.top_dirs(cur->index.total_dirs()))
            cur->by_path.emplace(normalise_scan_path(d->path), d);

        cur->env = environment();
        cur->cls = intel::Classifier(cur->env).run(cur->result);
        cur->graph = intel::build_graph(cur->result, cur->cls, cur->env);
        cur->finished_at = std::chrono::duration_cast<std::chrono::seconds>(
                               cur->result.scanned_at.time_since_epoch()).count();

        if (_cancel) { finish("cancelled"); return; }
        {
            std::unique_lock lock(_result_mtx);
            _current = cur;
        }
        {
            // duplicates found in an older scan point into its tree: drop them
            std::lock_guard lock(_dup_mtx);
            if (_dup_state != "running") { _dup_state = "idle"; _dup_groups.clear(); _dup_scan.reset(); }
        }
        if (_opts.auto_snapshot) { try { auto_snapshot(*cur); } catch (...) {} }
        finish("done");
        if (_opts.sample_usage) { try { record_usage(true); } catch (...) {} }
    } catch (const std::exception& e) {
        finish("error", e.what());
    }
}

json Engine::status() const {
    json j;
    {
        std::lock_guard lock(_state_mtx);
        bool running = _state == "scanning" || _state == "building";
        auto p = _progress ? _progress->snapshot() : ScanProgress{};
        j["state"]        = _state;
        j["running"]      = running;
        j["scan_path"]    = _scan_path;
        j["error"]        = _error;
        j["files"]        = p.files_scanned;
        j["dirs"]         = p.dirs_scanned;
        j["bytes"]        = p.bytes_seen;
        j["current_path"] = (_progress && running) ? _progress->current_path() : "";
        j["elapsed"]      = running ? std::chrono::duration<double>(
                                          std::chrono::steady_clock::now() - _started).count()
                                    : _last_elapsed;
    }
    std::shared_lock lock(_result_mtx);
    if (_current) {
        const auto& r = _current->result;
        j["result"] = {{"scan_path", r.root->path}, {"total_size", r.total_size},
                       {"total_files", r.total_files}, {"total_dirs", r.total_dirs},
                       {"allocated", r.total_allocated}, {"volume", _current->volume},
                       {"elapsed", r.elapsed_sec}, {"skipped", r.skipped.size()},
                       {"method", r.method},
                       {"finished_at", std::chrono::duration_cast<std::chrono::seconds>(
                                           r.scanned_at.time_since_epoch()).count()}};
    } else {
        j["result"] = nullptr;
    }
    return j;
}

bool Engine::wait_idle(std::chrono::milliseconds timeout) const {
    std::unique_lock lock(_state_mtx);
    return _state_cv.wait_for(lock, timeout, [this] {
        return _state != "scanning" && _state != "building";
    });
}

std::shared_ptr<const Engine::Current> Engine::current_or_throw() const {
    std::shared_lock lock(_result_mtx);
    if (!_current) throw NoScanError();
    return _current;
}

json Engine::node(const std::string& path, int depth, size_t max_children,
                  double min_fraction) const {
    auto cur = current_or_throw();
    const DirNode* d = cur->result.root;
    if (!path.empty()) {
        auto it = cur->by_path.find(normalise_scan_path(path));
        if (it == cur->by_path.end()) throw NotFoundError("Folder not in this scan: " + path);
        d = it->second;
    }
    depth        = std::clamp(depth, 0, 6);
    max_children = std::clamp<size_t>(max_children, 1, 1000);
    min_fraction = std::clamp(min_fraction, 0.0, 0.5);
    auto min_size = uint64_t(double(d->size) * min_fraction);

    json j = dir_tree(d, depth, max_children, min_size);
    // Breadcrumb from the scan root down to this folder
    json crumbs = json::array();
    for (const DirNode* p = d; p; p = p->parent)
        crumbs.push_back({{"name", std::string(p->name)}, {"path", p->path}});
    std::reverse(crumbs.begin(), crumbs.end());
    j["breadcrumb"] = std::move(crumbs);
    return j;
}

json Engine::top_files(size_t n) const {
    auto cur = current_or_throw();
    json arr = json::array();
    for (const FileNode* f : cur->index.top_files(std::clamp<size_t>(n, 1, 1000)))
        arr.push_back(file_json(f));
    return arr;
}

json Engine::top_dirs(size_t n) const {
    auto cur = current_or_throw();
    json arr = json::array();
    for (const DirNode* d : cur->index.top_dirs(std::clamp<size_t>(n, 1, 1000)))
        arr.push_back(dir_summary(d));
    return arr;
}

json Engine::extensions(size_t n) const {
    auto cur = current_or_throw();
    json arr = json::array();
    size_t i = 0;
    for (const auto& e : cur->index.extensions()) {
        if (i++ >= std::clamp<size_t>(n, 1, 1000)) break;
        arr.push_back({{"ext", std::string(e.ext)}, {"size", e.total_bytes},
                       {"count", e.file_count}});
    }
    return arr;
}

json Engine::search(const std::string& query, size_t limit) const {
    auto cur = current_or_throw();
    std::string q = lower(query);
    limit = std::clamp<size_t>(limit, 1, 500);
    json files = json::array(), dirs = json::array();
    if (!q.empty()) {
        // Both lists are sorted by size, so the biggest matches come first
        for (const DirNode* d : cur->index.top_dirs(cur->index.total_dirs())) {
            if (dirs.size() >= limit) break;
            if (lower(d->name).find(q) != std::string::npos) dirs.push_back(dir_summary(d));
        }
        for (const FileNode* f : cur->index.top_files(cur->index.total_files())) {
            if (files.size() >= limit) break;
            if (lower(f->name).find(q) != std::string::npos) files.push_back(file_json(f));
        }
    }
    return {{"query", query}, {"dirs", std::move(dirs)}, {"files", std::move(files)}};
}

json Engine::list_snapshots() const {
    std::string current_key;
    {
        std::shared_lock lock(_result_mtx);
        if (_current) current_key = normalise_scan_path(_current->result.root->path);
    }
    json arr = json::array();
    for (const auto& i : _store->list()) {
        json j = info_json(i);
        j["matches_current"] = !current_key.empty() &&
                               normalise_scan_path(i.scan_path) == current_key;
        arr.push_back(std::move(j));
    }
    return arr;
}

json Engine::save_snapshot(const std::string& label) {
    auto cur = current_or_throw();
    int64_t id = _store->save(snapshot_from_scan(cur->result), label);
    auto info = _store->info(id);
    return info ? info_json(*info) : json{{"id", id}};
}

void Engine::delete_snapshot(int64_t id) {
    if (!_store->remove(id)) throw NotFoundError("No snapshot with id " + std::to_string(id));
}

json Engine::diff(int64_t snapshot_id, size_t limit) const {
    auto cur = current_or_throw();
    auto info = _store->info(snapshot_id);
    if (!info) throw NotFoundError("No snapshot with id " + std::to_string(snapshot_id));

    Snapshot before = _store->load(snapshot_id);
    Snapshot after  = snapshot_from_scan(cur->result);
    DiffResult d    = diff_snapshots(before, after);

    limit = std::clamp<size_t>(limit, 1, 2000);
    auto list = [limit](const std::vector<FileDelta>& v) {
        json arr = json::array();
        for (size_t i = 0; i < v.size() && i < limit; ++i) arr.push_back(delta_json(v[i]));
        return arr;
    };
    auto sum = [](const std::vector<FileDelta>& v) {
        int64_t s = 0;
        for (const auto& x : v) s += x.delta();
        return s;
    };
    return {
        {"snapshot", info_json(*info)},
        {"scan_path", after.scan_path},
        {"same_path", normalise_scan_path(before.scan_path) ==
                      normalise_scan_path(after.scan_path)},
        {"net_delta", d.net_delta},
        {"unchanged", d.unchanged},
        {"counts", {{"added", d.added.size()}, {"removed", d.removed.size()},
                    {"grown", d.grown.size()}, {"shrunk", d.shrunk.size()}}},
        {"bytes", {{"added", sum(d.added)}, {"removed", sum(d.removed)},
                   {"grown", sum(d.grown)}, {"shrunk", sum(d.shrunk)}}},
        {"dirs", list(d.dirs)},
        {"added", list(d.added)},
        {"removed", list(d.removed)},
        {"grown", list(d.grown)},
        {"shrunk", list(d.shrunk)},
    };
}

// ════════════════════════════════════════════════════════════════
// Storage intelligence (Phase 2)
// ════════════════════════════════════════════════════════════════

namespace {

int64_t unix_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch()).count();
}

json label_json(const intel::Label& l) {
    return {{"role", intel::role_id(l.role)}, {"role_label", intel::role_label(l.role)},
            {"category", l.force_category ? json(intel::category_id(l.category)) : json(nullptr)},
            {"risk", intel::risk_id(l.risk)}, {"fix", intel::fix_id(l.fix)},
            {"confidence", l.confidence}, {"rule", l.rule}, {"owner", l.owner},
            {"reason", l.reason}};
}

json entry_json(const intel::BinEntry& e) {
    return {{"original", e.original}, {"r", e.r_path}, {"i", e.i_path},
            {"size", e.size}, {"is_dir", e.is_dir}};
}

intel::BinEntry entry_from(const json& j) {
    intel::BinEntry e;
    e.original = j.value("original", "");
    e.r_path   = j.value("r", "");
    e.i_path   = j.value("i", "");
    e.size     = j.value("size", uint64_t(0));
    e.is_dir   = j.value("is_dir", false);
    return e;
}

json action_json(const intel::ActionRecord& a) {
    json data = json::parse(a.data, nullptr, false);
    json j = {{"id", a.id}, {"kind", a.kind}, {"created_at", a.created_at}, {"state", a.state},
              {"bytes", a.bytes}, {"title", a.title},
              {"undoable", (a.state == "done" || a.state == "partial") && a.kind != "empty-bin"}};
    if (!data.is_discarded()) {
        if (a.kind == "move") {
            j["src"]  = data.value("src", "");
            j["dest"] = data.value("dest", "");
        } else if (data.contains("items")) {
            json items = json::array();
            for (const auto& it : data["items"])
            {
                json item = {{"path", it.value("path", "")},
                             {"bytes", it.value("bytes", uint64_t(0))},
                             {"skipped", it.value("skipped", uint64_t(0))},
                             {"error", it.value("error", "")}};
                if (it.contains("impact")) item["impact"] = it["impact"];
                items.push_back(std::move(item));
            }
            j["items"] = std::move(items);
        }
        if (data.contains("undo_errors")) j["undo_errors"] = data["undo_errors"];
    }
    return j;
}

} // namespace

intel::Environment Engine::environment() const {
    if (_opts.environment) return *_opts.environment;
    return intel::Environment::detect();
}

namespace {

json impact_json(const intel::Impact& im) {
    return {{"severity", intel::severity_id(im.severity)}, {"headline", im.headline},
            {"details", im.details}, {"commands", im.commands}, {"recover", im.recover}};
}

// Label of a scanned folder, or of the folder holding a scanned file
const intel::Label* label_for(const Engine::Current* cur, const std::string& path) {
    if (!cur) return nullptr;
    std::string key = normalise_scan_path(path);
    if (auto it = cur->by_path.find(key); it != cur->by_path.end()) return &cur->cls.label_of(it->second);
    auto slash = key.find_last_of('\\');
    if (slash == std::string::npos) return nullptr;
    if (auto it = cur->by_path.find(key.substr(0, slash == 2 ? 3 : slash)); it != cur->by_path.end()) {
        for (const FileNode* f : it->second->child_files)
            if (normalise_scan_path(f->path) == key) return &cur->cls.label_of(f, it->second);
        return &cur->cls.label_of(it->second);
    }
    return nullptr;
}

intel::Impact impact_of(const Engine::Current* cur, const intel::Environment& env,
                        const std::string& path, const std::string& duplicate_of) {
    intel::ImpactContext ctx{env.dirs, env.path_dirs};
    return intel::assess_impact(path, label_for(cur, path), ctx, duplicate_of);
}

} // namespace

json Engine::impact(const std::string& path, const std::string& duplicate_of) const {
    std::shared_ptr<const Current> cur;
    {
        std::shared_lock lock(_result_mtx);
        cur = _current;
    }
    auto env = cur ? cur->env : environment();
    return impact_json(impact_of(cur.get(), env, path, duplicate_of));
}

// ── Knowledge graph ──────────────────────────────────────────────

namespace {

json node_json(const intel::GraphNode& n) {
    json j = {{"id", n.id}, {"kind", intel::node_kind_id(n.kind)}, {"name", n.name},
              {"size", n.size}, {"files", n.files}};
    if (!n.path.empty()) j["path"] = n.path;
    if (n.modified) j["modified"] = n.modified;
    if (n.kind == intel::NodeKind::Folder) {
        j["role"] = intel::role_id(n.role);
        j["risk"] = intel::risk_id(n.risk);
        if (n.has_category) j["category"] = intel::category_id(n.category);
        if (!n.rule.empty()) j["rule"] = n.rule;
        if (!n.owner.empty()) j["owner"] = n.owner;
        if (!n.reason.empty()) j["reason"] = n.reason;
    }
    if (n.kind == intel::NodeKind::Owner) j["installed"] = n.installed;
    return j;
}

std::string lower_copy(std::string s) {
    for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

} // namespace

json Engine::graph_overview() const {
    auto cur = current_or_throw();
    const auto& g = cur->graph;
    std::vector<const intel::GraphNode*> owners, projects, folders;
    json roles = json::array(), cats = json::array();
    for (const auto& n : g.nodes) {
        switch (n.kind) {
            case intel::NodeKind::Owner:    if (n.size) owners.push_back(&n); break;
            case intel::NodeKind::Project:  projects.push_back(&n); break;
            case intel::NodeKind::Folder:   folders.push_back(&n); break;
            case intel::NodeKind::Role:     roles.push_back(node_json(n)); break;
            case intel::NodeKind::Category: cats.push_back(node_json(n)); break;
        }
    }
    auto top = [](std::vector<const intel::GraphNode*>& v, size_t n) {
        std::stable_sort(v.begin(), v.end(), [](auto* a, auto* b) { return a->size > b->size; });
        json out = json::array();
        for (size_t i = 0; i < v.size() && i < n; ++i) out.push_back(node_json(*v[i]));
        return out;
    };
    size_t n_owners = owners.size(), n_projects = projects.size(), n_folders = folders.size();
    return {{"scan_path", cur->result.root ? cur->result.root->path : ""},
            {"total_size", cur->result.total_size},
            {"counts", {{"nodes", g.nodes.size()}, {"edges", g.edges.size()},
                        {"owners", n_owners}, {"projects", n_projects}, {"folders", n_folders}}},
            {"roles", std::move(roles)}, {"categories", std::move(cats)},
            {"owners", top(owners, 15)}, {"projects", top(projects, 10)},
            {"folders", top(folders, 15)}, {"stale", !removed_since(cur->finished_at).empty()}};
}

json Engine::graph_search(const std::string& query, const std::string& kind, size_t limit) const {
    auto cur = current_or_throw();
    const std::string q = lower_copy(query);
    std::vector<const intel::GraphNode*> hits;
    for (const auto& n : cur->graph.nodes) {
        if (!kind.empty() && kind != intel::node_kind_id(n.kind)) continue;
        if (!q.empty() && lower_copy(n.name).find(q) == std::string::npos &&
            lower_copy(n.owner).find(q) == std::string::npos &&
            lower_copy(n.path).find(q) == std::string::npos)
            continue;
        hits.push_back(&n);
    }
    std::stable_sort(hits.begin(), hits.end(), [](auto* a, auto* b) { return a->size > b->size; });
    json out = json::array();
    for (size_t i = 0; i < hits.size() && i < limit; ++i) out.push_back(node_json(*hits[i]));
    return {{"query", query}, {"count", hits.size()}, {"nodes", std::move(out)}};
}

json Engine::graph_node(const std::string& id, size_t limit) const {
    auto cur = current_or_throw();
    const auto& g = cur->graph;
    auto it = g.by_id.find(id);
    if (it == g.by_id.end()) throw NotFoundError("No such node: " + id);
    uint32_t i = it->second;
    auto edges = [&](const std::vector<uint32_t>& idx, bool outgoing) {
        std::vector<std::pair<const intel::GraphEdge*, const intel::GraphNode*>> v;
        for (uint32_t e : idx) {
            const auto& ed = g.edges[e];
            v.push_back({&ed, &g.nodes[outgoing ? ed.to : ed.from]});
        }
        std::stable_sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second->size > b.second->size; });
        json out = json::array();
        for (size_t k = 0; k < v.size() && k < limit; ++k) {
            json n = node_json(*v[k].second);
            n["rel"] = v[k].first->rel;
            out.push_back(std::move(n));
        }
        return std::make_pair(std::move(out), v.size());
    };
    auto [out, n_out] = edges(g.out[i], true);
    auto [in, n_in] = edges(g.in[i], false);
    json j = node_json(g.nodes[i]);
    j["out"] = std::move(out);
    j["out_count"] = n_out;
    j["in"] = std::move(in);
    j["in_count"] = n_in;
    return j;
}

json Engine::categories() const {
    auto cur = current_or_throw();
    const auto& c = cur->cls;
    json cats = json::array(), roles = json::array();
    for (size_t i = 0; i < size_t(intel::Category::Count); ++i) {
        auto t = c.by_category[i];
        if (!t.bytes && !t.files) continue;
        auto cat = intel::Category(i);
        cats.push_back({{"id", intel::category_id(cat)}, {"label", intel::category_label(cat)},
                        {"size", t.bytes}, {"files", t.files}});
    }
    for (size_t i = 0; i < size_t(intel::Role::Count); ++i) {
        auto t = c.by_role[i];
        if (!t.bytes && !t.files) continue;
        auto r = intel::Role(i);
        roles.push_back({{"id", intel::role_id(r)}, {"label", intel::role_label(r)},
                         {"size", t.bytes}, {"files", t.files}});
    }
    auto by_size = [](const json& a, const json& b) {
        return a["size"].get<uint64_t>() > b["size"].get<uint64_t>();
    };
    std::sort(cats.begin(), cats.end(), by_size);
    std::sort(roles.begin(), roles.end(), by_size);
    return {{"categories", std::move(cats)}, {"roles", std::move(roles)},
            {"apps_known", cur->env.apps.size()}};
}

json Engine::classify(const std::string& path) const {
    auto cur = current_or_throw();
    const auto& c = cur->cls;
    auto key = normalise_scan_path(path);
    if (auto it = cur->by_path.find(key); it != cur->by_path.end()) {
        const DirNode* d = it->second;
        json j = label_json(c.label_of(d));
        j["path"] = d->path;
        j["type"] = "dir";
        int r = c.region_at(d);
        j["own_label"] = r >= 0;
        if (r < 0) {
            // where an inherited label comes from
            for (const DirNode* p = d->parent; p; p = p->parent)
                if (c.region_at(p) >= 0) { j["from"] = p->path; break; }
        }
        return j;
    }
    auto slash = key.find_last_of('\\');
    if (slash != std::string::npos) {
        std::string parent = key.substr(0, slash == 2 ? 3 : slash);
        if (auto it = cur->by_path.find(parent); it != cur->by_path.end()) {
            std::string name = key.substr(slash + 1);
            for (const FileNode* f : it->second->child_files) {
                if (normalise_scan_path(f->name) != name) continue;
                json j = label_json(c.label_of(f, it->second));
                j["path"]     = f->path;
                j["type"]     = "file";
                j["category"] = intel::category_id(c.category_of(f, it->second));
                return j;
            }
        }
    }
    throw NotFoundError("Not in this scan: " + path);
}

std::unordered_set<std::string> Engine::removed_since(int64_t ts) const {
    std::unordered_set<std::string> out;
    for (const auto& a : _intel->actions_since(ts)) {
        if (a.state != "done" && a.state != "partial") continue;
        json data = json::parse(a.data, nullptr, false);
        if (data.is_discarded()) continue;
        if (a.kind == "move") {
            out.insert(normalise_scan_path(data.value("src", "")));
        } else if (a.kind == "empty-bin") {
            out.insert(normalise_scan_path(data.value("drive", "") + "$Recycle.Bin"));
        } else if (data.contains("items")) {
            for (const auto& it : data["items"])
                if (!it.value("entries", json::array()).empty())
                    out.insert(normalise_scan_path(it.value("path", "")));
        }
    }
    return out;
}

json Engine::advice() const {
    auto cur = current_or_throw();
    intel::AdvisorOptions o;
    o.removed = removed_since(cur->finished_at);
    auto a = intel::advise(cur->result, cur->cls, cur->env.dirs, o);

    struct Sum { uint64_t all = 0, safe = 0; size_t n = 0; };
    std::unordered_map<std::string, Sum> totals;
    json items = json::array();
    for (auto s : a.items) {
        // What removing it would do; something that breaks is never "safe"
        auto im = impact_of(cur.get(), cur->env, s.path, "");
        if (im.severity == intel::Severity::Breaks) s.risk = intel::Risk::Careful;
        items.push_back({{"id", s.id}, {"group", s.group}, {"path", s.path}, {"name", s.name},
                         {"is_dir", s.is_dir}, {"size", s.size}, {"files", s.files},
                         {"impact", impact_json(im)},
                         {"modified", s.modified}, {"risk", intel::risk_id(s.risk)},
                         {"fix", intel::fix_id(s.fix)}, {"confidence", s.confidence},
                         {"rule", s.rule}, {"owner", s.owner}, {"reason", s.reason},
                         // caches: empty the folder but keep it, apps expect it to exist
                         {"keep_folder", s.group == "caches"}});
        auto& t = totals[s.group];
        t.all += s.size;
        if (s.risk == intel::Risk::Safe && s.fix == intel::Fix::Recycle) t.safe += s.size;
        ++t.n;
    }
    json groups = json::array();
    uint64_t total = 0, safe_total = 0;
    for (const auto& g : intel::advice_groups()) {
        Sum t;
        if (auto it = totals.find(g.id); it != totals.end()) t = it->second;
        if (std::string(g.id) != "elsewhere") { total += t.all; safe_total += t.safe; }
        groups.push_back({{"id", g.id}, {"title", g.title}, {"blurb", g.blurb},
                          {"size", t.all}, {"safe_size", t.safe}, {"count", t.n}});
    }
    return {{"groups", std::move(groups)}, {"items", std::move(items)}, {"total", total},
            {"safe_total", safe_total}, {"stale", !o.removed.empty()},
            {"elevated", _elevated}};
}

// ── Duplicates ───────────────────────────────────────────────────

void Engine::start_duplicates(uint64_t min_size) {
    auto cur = current_or_throw();
    std::lock_guard lock(_dup_mtx);
    if (_dup_state == "running") throw BadRequestError("Already looking for duplicates");
    if (_dup_worker.joinable()) _dup_worker.join();
    _dup_state  = "running";
    _dup_cancel = false;
    _dup_done   = 0;
    _dup_total  = 0;
    _dup_groups.clear();
    _dup_scan   = cur;
    _dup_worker = std::thread([this, cur, min_size] {
        intel::DuplicateOptions o;
        o.min_size    = std::max<uint64_t>(min_size, 1);
        o.cancel      = &_dup_cancel;
        o.bytes_done  = &_dup_done;
        o.bytes_total = &_dup_total;
        std::vector<intel::DuplicateGroup> groups;
        try { groups = intel::find_duplicates(cur->result, cur->cls, o); } catch (...) {}
        std::lock_guard lock(_dup_mtx);
        _dup_groups = std::move(groups);
        _dup_state  = _dup_cancel ? "cancelled" : "done";
    });
}

void Engine::cancel_duplicates() { _dup_cancel = true; }

json Engine::duplicates(size_t max_groups) const {
    std::lock_guard lock(_dup_mtx);
    json j = {{"state", _dup_state}, {"bytes_done", _dup_done.load()},
              {"bytes_total", _dup_total.load()}};
    json groups = json::array();
    uint64_t wasted = 0;
    size_t count = 0;
    if (_dup_state == "done" && _dup_scan) {
        auto removed = removed_since(_dup_scan->finished_at);
        for (const auto& g : _dup_groups) {
            json files = json::array();
            for (const FileNode* f : g.files)
                if (!intel::is_removed(normalise_scan_path(f->path), removed))
                    files.push_back({{"path", f->path}, {"name", std::string(f->name)},
                                     {"modified", f->modified}});
            if (files.size() < 2) continue;
            uint64_t w = g.size * (files.size() - 1);
            wasted += w;
            ++count;
            if (groups.size() < max_groups) {
                // What removing each copy would do, assuming another copy stays
                bool any_breaks = false;
                for (size_t i = 0; i < files.size(); ++i) {
                    const std::string other = files[i ? 0 : 1]["path"].get<std::string>();
                    auto im = impact_of(_dup_scan.get(), _dup_scan->env,
                                        files[i]["path"].get<std::string>(), other);
                    any_breaks |= im.severity == intel::Severity::Breaks;
                    files[i]["impact"] = impact_json(im);
                }
                groups.push_back({{"size", g.size}, {"hash", g.hash}, {"wasted", w},
                                  {"breaks", any_breaks}, {"files", std::move(files)}});
            }
        }
    }
    j["groups"] = std::move(groups);
    j["count"]  = count;
    j["wasted"] = wasted;
    return j;
}

// ── Actions ──────────────────────────────────────────────────────

void Engine::start_job(const std::string& kind, uint64_t total,
                       std::function<json(std::atomic<uint64_t>&, const std::atomic<bool>&)> work) {
    std::lock_guard lock(_job_mtx);
    if (_job_state == "running") throw BadRequestError("Another cleanup action is still running");
    if (_job_worker.joinable()) _job_worker.join();
    _job_kind   = kind;
    _job_state  = "running";
    _job_result = nullptr;
    _job_total  = total;
    _job_done   = 0;
    _job_cancel = false;
    _job_worker = std::thread([this, work = std::move(work)] {
        json result;
        std::string state = "done";
        try {
            result = work(_job_done, _job_cancel);
            if (result.value("state", "") == "failed") state = "failed";
        } catch (const std::exception& e) {
            result = {{"state", "failed"}, {"error", e.what()}};
            state  = "failed";
        }
        std::lock_guard lock(_job_mtx);
        _job_result = std::move(result);
        _job_state  = state;
        _job_cv.notify_all();
    });
}

json Engine::action_job() const {
    std::lock_guard lock(_job_mtx);
    return {{"kind", _job_kind}, {"state", _job_state}, {"bytes_done", _job_done.load()},
            {"bytes_total", _job_total}, {"result", _job_result}};
}

bool Engine::wait_job(std::chrono::milliseconds timeout) const {
    std::unique_lock lock(_job_mtx);
    return _job_cv.wait_for(lock, timeout, [this] { return _job_state != "running"; });
}

json Engine::recycle(const std::vector<RecycleItem>& items, bool dry_run, const std::string& title) {
    if (items.empty()) throw BadRequestError("Nothing selected");
    std::shared_ptr<const Current> cur;
    {
        std::shared_lock lock(_result_mtx);
        cur = _current;
    }
    const auto env  = cur ? cur->env : environment();
    const auto& dirs = env.dirs;

    json plan = json::array();
    uint64_t bytes = 0;
    std::vector<RecycleItem> todo;
    std::vector<std::string> unconfirmed;   // would break something, not acknowledged
    std::map<std::string, json> impacts;    // path -> what removing it does
    for (const auto& it : items) {
        // A leftover of an uninstalled program may be recycled even under
        // Program Files: there is nothing left to uninstall it with. The
        // stricter "move" rules still keep Windows and known folders safe.
        bool leftover = false;
        if (cur)
            if (auto f = cur->by_path.find(normalise_scan_path(it.path)); f != cur->by_path.end())
                leftover = cur->cls.label_of(f->second).role == intel::Role::Leftover;
        std::string problem = intel::protected_reason(it.path, dirs, leftover, it.keep_folder);
        std::error_code ec;
        fs::path p = u8path(it.path);
        if (problem.empty() && !fs::exists(fs::symlink_status(p, ec))) problem = "It no longer exists.";
        uint64_t size = 0;
        if (cur)
            if (auto f = cur->by_path.find(normalise_scan_path(it.path)); f != cur->by_path.end())
                size = f->second->size;
        if (!size && problem.empty() && fs::is_regular_file(p, ec)) size = fs::file_size(p, ec);
        json entry = {{"path", it.path}, {"keep_folder", it.keep_folder}, {"size", size},
                      {"ok", problem.empty()}, {"problem", problem}};
        if (problem.empty()) {
            // Say what removing it does; what breaks needs an explicit yes
            auto im = impact_of(cur.get(), env, it.path, it.duplicate_of);
            bool needs_ack = im.severity == intel::Severity::Breaks;
            entry["impact"] = impact_json(im);
            entry["needs_ack"] = needs_ack;
            impacts[it.path] = entry["impact"];
            if (needs_ack && !it.acknowledged)
                unconfirmed.push_back(fs::path(u8path(it.path)).filename().string() + ": " + im.headline);
            bytes += size;
            todo.push_back(it);
        }
        plan.push_back(std::move(entry));
    }
    json summary = {{"dry_run", dry_run}, {"items", plan}, {"bytes", bytes},
                    {"count", todo.size()}, {"blocked", items.size() - todo.size()},
                    {"unconfirmed", unconfirmed.size()}};
    if (dry_run) return summary;
    if (!unconfirmed.empty())
        throw BadRequestError("Nothing was removed. " + std::to_string(unconfirmed.size()) +
                              (unconfirmed.size() == 1 ? " item breaks" : " items break") +
                              " something and needs your confirmation first. " + unconfirmed.front());
    if (todo.empty()) throw BadRequestError(plan.front().value("problem", "Nothing can be removed"));

    std::string t = !title.empty() ? title
                  : "Moved " + std::to_string(todo.size()) +
                        (todo.size() == 1 ? " item" : " items") + " to the Recycle Bin";
    start_job("recycle", bytes, [this, todo, t, impacts](std::atomic<uint64_t>& done,
                                                const std::atomic<bool>& cancel) {
        json data_items = json::array(), result_items = json::array();
        uint64_t freed = 0, skipped = 0;
        size_t failed = 0;
        for (const auto& it : todo) {
            if (cancel) break;
            auto r = intel::recycle(it.path, it.keep_folder, &done, &cancel);
            json entries = json::array();
            for (const auto& e : r.entries) entries.push_back(entry_json(e));
            json rec = {{"path", it.path}, {"keep_folder", it.keep_folder},
                        {"bytes", r.bytes}, {"skipped", r.skipped}, {"error", r.error},
                        {"entries", std::move(entries)}};
            // Remember what removing it was expected to do, for Activity
            if (auto f = impacts.find(it.path); f != impacts.end()) rec["impact"] = f->second;
            data_items.push_back(std::move(rec));
            result_items.push_back({{"path", it.path}, {"bytes", r.bytes},
                                    {"skipped", r.skipped}, {"error", r.error}});
            freed   += r.bytes;
            skipped += r.skipped;
            if (r.entries.empty() && !r.error.empty()) ++failed;
        }
        std::string state = failed == todo.size() ? "failed"
                          : (failed || skipped)    ? "partial" : "done";
        int64_t id = 0;
        if (state != "failed")
            id = _intel->add_action({0, "recycle", unix_now(), state, freed, t,
                                     json{{"items", data_items}}.dump()});
        json res = {{"action_id", id}, {"state", state}, {"bytes", freed}, {"skipped", skipped},
                    {"failed", failed}, {"items", std::move(result_items)}};
        if (state == "failed") res["error"] = res["items"].front().value("error", "");
        return res;
    });
    summary["started"] = true;
    return summary;
}

json Engine::empty_bin(const std::string& drive_root, bool dry_run) {
    std::string root = drive_root;
    if (root.size() == 2 && root[1] == ':') root += "\\";
    if (root.size() != 3 || root[1] != ':') throw BadRequestError("Give a drive such as C:\\");
    uint64_t size = 0;
    {
        std::shared_lock lock(_result_mtx);
        if (_current)
            if (auto f = _current->by_path.find(normalise_scan_path(root + "$Recycle.Bin"));
                f != _current->by_path.end())
                size = f->second->size;
    }
    json summary = {{"dry_run", dry_run}, {"drive", root}, {"bytes", size}, {"permanent", true}};
    if (dry_run) return summary;
    start_job("empty-bin", size, [this, root, size](std::atomic<uint64_t>& done,
                                                    const std::atomic<bool>&) {
        std::string err = intel::empty_recycle_bin(root);
        if (!err.empty()) return json{{"state", "failed"}, {"error", err}};
        done = size;
        int64_t id = _intel->add_action({0, "empty-bin", unix_now(), "done", size,
                                         "Emptied the Recycle Bin on " + root.substr(0, 2),
                                         json{{"drive", root}}.dump()});
        return json{{"action_id", id}, {"state", "done"}, {"bytes", size}};
    });
    summary["started"] = true;
    return summary;
}

json Engine::move_folder(const std::string& src, const std::string& dest_parent, bool dry_run) {
    auto plan = intel::plan_move(src, dest_parent, environment().dirs);
    json j = {{"dry_run", dry_run}, {"src", plan.src}, {"dest", plan.dest},
              {"bytes", plan.bytes}, {"files", plan.files}, {"dest_free", plan.dest_free},
              {"problems", plan.problems}, {"ok", plan.problems.empty()}};
    if (dry_run) return j;
    if (!plan.problems.empty()) throw BadRequestError(plan.problems.front());
    start_job("move", plan.bytes, [this, plan](std::atomic<uint64_t>& done,
                                               const std::atomic<bool>& cancel) {
        auto r = intel::move_with_link(plan, &done, &cancel);
        if (!r.error.empty()) return json{{"state", "failed"}, {"error", r.error}};
        json data = {{"src", plan.src}, {"dest", plan.dest}, {"files", plan.files},
                     {"leftover", r.leftover}};
        std::string name = plan.src.substr(plan.src.find_last_of("\\/") + 1);
        int64_t id = _intel->add_action({0, "move", unix_now(), "done", plan.bytes,
                                         "Moved \"" + name + "\" to " + plan.dest.substr(0, 2),
                                         data.dump()});
        return json{{"action_id", id}, {"state", "done"}, {"bytes", plan.bytes},
                    {"dest", plan.dest}, {"leftover", r.leftover}};
    });
    j["started"] = true;
    return j;
}

json Engine::undo_action(int64_t id) {
    auto a = _intel->action(id);
    if (!a) throw NotFoundError("No action with id " + std::to_string(id));
    if (a->kind == "empty-bin") throw BadRequestError("Emptying the Recycle Bin can't be undone");
    if (a->state != "done" && a->state != "partial") throw BadRequestError("This was already undone");
    json data = json::parse(a->data, nullptr, false);
    if (data.is_discarded()) throw BadRequestError("This action's record is damaged");

    start_job("undo", a->bytes, [this, rec = *a, data](std::atomic<uint64_t>& done,
                                                       const std::atomic<bool>&) mutable {
        json errors = json::array();
        size_t restored = 0;
        if (rec.kind == "move") {
            std::string err = intel::undo_move(data.value("src", ""), data.value("dest", ""), &done);
            if (!err.empty()) return json{{"state", "failed"}, {"error", err}};
            restored = 1;
        } else {
            // newest first, so a folder emptied piece by piece comes back whole
            std::vector<intel::BinEntry> entries;
            for (const auto& it : data["items"])
                for (const auto& e : it.value("entries", json::array())) entries.push_back(entry_from(e));
            for (auto e = entries.rbegin(); e != entries.rend(); ++e) {
                std::string err = intel::restore(*e);
                if (err.empty()) { ++restored; done += e->size; }
                else errors.push_back({{"path", e->original}, {"error", err}});
            }
            if (!restored && !errors.empty())
                return json{{"state", "failed"}, {"error", errors.front().value("error", "")},
                            {"errors", errors}};
        }
        data["undo_errors"] = errors;
        _intel->update_action(rec.id, "undone", data.dump());
        return json{{"state", "done"}, {"restored", restored}, {"errors", errors},
                    {"action_id", rec.id}};
    });
    return {{"started", true}, {"id", id}};
}

json Engine::list_actions(size_t limit) const {
    json arr = json::array();
    for (const auto& a : _intel->actions(std::clamp<size_t>(limit, 1, 500)))
        arr.push_back(action_json(a));
    return arr;
}

// ── History ──────────────────────────────────────────────────────

void Engine::record_usage(bool after_scan) {
    int64_t now = unix_now();
    for (const auto& d : platform::list_drives()) {
        if (!d.ready || d.type != "fixed" || !d.total_bytes) continue;
        auto last = _intel->last_usage(d.root);
        int64_t gap = last ? now - last->ts : INT64_MAX;
        // hourly, or after a scan when the last sample is 5+ minutes old
        if (gap >= 3600 || (after_scan && gap >= 300))
            _intel->add_usage(d.root, {now, d.total_bytes, d.free_bytes});
    }
}

json Engine::history(const std::string& scan_path) const {
    int64_t now = unix_now();
    json drives = json::array();
    for (const auto& d : platform::list_drives()) {
        if (!d.ready || d.type != "fixed" || !d.total_bytes) continue;
        auto samples = _intel->usage(d.root, now - 180 * 86400);
        samples.push_back({now, d.total_bytes, d.free_bytes});   // "now" is always the last point
        auto f = intel::forecast(samples, now);
        auto alert = intel::alert_for(d.root.substr(0, 2), d.total_bytes, d.free_bytes, f);
        // at most ~300 points for the chart, always ending at now
        json pts = json::array();
        size_t step = std::max<size_t>(1, samples.size() / 300);
        for (size_t i = 0; i < samples.size(); i += step)
            pts.push_back({samples[i].ts, samples[i].total - std::min(samples[i].total, samples[i].free)});
        if ((samples.size() - 1) % step)
            pts.push_back({now, d.total_bytes - std::min(d.total_bytes, d.free_bytes)});
        drives.push_back({{"root", d.root}, {"label", d.label}, {"total", d.total_bytes},
                          {"free", d.free_bytes}, {"points", std::move(pts)},
                          {"forecast", {{"enough_data", f.enough_data},
                                        {"bytes_per_day", f.bytes_per_day},
                                        {"days_left", f.days_left}, {"full_at", f.full_at},
                                        {"fit", f.fit}, {"samples", f.samples},
                                        {"span_days", f.span_days}}},
                          {"alert", {{"level", intel::alert_id(alert.level)},
                                     {"message", alert.message}}}});
    }
    json snaps = json::array();
    json baseline = nullptr;
    if (!scan_path.empty()) {
        auto list = _store->list(scan_path);   // newest first
        // "What grew this week": the newest snapshot at least 5 days old,
        // else the oldest one older than a day
        for (const auto& s : list)
            if (now - s.created_at >= 5 * 86400) { baseline = s.id; break; }
        if (baseline.is_null())
            for (auto it = list.rbegin(); it != list.rend(); ++it)
                if (now - it->created_at >= 86400) { baseline = it->id; break; }
        for (auto it = list.rbegin(); it != list.rend(); ++it)
            snaps.push_back({{"id", it->id}, {"created_at", it->created_at},
                             {"total_size", it->total_size}, {"label", it->label}});
    }
    return {{"drives", std::move(drives)}, {"snapshots", std::move(snaps)},
            {"baseline", baseline}};
}

json Engine::alerts() const {
    json arr = json::array();
    if (_intel->setting("alerts", "1") != "1") return arr;
    int64_t now = unix_now();
    for (const auto& d : platform::list_drives()) {
        if (!d.ready || d.type != "fixed" || !d.total_bytes) continue;
        auto samples = _intel->usage(d.root, now - 60 * 86400);
        samples.push_back({now, d.total_bytes, d.free_bytes});
        auto a = intel::alert_for(d.root.substr(0, 2), d.total_bytes, d.free_bytes,
                                  intel::forecast(samples, now));
        if (a.level == intel::AlertLevel::None) continue;
        arr.push_back({{"drive", d.root}, {"level", intel::alert_id(a.level)},
                       {"message", a.message}, {"free", d.free_bytes}, {"total", d.total_bytes}});
    }
    return arr;
}

void Engine::auto_snapshot(const Current& cur) {
    if (_intel->setting("auto_snapshot", "1") != "1") return;
    const std::string path = cur.result.root->path;
    auto list = _store->list(path);   // newest first
    int64_t now = unix_now();
    for (const auto& s : list)
        if (s.label == "Automatic" && now - s.created_at < 20 * 3600) return;   // one a day
    _store->save(snapshot_from_scan(cur.result), "Automatic");
    // keep the 10 newest automatic snapshots of this path
    size_t kept = 1;
    for (const auto& s : list) {
        if (s.label != "Automatic") continue;
        if (++kept > 10) _store->remove(s.id);
    }
}

json Engine::settings() const {
    return {{"auto_snapshot", _intel->setting("auto_snapshot", "1") == "1"},
            {"alerts", _intel->setting("alerts", "1") == "1"}};
}

json Engine::update_settings(const json& c) {
    for (const char* k : {"auto_snapshot", "alerts"})
        if (c.contains(k) && c[k].is_boolean()) _intel->set_setting(k, c[k].get<bool>() ? "1" : "0");
    return settings();
}

} // namespace disktree::service
