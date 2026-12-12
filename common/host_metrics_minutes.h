#pragma once

#include <array>
#include <cstdint>
#include <limits>

namespace wave {

// /metrics/minutes uses little-endian fields. One header is followed by a
// record for each nonempty UTC minute, ordered from oldest to newest.
inline constexpr std::array<char, 8> host_metrics_minutes_magic{'W', 'A', 'V', 'E', 'M', 'I', 'N', '1'};

struct HostMetricsMinutesHeader {
    std::array<char, 8> magic;
    std::uint64_t from_ms, to_ms;
};

struct HostMetricsMinuteRecord {
    std::uint64_t start_ms, end_ms;
    std::uint32_t count, flags; // Bit 0 marks a break before this minute, bit 1 a continuous interval.
    struct Metric {
        double min, max, avg;
        std::uint64_t count; // Zero means no reading was available.
    };
    std::array<Metric, 4> series; // CPU, memory, upload, download.
};

static_assert(sizeof(HostMetricsMinutesHeader) == 24);
static_assert(sizeof(HostMetricsMinuteRecord) == 152 && std::numeric_limits<double>::is_iec559);

} // namespace wave
