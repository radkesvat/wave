#include "server_status_plot.h"

#include "view_helpers.h"

#include <implot.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <limits>
#include <ranges>
#include <span>
#include <string_view>
#include <vector>

namespace wave {
namespace {

using theme::Color;
using theme::packed;

constexpr float edge_padding = 10;
constexpr float tick_gap = 6;
constexpr float legend_inset = 8;
constexpr ImVec2 legend_padding{7, 5};
constexpr float legend_swatch = 9;
constexpr float legend_swatch_gap = 6;
constexpr float legend_row_gap = 4;

double positive_ceiling(double ceiling)
{
    return std::isfinite(ceiling) && ceiling > 0 ? ceiling : 1;
}

std::string decimal_label(double value, int precision)
{
    auto label = std::format("{:.{}f}", value, precision);
    label.erase(label.find_last_not_of('0') + 1);
    if (label.back() == '.') {
        label.pop_back();
    }
    return label;
}

std::string tick_label(double value)
{
    if (value != 0 && (value < 0.001 || value >= 100000)) {
        return std::format("{:.3g}", value);
    }
    return decimal_label(value, 4);
}

std::string tooltip_reading(double value, const StatusScale& scale)
{
    const auto reading = value * scale.multiplier;
    const char* separator = scale.unit == std::string_view("%") ? "" : " ";
    if (reading > 0 && reading < 0.01) {
        return std::format("<0.01{}{}", separator, scale.unit);
    }
    const auto number = reading >= 100000 ? std::format("{:.4g}", reading) : decimal_label(reading, 2);
    return std::format("{}{}{}", number, separator, scale.unit);
}

std::size_t sample_count(const StatusSeries& line)
{
    return line.samples.is_array() ? std::min(line.samples.size(), host_metrics_live_capacity) : 0;
}

struct PlotLegend {
    ImVec2 start;
    ImVec2 end;
    float text_width = 0;

    template <typename Series>
    PlotLegend(ImVec2 grid_start, ImVec2 grid_end, std::initializer_list<Series> series)
        : start{grid_start.x + legend_inset, grid_start.y + legend_inset}, end(start)
    {
        constexpr float chrome_width = 2 * legend_padding.x + legend_swatch + legend_swatch_gap;
        const float available_width = grid_end.x - start.x - legend_inset - chrome_width;
        const float available_height = grid_end.y - start.y - legend_inset;
        if (series.size() == 0 || available_width <= 0 ||
            available_height < ImGui::GetFontSize() + 2 * legend_padding.y) {
            return;
        }
        for (const auto& line : series) {
            text_width = std::max(text_width, ImGui::CalcTextSize(line.legend.c_str()).x + 1);
        }
        text_width = std::min(text_width, available_width);
        float height = 2 * legend_padding.y + legend_row_gap * (series.size() - 1);
        for (const auto& line : series) {
            height += row_height(line.legend);
        }
        end = {start.x + chrome_width + text_width, start.y + std::min(height, available_height)};
    }

    float row_height(std::string_view text) const
    {
        return ImGui::CalcTextSize(text.data(), text.data() + text.size(), false, text_width).y;
    }

    bool hovered() const
    {
        return text_width > 0 && ImGui::IsMouseHoveringRect(start, end);
    }

    bool contains(ImVec2 point) const
    {
        return text_width > 0 && point.x >= start.x && point.x <= end.x && point.y >= start.y &&
               point.y <= end.y;
    }

