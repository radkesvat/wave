#define IMGUI_DEFINE_MATH_OPERATORS
#include "pattern_input.h"

#include "theme.h"

#include <emscripten.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace wave::view {

struct PatternBoard {
    ImVec2 origin;
    float size;
    ImRect clip;

    ImVec2 center(int point) const
    {
        constexpr float inset = 0.225f;
        constexpr float step = (1 - 2 * inset) / (auth_pattern::side - 1);
        return {origin.x + size * (inset + step * (point % auth_pattern::side)),
                origin.y + size * (inset + step * (point / auth_pattern::side))};
    }

    float hit_radius_squared() const
    {
        const float radius = size * 0.058f;
        return radius * radius;
    }

    int hit(ImVec2 pointer) const
    {
        if (!clip.Contains(pointer)) {
            return -1;
        }
        for (int point = 0; point < auth_pattern::point_count; ++point) {
            const auto node = center(point);
            if (clip.Contains(node) && ImLengthSqr(pointer - node) <= hit_radius_squared()) {
                return point;
            }
        }
        return -1;
    }
};

namespace {

using theme::Color;

struct TouchTarget {
    PatternBoard board;
    ImGuiWindow* window;
};

std::vector<TouchTarget> touch_targets;
int touch_frame = -1;
bool touch_captured = false;

ImU32 ink(Color color, float alpha = 1.0f)
{
    return ImGui::GetColorU32(theme::packed(color), alpha);
}

ImU32 blend(Color from, Color to, float t, float alpha = 1.0f)
{
    auto color = ImLerp(theme::rgba(from), theme::rgba(to), t);
    color.w *= alpha;
    return ImGui::GetColorU32(color);
}

void draw_board(const PatternBoard& board, std::string_view trace, ImVec2 pointer)
{
    auto& draw = *ImGui::GetWindowDrawList();
    const auto [origin, size, clip] = board;
    const auto bottom = origin + ImVec2{size, size};
    const float scale = size / pattern_board_size;
    const float rounding = 16 * scale;
    draw.PushClipRect(clip.Min, clip.Max, true);
    draw.AddRectFilled(origin, bottom, ink(Color::inset), rounding);
    draw.AddRect(origin, bottom, ink(Color::divider), rounding);

    // The corner guides and dotted lattice sit behind the interactive nodes.
    for (int y : {-1, 1}) {
        for (int x : {-1, 1}) {
            const ImVec2 corner{(x > 0 ? origin.x : bottom.x) + x * 15 * scale,
                                (y > 0 ? origin.y : bottom.y) + y * 15 * scale};
            const auto color = ink(x == y ? Color::info : Color::accent, 0.65f);
            draw.AddLine(corner, {corner.x + x * 13 * scale, corner.y}, color, 1.5f);
            draw.AddLine(corner, {corner.x, corner.y + y * 13 * scale}, color, 1.5f);
        }
    }
    for (int point = 0; point < auth_pattern::point_count; ++point) {
        const auto center = board.center(point);
        const auto draw_connector = [&](int neighbor) {
            for (float step : {0.35f, 0.5f, 0.65f}) {
                draw.AddCircleFilled(ImLerp(center, board.center(neighbor), step), 0.95f * scale,
                                     ink(Color::control_border, 0.5f), 8);
            }
        };
        if (point % auth_pattern::side < auth_pattern::side - 1) {
            draw_connector(point + 1);
        }
        if (point / auth_pattern::side < auth_pattern::side - 1) {
            draw_connector(point + auth_pattern::side);
        }
    }

    std::array<ImVec2, auth_pattern::point_count + 1> path;
    const auto count = static_cast<int>(trace.size());
    if (count) {
        for (int i = 0; i < count; ++i) {
            path[i] = board.center(auth_pattern::decode(trace[i]));
        }
        path[count] = ImClamp(pointer, origin, bottom);
        draw.AddPolyline(path.data(), count + 1, ink(Color::info, 0.16f), 13 * scale);
        for (int i = 1; i < count; ++i) {
            const float color_step = static_cast<float>(i - 1) / std::max(1, count - 2);
            draw.AddLine(path[i - 1], path[i], blend(Color::info, Color::accent, color_step), 3 * scale);
        }
        draw.AddLine(path[count - 1], path[count], ink(Color::accent, 0.67f), 2 * scale);
    }

    for (int point = 0; point < auth_pattern::point_count; ++point) {
        const auto center = board.center(point);
        const auto index = trace.find(auth_pattern::encode(point));
        if (index != std::string_view::npos) {
            const float t = static_cast<float>(index) / std::max(1, count - 1);
            draw.AddCircleFilled(center, 16 * scale, blend(Color::info, Color::accent, t, 0.14f));
            draw.AddCircleFilled(center, 9.5f * scale, ink(Color::inset));
            draw.AddCircle(center, 9.5f * scale, blend(Color::info, Color::accent, t), 0, 1.6f);
            draw.AddCircleFilled(center, 4.5f * scale, blend(Color::info, Color::accent, t));
        } else {
            draw.AddCircleFilled(center, 9 * scale, ink(Color::raised));
            draw.AddCircle(center, 9 * scale, ink(Color::control_border, 0.75f));
            draw.AddCircleFilled(center, 3.5f * scale, ink(Color::primary_text));
        }
    }
    draw.PopClipRect();
}

} // namespace

