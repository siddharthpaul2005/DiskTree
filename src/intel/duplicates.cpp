#include "disktree/intel/duplicates.hpp"
#include "disktree/utils/thread_pool.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace fs = std::filesystem;

namespace disktree::intel {

// ── SHA-256 (FIPS 180-4) ─────────────────────────────────────────

namespace {

constexpr uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

} // namespace

Sha256::Sha256()
    : _h{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
         0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19} {}

void Sha256::block(const uint8_t* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
        w[i] = uint32_t(p[4 * i]) << 24 | uint32_t(p[4 * i + 1]) << 16 |
               uint32_t(p[4 * i + 2]) << 8 | uint32_t(p[4 * i + 3]);
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = _h[0], b = _h[1], c = _h[2], d = _h[3], e = _h[4], f = _h[5], g = _h[6], h = _h[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + K[i] + w[i];
        uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    _h[0] += a; _h[1] += b; _h[2] += c; _h[3] += d;
    _h[4] += e; _h[5] += f; _h[6] += g; _h[7] += h;
}

void Sha256::update(const void* data, size_t len) {
    auto* p = static_cast<const uint8_t*>(data);
    _total += len;
    if (_len) {
        size_t n = std::min(len, 64 - _len);
        std::memcpy(_buf + _len, p, n);
        _len += n; p += n; len -= n;
        if (_len == 64) { block(_buf); _len = 0; }
    }
    while (len >= 64) { block(p); p += 64; len -= 64; }
    if (len) { std::memcpy(_buf, p, len); _len = len; }
}

std::array<uint8_t, 32> Sha256::finish() {
    uint64_t bits = _total * 8;
    uint8_t pad = 0x80;
    update(&pad, 1);
    uint8_t zero = 0;
    while (_len != 56) update(&zero, 1);
    uint8_t len_be[8];
    for (int i = 0; i < 8; ++i) len_be[i] = uint8_t(bits >> (56 - 8 * i));
    update(len_be, 8);
    std::array<uint8_t, 32> out{};
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 4; ++j) out[size_t(4 * i + j)] = uint8_t(_h[i] >> (24 - 8 * j));
    return out;
}

std::string Sha256::hex(const std::array<uint8_t, 32>& d) {
    static const char* digits = "0123456789abcdef";
    std::string s(64, '0');
    for (size_t i = 0; i < 32; ++i) { s[2 * i] = digits[d[i] >> 4]; s[2 * i + 1] = digits[d[i] & 15]; }
    return s;
}

std::string sha256_hex(std::string_view data) {
    Sha256 h;
    h.update(data.data(), data.size());
    return Sha256::hex(h.finish());
}

// ── File hashing ─────────────────────────────────────────────────

namespace {

fs::path open_path(const std::string& utf8) {
    fs::path p(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
#ifdef _WIN32
    if (utf8.size() >= 240 && !utf8.starts_with("\\\\?\\"))
        p = fs::path(L"\\\\?\\" + p.wstring());
#endif
    return p;
}

} // namespace

std::string hash_file(const fs::path& p, uint64_t edge, std::atomic<uint64_t>* done,
                      const std::atomic<bool>* cancel) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    in.seekg(0, std::ios::end);
    const uint64_t size = uint64_t(in.tellg());
    in.seekg(0);
    Sha256 h;
    std::vector<char> buf(1 << 20);
    auto read_range = [&](uint64_t from, uint64_t count) -> bool {
        in.seekg(std::streamoff(from));
        while (count) {
            if (cancel && *cancel) return false;
            auto n = std::streamsize(std::min<uint64_t>(count, buf.size()));
            in.read(buf.data(), n);
            auto got = in.gcount();
            if (got <= 0) return false;
            h.update(buf.data(), size_t(got));
            if (done) *done += uint64_t(got);
            count -= uint64_t(got);
        }
        return true;
    };
    bool ok;
    if (edge && size > 2 * edge) ok = read_range(0, edge) && read_range(size - edge, edge);
    else                         ok = read_range(0, size);
    if (!ok) return {};
    return Sha256::hex(h.finish());
}

// ── Finder ───────────────────────────────────────────────────────

std::vector<DuplicateGroup> find_duplicates(const ScanResult& result, const Classification& cls,
                                            const DuplicateOptions& o) {
    constexpr uint64_t kEdge = 64 * 1024;
    auto cancelled = [&] { return o.cancel && o.cancel->load(); };

    // 1. size groups over your own files
    std::unordered_map<uint64_t, std::vector<const FileNode*>> by_size;
    std::vector<const DirNode*> stack{result.root};
    while (!stack.empty()) {
        const DirNode* d = stack.back();
        stack.pop_back();
        Role role = cls.label_of(d).role;
        bool mine = role == Role::UserData || role == Role::Unknown || role == Role::Leftover;
        if (mine) {
            for (const FileNode* f : d->child_files)
                if (f->size >= o.min_size && !f->is_hardlink && !f->is_symlink)
                    by_size[f->size].push_back(f);
        }
        for (const DirNode* c : d->child_dirs) stack.push_back(c);
    }
    std::vector<std::vector<const FileNode*>> candidates;
    uint64_t total = 0;
    for (auto& [size, v] : by_size) {
        if (v.size() < 2) continue;
        total += size <= 2 * kEdge ? size * v.size() : 2 * kEdge * v.size();
        candidates.push_back(std::move(v));
    }
    if (o.bytes_total) *o.bytes_total = total;

    size_t n = o.threads ? o.threads : std::max(1u, std::thread::hardware_concurrency());
    utils::ThreadPool pool(std::min<size_t>(n, 8));   // disks don't like more readers

    // Hash every file of every group with `edge`, then regroup by hash
    auto rehash = [&](const std::vector<std::vector<const FileNode*>>& in, uint64_t edge) {
        std::vector<std::string> hashes;
        std::vector<std::pair<size_t, size_t>> where;   // (group, file)
        for (size_t g = 0; g < in.size(); ++g)
            for (size_t i = 0; i < in[g].size(); ++i) where.push_back({g, i});
        hashes.resize(where.size());
        for (size_t k = 0; k < where.size(); ++k) {
            pool.submit([&, k] {
                if (cancelled()) return;
                const FileNode* f = in[where[k].first][where[k].second];
                hashes[k] = hash_file(open_path(f->path), edge, o.bytes_done, o.cancel);
            });
        }
        pool.wait_all();
        std::vector<std::pair<std::vector<const FileNode*>, std::string>> out;
        std::map<std::pair<size_t, std::string>, size_t> slot;
        for (size_t k = 0; k < where.size(); ++k) {
            if (hashes[k].empty()) continue;   // unreadable or cancelled
            auto key = std::make_pair(where[k].first, hashes[k]);
            auto it = slot.find(key);
            if (it == slot.end()) { it = slot.emplace(key, out.size()).first; out.push_back({{}, hashes[k]}); }
            out[it->second].first.push_back(in[where[k].first][where[k].second]);
        }
        std::erase_if(out, [](const auto& p) { return p.first.size() < 2; });
        return out;
    };

    // 2. first and last 64 KiB
    auto partial = rehash(candidates, kEdge);
    if (cancelled()) return {};

    // 3. whole files, for groups too big to be settled by the edges
    std::vector<DuplicateGroup> groups;
    std::vector<std::vector<const FileNode*>> need_full;
    uint64_t more = 0;
    for (auto& [files, hash] : partial) {
        uint64_t size = files.front()->size;
        if (size <= 2 * kEdge) {
            groups.push_back({size, hash, files});
        } else {
            more += size * files.size();
            need_full.push_back(files);
        }
    }
    if (o.bytes_total) *o.bytes_total += more;
    for (auto& [files, hash] : rehash(need_full, 0))
        groups.push_back({files.front()->size, hash, files});
    if (cancelled()) return {};

    for (auto& g : groups)
        std::sort(g.files.begin(), g.files.end(),
                  [](const FileNode* a, const FileNode* b) { return a->path < b->path; });
    std::sort(groups.begin(), groups.end(), [](const DuplicateGroup& a, const DuplicateGroup& b) {
        return a.wasted() != b.wasted() ? a.wasted() > b.wasted() : a.hash < b.hash;
    });
    return groups;
}

} // namespace disktree::intel
