#pragma once

#include <nlohmann/json_fwd.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace wave {

class PreviewSession;

enum class HostMetric : std::size_t {
    cpu,
    memory,
    upload,
    download,
    count
};

struct HostMetricValues {
    double min;
    double max;
    double avg;
    std::size_t count;
};

struct HostMetricPoint {
    std::int64_t start_ms;
    std::int64_t end_ms;
    std::size_t count;
    bool break_before;
    bool continuous;
    std::array<std::optional<HostMetricValues>, static_cast<std::size_t>(HostMetric::count)> values;
};

struct HostMetricsTimeline {
    std::int64_t from_ms = 0;
    std::int64_t to_ms = 0;
    std::int64_t resolution_ms = 0;
    std::vector<HostMetricPoint> points;
};

struct HostMetricsHistoryState {
    enum class Range {
        live,
        day,
        week,
        month,
        custom,
        inspect
    };

    Range range = Range::live;
    Range editing = Range::live;
    std::int64_t from_ms = 0;
    std::int64_t to_ms = 0;
    std::optional<std::int64_t> focused_ms;
    std::optional<std::int64_t> live_last_ms;
    std::optional<std::int64_t> last_recorded_ms;
    double live_last_changed_at = 0;
    bool stale = false;
    bool recording_paused = false;
    bool loading = false;
    std::string error;
    std::string range_error;
    std::string plot_description;
    std::array<char, 32> from_text{};
    std::array<char, 32> to_text{};
    std::optional<HostMetricsTimeline> history;
};

bool host_metrics_history_supported(const nlohmann::json& server);
std::optional<HostMetricsTimeline> live_host_metrics(const nlohmann::json& server);
std::string host_metrics_local_time(std::int64_t time_ms, bool exact = false);
std::string host_metrics_axis_time(std::int64_t time_ms, bool date, bool seconds);
void render_host_metrics_history(HostMetricsHistoryState& state, PreviewSession& session,
                                 const nlohmann::json& server, bool stacked);
std::string describe_host_metrics_history(const HostMetricsHistoryState& state, const nlohmann::json& server);

} // namespace wave