std::string_view PatternInput::pattern() const
{
    return {points_.data(), static_cast<std::size_t>(count_)};
}

bool PatternInput::ready() const
{
    return !dragging_ && count_ >= auth_pattern::minimum_points;
}

void PatternInput::reset()
{
    points_.fill('\0');
    count_ = 0;
    dragging_ = false;
    previous_ = {};
}

void PatternInput::append(int point)
{
    const auto missing = [this](int node) {
        return pattern().find(auth_pattern::encode(node)) == std::string_view::npos;
    };
    if (!missing(point)) {
        return;
    }
    if (count_) {
        auth_pattern::for_each_intermediate(auth_pattern::decode(points_[count_ - 1]), point, [&](int node) {
            if (missing(node)) {
                points_[count_++] = auth_pattern::encode(node);
            }
        });
    }
    points_[count_++] = auth_pattern::encode(point);
}

void PatternInput::follow(ImVec2 pointer, const PatternBoard& board)
{
    if (!ImGui::IsMousePosValid(&pointer)) {
        reset();
        return;
    }

    const auto direction = pointer - previous_;
    const auto squared_length = ImLengthSqr(direction);
    struct Crossing {
        int point;
        float time;
    };
    std::array<Crossing, auth_pattern::point_count> crossings;
    auto end = crossings.begin();
    for (int point = 0; point < auth_pattern::point_count; ++point) {
        const auto center = board.center(point);
        if (!board.clip.Contains(center)) {
            continue;
        }
        const float time = squared_length > 0
                               ? std::clamp(ImDot(direction, center - previous_) / squared_length, 0.0f, 1.0f)
                               : 0.0f;
        const auto closest = previous_ + direction * time;
        if (board.clip.Contains(closest) && ImLengthSqr(center - closest) <= board.hit_radius_squared()) {
            *end++ = {point, time};
        }
    }
    std::sort(crossings.begin(), end, [](const auto& a, const auto& b) { return a.time < b.time; });
    for (auto hit = crossings.begin(); hit != end; ++hit) {
        append(hit->point);
    }
    previous_ = pointer;
}

