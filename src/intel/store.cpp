#include "disktree/intel/store.hpp"

#include <sqlite3.h>

#include <stdexcept>

namespace fs = std::filesystem;

namespace disktree::intel {

namespace {

class Stmt {
public:
    Stmt(sqlite3* db, const char* sql) : _db(db) {
        if (sqlite3_prepare_v2(db, sql, -1, &_s, nullptr) != SQLITE_OK)
            throw std::runtime_error(std::string("SQLite prepare failed: ") + sqlite3_errmsg(db));
    }
    ~Stmt() { sqlite3_finalize(_s); }
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;

    Stmt& bind(int i, int64_t v) { check(sqlite3_bind_int64(_s, i, v)); return *this; }
    Stmt& bind(int i, const std::string& v) {
        check(sqlite3_bind_text(_s, i, v.data(), int(v.size()), SQLITE_TRANSIENT));
        return *this;
    }
    bool step() {
        int rc = sqlite3_step(_s);
        if (rc == SQLITE_ROW)  return true;
        if (rc == SQLITE_DONE) return false;
        throw std::runtime_error(std::string("SQLite step failed: ") + sqlite3_errmsg(_db));
    }
    int64_t i64(int c) const { return sqlite3_column_int64(_s, c); }
    std::string text(int c) const {
        auto p = reinterpret_cast<const char*>(sqlite3_column_text(_s, c));
        return p ? std::string(p, size_t(sqlite3_column_bytes(_s, c))) : std::string();
    }

private:
    void check(int rc) {
        if (rc != SQLITE_OK)
            throw std::runtime_error(std::string("SQLite bind failed: ") + sqlite3_errmsg(_db));
    }
    sqlite3*      _db;
    sqlite3_stmt* _s = nullptr;
};

constexpr const char* ACTION_COLS = "id, kind, created_at, state, bytes, title, data";

ActionRecord read_action(const Stmt& s) {
    ActionRecord a;
    a.id = s.i64(0); a.kind = s.text(1); a.created_at = s.i64(2); a.state = s.text(3);
    a.bytes = uint64_t(s.i64(4)); a.title = s.text(5); a.data = s.text(6);
    return a;
}

} // namespace

IntelStore::IntelStore(const fs::path& db_path) {
    std::error_code ec;
    if (db_path.has_parent_path()) fs::create_directories(db_path.parent_path(), ec);
    auto u8 = db_path.u8string();
    std::string p(reinterpret_cast<const char*>(u8.data()), u8.size());
    if (sqlite3_open(p.c_str(), &_db) != SQLITE_OK) {
        std::string msg = _db ? sqlite3_errmsg(_db) : "out of memory";
        sqlite3_close(_db);
        _db = nullptr;
        throw std::runtime_error("Cannot open database: " + msg);
    }
    sqlite3_busy_timeout(_db, 5000);
    exec("CREATE TABLE IF NOT EXISTS actions ("
         " id INTEGER PRIMARY KEY AUTOINCREMENT, kind TEXT NOT NULL, created_at INTEGER NOT NULL,"
         " state TEXT NOT NULL, bytes INTEGER NOT NULL, title TEXT NOT NULL, data TEXT NOT NULL)");
    exec("CREATE TABLE IF NOT EXISTS drive_usage ("
         " root TEXT NOT NULL, ts INTEGER NOT NULL, total INTEGER NOT NULL, free INTEGER NOT NULL)");
    exec("CREATE INDEX IF NOT EXISTS drive_usage_root_ts ON drive_usage(root, ts)");
    exec("CREATE TABLE IF NOT EXISTS settings (key TEXT PRIMARY KEY, value TEXT NOT NULL)");
}

IntelStore::~IntelStore() { sqlite3_close(_db); }

void IntelStore::exec(const char* sql) {
    char* err = nullptr;
    if (sqlite3_exec(_db, sql, nullptr, nullptr, &err) != SQLITE_OK) {
        std::string msg = err ? err : "unknown error";
        sqlite3_free(err);
        throw std::runtime_error("SQLite: " + msg);
    }
}

int64_t IntelStore::add_action(const ActionRecord& a) {
    std::lock_guard lock(_mtx);
    Stmt s(_db, "INSERT INTO actions (kind, created_at, state, bytes, title, data) VALUES (?,?,?,?,?,?)");
    s.bind(1, a.kind).bind(2, a.created_at).bind(3, a.state).bind(4, int64_t(a.bytes))
     .bind(5, a.title).bind(6, a.data);
    s.step();
    return sqlite3_last_insert_rowid(_db);
}

void IntelStore::update_action(int64_t id, const std::string& state, const std::string& data) {
    std::lock_guard lock(_mtx);
    Stmt s(_db, "UPDATE actions SET state = ?, data = ? WHERE id = ?");
    s.bind(1, state).bind(2, data).bind(3, id);
    s.step();
}

std::optional<ActionRecord> IntelStore::action(int64_t id) const {
    std::lock_guard lock(_mtx);
    Stmt s(_db, (std::string("SELECT ") + ACTION_COLS + " FROM actions WHERE id = ?").c_str());
    s.bind(1, id);
    if (!s.step()) return std::nullopt;
    return read_action(s);
}

std::vector<ActionRecord> IntelStore::actions(size_t limit) const {
    std::lock_guard lock(_mtx);
    Stmt s(_db, (std::string("SELECT ") + ACTION_COLS + " FROM actions ORDER BY id DESC LIMIT ?").c_str());
    s.bind(1, int64_t(limit));
    std::vector<ActionRecord> out;
    while (s.step()) out.push_back(read_action(s));
    return out;
}

std::vector<ActionRecord> IntelStore::actions_since(int64_t ts) const {
    std::lock_guard lock(_mtx);
    Stmt s(_db, (std::string("SELECT ") + ACTION_COLS +
                 " FROM actions WHERE created_at >= ? ORDER BY id").c_str());
    s.bind(1, ts);
    std::vector<ActionRecord> out;
    while (s.step()) out.push_back(read_action(s));
    return out;
}

void IntelStore::add_usage(const std::string& root, const UsageSample& u) {
    std::lock_guard lock(_mtx);
    Stmt s(_db, "INSERT INTO drive_usage (root, ts, total, free) VALUES (?,?,?,?)");
    s.bind(1, root).bind(2, u.ts).bind(3, int64_t(u.total)).bind(4, int64_t(u.free));
    s.step();
}

std::vector<UsageSample> IntelStore::usage(const std::string& root, int64_t since) const {
    std::lock_guard lock(_mtx);
    Stmt s(_db, "SELECT ts, total, free FROM drive_usage WHERE root = ? AND ts >= ? ORDER BY ts");
    s.bind(1, root).bind(2, since);
    std::vector<UsageSample> out;
    while (s.step()) out.push_back({s.i64(0), uint64_t(s.i64(1)), uint64_t(s.i64(2))});
    return out;
}

std::optional<UsageSample> IntelStore::last_usage(const std::string& root) const {
    std::lock_guard lock(_mtx);
    Stmt s(_db, "SELECT ts, total, free FROM drive_usage WHERE root = ? ORDER BY ts DESC LIMIT 1");
    s.bind(1, root);
    if (!s.step()) return std::nullopt;
    return UsageSample{s.i64(0), uint64_t(s.i64(1)), uint64_t(s.i64(2))};
}

std::vector<std::string> IntelStore::usage_roots() const {
    std::lock_guard lock(_mtx);
    Stmt s(_db, "SELECT DISTINCT root FROM drive_usage ORDER BY root");
    std::vector<std::string> out;
    while (s.step()) out.push_back(s.text(0));
    return out;
}

std::string IntelStore::setting(const std::string& key, const std::string& def) const {
    std::lock_guard lock(_mtx);
    Stmt s(_db, "SELECT value FROM settings WHERE key = ?");
    s.bind(1, key);
    return s.step() ? s.text(0) : def;
}

void IntelStore::set_setting(const std::string& key, const std::string& value) {
    std::lock_guard lock(_mtx);
    Stmt s(_db, "INSERT INTO settings (key, value) VALUES (?, ?) "
                "ON CONFLICT(key) DO UPDATE SET value = excluded.value");
    s.bind(1, key).bind(2, value);
    s.step();
}

} // namespace disktree::intel
