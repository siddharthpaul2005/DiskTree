#include "disktree/intel/history.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace disktree::intel {

Forecast forecast(const std::vector<UsageSample>& all, int64_t now, int window_days) {
    Forecast f;
    const int64_t since = now - int64_t(window_days) * 86400;
    std::vector<std::pair<double, double>> pts;   // (day, used bytes)
    for (const auto& s : all)
        if (s.ts >= since && s.total >= s.free)
            pts.push_back({double(s.ts - now) / 86400.0, double(s.total - s.free)});
    f.samples = int(pts.size());
    if (pts.size() < 3) return f;
    f.span_days = pts.back().first - pts.front().first;
    if (f.span_days < 2.0) return f;
    f.enough_data = true;

    double n = double(pts.size()), sx = 0, sy = 0, sxx = 0, sxy = 0, syy = 0;
    for (auto [x, y] : pts) { sx += x; sy += y; sxx += x * x; sxy += x * y; syy += y * y; }
    double den = n * sxx - sx * sx;
    if (den <= 0) return f;
    double slope = (n * sxy - sx * sy) / den;
    double vy = n * syy - sy * sy;
    f.fit = vy > 0 ? std::clamp((n * sxy - sx * sy) * (n * sxy - sx * sy) / (den * vy), 0.0, 1.0) : 1.0;
    f.bytes_per_day = slope;

    const auto& last = all.back();
    double free_now = double(last.free);
    // Growth under ~50 MB a day is noise, not a trend worth predicting from
    if (slope > 50.0 * 1024 * 1024) {
        f.days_left = free_now / slope;
        f.full_at   = now + int64_t(f.days_left * 86400.0);
    }
    return f;
}

const char* alert_id(AlertLevel l) {
    switch (l) {
        case AlertLevel::Critical: return "critical";
        case AlertLevel::Warning:  return "warning";
        default:                   return "none";
    }
}

Alert alert_for(const std::string& drive, uint64_t total, uint64_t free, const Forecast& f) {
    constexpr uint64_t GiB = 1ull << 30;
    Alert a;
    if (!total) return a;
    double pct = double(free) / double(total) * 100.0;
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.1f GB", double(free) / 1e9);
    std::string left = buf;
    if (free < 2 * GiB || pct < 3.0) {
        a.level   = AlertLevel::Critical;
        a.message = drive + " is almost full: only " + left + " left.";
    } else if (free < 10 * GiB || pct < 8.0) {
        a.level   = AlertLevel::Warning;
        a.message = drive + " is running low on space: " + left + " left.";
    } else if (f.enough_data && f.days_left >= 0 && f.days_left < 14 && f.fit >= 0.5) {
        a.level   = AlertLevel::Warning;
        a.message = drive + " is filling up fast. At the current rate it is full in about " +
                    std::to_string(std::max(1, int(std::lround(f.days_left)))) + " days.";
    }
    return a;
}

} // namespace disktree::intel
