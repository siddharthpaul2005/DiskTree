#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include "disktree/intel/actions.hpp"
#include "disktree/intel/classifier.hpp"
#include "disktree/intel/duplicates.hpp"
#include "disktree/intel/history.hpp"
#include "disktree/intel/store.hpp"
#include "disktree/platform/drives.hpp"
#include "disktree/service/engine.hpp"
#include "temp_tree.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace disktree;
using namespace disktree::intel;
using namespace disktree::service;
using json = nlohmann::json;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

std::string u8(const fs::path& p) {
    auto s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

constexpr size_t MiB = 1 << 20;

void age(const fs::path& p, int days) {
    fs::last_write_time(p, fs::file_time_type::clock::now() - std::chrono::hours(24 * days));
}

void write_bytes(const fs::path& p, size_t size, char fill) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    std::string s(size, fill);
    f.write(s.data(), std::streamsize(s.size()));
}

// A fake machine inside a temp folder: Windows, Program Files, a user
// profile with caches, projects, documents and downloads
struct FakePc {
    test::TempTree t;
    test::TempTree db;
    std::shared_ptr<Environment> env = std::make_shared<Environment>();
    std::unique_ptr<Engine> engine;
    fs::path root, profile, local;

    FakePc() {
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

        t.file("Windows/System32/kernel.dll", 3 * MiB);
        t.file("Program Files/FooApp/foo.exe", 2 * MiB);
        t.file("Program Files/OldThing/old.dll", 2 * MiB);
        age(root / "Program Files" / "OldThing" / "old.dll", 400);
        t.file("Users/me/AppData/Local/Temp/junk.tmp", 4 * MiB);
        t.file("Users/me/AppData/Local/Google/Chrome/User Data/Default/Cache/data_1", 5 * MiB);
        t.file("Users/me/Documents/report.pdf", 2 * MiB);
        t.file("Users/me/proj/package.json", 10);
        t.file("Users/me/proj/node_modules/lib/index.js", 6 * MiB);
        t.file("Users/me/rusty/Cargo.toml", 10);
        t.file("Users/me/rusty/target/debug/app.exe", 3 * MiB);
        age(root / "Users" / "me" / "rusty" / "Cargo.toml", 90);
        age(root / "Users" / "me" / "rusty" / "target" / "debug" / "app.exe", 90);
        t.file("Users/me/Downloads/setup.exe", 2 * MiB);
        t.file("Users/me/OneDrive/notes.docx", 1 * MiB);
        t.file("Users/me/.tool/state.bin", 1 * MiB);
        age(root / "Users" / "me" / "Downloads" / "setup.exe", 200);

        Engine::Options o{db.path() / "t.db"};
        o.environment = env;
        engine = std::make_unique<Engine>(o);
        Engine::ScanRequest r;
        r.path = u8(root);
        r.threads = 4;
        r.default_excludes = false;
        engine->start_scan(r);
        REQUIRE(engine->wait_idle(30s));
        REQUIRE(engine->status()["state"] == "done");
    }

    json label(const fs::path& p) const { return engine->classify(u8(p)); }
};

const json* find_item(const json& advice, const std::string& group, const std::string& name) {
    for (const auto& it : advice["items"])
        if (it["group"] == group && it["name"] == name) return &it;
    return nullptr;
}

} // namespace

// ── Building blocks ──────────────────────────────────────────────

TEST_CASE("intel: categories from extensions", "[intel]") {
    CHECK(category_of_ext(".MP4") == Category::Video);
    CHECK(category_of_ext("jpg") == Category::Image);
    CHECK(category_of_ext(".flac") == Category::Audio);
    CHECK(category_of_ext(".docx") == Category::Document);
    CHECK(category_of_ext(".iso") == Category::Archive);
    CHECK(category_of_ext(".rs") == Category::Code);
    CHECK(category_of_ext(".dll") == Category::App);
    CHECK(category_of_ext(".pak") == Category::Game);
    CHECK(category_of_ext("") == Category::Other);
    CHECK(fold_key("Google LLC") == "googlellc");
}

