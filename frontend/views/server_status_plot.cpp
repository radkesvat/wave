#include "server_status_plot.h"

#include "view_helpers.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <string_view>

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

std::string tick_label(double value)
{
    if (value != 0 && (value < 0.001 || value >= 100000)) {
        return std::format("{:.3g}", value);
    }
    auto label = std::format("{:.4f}", value);
    label.erase(label.find_last_not_of('0') + 1);
    if (label.back() == '.') {
        label.pop_back();
    }
    return label;
}

std::size_t sample_count(const StatusSeries& line)
{
    return line.samples.is_array() ? std::min(line.samples.size(), status_history_capacity) : 0;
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

    template <typename Series> void draw(ImDrawList& draw, std::initializer_list<Series> series) const
    {
        if (text_width <= 0) {
            return;
        }
        draw.AddRectFilled(start, end, packed(Color::pane), theme::control_radius);
        draw.AddRect(start, end, packed(Color::divider), theme::control_radius, theme::border_width);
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

std::optional<PlotArea> draw_plot_grid(const StatusTicks& ticks, float left_gutter, float height)
{
    const ImVec2 position = ImGui::GetCursorScreenPos();
    const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 corner{std::round(position.x), std::round(position.y)};
    const ImVec2 end{std::round(position.x + width), std::round(position.y + height)};
    ImGui::Dummy({width, height});
    if (!ImGui::IsItemVisible()) {
        return {};
    }

    auto& draw = *ImGui::GetWindowDrawList();
    draw.AddRectFilled(corner, end, packed(Color::inset), theme::pane_radius,
                       ImDrawFlags_RoundCornersBottom);
    draw.AddRect(corner, end, packed(Color::divider), theme::pane_radius, theme::border_width,
                 ImDrawFlags_RoundCornersBottom);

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

void draw_timeline_labels(const PlotArea& area, const HostMetricsTimeline& timeline, ImDrawList& draw)
{
    const auto span = timeline.to_ms - timeline.from_ms;
    const bool seconds = span < 60'000;
    const bool date = !seconds || host_metrics_local_time(timeline.from_ms).substr(0, 6) !=
                                      host_metrics_local_time(timeline.to_ms).substr(0, 6);
    const auto right = host_metrics_axis_time(timeline.to_ms, date, seconds);
    const auto right_x = area.right - ImGui::CalcTextSize(right.c_str()).x;
    const auto left = host_metrics_axis_time(timeline.from_ms, date, seconds);
    const auto color = packed(Color::secondary_text);
    if (right_x >= area.corner.x + edge_padding) {
        draw.AddText({right_x, area.bottom + 6}, color, right.c_str());
    }
    if (left != right && area.left + ImGui::CalcTextSize(left.c_str()).x + tick_gap <= right_x) {
        draw.AddText({area.left, area.bottom + 6}, color, left.c_str());
    }
}

std::string exact_reading(double value, const StatusScale& scale)
{
    const char* separator = scale.unit == std::string_view("%") ? "" : " ";
    return std::format("{}{}{}", value * scale.multiplier, separator, scale.unit);
}

} // namespace

void render_status_plot(const StatusTicks& ticks, float left_gutter, StatusScale scale, float height,
                        std::initializer_list<StatusSeries> series)
{
    const auto area = draw_plot_grid(ticks, left_gutter, height);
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
        std::array<ImVec2, status_history_capacity> points;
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
    if (hovered && ImGui::BeginTooltip()) {
        for (const auto& line : series) {
            if (age < sample_count(line)) {
                const auto sample = status_metric(line.samples[line.samples.size() - 1 - age]);
                if (sample) {
                    const auto formatted = format_status_reading(*sample * scale.multiplier, scale.unit);
                    ImGui::Text("%s %s", line.name, formatted.c_str());
                } else {
                    ImGui::Text("%s unavailable", line.name);
                }
            }
        }
        ImGui::EndTooltip();
    }
}

TimelineInteraction render_status_timeline(const StatusTicks& ticks, float left_gutter, StatusScale scale,
                                           float height, const HostMetricsTimeline& timeline,
                                           std::initializer_list<TimelineSeries> series,
                                           std::optional<std::int64_t> selected_ms)
{
    const auto area = draw_plot_grid(ticks, left_gutter, height);
    const auto span = timeline.to_ms - timeline.from_ms;
    if (!area || span <= 0) {
        return {};
    }
    auto& draw = *ImGui::GetWindowDrawList();
    const auto [_, left, right, top, bottom] = *area;
    ImGui::PushFont(nullptr, theme::annotation_font_size);
    draw_timeline_labels(*area, timeline, draw);
    const PlotLegend legend({left, top}, {right, bottom}, series);
    const auto mouse = ImGui::GetIO().MousePos;
    const bool hovered = ImGui::IsItemHovered() && mouse.x >= left && mouse.x <= right && mouse.y >= top &&
                         mouse.y <= bottom && !legend.hovered();
    const auto x_at = [&](std::int64_t time) {
        return left +
               static_cast<float>(static_cast<double>(time - timeline.from_ms) / span) * (right - left);
    };
    const auto y_at = [&](double value) {
        const auto ratio = std::clamp(value * scale.multiplier / positive_ceiling(scale.ceiling), 0.0, 1.0);
        return bottom - static_cast<float>(ratio) * (bottom - top);
    };
    const auto middle = [](const HostMetricPoint& point) {
        return point.start_ms + (point.end_ms - point.start_ms) / 2;
    };

    const HostMetricPoint* hit = nullptr;
    float hit_distance = 4.f;
    bool hovered_gap = false;
    ImVec4 gap_color = theme::rgba(Color::warning);
    gap_color.w *= 0.16f;
    const auto shade_gap = [&](float start, float end) {
        const auto low = std::clamp(start, left, right);
        const auto high = std::clamp(end, left, right);
        if (high > low) {
            draw.AddRectFilled({low, top}, {high, bottom}, ImGui::GetColorU32(gap_color));
        }
    };
    const HostMetricPoint* previous = nullptr;
    for (const auto& point : timeline.points) {
        const auto start = x_at(point.start_ms);
        const auto end = x_at(point.end_ms);
        const auto center = x_at(middle(point));
        const float distance = mouse.x < start ? start - mouse.x : mouse.x > end ? mouse.x - end : 0;
        if (hovered && distance <= hit_distance) {
            hit = &point;
            hit_distance = distance;
        }
        if (!point.continuous) {
            shade_gap(std::min(start, center - 2), std::max(end, center + 2));
        }
        if (previous) {
            const auto prior_end = x_at(previous->end_ms);
            if (gap_before(point, *previous)) {
                const auto gap_start = prior_end + 1;
                const auto gap_end = start - 1;
                shade_gap(gap_start, gap_end);
                hovered_gap |= hovered && mouse.x >= gap_start && mouse.x < gap_end;
            } else if (hovered && !hit && previous->continuous && point.continuous && mouse.x > prior_end &&
                       mouse.x < start) {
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
        for (const auto& point : timeline.points) {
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
                if (prior.min < prior.max || metric->min < metric->max) {
                    draw.AddQuadFilled({prior_x, y_at(prior.min)}, {prior_x, y_at(prior.max)}, {x, high},
                                       {x, low}, band);
                }
                draw.AddLine({prior_x, y_at(prior.avg)}, {x, mean}, line_color, 2);
            } else if (high < low) {
                draw.AddLineV(x, high, low, line_color, 1);
            }
            if (!connected || &point == hit || &point == &timeline.points.back()) {
                draw.AddCircleFilled({x, mean}, &point == hit ? 3.5f : 2.f, line_color);
            }
            if (incomplete(point, line.metric)) {
                draw.AddCircle({x, mean}, 4.f, packed(Color::warning), 0, 1);
            }
            last = &point;
        }
    }
    if (selected_ms && *selected_ms >= timeline.from_ms && *selected_ms <= timeline.to_ms) {
        draw.AddLineV(std::round(x_at(*selected_ms)), top, bottom, packed(Color::info), theme::border_width);
    }
    if (hovered) {
        const auto x = hit ? x_at(middle(*hit)) : mouse.x;
        draw.AddLineV(std::round(x), top, bottom, packed(Color::secondary_text), theme::border_width);
    }
    draw.PopClipRect();
    legend.draw(draw, series);
    ImGui::PopFont();
    if (!hovered) {
        return {};
    }

    const auto mouse_ms =
        timeline.from_ms +
        static_cast<std::int64_t>(std::llround(static_cast<double>(mouse.x - left) / (right - left) * span));
    const auto time = hit ? middle(*hit) : mouse_ms;
    TimelineInteraction interaction;
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        interaction.selection_ms = time;
    }
    if (ImGui::BeginTooltip()) {
        constexpr std::string_view tooltip_gap = "No samples were recorded here.";
        const auto text_width = std::clamp(ImGui::GetIO().DisplaySize.x - 40.f, 1.f, 480.f);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + text_width);
        const auto add_line = [&](std::string value) {
            view::text(value);
            interaction.tooltip += value + ' ';
        };
        if (!hit) {
            add_line(host_metrics_local_time(time, true));
            add_line(std::string(tooltip_gap));
        } else {
            add_line(host_metrics_local_time(hit->start_ms, true));
            if (hit->end_ms != hit->start_ms) {
                add_line("Through " + host_metrics_local_time(hit->end_ms, true));
            }
            if (!hit->continuous) {
                add_line("This interval contains gaps in recording.");
            } else if (hit->break_before && hit != &timeline.points.front()) {
                add_line("Timeline break before this sample.");
            }
            for (const auto& line : series) {
                if (const auto& metric = reading(*hit, line.metric)) {
                    if (hit->count > 1 || hit->end_ms != hit->start_ms) {
                        add_line(std::format(
                            "{} mean {}. Min {}. Max {}.", line.name, exact_reading(metric->avg, scale),
                            exact_reading(metric->min, scale), exact_reading(metric->max, scale)));
                    } else {
                        add_line(std::format("{} {}.", line.name, exact_reading(metric->avg, scale)));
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
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    return interaction;
}

} // namespace wave
