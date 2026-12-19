#pragma once

#include "disktree/intel/classifier.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace disktree::intel {

// ════════════════════════════════════════════════════════════════
// Duplicate finder
// Files with identical content, found in three passes so most files are
// never read:
//   1. group by exact size          (no I/O)
//   2. hash the first and last 64 KiB of same-size files
//   3. hash the whole file for groups that still match
// Hashing is SHA-256. Hard links are the same file, not duplicates, and
// only your own files are considered: apps, Windows, caches and build
// output often ship identical files on purpose.
// ════════════════════════════════════════════════════════════════

struct DuplicateOptions {
    uint64_t                     min_size = 1ull << 20;
    size_t                       threads  = 0;          // 0 = all cores
    const std::atomic<bool>*     cancel   = nullptr;
    // progress: bytes read so far / bytes that may need reading
    std::atomic<uint64_t>*       bytes_done  = nullptr;
    std::atomic<uint64_t>*       bytes_total = nullptr;
};

struct DuplicateGroup {
    uint64_t                     size = 0;
    std::string                  hash;     // hex SHA-256
    std::vector<const FileNode*> files;    // at least two
    uint64_t wasted() const { return size * (files.size() - 1); }
};

// Largest waste first. Returns what was found so far if cancelled.
std::vector<DuplicateGroup> find_duplicates(const ScanResult& result,
                                            const Classification& cls,
                                            const DuplicateOptions& opts);

// SHA-256 of a byte string, as 64 hex characters
std::string sha256_hex(std::string_view data);

class Sha256 {
public:
    Sha256();
    void update(const void* data, size_t len);
    std::array<uint8_t, 32> finish();
    static std::string hex(const std::array<uint8_t, 32>& d);
private:
    void block(const uint8_t* p);
    uint32_t _h[8];
    uint8_t  _buf[64];
    size_t   _len = 0;
    uint64_t _total = 0;
};

// Hash of a whole file, or of its first and last `edge` bytes when edge > 0.
// Empty string if the file can't be read.
std::string hash_file(const std::filesystem::path& p, uint64_t edge,
                      std::atomic<uint64_t>* bytes_done = nullptr,
                      const std::atomic<bool>* cancel = nullptr);

} // namespace disktree::intel
