#include "disktree/core/mft.hpp"
#include "disktree/core/arena.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <unordered_map>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#endif

namespace disktree::ntfs {

namespace {

template <typename T>
T rd(const uint8_t* p) { T v; std::memcpy(&v, p, sizeof v); return v; }

constexpr uint32_t kStandardInfo = 0x10;
constexpr uint32_t kFileName     = 0x30;
constexpr uint32_t kData         = 0x80;
constexpr uint32_t kReparse      = 0xC0;
constexpr uint32_t kEnd          = 0xFFFFFFFF;

int64_t filetime_to_unix(uint64_t ft) {
    if (ft < 116444736000000000ull) return 0;
    return int64_t((ft - 116444736000000000ull) / 10000000ull);
}

} // namespace

bool apply_fixups(uint8_t* rec, size_t size, size_t sector) {
    if (size < 48) return false;
    uint16_t usa_off = rd<uint16_t>(rec + 4);
    uint16_t usa_cnt = rd<uint16_t>(rec + 6);
    if (usa_cnt == 0 || usa_off + size_t(usa_cnt) * 2 > size) return false;
    if ((size_t(usa_cnt) - 1) * sector != size) return false;
    uint16_t usn = rd<uint16_t>(rec + usa_off);
    for (size_t i = 1; i < usa_cnt; ++i) {
        uint8_t* end = rec + i * sector - 2;
        if (rd<uint16_t>(end) != usn) return false; // torn write
        std::memcpy(end, rec + usa_off + i * 2, 2);
    }
    return true;
}

std::vector<Run> decode_runs(const uint8_t* p, size_t len) {
    std::vector<Run> runs;
    size_t i = 0;
    int64_t lcn = 0;
    while (i < len && p[i] != 0) {
        uint8_t h = p[i++];
        size_t nlen = h & 0x0F, olen = h >> 4;
        if (nlen == 0 || nlen > 8 || olen > 8 || i + nlen + olen > len) return {};
        uint64_t count = 0;
        for (size_t k = 0; k < nlen; ++k) count |= uint64_t(p[i + k]) << (8 * k);
        i += nlen;
        Run r;
        r.clusters = count;
        if (olen == 0) {
            r.lcn = -1; // sparse
        } else {
            int64_t off = 0;
            for (size_t k = 0; k < olen; ++k) off |= int64_t(p[i + k]) << (8 * k);
            if (olen < 8 && (p[i + olen - 1] & 0x80)) off -= int64_t(1) << (8 * olen); // sign-extend
            i += olen;
            lcn += off;
            if (lcn < 0) return {};
            r.lcn = lcn;
        }
        runs.push_back(r);
    }
    return runs;
}

bool parse_record(const uint8_t* rec, size_t size, Record& out) {
    out = Record{};
    if (size < 56 || std::memcmp(rec, "FILE", 4) != 0) return false;
    uint16_t first = rd<uint16_t>(rec + 0x14);
    uint16_t flags = rd<uint16_t>(rec + 0x16);
    uint32_t used  = rd<uint32_t>(rec + 0x18);
    if (used > size || first >= used) return false;
    out.sequence = rd<uint16_t>(rec + 0x10);
    out.in_use   = flags & 0x01;
    out.is_dir   = flags & 0x02;
    out.base     = rd<uint64_t>(rec + 0x20) & 0x0000FFFFFFFFFFFFull;
    out.number   = rd<uint32_t>(rec + 0x2C);

    size_t off = first;
    while (off + 16 <= used) {
        const uint8_t* a = rec + off;
        uint32_t type = rd<uint32_t>(a);
        if (type == kEnd) break;
        uint32_t alen = rd<uint32_t>(a + 4);
        if (alen < 16 || off + alen > used) return false;
        bool nonres = a[8] != 0;
        uint8_t name_len = a[9];
        if (!nonres) {
            uint32_t vlen = rd<uint32_t>(a + 0x10);
            uint16_t voff = rd<uint16_t>(a + 0x14);
            if (size_t(voff) + vlen > alen) return false;
            const uint8_t* v = a + voff;
            if (type == kStandardInfo && vlen >= 0x20) {
                out.modified = filetime_to_unix(rd<uint64_t>(v + 0x08));
            } else if (type == kFileName && vlen >= 0x42) {
                FileName fn;
                fn.parent = rd<uint64_t>(v);
                uint8_t chars = v[0x40];
                fn.space = v[0x41];
                if (0x42 + size_t(chars) * 2 > vlen) return false;
                fn.name.resize(chars);
                std::memcpy(fn.name.data(), v + 0x42, size_t(chars) * 2);
                out.names.push_back(std::move(fn));
            } else if (type == kData && name_len == 0) {
                out.has_data = true;
                out.size = vlen;
                out.allocated = 0; // stored inside the file table itself
            } else if (type == kReparse && vlen >= 4) {
                out.reparse_tag = rd<uint32_t>(v);
            }
        } else if (type == kData && name_len == 0) {
            if (alen < 0x40) return false;
            uint64_t start_vcn = rd<uint64_t>(a + 0x10);
            uint16_t runs_off  = rd<uint16_t>(a + 0x20);
            uint16_t aflags    = rd<uint16_t>(a + 0x0C);
            if (runs_off > alen) return false;
            auto runs = decode_runs(a + runs_off, alen - runs_off);
            out.data_runs.insert(out.data_runs.end(), runs.begin(), runs.end());
            if (start_vcn == 0) {
                out.has_data  = true;
                out.allocated = rd<uint64_t>(a + 0x28);
                out.size      = rd<uint64_t>(a + 0x30);
                // Compressed or sparse: what it really takes on disk
                if ((aflags & 0x8001) && alen >= 0x48) out.allocated = rd<uint64_t>(a + 0x40);
            }
        } else if (type == kReparse) {
            out.reparse_tag = out.reparse_tag ? out.reparse_tag : 1; // a reparse point we can't read the tag of
        }
        off += alen;
    }
    return true;
}

const FileName* best_name(const std::vector<FileName>& names, uint64_t parent) {
    const FileName* dos = nullptr;
    for (const auto& n : names) {
        if ((n.parent & 0x0000FFFFFFFFFFFFull) != parent) continue;
        if (n.space != 2) return &n;
        dos = &n;
    }
    return dos;
}

#ifdef _WIN32

namespace {

std::string utf8(const std::u16string& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(s.data()), int(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(s.data()), int(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~Handle() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};

bool read_at(HANDLE h, uint64_t offset, void* buf, DWORD len) {
    LARGE_INTEGER li;
    li.QuadPart = int64_t(offset);
    if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
    DWORD got = 0;
    return ReadFile(h, buf, len, &got, nullptr) && got == len;
}

// Compact per-file data kept while reading the table
struct Entry {
    uint16_t sequence = 0;
    bool     in_use = false, is_dir = false, has_data = false;
    uint32_t reparse_tag = 0;
    uint64_t size = 0, allocated = 0;
    int64_t  modified = 0;
    std::vector<FileName> names;
};

constexpr uint32_t kTagSymlink    = 0xA000000C;
constexpr uint32_t kTagMountPoint = 0xA0000003;

} // namespace

std::optional<ScanResult> scan_volume(const std::filesystem::path& root, const Scanner::Config& cfg,
                                      utils::ProgressTracker& progress, std::string* why) {
    auto fail = [&](std::string w) -> std::optional<ScanResult> { if (why) *why = std::move(w); return std::nullopt; };
    auto cancelled = [&] { return cfg.cancel && cfg.cancel->load(std::memory_order_relaxed); };

    // Only a drive root, like "C:\"
    std::wstring r = root.wstring();
    if (r.size() < 2 || r[1] != L':' || (r.size() > 3) || (r.size() == 3 && r[2] != L'\\' && r[2] != L'/'))
        return fail("not a drive root");
    wchar_t letter = wchar_t(towupper(r[0]));
    std::wstring root_w = std::wstring(1, letter) + L":\\";
    wchar_t fs[MAX_PATH + 1] = {};
    if (!GetVolumeInformationW(root_w.c_str(), nullptr, 0, nullptr, nullptr, nullptr, fs, MAX_PATH) || std::wstring(fs) != L"NTFS")
        return fail("not an NTFS volume");

    auto t0 = std::chrono::steady_clock::now();
    Handle vol;
    std::wstring dev = L"\\\\.\\" + std::wstring(1, letter) + L":";
    vol.h = CreateFileW(dev.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (vol.h == INVALID_HANDLE_VALUE)
        return fail(GetLastError() == ERROR_ACCESS_DENIED ? "needs administrator rights" : "can't open the volume");

    NTFS_VOLUME_DATA_BUFFER nv{};
    DWORD ret = 0;
    if (!DeviceIoControl(vol.h, FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &nv, sizeof nv, &ret, nullptr))
        return fail("can't read the NTFS volume data");
    const uint64_t cluster = nv.BytesPerCluster;
    const uint32_t rec_size = nv.BytesPerFileRecordSegment;
    const uint32_t sector = nv.BytesPerSector;
    if (!cluster || !rec_size || !sector || rec_size % sector || rec_size > 65536 || cluster % sector)
        return fail("unexpected NTFS geometry");

    // Record 0 describes the table itself: where all of it is on the volume
    std::vector<uint8_t> rec0(std::max<size_t>(rec_size, sector));
    if (!read_at(vol.h, uint64_t(nv.MftStartLcn.QuadPart) * cluster, rec0.data(), DWORD(rec0.size())))
        return fail("can't read the file table");
    Record mft;
    if (!apply_fixups(rec0.data(), rec_size, sector) || !parse_record(rec0.data(), rec_size, mft) || !mft.has_data || mft.data_runs.empty())
        return fail("the file table's own record is unreadable");
    uint64_t table_bytes = std::min<uint64_t>(mft.size, uint64_t(nv.MftValidDataLength.QuadPart));
    uint64_t runs_bytes = 0;
    for (const auto& run : mft.data_runs) runs_bytes += run.clusters * cluster;
    if (runs_bytes < table_bytes) return fail("the file table is split in a way DiskTree doesn't read yet");
    const uint64_t n_records = table_bytes / rec_size;
    if (n_records < 16 || n_records > (1ull << 32)) return fail("unexpected file table size");

    std::vector<Entry> entries(static_cast<size_t>(n_records));
    struct Extension { uint64_t base; Record rec; };
    std::vector<Extension> extensions;

    // Read the table in large sequential chunks
    constexpr uint64_t kChunk = 8ull << 20;
    std::vector<uint8_t> buf;
    uint64_t record_no = 0;
    for (const auto& run : mft.data_runs) {
        uint64_t run_bytes = run.clusters * cluster;
        uint64_t done = 0;
        while (done < run_bytes && record_no < n_records) {
            if (cancelled()) return fail("cancelled");
            uint64_t want = std::min(kChunk, run_bytes - done);
            want -= want % rec_size;
            if (want == 0) return fail("file table run isn't a whole number of records");
            buf.resize(size_t(want));
            if (run.lcn < 0) {
                std::fill(buf.begin(), buf.end(), uint8_t(0)); // sparse part: no records
            } else if (!read_at(vol.h, uint64_t(run.lcn) * cluster + done, buf.data(), DWORD(want))) {
                return fail("reading the file table failed");
            }
            for (uint64_t o = 0; o + rec_size <= want && record_no < n_records; o += rec_size, ++record_no) {
                uint8_t* rp = buf.data() + o;
                if (std::memcmp(rp, "FILE", 4) != 0) continue; // unused slot
                Record rec;
                if (!apply_fixups(rp, rec_size, sector) || !parse_record(rp, rec_size, rec) || !rec.in_use) continue;
                if (rec.base != 0) {
                    if (rec.base < n_records) extensions.push_back({rec.base, std::move(rec)});
                    continue;
                }
                Entry& e = entries[size_t(record_no)];
                e.in_use = true;
                e.sequence = rec.sequence;
                e.is_dir = rec.is_dir;
                e.has_data = rec.has_data;
                e.size = rec.size;
                e.allocated = rec.allocated;
                e.modified = rec.modified;
                e.reparse_tag = rec.reparse_tag;
                e.names = std::move(rec.names);
            }
            done += want;
        }
    }
    if (record_no < n_records) return fail("the file table ended early");

    // Big or heavily linked files keep some attributes in extension records
    for (auto& x : extensions) {
        Entry& e = entries[size_t(x.base)];
        if (!e.in_use) continue;
        for (auto& n : x.rec.names) e.names.push_back(std::move(n));
        if (x.rec.has_data && !e.has_data) { e.has_data = true; e.size = x.rec.size; e.allocated = x.rec.allocated; }
        if (x.rec.reparse_tag && !e.reparse_tag) e.reparse_tag = x.rec.reparse_tag;
    }
    extensions.clear();

    // Children of each folder, from every name's parent reference
    constexpr uint64_t kRoot = 5;
    if (!entries[kRoot].in_use || !entries[kRoot].is_dir) return fail("the root folder's record is missing");
    struct Child { uint32_t record; uint32_t name; };
    std::vector<std::vector<Child>> children(static_cast<size_t>(n_records));
    for (uint64_t i = 0; i < n_records; ++i) {
        const Entry& e = entries[size_t(i)];
        if (!e.in_use || i == kRoot) continue;
        if (i < 16) continue; // NTFS's own files ($MFT, $Bitmap, $Extend, ...), which no folder listing shows
        for (size_t k = 0; k < e.names.size(); ++k) {
            const FileName& n = e.names[k];
            uint64_t parent = n.parent & 0x0000FFFFFFFFFFFFull;
            uint16_t pseq = uint16_t(n.parent >> 48);
            if (parent >= n_records) continue;
            const Entry& p = entries[size_t(parent)];
            if (!p.in_use || !p.is_dir || (pseq && p.sequence != pseq)) continue; // stale name
            // A DOS short name that duplicates a long name in the same folder
            if (best_name(e.names, parent) != &n) continue;
            children[size_t(parent)].push_back({uint32_t(i), uint32_t(k)});
        }
    }

    // Build the tree from the root, the same shape Scanner::scan produces
    auto arena = std::make_unique<ScanArena>();
    DirNode* top = arena->alloc_dir();
    top->path = std::string(1, char(letter)) + ":\\";
    top->name = top->path;
    top->depth = 0;
    top->parent = nullptr;

    uint64_t total_files = 0, total_dirs = 0, total_bytes = 0, total_allocated = 0;
    std::vector<uint8_t> counted(static_cast<size_t>(n_records), 0); // hard links: space counted once
    struct Frame { uint64_t record; DirNode* node; };
    std::vector<Frame> stack{{kRoot, top}};
    size_t steps = 0;
    while (!stack.empty()) {
        if ((++steps & 0x3FF) == 0 && cancelled()) return fail("cancelled");
        Frame f = stack.back();
        stack.pop_back();
        ++total_dirs;
        progress.add_dir();
        const bool at_root = f.node == top;
        for (const Child& c : children[size_t(f.record)]) {
            const Entry& e = entries[c.record];
            const FileName& fn = e.names[c.name];
            std::string name = utf8(fn.name);
            if (name.empty()) continue;
            bool excluded = false;
            for (const auto& pat : cfg.exclude_patterns)
                if (Scanner::matches_pattern(pat, name)) { excluded = true; break; }
            if (excluded) continue;
            std::string full = at_root ? f.node->path + name : f.node->path + "\\" + name;
            bool is_link = e.reparse_tag == kTagSymlink || e.reparse_tag == kTagMountPoint;
            if (is_link && !cfg.follow_symlinks) {
                FileNode* l = arena->alloc_file();
                l->path = std::move(full);
                l->name = std::string_view(l->path).substr(l->path.size() - name.size());
                l->extension = arena->intern("");
                l->is_symlink = true;
                f.node->child_files.push_back(l);
                continue;
            }
            if (e.is_dir) {
                if (cfg.max_depth > 0 && f.node->depth >= cfg.max_depth) continue;
                DirNode* d = arena->alloc_dir();
                d->path = std::move(full);
                d->name = std::string_view(d->path).substr(d->path.size() - name.size());
                d->depth = f.node->depth + 1;
                d->parent = f.node;
                d->inode = (uint64_t(e.sequence) << 48) | c.record;
                f.node->child_dirs.push_back(d);
                stack.push_back({c.record, d});
            } else {
                if (e.size < cfg.min_size) continue;
                FileNode* file = arena->alloc_file();
                file->path = std::move(full);
                file->name = std::string_view(file->path).substr(file->path.size() - name.size());
                size_t dot = file->name.rfind('.');
                std::string ext = (dot == std::string_view::npos || dot == 0) ? "" : std::string(file->name.substr(dot));
                std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
                file->extension = arena->intern(ext);
                file->size = e.size;
                file->modified = e.modified;
                file->inode = (uint64_t(e.sequence) << 48) | c.record;
                if (counted[c.record]) file->is_hardlink = true;
                else { counted[c.record] = 1; total_allocated += e.allocated; }
                f.node->child_files.push_back(file);
                ++total_files;
                total_bytes += e.size;
                progress.add_file(e.size);
            }
        }
    }

    ScanResult res;
    res.root = top;
    res.scan_path = std::filesystem::path(root_w);
    res.scanned_at = std::chrono::system_clock::now();
    res.elapsed_sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    res.total_size = total_bytes;
    res.total_files = total_files;
    res.total_dirs = total_dirs;
    res.total_allocated = total_allocated;
    res.cancelled = false;
    res.platform = "windows";
    res.method = "mft";
    res.arena = std::move(arena);
    return res;
}

#else

std::optional<ScanResult> scan_volume(const std::filesystem::path&, const Scanner::Config&,
                                      utils::ProgressTracker&, std::string* why) {
    if (why) *why = "only on Windows";
    return std::nullopt;
}

#endif

} // namespace disktree::ntfs
