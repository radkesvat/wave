#include "host_metrics_history.h"

#include "dialog.h"
#include "preview_session.h"
#include "server_status_plot.h"
#include "view_helpers.h"

#include <emscripten.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <format>
#include <limits>
#include <utility>

namespace wave {
namespace {

using namespace view;
using Range = HostMetricsHistoryState::Range;
using theme::Color;

constexpr std::int64_t sample_ms = host_metrics_sample_interval.count();
constexpr std::int64_t minute_ms = 60'000;
constexpr std::int64_t day_ms = 24 * 60 * minute_ms;
constexpr int history_days = 30;
constexpr std::int64_t minimum_zoom_ms = 2 * sample_ms;
constexpr double detail_request_interval_ms = 100;
constexpr double preload_grace_ms = 300;
constexpr char range_title[] = "Custom metrics range";
constexpr char inspect_title[] = "Inspect samples";
constexpr char from_days_label[] = "From (days ago)";
constexpr char to_days_label[] = "To (days ago)";
constexpr char custom_range_help[] = "Use 0 for now.";
constexpr char loading_label[] = "Loading metrics history.";
constexpr char empty_label[] = "No metrics were recorded in this range.";
constexpr char aggregate_help[] =
    "Lines show means, shaded bands show minima and maxima, and breaks show missing data.";
constexpr char raw_help[] = "Points show recorded samples. Breaks show missing data.";
constexpr char date_input_hint[] = "YYYY-MM-DD HH:MM:SS ±HH:MM";
constexpr std::array metric_names{"cpu_percent", "memory_used_gib", "upload_rate", "download_rate"};
constexpr std::array live_names{"cpu_history", "memory_history", "upload_history", "download_history"};
constexpr std::array chart_names{"CPU", "Memory", "Host Network"};
constexpr std::string_view zoom_help =
    "Scroll or left-drag to zoom. Right-drag to pan. Double-click to reset.";

struct Preset {
    Range range;
    const char* label;
    std::int64_t duration_ms;
};

constexpr std::array presets{Preset{Range::day, "Last 24 hours", day_ms},
                             Preset{Range::week, "Last 7 days", 7 * day_ms},
                             Preset{Range::month, "Last 30 days", history_days * day_ms}};

std::optional<std::int64_t> timestamp(const Json& value)
{
    constexpr std::int64_t date_limit = 8'640'000'000'000'000;
    if (!value.is_number_integer() || value < 0 || value > date_limit) {
        return {};
    }
    return value.get<std::int64_t>();
}

std::optional<std::size_t> count_value(const Json& value)
{
    if (!value.is_number_integer() || value < 1 || value > std::numeric_limits<std::size_t>::max()) {
        return {};
    }
    return value.get<std::size_t>();
}

std::string time_string(std::int64_t ms, const char* format)
{
    const auto seconds = static_cast<std::time_t>(ms / 1000);
    std::array<char, 64> buffer{};
    if (const auto* local = std::localtime(&seconds)) {
        const auto length = std::strftime(buffer.data(), buffer.size(), format, local);
        return {buffer.data(), length};
    }
    return {};
}

std::string utc_offset(std::int64_t ms)
{
    auto offset = time_string(ms, "%z");
    if (offset.size() == 5) {
        offset.insert(3, ":");
    }
    return offset;
}

std::string format_range_input(std::int64_t ms)
{
    const auto fraction = ms % 1000;
    const auto suffix = fraction == 0 ? std::string{} : std::format(".{:03}", fraction);
    return std::format("{}{} {}", time_string(ms, "%Y-%m-%d %H:%M:%S"), suffix, utc_offset(ms));
}

int date_component(std::string_view digits)
{
    int number = 0;
    for (const char digit : digits) {
        if (digit < '0' || digit > '9') {
            return -1;
        }
        number = 10 * number + (digit - '0');
    }
    return number;
}

std::optional<std::int64_t> local_wall_time(std::int64_t ms)
{
    using namespace std::chrono;
    const auto whole_seconds = floor<seconds>(milliseconds(ms));
    const auto time = static_cast<std::time_t>(whole_seconds.count());
    const auto* local = std::localtime(&time);
    if (!local) {
        return {};
    }
    const auto date = year(local->tm_year + 1900) / month(local->tm_mon + 1) / day(local->tm_mday);
    const auto wall = sys_days(date) + hours(local->tm_hour) + minutes(local->tm_min) +
                      seconds(local->tm_sec) + (milliseconds(ms) - whole_seconds);
    return wall.time_since_epoch().count();
}

struct ParsedRangeTime {
    std::optional<std::int64_t> time;
    std::string error;
};

ParsedRangeTime parse_local_time(std::string_view input)
{
    using namespace std::chrono;
    std::optional<std::int64_t> offset_ms;
    if (input.size() >= 23) {
        const auto offset = input.substr(input.size() - 7);
        if (offset[0] == ' ' && (offset[1] == '+' || offset[1] == '-')) {
            const auto offset_hours = date_component(offset.substr(2, 2));
            const auto offset_minutes = date_component(offset.substr(5, 2));
            if (offset[4] != ':' || offset_hours < 0 || offset_hours > 23 || offset_minutes < 0 ||
                offset_minutes > 59) {
                return {};
            }
            offset_ms = (offset[1] == '-' ? -1 : 1) * (60 * offset_hours + offset_minutes) * minute_ms;
            input.remove_suffix(7);
        }
    }
    if ((input.size() != 16 && input.size() != 19 && input.size() != 23) || input[4] != '-' ||
        input[7] != '-' || (input[10] != ' ' && input[10] != 'T') || input[13] != ':' ||
        (input.size() >= 19 && input[16] != ':') || (input.size() == 23 && input[19] != '.')) {
        return {};
    }
    const auto year_number = date_component(input.substr(0, 4));
    const auto date = year(year_number) / month(date_component(input.substr(5, 2))) /
                      day(date_component(input.substr(8, 2)));
    const auto hour = date_component(input.substr(11, 2));
    const auto minute = date_component(input.substr(14, 2));
    const auto second = input.size() >= 19 ? date_component(input.substr(17, 2)) : 0;
    const auto fraction = input.size() == 23 ? date_component(input.substr(20, 3)) : 0;
    if (year_number < 1970 || !date.ok() || hour < 0 || hour > 23 || minute < 0 || minute > 59 ||
        second < 0 || second > 59 || fraction < 0) {
        return {};
    }
    const auto wall =
        sys_days(date) + hours(hour) + minutes(minute) + seconds(second) + milliseconds(fraction);
    const auto wall_ms = wall.time_since_epoch().count();
    const auto match = [&](std::int64_t time) -> std::optional<std::int64_t> {
        // A nonexistent local time cannot round-trip under any offset.
        return time >= 0 && local_wall_time(time) == wall_ms ? std::optional(time) : std::nullopt;
    };
    if (offset_ms) {
        return {match(wall_ms - *offset_ms), {}};
    }

    std::optional<std::int64_t> time;
    // Probe either side of a local time change for possible UTC offsets.
    for (const auto probe : {wall_ms - day_ms, wall_ms, wall_ms + day_ms}) {
        const auto local = local_wall_time(probe);
        const auto candidate = local ? match(wall_ms - (*local - probe)) : std::nullopt;
        if (!candidate) {
            continue;
        }
        if (time && time != candidate) {
            return {{},
                    std::format("This local time occurs twice. Add {} or {} after the time.",
                                utc_offset(*time), utc_offset(*candidate))};
        }
        time = candidate;
    }
    return {time, {}};
}

std::int64_t now_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

MetricsTimeRange days_ago_range(const std::array<int, 2>& days)
{
    const auto now = now_ms();
    const auto [from, to] = days;
    return {now - from * day_ms, now - to * day_ms};
}

const char* range_label(Range range)
{
    switch (range) {
    case Range::live:
        return "Live";
    case Range::day:
        return "24h";
    case Range::week:
        return "7d";
    case Range::month:
        return "30d";
    case Range::custom:
        return "Custom";
    case Range::inspect:
        return "Raw samples";
    }
    return "Live";
}

std::optional<HostMetricsTimeline> decode_history(const Json& result, std::int64_t from, std::int64_t to,
                                                  bool raw_only)
{
    const auto resolution = timestamp(field(result, "resolution_ms"));
    const auto& points = field(result, "points");
    if (timestamp(field(result, "from_ms")) != from || timestamp(field(result, "to_ms")) != to ||
        !resolution || *resolution == 0 || (raw_only && *resolution != sample_ms) || !points.is_array() ||
        points.size() > raw_buckets) {
        return {};
    }
    HostMetricsTimeline timeline{from, to, *resolution, {}, *resolution == sample_ms};
    timeline.points.reserve(points.size());
    for (const auto& item : points) {
        const auto start = timestamp(field(item, "start_ms"));
        const auto end = timestamp(field(item, "end_ms"));
        const auto count = count_value(field(item, "count"));
        const auto& separate = field(item, "break_before");
        const auto& continuous = field(item, "continuous");
        if (!start || !end || *start < from || *end >= to || *end < *start || !count ||
            (raw_only && (*count != 1 || *start != *end)) || !separate.is_boolean() ||
            !continuous.is_boolean() ||
            (!timeline.points.empty() && *start < timeline.points.back().end_ms)) {
            return {};
        }
        auto& point = timeline.points.emplace_back(
            HostMetricPoint{*start, *end, *count, separate.get<bool>(), continuous.get<bool>(), {}});
        timeline.individual_samples &= *count == 1 && *start == *end;
        for (std::size_t index = 0; index < metric_names.size(); ++index) {
            const auto& metric = field(item, metric_names[index]);
            if (metric.is_null()) {
                continue;
            }
            const auto minimum = status_metric(field(metric, "min"));
            const auto maximum = status_metric(field(metric, "max"));
            const auto average = status_metric(field(metric, "avg"));
            const auto readings = count_value(field(metric, "count"));
            if (!minimum || !maximum || !average || !readings || *readings > *count || *minimum > *maximum) {
                return {};
            }
            point.values[index] = HostMetricValues{*minimum, *maximum, *average, *readings};
        }
    }
    return timeline;
}

MetricsTimeRange timeline_range(const HostMetricsTimeline* timeline)
{
    return timeline ? MetricsTimeRange{timeline->from_ms, timeline->to_ms} : MetricsTimeRange{};
}

bool covers(MetricsTimeRange range, MetricsTimeRange view)
{
    return range.from_ms <= view.from_ms && range.to_ms >= view.to_ms;
}

bool overlaps(MetricsTimeRange range, MetricsTimeRange view)
{
    return range.from_ms < view.to_ms && range.to_ms > view.from_ms;
}

bool needs_zoom_detail(const HostMetricsHistoryState& state)
{
    if (!state.zoom || state.range == Range::live || state.waiting_for_minutes || !state.error.empty()) {
        return false;
    }
    if (state.using_minutes) {
        return state.missing_detail.has_value();
    }
    const auto already_loaded = [&](const std::optional<HostMetricsTimeline>& data) {
        if (!data) {
            return false;
        }
        const auto range = timeline_range(&*data);
        return range == *state.zoom || (data->individual_samples && covers(range, *state.zoom));
    };
    return !already_loaded(state.detail) && !already_loaded(state.history);
}

bool loading_history(const HostMetricsHistoryState& state)
{
    return state.waiting_for_minutes || state.pending_range.has_value() || needs_zoom_detail(state);
}

void request_history(HostMetricsHistoryState& state, MetricsChart chart, PreviewSession& session,
                     std::optional<MetricsTimeRange> interval = {})
{
    const auto range = interval.value_or(state.zoom.value_or(state.base));
    const auto [from, to] = range;
    state.error.clear();
    const bool raw_only = state.range == Range::inspect;
    const int buckets =
        raw_only || (state.zoom && to - from <= inspect_duration_ms) ? raw_buckets : history_buckets;
    if (session.request_metrics_history(chart, from, to, buckets, raw_only)) {
        state.pending_range = range;
        if (state.zoom) {
            state.next_detail_request_at = emscripten_get_now() + detail_request_interval_ms;
        }
    } else {
        session.cancel_metrics_history(chart);
        state.pending_range.reset();
        state.error = "The metrics connection is unavailable.";
    }
}

void request_zoom_detail(HostMetricsHistoryState& state, MetricsChart chart, PreviewSession& session)
{
    // Let useful in-flight readings arrive during a gesture. Then fetch the latest view at a bounded rate.
    if (needs_zoom_detail(state) && emscripten_get_now() >= state.next_detail_request_at &&
        (!state.pending_range || !overlaps(*state.pending_range, *state.zoom)) &&
        (!state.missing_detail || !session.metrics_detail_pending(*state.missing_detail))) {
        request_history(state, chart, session, state.missing_detail);
    }
}

void rebuild_zoom(HostMetricsHistoryState& state, const HostMetricsMinutesCache& cache)
{
    state.detail_revision = cache.detail_revision;
    state.detail = cache.zoomed(*state.zoom, state.missing_detail);
}

void load_base(HostMetricsHistoryState& state, MetricsChart chart, PreviewSession& session)
{
    const auto& cache = session.metrics_cache();
    if (state.range == Range::inspect) {
        for (const auto& data : cache.details) {
            if (data.individual_samples && covers(timeline_range(&data), state.base)) {
                state.history = data;
                std::erase_if(state.history->points, [&](const auto& point) {
                    return point.start_ms < state.base.from_ms || point.start_ms >= state.base.to_ms;
                });
                return;
            }
        }
    } else {
        state.waiting_for_minutes = cache.loading();
        if (cache.minutes) {
            state.using_minutes = true;
            state.history = cache.overview(state.base);
            if (state.zoom) {
                rebuild_zoom(state, cache);
            }
            return;
        }
        if (state.waiting_for_minutes) {
            state.next_detail_request_at = emscripten_get_now() + preload_grace_ms;
            return;
        }
    }
    // Older servers and failed preloads still have the bounded JSON endpoint.
    request_history(state, chart, session, state.base);
}

void choose_range(HostMetricsHistoryState& state, MetricsChart chart, PreviewSession& session, Range range,
                  MetricsTimeRange bounds = {})
{
    session.cancel_metrics_history(chart);
    state.range = range;
    state.base = bounds;
    state.focused_ms.reset();
    state.zoom.reset();
    state.pending_range.reset();
    state.missing_detail.reset();
    state.using_minutes = false;
    state.waiting_for_minutes = false;
    state.next_detail_request_at = 0;
    state.history.reset();
    state.detail.reset();
    state.error.clear();
    if (range != Range::live) {
        load_base(state, chart, session);
    }
}

bool menu_reset_returns_to_live(Range range)
{
    return range == Range::custom || range == Range::inspect;
}

bool can_reset_from_menu(const HostMetricsHistoryState& state)
{
    return state.zoom.has_value() || menu_reset_returns_to_live(state.range);
}

std::string archive_notice(const HostMetricsHistoryState& state)
{
    if (!state.recording_paused) {
        return {};
    }
    return state.last_recorded_ms ? std::format("Metrics history recording is paused. Last recorded at {}.",
                                                host_metrics_local_time(*state.last_recorded_ms, true))
                                  : "Metrics history recording is paused.";
}

std::string live_notice(const HostMetricsHistoryState& state)
{
    if (state.stale) {
        if (state.live_last_ms) {
            return std::format("Live readings are unavailable. Last sample at {}.",
                               host_metrics_local_time(*state.live_last_ms, true));
        }
        return "Live readings are unavailable.";
    }
    return archive_notice(state);
}

std::string history_notice(const HostMetricsHistoryState& state)
{
    if (loading_history(state)) {
        return loading_label;
    }
    if (!state.error.empty()) {
        return state.error;
    }
    const auto* history = host_metrics_timeline(state, nullptr);
    if (!history || history->points.empty()) {
        return empty_label;
    }
    return history->individual_samples ? raw_help : aggregate_help;
}

std::string range_description(const HostMetricsHistoryState& state)
{
    const auto [start, end] = state.zoom.value_or(state.base);
    auto from = host_metrics_local_time(start);
    auto to = host_metrics_local_time(end);
    const auto from_offset = utc_offset(start);
    const auto to_offset = utc_offset(end);
    if (from_offset != to_offset) {
        from += ' ' + from_offset;
        to += ' ' + to_offset;
    }
    return std::format("{} to {} (local time)", from, to);
}

const char* dialog_title(Range range)
{
    return range == Range::inspect ? inspect_title : range_title;
}

void open_range_dialog(HostMetricsHistoryState& state, Range range)
{
    state.editing = range;
    state.range_error.clear();
    if (range == Range::inspect) {
        const auto end = state.zoom.value_or(state.base).to_ms;
        const auto to = std::clamp(state.focused_ms.value_or(end) + inspect_duration_ms / 2,
                                   inspect_duration_ms, now_ms());
        fill(state.from_text, format_range_input(to - inspect_duration_ms));
        fill(state.to_text, format_range_input(to));
    } else {
        state.editing_days = state.custom_days;
    }
    ImGui::OpenPopup(dialog_title(range));
}

void edit_days_ago(const char* id, int& days)
{
    ImGui::SetNextItemWidth(-1);
    ImGui::InputInt(id, &days, 1, 1, ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_ParseEmptyRefVal);
}

void render_range_dialog(HostMetricsHistoryState& state, MetricsChart chart, PreviewSession& session)
{
    if (state.editing == Range::live) {
        return;
    }
    const bool custom = state.editing == Range::custom;
    Dialog popup(dialog_title(state.editing), custom ? 350 : 510,
                 {{"Cancel"}, {"Show range", !session.ready()}});
    if (!popup) {
        return;
    }
    auto& [from_days, to_days] = state.editing_days;
    if (custom) {
        constexpr auto table_flags =
            ImGuiTableFlags_NoPadOuterX | ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_SizingStretchSame;
        if (ImGui::BeginTable("Day range", 2, table_flags)) {
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(from_days_label);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(to_days_label);
            ImGui::PushStyleVarY(ImGuiStyleVar_FramePadding, 8);
            ImGui::TableNextColumn();
            edit_days_ago("##from-days", from_days);
            ImGui::TableNextColumn();
            edit_days_ago("##to-days", to_days);
            ImGui::PopStyleVar();
            ImGui::EndTable();
        }
        wrapped(custom_range_help, Color::secondary_text);
    } else {
        wrapped("Choose up to 10 minutes to see individual readings.");
        edit("From (local time)", state.from_text, date_input_hint);
        edit("To (local time)", state.to_text, date_input_hint);
    }
    if (!state.range_error.empty()) {
        wrapped(state.range_error, Color::error);
    }
    const auto action = popup.footer();
    if (action == 1) {
        if (custom) {
            if (from_days < 0 || from_days > history_days || to_days < 0 || to_days > history_days) {
                state.range_error = "Enter a number from 0 to 30 for each field.";
                return;
            }
            if (from_days <= to_days) {
                state.range_error = "From must be more days ago than To.";
                return;
            }
            state.custom_days = state.editing_days;
            choose_range(state, chart, session, Range::custom, days_ago_range(state.custom_days));
        } else {
            const auto [from, from_error] = parse_local_time(state.from_text.data());
            const auto [to, to_error] = parse_local_time(state.to_text.data());
            if (!from_error.empty() || !to_error.empty()) {
                state.range_error = !from_error.empty() ? from_error : to_error;
                return;
            }
            if (!from || !to || *to <= *from) {
                state.range_error =
                    "Enter a valid local date and time for each field. To must be after From.";
                return;
            }
            if (*to - *from > inspect_duration_ms) {
                state.range_error = "Choose 10 minutes or less to see individual readings.";
                return;
            }
            choose_range(state, chart, session, Range::inspect, {*from, *to});
        }
    }
    if (action >= 0 || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        ImGui::CloseCurrentPopup();
        state.editing = Range::live;
    }
}

} // namespace

bool host_metrics_history_supported(const nlohmann::json& server)
{
    return field(server, "metrics_recording").is_boolean();
}

std::optional<HostMetricsTimeline> live_host_metrics(const nlohmann::json& server)
{
    const auto& times = field(server, "history_times_ms");
    if (!times.is_array()) {
        return {};
    }
    const auto& breaks = array_field(server, "history_breaks");
    HostMetricsTimeline timeline{0, 0, sample_ms, {}, true};
    for (std::size_t row = times.size() - std::min(times.size(), host_metrics_live_capacity);
         row < times.size(); ++row) {
        const auto time = timestamp(times[row]);
        if (!time) {
            continue;
        }
        // A host clock correction can move backwards. Keep the newest ordered run for plot searches.
        if (!timeline.points.empty() && *time < timeline.points.back().start_ms) {
            timeline.points.clear();
        }
        auto& point = timeline.points.emplace_back(
            HostMetricPoint{*time, *time, 1, row < breaks.size() && breaks[row] == true, true, {}});
        for (std::size_t metric = 0; metric < live_names.size(); ++metric) {
            const auto& values = array_field(server, live_names[metric]);
            const auto age = times.size() - row;
            if (age <= values.size()) {
                if (const auto value = status_metric(values[values.size() - age])) {
                    point.values[metric] = HostMetricValues{*value, *value, *value, 1};
                }
            }
        }
    }
    if (!timeline.points.empty()) {
        timeline.to_ms = timeline.points.back().start_ms;
        const auto earliest = timeline.to_ms - host_metrics_live_window.count();
        timeline.from_ms = std::max(timeline.points.front().start_ms, earliest);
        std::erase_if(timeline.points,
                      [earliest](const HostMetricPoint& point) { return point.start_ms < earliest; });
        if (timeline.to_ms == timeline.from_ms) {
            timeline.from_ms = std::max<std::int64_t>(0, timeline.to_ms - sample_ms);
        }
        // History requests exclude their end timestamp.
        ++timeline.to_ms;
    }
    return timeline;
}

std::string host_metrics_local_time(std::int64_t time_ms, bool exact)
{
    if (!exact) {
        return time_string(time_ms, "%b %d %H:%M");
    }
    return std::format("{}.{:03} UTC{}", time_string(time_ms, "%Y-%m-%d %H:%M:%S"), time_ms % 1000,
                       time_string(time_ms, "%z"));
}

std::string host_metrics_axis_time(std::int64_t time_ms, bool date, bool seconds)
{
    if (date) {
        return time_string(time_ms, seconds ? "%b %d %H:%M:%S" : "%b %d %H:%M");
    }
    return time_string(time_ms, seconds ? "%H:%M:%S" : "%H:%M");
}

std::string host_metrics_tooltip_time(MetricsTimeRange range, bool raw_sample)
{
    const auto [from, to] = range;
    const bool show_fraction = raw_sample || (from != to && from / 1000 == to / 1000);
    const auto clock = [show_fraction](std::int64_t time_ms) {
        auto label = time_string(time_ms, "%H:%M:%S");
        if (show_fraction && time_ms % 1000 != 0) {
            auto fraction = std::format(".{:03}", time_ms % 1000);
            fraction.erase(fraction.find_last_not_of('0') + 1);
            label += fraction;
        }
        return label;
    };
    const auto from_date = time_string(from, "%b %d");
    auto label = std::format("{}, {}", from_date, clock(from));
    const auto from_offset = utc_offset(from);
    if (from == to) {
        if (raw_sample) {
            label += ' ' + from_offset;
        }
        return label;
    }

    const auto to_date = time_string(to, "%b %d");
    auto end = clock(to);
    if (to_date != from_date) {
        end = std::format("{}, {}", to_date, end);
    }
    const auto to_offset = utc_offset(to);
    if (to_offset != from_offset) {
        label += ' ' + from_offset;
        end += ' ' + to_offset;
    }
    return label + " – " + end;
}

void update_host_metrics_chart(HostMetricsHistoryState& state, MetricsChart chart, PreviewSession& session,
                               const Json& server)
{
    const auto last_sample = timestamp(field(server, "metrics_last_sample_ms"));
    const auto now = emscripten_get_now();
    if (last_sample != state.live_last_ms) {
        state.live_last_ms = last_sample;
        state.live_last_changed_at = now;
    }
    state.stale = !session.ready() || (last_sample && now - state.live_last_changed_at > 3000);
    state.recording_paused = session.ready() && !bool_field(server, "metrics_recording");
    state.last_recorded_ms = server.contains("metrics_last_recorded_ms")
                                 ? timestamp(field(server, "metrics_last_recorded_ms"))
                                 : last_sample;
    state.plot_description.clear();
    state.menu_open = false;
    auto& cache = session.metrics_cache();
    const bool archive = state.range != Range::live && state.range != Range::inspect;
    if (archive && !state.using_minutes && cache.minutes) {
        // The small JSON fallback may still be in flight when the preload finishes.
        session.cancel_metrics_history(chart);
        state.pending_range.reset();
        state.error.clear();
        load_base(state, chart, session);
    } else if (state.waiting_for_minutes && !cache.loading()) {
        state.waiting_for_minutes = false;
        if (cache.refresh_failed && state.history) {
            state.error = "Wave could not refresh metrics history.";
        } else {
            load_base(state, chart, session);
        }
    } else if (state.waiting_for_minutes && !cache.minutes && now >= state.next_detail_request_at) {
        // A slow monthly download must not hold up an explicit range selection.
        state.waiting_for_minutes = false;
        request_history(state, chart, session, state.base);
    }
    if (const auto reply = session.take_metrics_history_reply(chart); reply && state.pending_range) {
        const auto requested = *std::exchange(state.pending_range, std::nullopt);
        const auto viewport = state.zoom.value_or(state.base);
        const auto result = Json::parse(reply->contents, nullptr, false);
        auto timeline = reply->status == 200 ? decode_history(result, requested.from_ms, requested.to_ms,
                                                              state.range == Range::inspect)
                                             : std::nullopt;
        if (timeline) {
            if (state.using_minutes) {
                cache.remember(std::move(*timeline));
                if (state.zoom) {
                    rebuild_zoom(state, cache);
                    // A dense edge can come back as summaries even at 500 ms.
                    // Resolve it once with its neighbors instead of retrying it.
                    if (state.missing_detail == requested) {
                        state.missing_detail = state.zoom;
                    }
                }
            } else if (requested == state.base) {
                if (state.range == Range::inspect) {
                    cache.remember(*timeline);
                }
                state.history = std::move(timeline);
            } else if (overlaps(requested, viewport)) {
                const bool keep_detail =
                    state.detail && covers(timeline_range(&*state.detail), viewport) &&
                    (!covers(requested, viewport) || state.detail->resolution_ms < timeline->resolution_ms);
                if (requested == viewport || !keep_detail) {
                    state.detail = std::move(timeline);
                }
            }
        } else if (requested == viewport || requested == state.missing_detail) {
            state.error = string_field(result, "error",
                                       "Wave could not load metrics history. Try refreshing the range.");
        }
    }
    if (state.missing_detail && state.detail_revision != cache.detail_revision) {
        rebuild_zoom(state, cache);
    }
    request_zoom_detail(state, chart, session);
}

MetricsTimeRange host_metrics_viewport(const HostMetricsHistoryState& state, const HostMetricsTimeline* live)
{
    return state.zoom.value_or(host_metrics_zoom_bounds(state, live));
}

MetricsTimeRange host_metrics_zoom_bounds(const HostMetricsHistoryState& state,
                                          const HostMetricsTimeline* live)
{
    return state.zoom || state.range != Range::live ? state.base : timeline_range(live);
}

MetricsTimeRange clamp_host_metrics_zoom(MetricsTimeRange bounds, MetricsTimeRange selection)
{
    const auto max_span = bounds.to_ms - bounds.from_ms;
    if (max_span <= minimum_zoom_ms) {
        return bounds;
    }
    const auto span = std::clamp(selection.to_ms - selection.from_ms, minimum_zoom_ms, max_span);
    const auto from = std::clamp(selection.from_ms, bounds.from_ms, bounds.to_ms - span);
    return {from, from + span};
}

const HostMetricsTimeline* host_metrics_timeline(const HostMetricsHistoryState& state,
                                                 const HostMetricsTimeline* live)
{
    if (state.zoom && state.detail) {
        const auto& detail = *state.detail;
        const auto range = timeline_range(&detail);
        if (covers(range, *state.zoom) || (loading_history(state) && overlaps(range, *state.zoom))) {
            return &detail;
        }
    }
    if (!state.zoom && state.range == Range::live) {
        return live;
    }
    return state.history ? &*state.history : nullptr;
}

void reset_host_metrics_zoom(HostMetricsHistoryState& state, MetricsChart chart, PreviewSession& session)
{
    if (!state.zoom) {
        return;
    }
    session.cancel_metrics_history(chart);
    state.zoom.reset();
    state.pending_range.reset();
    state.missing_detail.reset();
    state.next_detail_request_at = 0;
    state.detail.reset();
    state.focused_ms.reset();
    state.error.clear();
    if (state.range == Range::live) {
        state.history.reset();
    } else if (!state.history) {
        load_base(state, chart, session);
    }
}

void zoom_host_metrics_chart(HostMetricsHistoryState& state, MetricsChart chart, PreviewSession& session,
                             const HostMetricsTimeline* live, MetricsTimeRange zoom)
{
    const auto base = host_metrics_zoom_bounds(state, live);
    if (zoom == base) {
        reset_host_metrics_zoom(state, chart, session);
        return;
    }
    if (state.zoom == zoom) {
        return;
    }
    if (!state.zoom && state.range == Range::live && live) {
        state.base = base;
        state.history = *live;
    }
    state.zoom = zoom;
    state.error.clear();
    if (state.using_minutes) {
        rebuild_zoom(state, session.metrics_cache());
        // Draw from memory on every gesture. Only refine the settled viewport.
        state.next_detail_request_at = emscripten_get_now() + detail_request_interval_ms;
        if (state.pending_range && (!state.missing_detail || !overlaps(*state.pending_range, zoom))) {
            session.cancel_metrics_history(chart);
            state.pending_range.reset();
        }
    }
    request_zoom_detail(state, chart, session);
    if (state.focused_ms && (*state.focused_ms < zoom.from_ms || *state.focused_ms > zoom.to_ms)) {
        state.focused_ms.reset();
    }
}

void render_host_metrics_menu(HostMetricsHistoryState& state, MetricsChart chart, PreviewSession& session,
                              float width)
{
    ImGui::SetNextItemWidth(width);
    constexpr auto limit = std::numeric_limits<float>::max();
    ImGui::SetNextWindowSizeConstraints({170, 0}, {limit, limit});
    const auto notice =
        state.range == Range::live && !state.zoom ? live_notice(state) : archive_notice(state);
    if (!notice.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Border, theme::rgba(Color::warning));
    }
    const auto* label = state.zoom                      ? "Zoomed"
                        : state.range == Range::inspect ? "Raw"
                                                        : range_label(state.range);
    state.menu_open = ImGui::BeginCombo("##metrics-range", label, ImGuiComboFlags_HeightLargest);
    if (!notice.empty()) {
        ImGui::PopStyleColor();
    }

