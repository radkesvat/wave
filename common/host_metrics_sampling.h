#pragma once

#include <chrono>
#include <cstddef>

namespace wave {

inline constexpr std::chrono::milliseconds host_metrics_sample_interval{500};
inline constexpr std::chrono::milliseconds host_metrics_live_window{30'000};
// The live plot includes readings at both ends of the window.
inline constexpr std::size_t host_metrics_live_capacity =
    static_cast<std::size_t>(host_metrics_live_window /
                             host_metrics_sample_interval) +
    1;

} // namespace wave