    template <typename Series> void draw(ImDrawList& draw, std::initializer_list<Series> series) const
    {
        if (text_width <= 0) {
            return;
        }
        draw.AddRectFilled(start, end, packed(Color::pane), theme::pane_radius);
        draw.AddRect(start, end, packed(Color::divider), theme::pane_radius, theme::border_width);
        draw.PushClipRect(start, end, true);
        const float x = start.x + legend_padding.x;
        const float swatch_offset = std::floor((ImGui::GetFontSize() - legend_swatch) * 0.5f);
        float y = start.y + legend_padding.y;
        for (const auto& line : series) {
            draw.AddRectFilled({x, y + swatch_offset}, {x + legend_swatch, y + swatch_offset + legend_swatch},
                               packed(line.color));
            const auto& text = line.legend;
            draw.AddText(ImGui::GetFont(), ImGui::GetFontSize(), {x + legend_swatch + legend_swatch_gap, y},
                         packed(Color::primary_text), text.data(), text.data() + text.size(), text_width);
            y += row_height(text) + legend_row_gap;
        }
        draw.PopClipRect();
    }
};

} // namespace

std::optional<double> status_metric(const nlohmann::json& value)
{
    const auto sample = view::number(value, -1);
    return sample >= 0 ? std::optional{sample} : std::nullopt;
}

std::string format_status_reading(double value, std::string_view unit)
{
    if (unit == "%") {
        return std::format("{:.1f}%", value);
    }
    if ((unit == "MiB/s" || unit == "KiB/s") && value > 0 && value < 0.1) {
        return std::format("{:.3g} {}", value, unit);
    }
    return std::format("{:.1f} {}", value, unit);
}

bool begin_status_tooltip()
{
    ImGui::SetNextWindowBgAlpha(0.90f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{8, 6});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, theme::outer_radius);
    ImGui::PushStyleColor(ImGuiCol_Border, theme::rgba(Color::divider));
    const bool open = ImGui::BeginTooltip();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if (open) {
        ImGui::PushFont(nullptr, theme::annotation_font_size);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2{5, 3});
        const auto width = std::clamp(ImGui::GetIO().DisplaySize.x - 40.f, 1.f, 300.f);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
    }
    return open;
}

void end_status_tooltip()
{
    ImGui::PopTextWrapPos();
    ImGui::PopStyleVar();
    ImGui::PopFont();
    ImGui::EndTooltip();
}

StatusTicks status_ticks(double ceiling)
{
    StatusTicks ticks;
    ceiling = positive_ceiling(ceiling);
    for (std::size_t index = 0; index < ticks.size(); ++index) {
        const double fraction = static_cast<double>(index) / (ticks.size() - 1);
        ticks[index] = tick_label(ceiling * fraction);
    }
    return ticks;
}

float status_axis_gutter(const StatusTicks& ticks)
{
    ImGui::PushFont(nullptr, theme::annotation_font_size);
    float width = 0;
    for (const auto& label : ticks) {
        width = std::max(width, ImGui::CalcTextSize(label.c_str()).x);
    }
    ImGui::PopFont();
    return edge_padding + width + tick_gap;
}

