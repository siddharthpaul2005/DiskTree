#pragma once

#include "disktree/intel/classifier.hpp"

#include <string>
#include <vector>

namespace disktree::intel {

// ════════════════════════════════════════════════════════════════
// Impact: what happens if you remove this
// Before anything goes to the Recycle Bin, DiskTree looks at the folder
// or file itself and says, in plain words, what will stop working and how
// to get it back. "Junk" that something still depends on is called out:
// a global npm folder holds the commands you type, a virtual environment
// without a requirements file can't be rebuilt exactly, a folder on PATH
// takes its commands with it.
//
// Severity
//   none    nothing you use breaks (caches, old installers, a duplicate copy)
//   slow    it comes back, but costs time: a reinstall, a rebuild
//   breaks  something stops working, or it can't be put back exactly.
//           Such items are never pre-selected, and the engine refuses to
//           remove them unless the request says the user acknowledged it.
// ════════════════════════════════════════════════════════════════

enum class Severity : uint8_t { None, Slow, Breaks };
const char* severity_id(Severity s);

struct Impact {
    Severity                 severity = Severity::None;
    std::string              headline;   // one sentence: what happens
    std::vector<std::string> details;    // specific consequences
    std::vector<std::string> commands;   // commands that stop working
    std::string              recover;    // how to get it back
};

struct ImpactContext {
    platform::KnownDirs      dirs;
    std::vector<std::string> path_dirs;  // folders on PATH
};

// `label` may be null (unknown). `duplicate_of`: another identical copy
// that stays, when the item is a duplicate file.
Impact assess_impact(const std::string& path, const Label* label, const ImpactContext& ctx,
                     const std::string& duplicate_of = {});

// Folders on this machine's PATH (user and system)
std::vector<std::string> path_dirs_from_env();

} // namespace disktree::intel
