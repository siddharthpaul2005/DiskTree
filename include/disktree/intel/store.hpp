#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct sqlite3;

namespace disktree::intel {

// One cleanup action and what is needed to undo it
struct ActionRecord {
    int64_t     id         = 0;
    std::string kind;          // "recycle" | "move" | "empty-bin"
    int64_t     created_at = 0;
    std::string state;         // "done" | "partial" | "undone" | "failed"
    uint64_t    bytes      = 0;
    std::string title;         // shown in Activity
    std::string data;          // JSON: items, recycle-bin entries, move target, ...
};

// Free/total space of a drive at one moment
struct UsageSample {
    int64_t  ts    = 0;
    uint64_t total = 0;
    uint64_t free  = 0;
};

// ════════════════════════════════════════════════════════════════
// IntelStore
// Phase 2 tables in the same SQLite database as the snapshots
// (%LOCALAPPDATA%\DiskTree\disktree.db):
//   actions      every cleanup action, for Activity and undo
//   drive_usage  drive space over time, for trends and the forecast
//   settings     small key/value preferences
// Thread-safe: every call takes an internal mutex.
// ════════════════════════════════════════════════════════════════
class IntelStore {
public:
    explicit IntelStore(const std::filesystem::path& db_path);
    ~IntelStore();
    IntelStore(const IntelStore&)            = delete;
    IntelStore& operator=(const IntelStore&) = delete;

    int64_t add_action(const ActionRecord& a);        // returns id
    void    update_action(int64_t id, const std::string& state, const std::string& data);
    std::optional<ActionRecord> action(int64_t id) const;
    std::vector<ActionRecord>   actions(size_t limit) const;            // newest first
    std::vector<ActionRecord>   actions_since(int64_t ts) const;        // oldest first

    void add_usage(const std::string& root, const UsageSample& s);
    std::vector<UsageSample>    usage(const std::string& root, int64_t since) const;   // oldest first
    std::optional<UsageSample>  last_usage(const std::string& root) const;
    std::vector<std::string>    usage_roots() const;

    std::string setting(const std::string& key, const std::string& def) const;
    void        set_setting(const std::string& key, const std::string& value);

private:
    void exec(const char* sql);
    sqlite3*           _db = nullptr;
    mutable std::mutex _mtx;
};

} // namespace disktree::intel