namespace {

struct PlotArea {
    ImVec2 corner;
    float left;
    float right;
    float top;
    float bottom;
};

std::optional<PlotArea> draw_plot_grid(const StatusTicks& ticks, float left_gutter, ImVec2 size)
{
    const ImVec2 position = ImGui::GetCursorScreenPos();
    const ImVec2 corner{std::round(position.x), std::round(position.y)};
    const ImVec2 end{std::round(position.x + size.x), std::round(position.y + size.y)};
    if (!ImGui::IsRectVisible(corner, end)) {
        return {};
    }

    auto& draw = *ImGui::GetWindowDrawList();
    draw.AddRectFilled(corner, end, packed(Color::inset), theme::pane_radius, ImDrawFlags_RoundCornersBottom);

    const float left = corner.x + left_gutter;
    const float right = end.x - edge_padding;
    ImGui::PushFont(nullptr, theme::annotation_font_size);
    const float font_size = ImGui::GetFontSize();
    const float top = corner.y + std::ceil(font_size * 0.5f) + 4;
    const float bottom = end.y - font_size - 12;
    if (right <= left || bottom <= top) {
        ImGui::PopFont();
        return {};
    }

    const auto grid = packed(Color::plot_grid);
    const auto label_color = packed(Color::secondary_text);
    for (std::size_t index = 0; index < ticks.size(); ++index) {
        const float fraction = static_cast<float>(index) / (ticks.size() - 1);
        const float y = std::round(bottom - (bottom - top) * fraction);
        const float x = std::round(left + (right - left) * fraction);
        draw.AddLineH(left, right, y, grid, theme::border_width);
        draw.AddLineV(x, top, bottom, grid, theme::border_width);
        const auto* label = ticks[index].c_str();
        draw.AddText({left - ImGui::CalcTextSize(label).x - tick_gap, std::floor(y - font_size * 0.5f)},
                     label_color, label);
    }
    ImGui::PopFont();
    return PlotArea{corner, left, right, top, bottom};
}

const std::optional<HostMetricValues>& reading(const HostMetricPoint& point, HostMetric metric)
{
    return point.values[static_cast<std::size_t>(metric)];
}

bool gap_before(const HostMetricPoint& current, const HostMetricPoint& previous)
{
    return current.break_before || current.start_ms <= previous.end_ms;
}

bool incomplete(const HostMetricPoint& point, HostMetric metric)
{
    const auto& values = reading(point, metric);
    return !point.continuous || !values || values->count != point.count;
}

std::span<const HostMetricPoint> visible_points(const HostMetricsTimeline& timeline,
                                                MetricsTimeRange viewport)
{
    // Include a point on either side for lines and gaps that cross the visible edges.
    const auto first =
        std::ranges::lower_bound(timeline.points, viewport.from_ms, {}, &HostMetricPoint::end_ms);
    const auto end =
        std::ranges::upper_bound(timeline.points, viewport.to_ms, {}, &HostMetricPoint::start_ms);
    return {first == timeline.points.begin() ? first : first - 1,
            end == timeline.points.end() ? end : end + 1};
}

double status_plot_ratio(double value, StatusScale scale)
{
    return std::clamp(value * scale.multiplier / positive_ceiling(scale.ceiling), 0.0, 1.0);
}

void plot_sampled_lines(std::span<const HostMetricPoint> points, std::initializer_list<TimelineSeries> series,
                        StatusScale scale, MetricsTimeRange viewport, ImPlotRange axis_range)
{
    constexpr double gap = std::numeric_limits<double>::quiet_NaN();
    const double span = static_cast<double>(viewport.to_ms - viewport.from_ms);
    std::vector<double> timestamps;
    std::vector<double> values;
    timestamps.reserve(points.size());
    values.reserve(points.size());
    for (const auto& line : series) {
        timestamps.clear();
        values.clear();
        const HostMetricPoint* previous = nullptr;
        for (const auto& point : points) {
            // Match Wave's clamped viewport even on the frame that changes ImPlot's linked range.
            const auto x =
                std::lerp(axis_range.Min, axis_range.Max, (point.start_ms - viewport.from_ms) / span);
            if (previous && gap_before(point, *previous)) {
                timestamps.push_back(x);
                values.push_back(gap);
            }
            timestamps.push_back(x);
            values.push_back(incomplete(point, line.metric)
                                 ? gap
                                 : status_plot_ratio(reading(point, line.metric)->avg, scale));
            previous = &point;
        }
        constexpr auto flags = static_cast<ImPlotItemFlags>(ImPlotItemFlags_NoFit) |
                               ImPlotLineFlags_SampleMinMax | ImPlotLineFlags_SortedX;
        ImPlot::PlotLine(line.name, timestamps.data(), values.data(), static_cast<int>(values.size()),
                         {ImPlotProp_LineColor, theme::rgba(line.color), ImPlotProp_LineWeight, 2.0f,
                          ImPlotProp_Flags, flags});
    }
}

void draw_timeline_labels(const PlotArea& area, const MetricsTimeRange& viewport, ImDrawList& draw)
{
    const auto span = viewport.to_ms - viewport.from_ms;
    const bool seconds = span < 60'000;
    const bool date = !seconds || host_metrics_local_time(viewport.from_ms).substr(0, 6) !=
                                      host_metrics_local_time(viewport.to_ms).substr(0, 6);
    const auto right = host_metrics_axis_time(viewport.to_ms, date, seconds);
    const auto right_x = area.right - ImGui::CalcTextSize(right.c_str()).x;
    const auto left = host_metrics_axis_time(viewport.from_ms, date, seconds);
    const auto color = packed(Color::secondary_text);
    if (right_x >= area.corner.x + edge_padding) {
        draw.AddText({right_x, area.bottom + 6}, color, right.c_str());
    }
    if (left != right && area.left + ImGui::CalcTextSize(left.c_str()).x + tick_gap <= right_x) {
        draw.AddText({area.left, area.bottom + 6}, color, left.c_str());
    }
}

struct TimelinePlotResult {
    bool hovered = false;
    bool clicked = false;
    bool sampled_lines = false;
};

TimelinePlotResult plot_timeline(const PlotArea& area, const HostMetricsTimeline& timeline,
                                 std::initializer_list<TimelineSeries> series, StatusScale scale,
                                 MetricsTimeRange& viewport, MetricsTimeRange bounds, bool zoomed,
                                 TimelineInteraction& interaction)
{
    auto& input = ImPlot::GetInputMap();
    const auto previous_input = input;
    ImPlot::MapInputReverse();
    input.Fit = ImGuiMouseButton_Middle;
    ImPlot::PushStyleVar(ImPlotStyleVar_PlotPadding, ImVec2{0, 0});
    ImPlot::PushStyleColor(ImPlotCol_PlotBg, ImVec4{});
    ImPlot::PushStyleColor(ImPlotCol_PlotBorder, ImVec4{});
    ImPlot::PushStyleColor(ImPlotCol_Selection, theme::rgba(Color::info));
    ImGui::SetCursorScreenPos({area.left, area.top});

    constexpr auto flags =
        ImPlotFlags_NoFrame | ImPlotFlags_NoLegend | ImPlotFlags_NoMenus | ImPlotFlags_NoMouseText;
    TimelinePlotResult result;
    if (ImPlot::BeginPlot("##metrics-timeline", {area.right - area.left, area.bottom - area.top}, flags)) {
        double from = 0;
        double to = (viewport.to_ms - viewport.from_ms) / 1000.0;
        constexpr auto axis_flags = ImPlotAxisFlags_NoDecorations | ImPlotAxisFlags_NoInitialFit;
        ImPlot::SetupAxes(nullptr, nullptr, axis_flags, axis_flags);
        ImPlot::SetupAxisLinks(ImAxis_X1, &from, &to);
        ImPlot::SetupAxisLimits(ImAxis_Y1, 0, 1, ImPlotCond_Always);
        ImPlot::SetupFinish();

        const auto pos = ImPlot::GetPlotPos();
        const auto size = ImPlot::GetPlotSize();
        const auto clip_min = ImGui::GetWindowDrawList()->GetClipRectMin();
        const auto clip_max = ImGui::GetWindowDrawList()->GetClipRectMax();
        const float left = std::max(pos.x, clip_min.x);
        const float top = std::max(pos.y, clip_min.y);
        interaction.plot_target = MetricsPlotTarget{{left, top, std::min(pos.x + size.x, clip_max.x) - left,
                                                     std::min(pos.y + size.y, clip_max.y) - top},
                                                    ImGui::GetItemID()};

        const auto range = ImPlot::GetPlotLimits().X;
        const MetricsTimeRange changed{viewport.from_ms + std::llround(range.Min * 1000),
                                       viewport.from_ms + std::llround(range.Max * 1000)};
        if (changed != viewport) {
            const auto next = clamp_host_metrics_zoom(bounds, changed);
            if (next != viewport) {
                interaction.zoom = next;
                viewport = next;
            }
        }
        constexpr auto button = ImGuiMouseButton_Left;
        result.hovered = ImPlot::IsPlotHovered();
        const auto drag = ImGui::GetMouseDragDelta(button);
        result.clicked = ImGui::IsItemDeactivated() && ImGui::IsMouseReleased(button) &&
                         ImGui::GetIO().MouseClickedLastCount[button] == 1 && drag.x == 0 && drag.y == 0;
        if (zoomed && result.hovered && ImGui::IsMouseDoubleClicked(button)) {
            interaction.reset_zoom = true;
        }
        if (ImPlot::IsPlotSelected()) {
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                ImPlot::CancelPlotSelection();
            }
            result.hovered = false;
        }
        // The archive decoder validates timestamp order. Live has at most host_metrics_live_capacity points.
        if (timeline.individual_samples && timeline.points.size() > host_metrics_live_capacity &&
            viewport.to_ms > viewport.from_ms) {
            const auto points = visible_points(timeline, viewport);
            if (points.size() > 2 * size.x) {
                plot_sampled_lines(points, series, scale, viewport, range);
                result.sampled_lines = true;
            }
        }
        ImPlot::EndPlot();
    }
    ImPlot::PopStyleColor(3);
    ImPlot::PopStyleVar();
    input = previous_input;
    return result;
}

} // namespace