void pattern_input(const char* id, PatternInput& state, PatternInputOptions options)
{
    const int frame = ImGui::GetFrameCount();
    if (state.dragging_ && state.last_frame_ + 1 != frame) {
        state.reset();
    }
    state.last_frame_ = frame;
    if (touch_frame != frame) {
        touch_targets.clear();
        touch_frame = frame;
    }
    const float start = ImGui::GetCursorPosX();
    const float available = ImGui::GetContentRegionAvail().x;
    const float size = std::max(1.0f, std::min(available, options.max_size));
    const float left = start + std::floor((available - size) * 0.5f);
    ImGui::PushID(id);
    ImGui::SetCursorPosX(left);
    ImGui::InvisibleButton("##grid", {size, size});
    const auto* draw = ImGui::GetWindowDrawList();
    const auto origin = ImGui::GetItemRectMin();
    PatternBoard board{origin, size, {draw->GetClipRectMin(), draw->GetClipRectMax()}};
    board.clip.ClipWith({origin, ImGui::GetItemRectMax()});

    const auto& io = ImGui::GetIO();
    const bool visible = ImGui::IsItemVisible();
    const bool enabled = !(ImGui::GetItemFlags() & ImGuiItemFlags_Disabled);
    const bool active = ImGui::IsItemActive();
    if (visible && enabled) {
        touch_targets.push_back({board, ImGui::GetCurrentWindow()});
    }
    if (!enabled && state.dragging_) {
        state.reset();
    } else if (active && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const auto pointer = io.MouseClickedPos[ImGuiMouseButton_Left];
        const int point = board.hit(pointer);
        if (point >= 0) {
            state.reset();
            state.append(point);
            state.previous_ = pointer;
            state.dragging_ = true;
        }
    } else if (state.dragging_) {
        // ImGui's final pointer position alone can skip corners between frames.
        for (const auto& event : ImGui::GetCurrentContext()->InputEventsTrail) {
            if (event.Type == ImGuiInputEventType_MousePos && state.dragging_) {
                state.follow({event.MousePos.PosX, event.MousePos.PosY}, board);
            }
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            state.dragging_ = false;
            state.previous_ = {};
        } else if (!active) {
            state.reset();
        }
    }
    if (visible) {
        draw_board(board, state.dragging_ ? state.pattern() : std::string_view{}, state.previous_);
        if (state.dragging_ || (ImGui::IsItemHovered() && board.hit(io.MousePos) >= 0)) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
    }

    if (options.feedback == PatternInputFeedback::none) {
        ImGui::PopID();
        return;
    }

    const bool signing_in = options.feedback == PatternInputFeedback::sign_in;
    const bool ready = state.ready();
    const char* status = pattern_minimum_prompt.c_str();
    Color status_color = Color::secondary_text;
    if (ready && !signing_in) {
        status = "Pattern ready";
        status_color = Color::success;
    } else if (state.dragging_ && state.count_ >= auth_pattern::minimum_points) {
        status = signing_in ? "Release to sign in" : "Release to finish";
    } else if (state.count_ && !state.dragging_ && !ready) {
        status_color = Color::warning;
    }
    const float status_width = ImGui::CalcTextSize(status).x;
    if (signing_in) {
        ImGui::SetCursorPosX(start + std::max(0.0f, std::floor((available - status_width) * 0.5f)));
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(theme::rgba(status_color), "%s", status);
        ImGui::PopTextWrapPos();
    } else {
        const auto& style = ImGui::GetStyle();
        const float clear_width = ImGui::CalcTextSize("Clear").x + 2 * style.FramePadding.x;
        const float row_width = std::max(size, status_width + style.ItemSpacing.x + clear_width);
        ImGui::SetCursorPosX(start + std::max(0.0f, std::floor((available - row_width) * 0.5f)));
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::rgba(status_color), "%s", status);
        if (row_width <= available) {
            ImGui::SameLine(0, row_width - status_width - clear_width);
        }
        ImGui::BeginDisabled(state.count_ == 0);
        if (theme::button("Clear")) {
            state.reset();
        }
        ImGui::EndDisabled();
    }
    ImGui::PopID();
}

} // namespace wave::view

extern "C" EMSCRIPTEN_KEEPALIVE bool wave_pattern_touch_begin(float x, float y)
{
    using namespace wave::view;
    if (touch_captured || !ImGui::GetCurrentContext() || touch_frame != ImGui::GetFrameCount()) {
        return false;
    }
    const ImVec2 point{x, y};
    ImGuiWindow* hovered = nullptr;
    ImGui::FindHoveredWindowEx(point, false, &hovered, nullptr);
    for (const auto& target : touch_targets) {
        if (target.window == hovered && target.board.hit(point) >= 0 &&
            ImGui::IsWindowContentHoverable(target.window)) {
            touch_captured = true;
            auto& io = ImGui::GetIO();
            io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
            io.AddMousePosEvent(x, y);
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            return true;
        }
    }
    return false;
}

extern "C" EMSCRIPTEN_KEEPALIVE void wave_pattern_touch_move(float x, float y)
{
    if (wave::view::touch_captured) {
        auto& io = ImGui::GetIO();
        io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
        io.AddMousePosEvent(x, y);
    }
}

extern "C" EMSCRIPTEN_KEEPALIVE void wave_pattern_touch_end(float x, float y, bool cancelled)
{
    if (wave::view::touch_captured) {
        const float unavailable = -FLT_MAX;
        wave_pattern_touch_move(cancelled ? unavailable : x, cancelled ? unavailable : y);
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        wave::view::touch_captured = false;
    }
}