    auto dialog = Range::live;
    if (state.menu_open) {
        constexpr ImVec2 row{0, 24};
        if (ImGui::Selectable("Live", state.range == Range::live && !state.zoom, 0, row)) {
            choose_range(state, chart, session, Range::live);
        }
        ImGui::BeginDisabled(!session.ready());
        for (const auto& preset : presets) {
            if (ImGui::Selectable(preset.label, state.range == preset.range, 0, row)) {
                const auto to = now_ms();
                choose_range(state, chart, session, preset.range, {to - preset.duration_ms, to});
            }
        }
        if (ImGui::Selectable("Custom range", state.range == Range::custom, 0, row)) {
            dialog = Range::custom;
        }
        if (state.range != Range::live || state.zoom) {
            ImGui::Separator();
            if (ImGui::Selectable(inspect_title, state.range == Range::inspect, 0, row)) {
                dialog = Range::inspect;
            }
            if (state.range != Range::live && ImGui::Selectable("Refresh", false, 0, row)) {
                const auto preset = std::ranges::find(presets, state.range, &Preset::range);
                if (state.range != Range::inspect &&
                    (!state.zoom || state.zoom->to_ms - state.zoom->from_ms >= history_buckets * minute_ms)) {
                    state.waiting_for_minutes =
                        session.metrics_cache().loading() || session.refresh_metrics_minutes();
                    state.error.clear();
                    state.next_detail_request_at = emscripten_get_now() + preload_grace_ms;
                }
                if (!state.zoom && preset != presets.end()) {
                    const auto to = now_ms();
                    choose_range(state, chart, session, state.range, {to - preset->duration_ms, to});
                } else if (!state.zoom && state.range == Range::custom) {
                    choose_range(state, chart, session, Range::custom, days_ago_range(state.custom_days));
                } else if (!state.waiting_for_minutes) {
                    request_history(state, chart, session);
                }
            }
        }
        ImGui::EndDisabled();
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Text, theme::rgba(Color::accent));
        const auto reset_flags =
            can_reset_from_menu(state) ? ImGuiSelectableFlags_None : ImGuiSelectableFlags_Disabled;
        if (ImGui::Selectable("Reset zoom", false, reset_flags, row)) {
            if (menu_reset_returns_to_live(state.range)) {
                choose_range(state, chart, session, Range::live);
            } else {
                reset_host_metrics_zoom(state, chart, session);
            }
        }
        ImGui::PopStyleColor();
        ImGui::EndCombo();
    } else if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && begin_status_tooltip()) {
        if (state.range != Range::live || state.zoom) {
            text(range_description(state));
            ImGui::TextColored(theme::rgba(Color::secondary_text), "%s", history_notice(state).c_str());
        }
        if (!notice.empty()) {
            ImGui::TextColored(theme::rgba(Color::warning), "%s", notice.c_str());
        }
        ImGui::TextColored(theme::rgba(Color::secondary_text), "%s", zoom_help.data());
        end_status_tooltip();
    }
    if (dialog != Range::live) {
        open_range_dialog(state, dialog);
    }
    render_range_dialog(state, chart, session);
}