TEST_CASE("intel: sha-256 matches the standard test vectors", "[intel]") {
    CHECK(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    std::string million(1000000, 'a');
    CHECK(sha256_hex(million) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST_CASE("intel: forecast and alerts", "[intel]") {
    const int64_t now = 1'800'000'000;
    const uint64_t GB = 1'000'000'000, total = 300 * GB;
    auto series = [&](uint64_t free_end) {
        std::vector<UsageSample> s;   // used grows 2 GB a day
        for (int d = 10; d >= 0; --d) s.push_back({now - d * 86400, total, free_end + uint64_t(d) * 2 * GB});
        return s;
    };
    auto f = forecast(series(40 * GB), now);
    REQUIRE(f.enough_data);
    CHECK(f.bytes_per_day == Catch::Approx(2.0 * GB).epsilon(0.01));
    CHECK(f.days_left == Catch::Approx(20.0).epsilon(0.01));
    CHECK(f.fit > 0.99);
    CHECK(alert_for("C:", total, 40 * GB, f).level == AlertLevel::None);       // 20 days: fine

    auto f2 = forecast(series(26 * GB), now);                                  // 13 days left
    CHECK(alert_for("C:", total, 26 * GB, f2).level == AlertLevel::Warning);
    CHECK(alert_for("C:", total, 20 * GB, f).level == AlertLevel::Warning);    // under 8 %
    CHECK(alert_for("C:", total, 1 * GB, f).level == AlertLevel::Critical);

    std::vector<UsageSample> flat{{now - 5 * 86400, total, 100 * GB}, {now - 86400, total, 100 * GB},
                                  {now, total, 100 * GB}};
    CHECK(forecast(flat, now).days_left < 0);   // not filling up
    CHECK_FALSE(forecast({{now, total, GB}}, now).enough_data);
}

TEST_CASE("intel: store keeps actions, usage and settings", "[intel]") {
    test::TempTree dir;
    IntelStore st(dir.path() / "x.db");
    int64_t id = st.add_action({0, "recycle", 100, "done", 42, "Test", "{\"items\":[]}"});
    CHECK(st.action(id)->bytes == 42);
    st.update_action(id, "undone", "{}");
    CHECK(st.action(id)->state == "undone");
    CHECK(st.actions(10).size() == 1);
    CHECK(st.actions_since(101).empty());

    st.add_usage("C:\\", {10, 100, 50});
    st.add_usage("C:\\", {20, 100, 40});
    CHECK(st.usage("C:\\", 15).size() == 1);
    CHECK(st.last_usage("C:\\")->free == 40);
    CHECK(st.setting("k", "def") == "def");
    st.set_setting("k", "v");
    st.set_setting("k", "w");
    CHECK(st.setting("k", "def") == "w");
}

TEST_CASE("intel: protected locations are refused", "[intel]") {
    platform::KnownDirs k;
    k.windows = "C:\\Windows";
    k.program_files = "C:\\Program Files";
    k.profile = "C:\\Users\\me";
    k.documents = "C:\\Users\\me\\Documents";
    k.temp = "C:\\Users\\me\\AppData\\Local\\Temp";
    CHECK_FALSE(protected_reason("C:\\", k, false).empty());
    CHECK_FALSE(protected_reason("C:\\Windows\\Temp", k, false).empty());
    CHECK_FALSE(protected_reason("C:\\Users", k, false).empty());            // holds the profile
    CHECK_FALSE(protected_reason("C:\\Users\\me\\Documents", k, false).empty());
    CHECK_FALSE(protected_reason("C:\\Program Files\\Foo", k, false).empty());
    CHECK(protected_reason("C:\\Program Files\\Foo", k, true).empty());       // games may move
    CHECK(protected_reason("C:\\Users\\me\\Documents\\old.zip", k, false).empty());
    CHECK(protected_reason("C:\\Users\\me\\AppData\\Local\\Temp", k, false, true).empty());  // empty it
    CHECK_FALSE(protected_reason("C:\\Users\\me\\AppData\\Local\\Temp", k, false, false).empty());
    CHECK_FALSE(protected_reason("D:\\$RECYCLE.BIN", k, false).empty());
}

// ── Classifier on a fake PC ──────────────────────────────────────

TEST_CASE("intel: classifier labels roles and categories", "[intel]") {
    FakePc pc;
    auto role = [&](const fs::path& p) { return pc.label(p)["role"].get<std::string>(); };

    CHECK(role(pc.root / "Windows" / "System32") == "system");
    CHECK(role(pc.root / "Program Files" / "FooApp") == "app");
    CHECK(pc.label(pc.root / "Program Files" / "FooApp")["owner"] == "Foo App");
    CHECK(role(pc.root / "Program Files" / "OldThing") == "leftover");
    CHECK(role(pc.local / "Temp") == "cache");
    auto chrome = pc.label(pc.local / "Google" / "Chrome" / "User Data" / "Default" / "Cache");
    CHECK(chrome["role"] == "cache");
    CHECK(chrome["rule"] == "browser-cache");
    CHECK(chrome["owner"] == "Google Chrome");
    CHECK(role(pc.profile / "Documents") == "user");
    CHECK(role(pc.profile / "proj" / "node_modules") == "regenerable");
    CHECK(role(pc.profile / "proj" / "node_modules" / "lib") == "regenerable");   // inherited
    CHECK(role(pc.profile / "rusty" / "target") == "regenerable");
    CHECK(role(pc.profile / "proj") == "user");                 // a folder of yours in the profile
    CHECK(pc.label(pc.profile / "OneDrive")["rule"] == "onedrive");
    CHECK(role(pc.profile / ".tool") == "unknown");               // tools' dot-folders aren't yours
    CHECK(role(pc.profile / "AppData") == "unknown");

    auto pdf = pc.label(pc.profile / "Documents" / "report.pdf");
    CHECK(pdf["type"] == "file");
    CHECK(pdf["category"] == "doc");
    CHECK(pc.label(pc.root / "Windows" / "System32" / "kernel.dll")["category"] == "system");

    json cats = pc.engine->categories();
    uint64_t sum = 0;
    for (const auto& c : cats["categories"]) sum += c["size"].get<uint64_t>();
    CHECK(sum == pc.engine->status()["result"]["total_size"].get<uint64_t>());
    bool has_system = false;
    for (const auto& r : cats["roles"]) has_system |= r["id"] == "system";
    CHECK(has_system);
}

TEST_CASE("intel: advisor suggests safe cleanups with reasons", "[intel]") {
    FakePc pc;
    json a = pc.engine->advice();

    auto* temp = find_item(a, "caches", "Temp");
    REQUIRE(temp);
    CHECK((*temp)["risk"] == "safe");
    CHECK((*temp)["keep_folder"] == true);
    CHECK(find_item(a, "caches", "Cache"));

    auto* nm = find_item(a, "dev", "node_modules");
    REQUIRE(nm);
    CHECK((*nm)["risk"] == "review");      // the project was just edited
    auto* target = find_item(a, "dev", "target");
    REQUIRE(target);
    CHECK((*target)["risk"] == "safe");    // project idle for 90 days
    CHECK((*target)["reason"].get<std::string>().find("hasn't changed") != std::string::npos);

    CHECK(find_item(a, "leftovers", "OldThing"));
    auto* dl = find_item(a, "downloads", "setup.exe");
    REQUIRE(dl);
    CHECK((*dl)["risk"] == "safe");

    // Never offered: Windows, installed apps, your documents
    for (const auto& it : a["items"]) {
        std::string p = it["path"];
        CHECK(p.find("System32") == std::string::npos);
        CHECK(p.find("FooApp") == std::string::npos);
        CHECK(p.find("report.pdf") == std::string::npos);
    }
    CHECK(a["total"].get<uint64_t>() >= 4 * MiB + 5 * MiB + 6 * MiB + 3 * MiB);
}

// ── Duplicates ───────────────────────────────────────────────────

TEST_CASE("intel: duplicate finder groups identical files only", "[intel]") {
    test::TempTree t, db;
    write_bytes(t.path() / "a" / "photo.jpg", 2 * MiB, 'a');
    write_bytes(t.path() / "b" / "copy of photo.jpg", 2 * MiB, 'a');
    write_bytes(t.path() / "c" / "different.jpg", 2 * MiB, 'b');      // same size, other content
    {   // same size and same edges, different middle: only the full hash tells them apart
        write_bytes(t.path() / "d" / "edge1.bin", 3 * MiB, 'e');
        write_bytes(t.path() / "d" / "edge2.bin", 3 * MiB, 'e');
        std::fstream f(t.path() / "d" / "edge2.bin", std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(MiB);
        f.put('Z');
    }
    write_bytes(t.path() / "small1.txt", 100, 's');                    // under min size
    write_bytes(t.path() / "small2.txt", 100, 's');

    auto env = std::make_shared<Environment>();
    Engine::Options o{db.path() / "t.db"};
    o.environment = env;
    Engine e(o);
    Engine::ScanRequest r;
    r.path = u8(t.path());
    r.threads = 2;
    e.start_scan(r);
    REQUIRE(e.wait_idle(30s));

    e.start_duplicates(MiB);
    json d;
    for (int i = 0; i < 300; ++i) {
        d = e.duplicates(10);
        if (d["state"] != "running") break;
        std::this_thread::sleep_for(20ms);
    }
    REQUIRE(d["state"] == "done");
    REQUIRE(d["count"] == 1);
    auto g = d["groups"][0];
    CHECK(g["files"].size() == 2);
    CHECK(g["wasted"] == 2 * MiB);
    CHECK(g["size"] == 2 * MiB);
}

// ── Actions: recycle and undo, move ──────────────────────────────

#ifdef _WIN32
TEST_CASE("intel: recycle goes to the Recycle Bin and undo puts it back", "[intel][actions]") {
    FakePc pc;
    fs::path junk = pc.local / "Temp" / "junk.tmp";
    fs::path nm   = pc.profile / "proj" / "node_modules";
    REQUIRE(fs::exists(junk));

    // dry run changes nothing and flags protected items
    json plan = pc.engine->recycle({{u8(pc.local / "Temp"), true}, {u8(nm), false},
                                    {u8(pc.root / "Windows" / "System32"), false}},
                                   true, "");
    CHECK(plan["count"] == 2);
    CHECK(plan["blocked"] == 1);
    CHECK(fs::exists(junk));

    json started = pc.engine->recycle({{u8(pc.local / "Temp"), true}, {u8(nm), false}}, false, "");
    REQUIRE(started["started"] == true);
    REQUIRE(pc.engine->wait_job(30s));
    json job = pc.engine->action_job();
    REQUIRE(job["state"] == "done");
    CHECK(job["result"]["state"] == "done");
    CHECK_FALSE(fs::exists(junk));
    CHECK(fs::exists(pc.local / "Temp"));        // the folder itself stays
    CHECK_FALSE(fs::exists(nm));
    CHECK(job["result"]["bytes"].get<uint64_t>() == 10 * MiB);

    // the advice no longer offers what was removed
    json a = pc.engine->advice();
    CHECK(a["stale"] == true);
    CHECK_FALSE(find_item(a, "dev", "node_modules"));

    json actions = pc.engine->list_actions(10);
    REQUIRE(actions.size() == 1);
    CHECK(actions[0]["undoable"] == true);
    pc.engine->undo_action(actions[0]["id"]);
    REQUIRE(pc.engine->wait_job(30s));
    CHECK(pc.engine->action_job()["result"]["state"] == "done");
    CHECK(fs::exists(junk));
    CHECK(fs::file_size(junk) == 4 * MiB);
    CHECK(fs::exists(nm / "lib" / "index.js"));
    CHECK(pc.engine->list_actions(10)[0]["state"] == "undone");
    CHECK_THROWS_AS(pc.engine->undo_action(actions[0]["id"]), BadRequestError);
}

TEST_CASE("intel: a file in use is skipped, the rest is recycled", "[intel][actions]") {
    test::TempTree t;
    t.file("cache/a.bin", 1000);
    t.file("cache/b.bin", 1000);
    std::ifstream hold(t.path() / "cache" / "a.bin");   // opened without delete sharing
    REQUIRE(hold);
    auto r = recycle(u8(t.path() / "cache"), true);
    CHECK(r.error.empty());
    CHECK(r.skipped == 1);
    CHECK(r.entries.size() == 1);
    CHECK(fs::exists(t.path() / "cache" / "a.bin"));
    CHECK_FALSE(fs::exists(t.path() / "cache" / "b.bin"));
    hold.close();
    for (const auto& e : r.entries) CHECK(restore(e).empty());
    CHECK(fs::exists(t.path() / "cache" / "b.bin"));
}

TEST_CASE("intel: moving a folder to another drive leaves a working link", "[intel][actions]") {
    test::TempTree src;
    src.file("Game/data/level1.pak", 300000);
    src.file("Game/game.exe", 2000);
    platform::KnownDirs none;

    // same drive: refused, frees nothing
    auto same = plan_move(u8(src.path() / "Game"), u8(src.path()), none);
    CHECK_FALSE(same.problems.empty());

    // find a second fixed drive
    std::string here = u8(src.path().root_path());
    std::string other;
    for (const auto& d : platform::list_drives())
        if (d.ready && d.type == "fixed" && _stricmp(d.root.c_str(), here.c_str()) != 0 &&
            d.free_bytes > (1ull << 30)) { other = d.root; break; }
    if (other.empty()) { SUCCEED("only one fixed drive: skipping the cross-drive move"); return; }

    fs::path dest_parent = fs::path(other) / ("disktree_move_test_" +
                           std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    if (!fs::create_directories(dest_parent, ec)) { SUCCEED("can't write to " + other); return; }
    struct Cleanup { fs::path p; ~Cleanup() { std::error_code e; fs::remove_all(p, e); } } cleanup{dest_parent};

    auto plan = plan_move(u8(src.path() / "Game"), u8(dest_parent), none);
    REQUIRE(plan.problems.empty());
    CHECK(plan.files == 2);
    CHECK(plan.bytes == 302000);

    auto out = move_with_link(plan);
    REQUIRE(out.error.empty());
    CHECK(out.leftover.empty());
    CHECK(is_link_to(u8(src.path() / "Game"), u8(dest_parent / "Game")));
    CHECK(fs::exists(dest_parent / "Game" / "game.exe"));
    // the old path still works through the link
    CHECK(fs::file_size(src.path() / "Game" / "data" / "level1.pak") == 300000);

    REQUIRE(undo_move(u8(src.path() / "Game"), u8(dest_parent / "Game")).empty());
    CHECK_FALSE(is_link_to(u8(src.path() / "Game"), u8(dest_parent / "Game")));
    CHECK(fs::file_size(src.path() / "Game" / "data" / "level1.pak") == 300000);
    CHECK_FALSE(fs::exists(dest_parent / "Game"));
}
#endif
