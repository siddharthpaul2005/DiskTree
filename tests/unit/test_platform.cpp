// Disk health verdicts, and the NTFS file-table scanner's pure parts.
#include <catch2/catch_test_macros.hpp>

#include "disktree/platform/disk_health.hpp"

using namespace disktree::platform;

namespace {
DiskHealth nvme(uint8_t life, uint8_t warn = 0, uint8_t spare = 100, uint64_t errors = 0, int temp = 40) {
    DiskHealth d;
    d.status = "healthy";
    NvmeHealth n;
    n.life_used_pct = life;
    n.warning_bits = warn;
    n.critical_warning = warn != 0;
    n.spare_pct = spare;
    n.spare_threshold = 5;
    n.media_errors = errors;
    n.temperature_c = temp;
    n.bytes_written = 1ull << 40;
    d.nvme = n;
    return d;
}
}

TEST_CASE("disk health verdicts", "[health]") {
    auto good = nvme(12);
    judge(good);
    CHECK(good.verdict == "good");
    REQUIRE(good.notes.size() == 1);
    CHECK(good.notes[0].find("88% of rated life left") != std::string::npos);

    auto worn = nvme(85);
    judge(worn);
    CHECK(worn.verdict == "watch");

    auto spent = nvme(104);
    judge(spent);
    CHECK(spent.verdict == "replace");

    auto readonly = nvme(10, 0x08);
    judge(readonly);
    CHECK(readonly.verdict == "replace");
    CHECK(readonly.notes[0].find("read-only") != std::string::npos);

    auto hot = nvme(10, 0, 100, 0, 75);
    judge(hot);
    CHECK(hot.verdict == "watch");

    auto errs = nvme(10, 0, 100, 3);
    judge(errs);
    CHECK(errs.verdict == "watch");

    auto lowspare = nvme(10, 0, 12);
    judge(lowspare);
    CHECK(lowspare.verdict == "watch");

    DiskHealth sick;
    sick.status = "unhealthy";
    judge(sick);
    CHECK(sick.verdict == "replace");

    DiskHealth plain;
    plain.status = "healthy";
    judge(plain);
    CHECK(plain.verdict == "good");
    CHECK(plain.notes[0].find("administrator") != std::string::npos);

    DiskHealth nothing;
    nothing.status = "unknown";
    judge(nothing);
    CHECK(nothing.verdict == "unknown");
}

// ── NTFS file table parsing ──
#include "disktree/core/mft.hpp"
#include <cstring>
#include <vector>

namespace {
using namespace disktree::ntfs;

template <typename T> void put(std::vector<uint8_t>& b, size_t at, T v) { std::memcpy(b.data() + at, &v, sizeof v); }

// A 1024-byte file record: header, then the given attributes, then the end marker
struct RecordBuilder {
    std::vector<uint8_t> b = std::vector<uint8_t>(1024, 0);
    size_t at = 0x38;
    RecordBuilder(uint16_t flags, uint16_t seq, uint32_t number, uint64_t base = 0) {
        std::memcpy(b.data(), "FILE", 4);
        put<uint16_t>(b, 0x04, 0x30);  // update sequence array offset
        put<uint16_t>(b, 0x06, 3);     // 1 + 2 sectors
        put<uint16_t>(b, 0x10, seq);
        put<uint16_t>(b, 0x14, 0x38);  // first attribute
        put<uint16_t>(b, 0x16, flags);
        put<uint32_t>(b, 0x1C, 1024);
        put<uint64_t>(b, 0x20, base);
        put<uint32_t>(b, 0x2C, number);
    }
    void resident(uint32_t type, const std::vector<uint8_t>& value, uint8_t name_len = 0) {
        size_t len = (0x18 + value.size() + 7) & ~size_t(7);
        put<uint32_t>(b, at, type);
        put<uint32_t>(b, at + 4, uint32_t(len));
        b[at + 9] = name_len;
        put<uint32_t>(b, at + 0x10, uint32_t(value.size()));
        put<uint16_t>(b, at + 0x14, 0x18);
        std::memcpy(b.data() + at + 0x18, value.data(), value.size());
        at += len;
    }
    void nonresident_data(uint64_t start_vcn, uint64_t alloc, uint64_t size, const std::vector<uint8_t>& runs) {
        size_t len = (0x40 + runs.size() + 1 + 7) & ~size_t(7);
        put<uint32_t>(b, at, 0x80);
        put<uint32_t>(b, at + 4, uint32_t(len));
        b[at + 8] = 1;
        put<uint64_t>(b, at + 0x10, start_vcn);
        put<uint16_t>(b, at + 0x20, 0x40);
        put<uint64_t>(b, at + 0x28, alloc);
        put<uint64_t>(b, at + 0x30, size);
        std::memcpy(b.data() + at + 0x40, runs.data(), runs.size());
        at += len;
    }
    // Finish: end marker, bytes in use, and the update sequence protection
    std::vector<uint8_t> done(uint16_t usn = 7) {
        put<uint32_t>(b, at, 0xFFFFFFFF);
        put<uint32_t>(b, 0x18, uint32_t(at + 8));
        put<uint16_t>(b, 0x30, usn);
        for (int i = 1; i <= 2; ++i) {
            std::memcpy(b.data() + 0x30 + i * 2, b.data() + i * 512 - 2, 2);
            put<uint16_t>(b, size_t(i) * 512 - 2, usn);
        }
        return b;
    }
};

std::vector<uint8_t> file_name(uint64_t parent, uint16_t parent_seq, const std::u16string& name, uint8_t space) {
    std::vector<uint8_t> v(0x42 + name.size() * 2, 0);
    put<uint64_t>(v, 0, parent | (uint64_t(parent_seq) << 48));
    v[0x40] = uint8_t(name.size());
    v[0x41] = space;
    std::memcpy(v.data() + 0x42, name.data(), name.size() * 2);
    return v;
}

std::vector<uint8_t> std_info(int64_t unix_time) {
    std::vector<uint8_t> v(0x48, 0);
    put<uint64_t>(v, 0x08, uint64_t(unix_time) * 10000000ull + 116444736000000000ull);
    return v;
}
} // namespace