std::string host_metrics_chart_notice(const HostMetricsHistoryState& state)
{
    if (state.range == Range::live && !state.zoom) {
        return state.stale || !state.live_last_ms ? live_notice(state) : std::string{};
    }
    if (!state.error.empty()) {
        return state.error;
    }
    const auto* data = host_metrics_timeline(state, nullptr);
    if (loading_history(state)) {
        return !data ? loading_label : "";
    }
    return data && !data->points.empty() ? "" : empty_label;
}

std::string describe_host_metrics_history(const HostMetricsCharts& charts, const Json& server)
{
    if (!host_metrics_history_supported(server)) {
        return {};
    }
    std::string description;
    for (std::size_t i = 0; i < charts.size(); ++i) {
        const auto& state = charts[i];
        if (!description.empty()) {
            description += ' ';
        }
        description += std::format("{}. Metrics range: {}.", chart_names[i], range_label(state.range));
        if (state.zoom) {
            description += " Zoomed range.";
        }
        if (state.range == Range::live && !state.zoom) {
            if (const auto notice = live_notice(state); !notice.empty()) {
                description += ' ' + notice;
            }
        } else {
            description += std::format(" {}. {}", range_description(state), history_notice(state));
            if (const auto notice = archive_notice(state); !notice.empty()) {
                description += ' ' + notice;
            }
        }
        if (state.menu_open) {
            description +=
                std::format(" {} range menu. Live. Last 24 hours. Last 7 days. Last 30 days. Custom range.",
                            chart_names[i]);
            if (state.range != Range::live || state.zoom) {
                description += " Inspect samples.";
            }
            if (state.range != Range::live) {
                description += " Refresh.";
            }
            description += can_reset_from_menu(state) ? " Reset zoom." : " Reset zoom (unavailable).";
        }
        if (state.editing == Range::custom) {
            description += std::format(" {}. {}. {}. {} Show range. {}", range_title, from_days_label,
                                       to_days_label, custom_range_help, state.range_error);
        } else if (state.editing == Range::inspect) {
            description += std::format(" {}. From (local time). To (local time). Show range. {}",
                                       inspect_title, state.range_error);
        }
        if (!state.plot_description.empty()) {
            description += ' ' + state.plot_description;
        }
    }
    return description;
}

} // namespace wave
