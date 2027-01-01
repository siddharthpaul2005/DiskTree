#pragma once
// Health of the physical disks: what Windows' storage service reports for
// each one, plus the NVMe health log (temperature, life used, spare
// capacity, errors) when the drive answers without administrator rights.
// Read-only: nothing here writes to a disk.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace disktree::platform {

struct NvmeHealth {
    bool     critical_warning = false; // any bit of the drive's critical-warning byte
    uint8_t  warning_bits     = 0;     // spare low, temperature, reliability, read-only, backup
    int      temperature_c    = 0;
    uint8_t  spare_pct        = 0;     // available spare capacity
    uint8_t  spare_threshold  = 0;     // the drive warns below this
    uint8_t  life_used_pct    = 0;     // "percentage used": 100 = rated life reached (can exceed 100)
    uint64_t bytes_read       = 0;
    uint64_t bytes_written    = 0;
    uint64_t power_on_hours   = 0;
    uint64_t power_cycles     = 0;
    uint64_t unsafe_shutdowns = 0;
    uint64_t media_errors     = 0;
};

struct DiskHealth {
    int         number = -1;         // PhysicalDriveN
    std::string model;
    std::string bus;                 // "NVMe", "SATA", "USB", ...
    std::string media;               // "SSD", "HDD" or "" when unknown
    uint64_t    size = 0;
    std::string status;              // Windows: "healthy", "warning", "unhealthy", "unknown"
    std::vector<std::string> drives; // letters on this disk, e.g. "C:\\"
    std::optional<NvmeHealth> nvme;  // only when the drive reported it

    // DiskTree's summary of the above
    std::string verdict;             // "good", "watch", "replace" or "unknown"
    std::vector<std::string> notes;  // plain-words reasons for the verdict
};

std::vector<DiskHealth> disk_health();

/// Verdict and notes from the raw values (separate so it can be tested).
void judge(DiskHealth& d);

} // namespace disktree::platform
