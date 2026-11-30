#include "host_metrics_history.h"

#include "dialog.h"
#include "preview_session.h"
#include "server_status_plot.h"
#include "view_helpers.h"

#include <emscripten.h>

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

constexpr std::int64_t sample_ms = 500;
constexpr std::int64_t minute_ms = 60'000;
constexpr std::int64_t day_ms = 24 * 60 * minute_ms;
constexpr int history_buckets = 720;
constexpr int raw_buckets = 1200;
constexpr auto inspect_duration_ms = sample_ms * raw_buckets;
constexpr char range_title[] = "Custom metrics range";
constexpr char inspect_title[] = "Inspect samples";
constexpr char loading_label[] = "Loading metrics history.";
constexpr char empty_label[] = "No metrics were recorded in this range.";
constexpr char aggregate_help[] =
    "Lines show means, shaded bands show minima and maxima, and breaks show missing data.";
constexpr char raw_help[] = "Points show recorded samples. Breaks show missing data.";
constexpr char date_input_hint[] = "YYYY-MM-DD HH:MM:SS ±HH:MM";
constexpr std::array metric_names{"cpu_percent", "memory_used_gib", "upload_rate", "download_rate"};
constexpr std::array live_names{"cpu_history", "memory_history", "upload_history", "download_history"};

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
    HostMetricsTimeline timeline{from, to, *resolution, {}};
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

void begin_history(HostMetricsHistoryState& state, PreviewSession& session, Range range, std::int64_t from,
                   std::int64_t to)
{
    state.range = range;
    state.from_ms = from;
    state.to_ms = to;
    state.focused_ms.reset();
    state.history.reset();
    state.error.clear();
    const bool raw_only = range == Range::inspect;
    state.loading =
        session.request_metrics_history(from, to, raw_only ? raw_buckets : history_buckets, raw_only);
    if (!state.loading) {
        state.error = "The metrics connection is unavailable.";
    }
}

void update_history(HostMetricsHistoryState& state, PreviewSession& session, const Json& server)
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
    auto reply = session.take_metrics_history_reply();
    if (!reply || !state.loading) {
        return;
    }
    state.loading = false;
    const auto result = Json::parse(reply->contents, nullptr, false);
    if (reply->status == 200) {
        state.history = decode_history(result, state.from_ms, state.to_ms, state.range == Range::inspect);
        if (state.history) {
            return;
        }
    }
    state.error =
        string_field(result, "error", "Wave could not load metrics history. Try refreshing the range.");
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
    if (state.loading) {
        return loading_label;
    }
    if (!state.error.empty()) {
        return state.error;
    }
    if (!state.history || state.history->points.empty()) {
        return empty_label;
    }
    const bool aggregates =
        state.history->resolution_ms > sample_ms ||
        std::ranges::any_of(state.history->points, [](const auto& point) { return point.count > 1; });
    return aggregates ? aggregate_help : raw_help;
}

std::string range_description(const HostMetricsHistoryState& state)
{
    auto from = host_metrics_local_time(state.from_ms);
    auto to = host_metrics_local_time(state.to_ms);
    const auto from_offset = utc_offset(state.from_ms);
    const auto to_offset = utc_offset(state.to_ms);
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
    const auto now = now_ms();
    auto from = state.range == Range::live ? now - day_ms : state.from_ms;
    auto to = state.range == Range::live ? now : state.to_ms;
    if (range == Range::inspect) {
        to = std::clamp(state.focused_ms.value_or(to) + inspect_duration_ms / 2, inspect_duration_ms, now);
        from = to - inspect_duration_ms;
    }
    fill(state.from_text, format_range_input(from));
    fill(state.to_text, format_range_input(to));
    ImGui::OpenPopup(dialog_title(range));
}

void render_range_dialog(HostMetricsHistoryState& state, PreviewSession& session)
{
    if (state.editing == Range::live) {
        return;
    }
    Dialog popup(dialog_title(state.editing), 510, {{"Cancel"}, {"Show range", !session.ready()}});
    if (!popup) {
        return;
    }
    if (state.editing == Range::inspect) {
        wrapped("Choose up to 10 minutes to see individual readings.");
    }
    edit("From (local time)", state.from_text, date_input_hint);
    edit("To (local time)", state.to_text, date_input_hint);
    if (!state.range_error.empty()) {
        wrapped(state.range_error, Color::error);
    }
    const auto action = popup.footer();
    if (action == 1) {
        const auto [from, from_error] = parse_local_time(state.from_text.data());
        const auto [to, to_error] = parse_local_time(state.to_text.data());
        if (!from_error.empty() || !to_error.empty()) {
            state.range_error = !from_error.empty() ? from_error : to_error;
            return;
        }
        if (!from || !to || *to <= *from) {
            state.range_error = "Enter a valid local date and time for each field. To must be after From.";
            return;
        }
        if (state.editing == Range::inspect && *to - *from > inspect_duration_ms) {
            state.range_error = "Choose 10 minutes or less to see individual readings.";
            return;
        }
        if (*to - *from > 30 * day_ms) {
            state.range_error = "Choose a range of 30 days or less.";
            return;
        }
        begin_history(state, session, state.editing, *from, *to);
    }
    if (action >= 0 || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        ImGui::CloseCurrentPopup();
        state.editing = Range::live;
    }
}

