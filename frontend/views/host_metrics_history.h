#pragma once

#include "browser_ui.h"
#include "host_metrics_sampling.h"

#include <nlohmann/json_fwd.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace wave {

class PreviewSession;

inline constexpr int history_buckets = 720;
inline constexpr int raw_buckets = 1200;
inline constexpr auto inspect_duration_ms = host_metrics_sample_interval.count() * raw_buckets;

enum class MetricsChart : std::size_t {
    cpu,
    memory,
    network,
    count
};

struct MetricsTimeRange {
    std::int64_t from_ms = 0;
    std::int64_t to_ms = 0;

    bool operator==(const MetricsTimeRange&) const = default;
};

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
    bool individual_samples = false;
};

struct MetricsPlotTarget {
    CanvasViewport bounds;
    std::uint32_t item_id;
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
    MetricsTimeRange base;
    std::optional<MetricsPlotTarget> plot_target;
    std::optional<MetricsTimeRange> zoom;
    std::optional<MetricsTimeRange> pending_range;
    std::optional<MetricsTimeRange> missing_detail;
    std::uint64_t detail_revision = 0;
    bool waiting_for_minutes = false;
    bool using_minutes = false;
    std::optional<std::int64_t> focused_ms;
    std::optional<std::int64_t> live_last_ms;
    std::optional<std::int64_t> last_recorded_ms;
    double live_last_changed_at = 0;
    double next_detail_request_at = 0;
    bool stale = false;
    bool recording_paused = false;
    bool menu_open = false;
    std::string error;
    std::string range_error;
    std::string plot_description;
    std::array<int, 2> custom_days{7, 0};
    std::array<int, 2> editing_days{};
    std::array<char, 32> from_text{};
    std::array<char, 32> to_text{};
    std::optional<HostMetricsTimeline> history;
    std::optional<HostMetricsTimeline> detail;
};

using HostMetricsCharts = std::array<HostMetricsHistoryState, static_cast<std::size_t>(MetricsChart::count)>;

void merge_host_metric_point(HostMetricPoint& bucket, const HostMetricPoint& point);
bool host_metrics_history_supported(const nlohmann::json& server);
std::optional<HostMetricsTimeline> live_host_metrics(const nlohmann::json& server);
std::string host_metrics_local_time(std::int64_t time_ms, bool exact = false);
std::string host_metrics_axis_time(std::int64_t time_ms, bool date, bool seconds);
std::string host_metrics_tooltip_time(MetricsTimeRange range, bool raw_sample = false);
void update_host_metrics_chart(HostMetricsHistoryState& state, MetricsChart chart, PreviewSession& session,
                               const nlohmann::json& server);
MetricsTimeRange host_metrics_viewport(const HostMetricsHistoryState& state, const HostMetricsTimeline* live);
MetricsTimeRange host_metrics_zoom_bounds(const HostMetricsHistoryState& state,
                                          const HostMetricsTimeline* live);
MetricsTimeRange clamp_host_metrics_zoom(MetricsTimeRange bounds, MetricsTimeRange selection);
const HostMetricsTimeline* host_metrics_timeline(const HostMetricsHistoryState& state,
                                                 const HostMetricsTimeline* live);
void zoom_host_metrics_chart(HostMetricsHistoryState& state, MetricsChart chart, PreviewSession& session,
                             const HostMetricsTimeline* live, MetricsTimeRange zoom);
void reset_host_metrics_zoom(HostMetricsHistoryState& state, MetricsChart chart, PreviewSession& session);
void render_host_metrics_menu(HostMetricsHistoryState& state, MetricsChart chart, PreviewSession& session,
                              float width);
std::string host_metrics_chart_notice(const HostMetricsHistoryState& state);
std::string describe_host_metrics_history(const HostMetricsCharts& charts, const nlohmann::json& server);

} // namespace wave
