#pragma once

#include "disktree/platform/system.hpp"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace disktree::intel {

// ════════════════════════════════════════════════════════════════
// Safe actions
// The only code in DiskTree that changes the disk. Every action can be
// undone:
//   recycle         moves items into their drive's Recycle Bin by renaming
//                   them there (instant, no copying, no size limit) and
//                   writing the $I record Windows uses, so Explorer can
//                   restore them too. DiskTree records each entry and puts
//                   it back exactly on undo.
//   move_with_link  copies a folder to another drive, checks the copy,
//                   then leaves a junction at the old path so programs
//                   still find it there. Undo copies it back.
// Emptying the Recycle Bin is the one permanent action; it is logged.
//
// Paths are UTF-8. Protected locations (Windows, Program Files, your
// user folders themselves, drive roots, ...) are always refused.
// ════════════════════════════════════════════════════════════════

// Why `path` may not be removed or moved, or "" when it may.
// keep_folder: only the folder's contents would go, the folder stays.
std::string protected_reason(const std::string& path, const platform::KnownDirs& dirs,
                             bool for_move, bool keep_folder = false);

// One item in a Recycle Bin, as created by recycle()
struct BinEntry {
    std::string original;   // where it was
    std::string r_path;     // ...\$Recycle.Bin\<sid>\$Rxxxxxx.ext  (the item)
    std::string i_path;     // ...\$Recycle.Bin\<sid>\$Ixxxxxx.ext  (its record)
    uint64_t    size   = 0;
    bool        is_dir = false;
};

struct RecycleOutcome {
    std::vector<BinEntry> entries;
    uint64_t              bytes   = 0;
    uint64_t              skipped = 0;   // items in use, left where they were
    std::string           error;         // set when nothing could be recycled
};

// Moves `path` (or, with keep_folder, everything inside it) to the Recycle
// Bin. Items another program has open are skipped and counted.
RecycleOutcome recycle(const std::string& path, bool keep_folder,
                       std::atomic<uint64_t>* bytes_done = nullptr,
                       const std::atomic<bool>* cancel = nullptr);

// Puts one recycled item back. Returns "" or why it couldn't.
std::string restore(const BinEntry& e);

// Empties one drive's Recycle Bin ("C:\") for the current user. Permanent.
std::string empty_recycle_bin(const std::string& drive_root);

struct MovePlan {
    std::string src;          // folder to move
    std::string dest;         // where it will live: <dest_parent>\<name>
    uint64_t    bytes = 0;
    uint64_t    files = 0;
    uint64_t    dest_free = 0;
    std::vector<std::string> problems;   // empty = good to go
};

// Checks a move without changing anything
MovePlan plan_move(const std::string& src, const std::string& dest_parent,
                   const platform::KnownDirs& dirs);

struct MoveOutcome {
    std::string error;
    std::string leftover;     // old copy that couldn't be fully deleted, if any
};

MoveOutcome move_with_link(const MovePlan& plan, std::atomic<uint64_t>* bytes_done = nullptr,
                           const std::atomic<bool>* cancel = nullptr);

// Reverses move_with_link: the junction at src goes, the folder comes back
std::string undo_move(const std::string& src, const std::string& dest,
                      std::atomic<uint64_t>* bytes_done = nullptr);

// true if `link` is a junction pointing at `target`
bool is_link_to(const std::string& link, const std::string& target);

} // namespace disktree::intel