void render_status_plot(const StatusTicks& ticks, float left_gutter, StatusScale scale, float height,
                        std::initializer_list<StatusSeries> series)
{
    const ImVec2 size{std::max(1.0f, ImGui::GetContentRegionAvail().x), height};
    const auto area = draw_plot_grid(ticks, left_gutter, size);
    ImGui::Dummy(size);
    if (!area) {
        return;
    }
    auto& draw = *ImGui::GetWindowDrawList();
    const auto [corner, left, right, top, bottom] = *area;
    ImGui::PushFont(nullptr, theme::annotation_font_size);
    const auto label_color = packed(Color::secondary_text);
    const float now_x = right - ImGui::CalcTextSize("Now").x;
    constexpr char recent[] = "Recent samples";
    const float recent_width = ImGui::CalcTextSize(recent).x;
    const float recent_x = std::max(corner.x + edge_padding, std::min(left, now_x - tick_gap - recent_width));
    if (recent_x + recent_width + tick_gap <= now_x) {
        draw.AddText({recent_x, bottom + 6}, label_color, recent);
        draw.AddText({now_x, bottom + 6}, label_color, "Now");
    }
    std::size_t count = 0;
    for (const auto& line : series) {
        count = std::max(count, sample_count(line));
    }
    const PlotLegend legend({left, top}, {right, bottom}, series);
    const auto mouse = ImGui::GetIO().MousePos;
    const bool hovered = count > 0 && ImGui::IsItemHovered() && mouse.x >= left && mouse.x <= right &&
                         mouse.y >= top && mouse.y <= bottom && !legend.hovered();
    // Index from the newest sample, so channels with fewer samples still share the same time axis.
    const float step = (right - left) / (std::max<std::size_t>(2, count) - 1);
    const auto age =
        hovered && count > 1 ? static_cast<std::size_t>(std::lround((right - mouse.x) / step)) : 0;
    if (hovered) {
        draw.AddLineV(std::round(right - step * age), top, bottom, label_color, theme::border_width);
    }

    const double ceiling = positive_ceiling(scale.ceiling);
    for (const auto& line : series) {
        const auto size = sample_count(line);
        std::array<ImVec2, host_metrics_live_capacity> points;
        std::size_t length = 0;
        std::optional<ImVec2> marker;
        const auto color = packed(line.color);
        const auto draw_segment = [&] {
            if (length > 1) {
                draw.AddPolyline(points.data(), static_cast<int>(length), color, 2);
            } else if (length == 1) {
                draw.AddCircleFilled(points.front(), 2, color);
            }
            length = 0;
        };
        for (std::size_t index = 0; index < size; ++index) {
            const auto raw = status_metric(line.samples[line.samples.size() - size + index]);
            if (!raw) {
                draw_segment();
                continue;
            }
            const auto age_from_end = size - 1 - index;
            const auto ratio = static_cast<float>(std::clamp(*raw * scale.multiplier / ceiling, 0.0, 1.0));
            const ImVec2 point{right - step * age_from_end, bottom - (bottom - top) * ratio};
            points[length++] = point;
            if (age_from_end == age) {
                marker = point;
            }
        }
        draw_segment();
        if (marker) {
            draw.AddCircleFilled(*marker, hovered ? 4 : 3, color);
        }
    }
    legend.draw(draw, series);
    ImGui::PopFont();
    if (hovered && begin_status_tooltip()) {
        for (const auto& line : series) {
            if (age < sample_count(line)) {
                const auto sample = status_metric(line.samples[line.samples.size() - 1 - age]);
                if (sample) {
                    const auto formatted = tooltip_reading(*sample, scale);
                    ImGui::Text("%s %s", line.name, formatted.c_str());
                } else {
                    ImGui::Text("%s unavailable", line.name);
                }
            }
        }
        end_status_tooltip();
    }
}