bool range_button(const char* label, bool selected, float height, bool first)
{
    const auto right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (!first &&
        right - ImGui::GetItemRectMax().x >= button_width(label) + ImGui::GetStyle().ItemSpacing.x) {
        ImGui::SameLine();
    }
    if (selected) {
        ImGui::PushStyleColor(ImGuiCol_Border, theme::rgba(Color::accent));
    }
    const bool pressed = theme::button(label, {0, height});
    if (selected) {
        ImGui::PopStyleColor();
    }
    return pressed;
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
    HostMetricsTimeline timeline{0, 0, sample_ms, {}};
    for (std::size_t row = times.size() - std::min(times.size(), status_history_capacity); row < times.size();
         ++row) {
        const auto time = timestamp(times[row]);
        if (!time) {
            continue;
        }
        if (timeline.points.empty()) {
            timeline.from_ms = *time;
            timeline.to_ms = *time;
        } else {
            timeline.from_ms = std::min(timeline.from_ms, *time);
            timeline.to_ms = std::max(timeline.to_ms, *time);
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
    if (timeline.to_ms == timeline.from_ms) {
        timeline.from_ms = std::max<std::int64_t>(0, timeline.to_ms - sample_ms);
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

void render_host_metrics_history(HostMetricsHistoryState& state, PreviewSession& session, const Json& server,
                                 bool stacked)
{
    if (!host_metrics_history_supported(server)) {
        return;
    }
    update_history(state, session, server);
    const float height = stacked ? 44.f : 0.f;
    if (range_button("Live", state.range == Range::live, height, true)) {
        session.cancel_metrics_history();
        state.range = Range::live;
        state.loading = false;
        state.focused_ms.reset();
    }
    constexpr std::array ranges{std::pair{Range::day, day_ms}, std::pair{Range::week, 7 * day_ms},
                                std::pair{Range::month, 30 * day_ms}};
    ImGui::BeginDisabled(!session.ready());
    for (const auto [range, period] : ranges) {
        if (range_button(range_label(range), state.range == range, height, false)) {
            const auto to = now_ms();
            begin_history(state, session, range, to - period, to);
        }
    }
    if (range_button("Custom", state.range == Range::custom, height, false)) {
        open_range_dialog(state, Range::custom);
    }
    if (state.range != Range::live) {
        if (range_button(inspect_title, state.range == Range::inspect, height, false)) {
            open_range_dialog(state, Range::inspect);
        }
        if (range_button("Refresh", false, height, false)) {
            const auto time = now_ms();
            const bool preset =
                state.range == Range::day || state.range == Range::week || state.range == Range::month;
            const auto to = preset ? time : state.to_ms;
            begin_history(state, session, state.range, to - (state.to_ms - state.from_ms), to);
        }
    }
    ImGui::EndDisabled();
    if (state.range == Range::live) {
        if (const auto notice = live_notice(state); !notice.empty()) {
            wrapped(notice, Color::warning);
        }
    } else {
        wrapped(range_description(state), Color::secondary_text);
        wrapped(history_notice(state), state.error.empty() ? Color::secondary_text : Color::error);
        if (const auto notice = archive_notice(state); !notice.empty()) {
            wrapped(notice, Color::warning);
        }
    }
    render_range_dialog(state, session);
    ImGui::Spacing();
}

std::string describe_host_metrics_history(const HostMetricsHistoryState& state, const Json& server)
{
    if (!host_metrics_history_supported(server)) {
        return {};
    }
    auto result = std::format("Metrics range: {}.", range_label(state.range));
    if (state.range == Range::live) {
        if (const auto notice = live_notice(state); !notice.empty()) {
            result += ' ' + notice;
        }
    } else {
        result += std::format(" {}. {}", range_description(state), history_notice(state));
        if (const auto notice = archive_notice(state); !notice.empty()) {
            result += ' ' + notice;
        }
    }
    if (state.editing != Range::live) {
        result += std::format(" {}. From (local time). To (local time). Show range. {}",
                              dialog_title(state.editing), state.range_error);
    }
    if (!state.plot_description.empty()) {
        result += ' ' + state.plot_description;
    }
    return result;
}

} // namespace wave
