#pragma once

#include "disktree/core/builder.hpp"
#include "disktree/core/index.hpp"
#include "disktree/core/scanner.hpp"
#include "disktree/core/snapshot.hpp"
#include "disktree/core/snapshot_store.hpp"
#include "disktree/intel/classifier.hpp"
#include "disktree/intel/duplicates.hpp"
#include "disktree/intel/graph.hpp"
#include "disktree/intel/store.hpp"
#include "disktree/utils/progress.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace disktree::service {

// Thrown by queries when there is no finished scan to answer from
struct NoScanError : std::runtime_error {
    NoScanError() : std::runtime_error("No scan results yet. Start a scan first.") {}
};
// Thrown for bad input (unknown path, bad id, ...) -> HTTP 400/404
struct NotFoundError : std::runtime_error { using std::runtime_error::runtime_error; };
struct BadRequestError : std::runtime_error { using std::runtime_error::runtime_error; };

// ════════════════════════════════════════════════════════════════
// Engine
// Everything the desktop app needs, independent of HTTP: runs scans on
// a background thread, keeps the latest finished result, and answers
// queries about it as JSON. The API server (api_server.hpp) is a thin
// layer that maps routes onto these methods, and tests call them
// directly.
//
// Concurrency: one scan at a time. Queries read the current result
// under a shared lock; a finished scan swaps in its result under an
// exclusive lock, so readers never see a half-built tree.
// ════════════════════════════════════════════════════════════════
class Engine {
public:
    struct Options {
        std::filesystem::path db_path;      // snapshot database
        // Known folders and installed apps the classifier uses; detected
        // from the machine when null (tests pass their own)
        std::shared_ptr<const intel::Environment> environment;
        // Record drive space in the background, and save an automatic
        // snapshot after scans (the app turns these on; tests leave them off)
        bool sample_usage  = false;
        bool auto_snapshot = false;
    };

    struct ScanRequest {
        std::string              path;
        std::vector<std::string> excludes;            // in addition to defaults
        bool                     default_excludes = true;
        size_t                   threads = 0;          // 0 = all cores
        bool                     whole_pc = false;     // every fixed drive, under "This PC"
    };

    // Name of the synthetic root of a whole-PC scan
    static constexpr const char* kWholePc = "This PC";

    explicit Engine(Options opts);
    ~Engine();   // cancels a running scan and waits for it

    Engine(const Engine&)            = delete;
    Engine& operator=(const Engine&) = delete;

    nlohmann::json health() const;
    nlohmann::json drives() const;
    nlohmann::json places() const;   // Desktop, Downloads, Documents, ... that exist

    // Starts a scan. Throws BadRequestError if the path is invalid or a
    // scan is already running.
    void start_scan(const ScanRequest& req);
    void cancel_scan();
    nlohmann::json status() const;

    // For tests and shutdown: true if the engine became idle in time
    bool wait_idle(std::chrono::milliseconds timeout) const;

    // ── Queries on the latest finished scan (throw NoScanError) ──
    // A directory and its children down to `depth` levels. Per directory,
    // at most `max_children` entries are listed, and entries smaller than
    // `min_fraction` of the requested directory are folded into one
    // "other" entry, so the response stays small for any drive.
    nlohmann::json node(const std::string& path, int depth,
                        size_t max_children, double min_fraction) const;
    nlohmann::json top_files(size_t n) const;
    nlohmann::json top_dirs(size_t n) const;
    nlohmann::json extensions(size_t n) const;
    nlohmann::json search(const std::string& query, size_t limit) const;

    // ── Snapshots ────────────────────────────────────────────────
    nlohmann::json list_snapshots() const;
    nlohmann::json save_snapshot(const std::string& label);   // of the current scan
    void           delete_snapshot(int64_t id);
    nlohmann::json diff(int64_t snapshot_id, size_t limit) const;

    // ── Storage intelligence (Phase 2) ───────────────────────────
    // Space per category and per role of the current scan
    nlohmann::json categories() const;
    // Label of one folder or file: role, category, reason, ...
    nlohmann::json classify(const std::string& path) const;
    // Cleanup suggestions, grouped
    nlohmann::json advice() const;

    // Duplicate search runs in the background over the current scan
    void           start_duplicates(uint64_t min_size);
    void           cancel_duplicates();
    nlohmann::json duplicates(size_t max_groups) const;

