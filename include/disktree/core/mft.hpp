#pragma once
// Instant scans of a whole NTFS drive from its master file table (MFT).
//
// Listing hundreds of thousands of folders one by one is what makes a drive
// scan take seconds to minutes. NTFS keeps every file's name, parent folder,
// size and dates in one table, so reading that table front to back gives
// the same tree in one sequential read. It needs administrator rights (the
// table is read straight from the volume) and is only used to scan a whole
// NTFS drive; anything unexpected makes it give up, and the normal scanner
// runs instead. Read-only: the volume is opened for reading.
//
// The parsing functions below work on plain buffers so they can be tested
// without a real disk.

#include "disktree/core/models.hpp"
#include "disktree/core/scanner.hpp"
#include "disktree/utils/progress.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace disktree::ntfs {

// ── Parsing (pure) ──

/// Undoes NTFS's "update sequence" protection: the last two bytes of every
/// sector were swapped out on write. False if the record is torn or corrupt.
bool apply_fixups(uint8_t* record, size_t size, size_t sector = 512);

struct Run {
    int64_t  lcn = 0;        // first cluster on the volume; -1 for a sparse (unallocated) run
    uint64_t clusters = 0;
};

/// Decodes a non-resident attribute's run list. Empty if it is malformed.
std::vector<Run> decode_runs(const uint8_t* p, size_t len);

struct FileName {
    uint64_t       parent = 0;   // file reference: record number in the low 48 bits, sequence in the high 16
    uint8_t        space  = 0;   // 0 POSIX, 1 Win32, 2 DOS (8.3), 3 Win32 and DOS
    std::u16string name;
};

struct Record {
    uint64_t number   = 0;
    uint64_t base     = 0;     // non-zero: an extension of this record number
    uint16_t sequence = 0;
    bool     in_use   = false;
    bool     is_dir   = false;
    std::vector<FileName> names;
    bool     has_data  = false; // an unnamed $DATA with its sizes (first fragment)
    uint64_t size      = 0;     // bytes
    uint64_t allocated = 0;     // bytes on disk; 0 for data stored inside the record
    int64_t  modified  = 0;     // unix time, from $STANDARD_INFORMATION
    uint32_t reparse_tag = 0;   // non-zero for reparse points
    std::vector<Run> data_runs; // unnamed $DATA runs (used for the MFT's own record)
};

/// Parses one file record (after fixups). False if it isn't a valid record.
bool parse_record(const uint8_t* rec, size_t size, Record& out);

/// The name to show for a set of names: Win32 over DOS 8.3 short names.
const FileName* best_name(const std::vector<FileName>& names, uint64_t parent);

// ── Scanning ──

/// Scans a whole NTFS drive (`root` like "C:\") from its file table. Returns
/// nothing, with the reason in `why`, if that isn't possible: not an NTFS
/// volume root, no administrator rights, or anything unexpected in the
/// table. The result has the same shape as Scanner::scan's.
std::optional<ScanResult> scan_volume(const std::filesystem::path& root, const Scanner::Config& cfg,
                                      utils::ProgressTracker& progress, std::string* why = nullptr);

} // namespace disktree::ntfs
