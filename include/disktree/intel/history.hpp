#pragma once

#include "disktree/intel/store.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace disktree::intel {

// When a drive will be full, from how its used space has changed
struct Forecast {
    bool    enough_data   = false;   // at least 3 samples over 2+ days
    double  bytes_per_day = 0.0;     // growth of used space (negative = shrinking)
    double  days_left     = -1.0;    // -1 = not filling up
    int64_t full_at       = 0;       // unix seconds, 0 = never
    double  fit           = 0.0;     // r^2 of the trend, 0-1
    int     samples       = 0;
    double  span_days     = 0.0;
};

// Linear trend of used space over the last `window_days`
Forecast forecast(const std::vector<UsageSample>& samples, int64_t now, int window_days = 60);

enum class AlertLevel { None, Warning, Critical };

struct Alert {
    AlertLevel  level = AlertLevel::None;
    std::string message;
};

// Critical below 2 GiB or 3 % free; warning below 10 GiB or 8 % free, or
// when the trend says the drive fills within two weeks
Alert alert_for(const std::string& drive, uint64_t total, uint64_t free, const Forecast& f);

const char* alert_id(AlertLevel l);

} // namespace disktree::intel