TEST_CASE("NTFS run lists decode, including backwards jumps and sparse runs", "[mft]") {
    // 0x10 clusters at 0x1000; 8 clusters 0x100 back (at 0xF00); 4 sparse clusters
    const uint8_t runs[] = {0x21, 0x10, 0x00, 0x10, 0x21, 0x08, 0x00, 0xFF, 0x01, 0x04, 0x00};
    auto r = decode_runs(runs, sizeof runs);
    REQUIRE(r.size() == 3);
    CHECK(r[0].lcn == 0x1000);
    CHECK(r[0].clusters == 0x10);
    CHECK(r[1].lcn == 0xF00);
    CHECK(r[1].clusters == 8);
    CHECK(r[2].lcn == -1);
    CHECK(r[2].clusters == 4);
    const uint8_t bad[] = {0x29, 0x01};
    CHECK(decode_runs(bad, sizeof bad).empty());
}

TEST_CASE("NTFS file records parse names, sizes and dates", "[mft]") {
    RecordBuilder rb(0x01, 3, 42);
    rb.resident(0x10, std_info(1767225600));
    rb.resident(0x30, file_name(5, 5, u"REPORT~1.PDF", 2));
    rb.resident(0x30, file_name(5, 5, u"report final.pdf", 1));
    rb.nonresident_data(0, 8192, 6000, {0x11, 0x02, 0x20});
    auto rec = rb.done();

    REQUIRE(apply_fixups(rec.data(), rec.size()));
    Record r;
    REQUIRE(parse_record(rec.data(), rec.size(), r));
    CHECK(r.in_use);
    CHECK_FALSE(r.is_dir);
    CHECK(r.number == 42);
    CHECK(r.sequence == 3);
    CHECK(r.modified == 1767225600);
    CHECK(r.has_data);
    CHECK(r.size == 6000);
    CHECK(r.allocated == 8192);
    REQUIRE(r.names.size() == 2);
    const FileName* best = best_name(r.names, 5);
    REQUIRE(best);
    CHECK(best->name == u"report final.pdf");
    CHECK(best_name(r.names, 6) == nullptr);
    REQUIRE(r.data_runs.size() == 1);
    CHECK(r.data_runs[0].lcn == 0x20);
}

TEST_CASE("NTFS small files stored in the record take no extra space", "[mft]") {
    RecordBuilder rb(0x01, 1, 77);
    rb.resident(0x30, file_name(5, 5, u"note.txt", 3));
    rb.resident(0x80, std::vector<uint8_t>(300, 'x'));
    rb.resident(0x80, std::vector<uint8_t>(50, 'y'), 4); // a named stream: ignored
    auto rec = rb.done();
    REQUIRE(apply_fixups(rec.data(), rec.size()));
    Record r;
    REQUIRE(parse_record(rec.data(), rec.size(), r));
    CHECK(r.size == 300);
    CHECK(r.allocated == 0);
}

TEST_CASE("NTFS directories, extension records and torn records", "[mft]") {
    RecordBuilder dir(0x03, 2, 100);
    dir.resident(0x30, file_name(5, 5, u"Projects", 1));
    auto d = dir.done();
    REQUIRE(apply_fixups(d.data(), d.size()));
    Record r;
    REQUIRE(parse_record(d.data(), d.size(), r));
    CHECK(r.is_dir);
    CHECK_FALSE(r.has_data);

    RecordBuilder ext(0x01, 1, 101, 42 | (uint64_t(3) << 48));
    ext.nonresident_data(0, 1 << 20, 900000, {0x11, 0x01, 0x40});
    auto e = ext.done();
    REQUIRE(apply_fixups(e.data(), e.size()));
    REQUIRE(parse_record(e.data(), e.size(), r));
    CHECK(r.base == 42);
    CHECK(r.size == 900000);

    RecordBuilder torn(0x01, 1, 102);
    torn.resident(0x30, file_name(5, 5, u"x", 1));
    auto t = torn.done(9);
    t[1022] = 0; // the second sector's last bytes no longer match the sequence number
    CHECK_FALSE(apply_fixups(t.data(), t.size()));

    std::vector<uint8_t> junk(1024, 0xAB);
    CHECK_FALSE(parse_record(junk.data(), junk.size(), r));
}