    // Actions. With dry_run nothing changes: the response is the plan.
    // Otherwise the action runs as a background job (see action_job()).
    // acknowledged: the user saw what breaks and confirmed (required for
    // items whose impact is "breaks"). duplicate_of: the identical copy
    // that stays, when the item is a duplicate file.
    struct RecycleItem {
        std::string path;
        bool        keep_folder  = false;
        bool        acknowledged = false;
        std::string duplicate_of;
    };
    // What happens if `path` is removed (see intel/impact.hpp)
    nlohmann::json impact(const std::string& path, const std::string& duplicate_of = {}) const;
    nlohmann::json recycle(const std::vector<RecycleItem>& items, bool dry_run,
                           const std::string& title);
    nlohmann::json empty_bin(const std::string& drive_root, bool dry_run);
    nlohmann::json move_folder(const std::string& src, const std::string& dest_parent, bool dry_run);
    nlohmann::json undo_action(int64_t id);
    nlohmann::json action_job() const;
    nlohmann::json list_actions(size_t limit) const;
    bool           wait_job(std::chrono::milliseconds timeout) const;   // tests

    // History: drive space over time, forecast, and the baseline snapshot
    // for "what grew"; alerts for drives running out of space
    nlohmann::json history(const std::string& scan_path) const;
    nlohmann::json alerts() const;
    void           record_usage(bool after_scan);

    // ── Knowledge graph (Phase 3) ────────────────────────────────
    // Summary of the current scan's graph: totals, biggest owners,
    // projects and folders
    nlohmann::json graph_overview() const;
    // Nodes whose name, owner or path contains `query` (case-insensitive),
    // biggest first; `kind` limits to owner/project/folder/category/role
    nlohmann::json graph_search(const std::string& query, const std::string& kind,
                                size_t limit) const;
    // One node and its neighbours, biggest first. Throws NotFoundError.
    nlohmann::json graph_node(const std::string& id, size_t limit) const;

    nlohmann::json settings() const;
    nlohmann::json update_settings(const nlohmann::json& changes);

    // The latest finished scan with its labels and graph (read-only;
    // public so helpers in engine.cpp can take it)
    struct Current {
        // Per-drive results of a whole-PC scan; they own the memory that
        // `result` points into, so they are declared first (destroyed last).
        std::vector<ScanResult>                      parts;
        ScanResult                                   result;
        Index                                        index;
        std::unordered_map<std::string, const DirNode*> by_path;  // normalised path
        // Space on the drive(s) this scan covers in full (a drive root or
        // the whole PC); null for a folder scan. Read when the scan ends.
        nlohmann::json                               volume;
        intel::Classification                        cls;
        intel::Graph                                 graph;
        intel::Environment                           env;
        int64_t                                      finished_at = 0;   // unix seconds
    };

private:

    void run_scan(ScanRequest req);
    void auto_snapshot(const Current& cur);
    std::unordered_set<std::string> removed_since(int64_t ts) const;
    intel::Environment environment() const;
    void start_job(const std::string& kind, uint64_t total,
                   std::function<nlohmann::json(std::atomic<uint64_t>&, const std::atomic<bool>&)> work);
    std::shared_ptr<const Current> current_or_throw() const;

    Options                                  _opts;
    std::unique_ptr<SnapshotStore>           _store;
    bool                                     _elevated  = false;   // running as administrator
    bool                                     _full_read = false;   // backup privilege on

    // scan state (guarded by _state_mtx)
    mutable std::mutex                       _state_mtx;
    mutable std::condition_variable          _state_cv;
    std::string                              _state = "idle";  // idle|scanning|building|done|cancelled|error
    std::string                              _error;
    std::string                              _scan_path;
    std::chrono::steady_clock::time_point    _started;
    double                                   _last_elapsed = 0.0;
    std::shared_ptr<utils::ProgressTracker>  _progress;
    std::atomic<bool>                        _cancel{false};
    std::thread                              _worker;

    // latest finished result
    mutable std::shared_mutex                _result_mtx;
    std::shared_ptr<const Current>           _current;

    std::unique_ptr<intel::IntelStore>       _intel;

    // duplicate search (guarded by _dup_mtx)
    mutable std::mutex                       _dup_mtx;
    std::string                              _dup_state = "idle";   // idle|running|done|cancelled
    std::vector<intel::DuplicateGroup>       _dup_groups;
    std::shared_ptr<const Current>           _dup_scan;   // keeps the groups' nodes alive
    std::atomic<uint64_t>                    _dup_done{0}, _dup_total{0};
    std::atomic<bool>                        _dup_cancel{false};
    std::thread                              _dup_worker;

    // the one running action (guarded by _job_mtx)
    mutable std::mutex                       _job_mtx;
    mutable std::condition_variable          _job_cv;
    std::string                              _job_kind;
    std::string                              _job_state = "idle";   // idle|running|done|failed
    nlohmann::json                           _job_result;
    uint64_t                                 _job_total = 0;
    std::atomic<uint64_t>                    _job_done{0};
    std::atomic<bool>                        _job_cancel{false};
    std::thread                              _job_worker;

    // background drive-space sampling
    std::mutex                               _sampler_mtx;
    std::condition_variable                  _sampler_cv;
    bool                                     _stopping = false;
    std::thread                              _sampler;
};

} // namespace disktree::service
