#pragma once

#include "disktree/intel/classifier.hpp"

#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace disktree::intel {

// ════════════════════════════════════════════════════════════════
// Advisor
// Turns a classified scan into cleanup suggestions, grouped as:
//   caches     temp files and app/browser/shader caches
//   dev        build output and package caches of developer tools
//   downloads  old installers and archives in Downloads
//   large      big files nobody has touched for a long time
//   leftovers  folders of programs that are no longer installed
//   trash      the Recycle Bin
//   system     Windows' own space (explained, handled in Windows' settings)
// Every suggestion says how big it is, how risky, why, and how it is freed.
// Nothing here changes the disk.
// ════════════════════════════════════════════════════════════════

struct Suggestion {
    std::string id;          // stable across calls for the same scan
    std::string group;
    std::string path;
    std::string name;
    bool        is_dir   = true;
    uint64_t    size     = 0;
    uint64_t    files    = 0;
    int64_t     modified = 0;   // newest change inside (unix seconds)
    Risk        risk     = Risk::Review;
    Fix         fix      = Fix::Recycle;
    uint8_t     confidence = 0;
    std::string rule;
    std::string owner;
    std::string reason;
};

struct AdvisorOptions {
    int64_t  now              = 0;          // unix seconds; 0 = current time
    uint64_t min_size         = 1ull << 20; // ignore anything smaller than 1 MiB
    int      project_idle_days = 30;        // build output of projects idle this long is safe
    int      download_age_days = 90;
    uint64_t large_size       = 500ull << 20;
    int      large_age_days   = 365;
    size_t   max_per_group    = 200;
    // Paths already removed or moved by an action since the scan: skipped
    std::unordered_set<std::string> removed;   // normalised
};

struct Advice {
    std::vector<Suggestion> items;   // grouped, largest first within a group
};

Advice advise(const ScanResult& result, const Classification& cls,
              const platform::KnownDirs& dirs, const AdvisorOptions& opts);

// Group ids in display order, with a title and one line of explanation
struct GroupInfo { const char* id; const char* title; const char* blurb; };
const std::vector<GroupInfo>& advice_groups();

// true if `path` (normalised) is one of `removed` or inside one
bool is_removed(const std::string& path, const std::unordered_set<std::string>& removed);

} // namespace disktree::intel