TimelineInteraction render_status_timeline(const StatusTicks& ticks, float left_gutter, StatusScale scale,
                                           float height, const HostMetricsTimeline& timeline,
                                           std::initializer_list<TimelineSeries> series,
                                           std::optional<std::int64_t> selected_ms, MetricsTimeRange viewport,
                                           MetricsTimeRange bounds, bool zoomed, bool refining)
{
    const auto position = ImGui::GetCursorScreenPos();
    const ImVec2 size{std::max(1.0f, ImGui::GetContentRegionAvail().x), height};
    const auto area = draw_plot_grid(ticks, left_gutter, size);
    TimelineInteraction interaction;
    const auto plot =
        area && viewport.to_ms > viewport.from_ms
            ? plot_timeline(*area, timeline, series, scale, viewport, bounds, zoomed, interaction)
            : TimelinePlotResult{};
    ImGui::SetCursorScreenPos(position);
    ImGui::Dummy(size);
    const auto span = viewport.to_ms - viewport.from_ms;
    if (!area || span <= 0) {
        return {};
    }
    auto& draw = *ImGui::GetWindowDrawList();
    const auto [_, left, right, top, bottom] = *area;
    ImGui::PushFont(nullptr, theme::annotation_font_size);
    draw_timeline_labels(*area, viewport, draw);
    const PlotLegend legend({left, top}, {right, bottom}, series);
    const auto in_plot = [&](ImVec2 point) {
        return point.x >= left && point.x <= right && point.y >= top && point.y <= bottom &&
               !legend.contains(point);
    };
    const auto& io = ImGui::GetIO();
    const auto mouse = io.MousePos;
    const auto x_at = [&](std::int64_t time) {
        return left +
               static_cast<float>(static_cast<double>(time - viewport.from_ms) / span) * (right - left);
    };
    const auto time_at = [&](float x) {
        const auto fraction = std::clamp(static_cast<double>(x - left) / (right - left), 0.0, 1.0);
        return viewport.from_ms + static_cast<std::int64_t>(std::llround(fraction * span));
    };
    const bool show_hover = plot.hovered && in_plot(mouse) && !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
                            !interaction.zoom && !interaction.reset_zoom;
    const auto y_at = [&](double value) {
        return bottom - static_cast<float>(status_plot_ratio(value, scale)) * (bottom - top);
    };
    const auto middle = [](const HostMetricPoint& point) {
        return point.start_ms + (point.end_ms - point.start_ms) / 2;
    };

    const auto visible = visible_points(timeline, viewport);

    const HostMetricPoint* hit = nullptr;
    float hit_distance = 4.f;
    bool hovered_gap = false;
    bool hovered_incomplete = false;
    ImVec4 gap_color = theme::rgba(Color::warning);
    gap_color.w *= 0.55f;
    const auto mark_gap = [&](float start, float end) {
        constexpr float marker_height = 4;
        const auto low = std::clamp(start, left, right);
        const auto high = std::clamp(end, left, right);
        if (high > low) {
            draw.AddRectFilled({low, bottom - marker_height}, {high, bottom}, ImGui::GetColorU32(gap_color));
        }
    };
    const HostMetricPoint* previous = nullptr;
    for (const auto& point : visible) {
        const auto start = x_at(point.start_ms);
        const auto end = x_at(point.end_ms);
        const auto center = x_at(middle(point));
        // An incomplete bucket records summary values, but does not locate its internal gaps.
        const float hover_x = point.continuous ? std::clamp(mouse.x, start, end) : center;
        const float distance = std::abs(mouse.x - hover_x);
        const bool on_screen =
            point.continuous ? end >= left && start <= right : center >= left && center <= right;
        if (show_hover && on_screen && distance <= hit_distance) {
            hit = &point;
            hit_distance = distance;
        }
        hovered_incomplete |= show_hover && !point.continuous && mouse.x >= start && mouse.x <= end;
        if (previous) {
            const auto prior_end = x_at(previous->end_ms);
            if (gap_before(point, *previous)) {
                const auto gap_start = prior_end + 1;
                const auto gap_end = start - 1;
                mark_gap(gap_start, gap_end);
                hovered_gap |= show_hover && mouse.x >= gap_start && mouse.x < gap_end;
            } else if (show_hover && !hit && previous->continuous && point.continuous &&
                       mouse.x > prior_end && mouse.x < start) {
                const auto before_distance = mouse.x - prior_end;
                const auto after_distance = start - mouse.x;
                hit = before_distance < after_distance ? previous : &point;
                hit_distance = std::min(before_distance, after_distance);
            }
        }
        previous = &point;
    }
    if (hovered_gap) {
        hit = nullptr;
    }

    draw.PushClipRect({left - 4, top}, {right + 4, bottom}, true);
    for (const auto& line : series) {
        auto band_color = theme::rgba(line.color);
        band_color.w *= 0.20f;
        const auto band = ImGui::GetColorU32(band_color);
        const auto line_color = packed(line.color);
        const HostMetricPoint* last = nullptr;
        for (const auto& point : visible) {
            const auto& metric = reading(point, line.metric);
            if (!metric) {
                last = nullptr;
                continue;
            }
            const float x = x_at(middle(point));
            const float low = y_at(metric->min);
            const float high = y_at(metric->max);
            const float mean = y_at(metric->avg);
            const bool connected = last && !gap_before(point, *last) && !incomplete(point, line.metric) &&
                                   !incomplete(*last, line.metric);
            if (connected) {
                const auto& prior = *reading(*last, line.metric);
                const float prior_x = x_at(middle(*last));
                const bool has_band = prior.min < prior.max || metric->min < metric->max;
                if ((!plot.sampled_lines || has_band) && prior_x <= right && x >= left) {
                    const float first_x = std::max(prior_x, left);
                    const float last_x = std::min(x, right);
                    const double first_fraction = x > prior_x ? (first_x - prior_x) / (x - prior_x) : 0;
                    const double last_fraction = x > prior_x ? (last_x - prior_x) / (x - prior_x) : 1;
                    if (has_band) {
                        draw.AddQuadFilled({first_x, y_at(std::lerp(prior.min, metric->min, first_fraction))},
                                           {first_x, y_at(std::lerp(prior.max, metric->max, first_fraction))},
                                           {last_x, y_at(std::lerp(prior.max, metric->max, last_fraction))},
                                           {last_x, y_at(std::lerp(prior.min, metric->min, last_fraction))},
                                           band);
                    }
                    if (!plot.sampled_lines) {
                        draw.AddLine({first_x, y_at(std::lerp(prior.avg, metric->avg, first_fraction))},
                                     {last_x, y_at(std::lerp(prior.avg, metric->avg, last_fraction))},
                                     line_color, 2);
                    }
                }
            } else if (x >= left && x <= right && high < low) {
                draw.AddLineV(x, high, low, line_color, 1);
            }
            if (x >= left && x <= right) {
                if (!connected || &point == hit || &point == &timeline.points.back()) {
                    draw.AddCircleFilled({x, mean}, &point == hit ? 3.5f : 2.f, line_color);
                }
                if (incomplete(point, line.metric)) {
                    draw.AddCircle({x, mean}, 4.f, packed(Color::warning), 0, 1);
                }
            }
            last = &point;
        }
    }
    if (selected_ms && *selected_ms >= viewport.from_ms && *selected_ms <= viewport.to_ms) {
        draw.AddLineV(std::round(x_at(*selected_ms)), top, bottom, packed(Color::info), theme::border_width);
    }
    if (show_hover) {
        const auto x = hit ? std::clamp(x_at(middle(*hit)), left, right) : mouse.x;
        draw.AddLineV(std::round(x), top, bottom, packed(Color::secondary_text), theme::border_width);
    }
    draw.PopClipRect();
    legend.draw(draw, series);
    ImGui::PopFont();
    if (!show_hover) {
        return interaction;
    }

    const auto time = hit ? std::clamp(middle(*hit), viewport.from_ms, viewport.to_ms) : time_at(mouse.x);
    if (plot.clicked && in_plot(io.MouseClickedPos[ImGuiMouseButton_Left])) {
        interaction.selection_ms = time;
    }
    if (begin_status_tooltip()) {
        const auto add_line = [&](std::string_view value, Color color = Color::primary_text) {
            ImGui::PushStyleColor(ImGuiCol_Text, theme::rgba(color));
            view::text(value);
            ImGui::PopStyleColor();
            interaction.tooltip += value;
            interaction.tooltip += ' ';
        };
        if (!hit) {
            add_line(host_metrics_tooltip_time({time, time}), Color::secondary_text);
            const bool loading_time =
                timeline.from_ms < timeline.to_ms &&
                (time < timeline.from_ms || (time >= timeline.to_ms && timeline.to_ms < viewport.to_ms));
            if (loading_time || (refining && !hovered_incomplete)) {
                add_line("Loading readings for this time.");
            } else if (hovered_incomplete && !hovered_gap) {
                add_line("This interval contains gaps in recording.", Color::warning);
            } else {
                add_line("No samples were recorded here.");
            }
        } else {
            const bool aggregate = hit->count > 1 || hit->end_ms != hit->start_ms;
            add_line(host_metrics_tooltip_time({hit->start_ms, hit->end_ms}, !aggregate),
                     Color::secondary_text);
            if (!hit->continuous) {
                add_line("This interval contains gaps in recording.", Color::warning);
            } else if (hit->break_before && hit != &timeline.points.front()) {
                add_line("Timeline break before this sample.", Color::warning);
            }
            for (const auto& line : series) {
                if (const auto& metric = reading(*hit, line.metric)) {
                    if (aggregate) {
                        add_line(std::format(
                            "{} mean {}. Min {}. Max {}.", line.name, tooltip_reading(metric->avg, scale),
                            tooltip_reading(metric->min, scale), tooltip_reading(metric->max, scale)));
                    } else {
                        add_line(std::format("{} {}.", line.name, tooltip_reading(metric->avg, scale)));
                    }
                    if (metric->count != hit->count) {
                        add_line(
                            std::format("{} readings are unavailable for part of this interval.", line.name));
                    }
                } else {
                    add_line(std::format("{} unavailable.", line.name));
                }
            }
        }
        end_status_tooltip();
    }
    return interaction;
}

} // namespace wave
