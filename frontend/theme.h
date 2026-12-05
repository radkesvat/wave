#pragma once

#include "panel_theme.h"

#include <imgui.h>

namespace wave::theme {

inline constexpr float annotation_font_size = 15;
inline constexpr float secondary_font_size = 18;
inline constexpr float workspace_font_size = 23;
inline constexpr float title_font_size = 26;
inline constexpr int workspace_font_breakpoint = 1600;
inline constexpr ImVec2 window_padding{11, 9};
inline constexpr ImVec2 inset_padding{5, 4};
inline constexpr float pane_gap = 5;
inline constexpr float scrollbar_size = 13;

struct Appearance {
    Preset preset = Preset::standard;
    bool high_contrast = false;

    bool operator==(const Appearance&) const = default;
};

enum class Color {
    canvas,
    header,
    inset,
    pane,
    toolbar,
    terminal,
    raised,
    divider,
    plot_grid,
    control_border,
    primary_text,
    secondary_text,
    disabled_text,
    accent,
    focus,
    success,
    info,
    error,
    warning,
    hover,
    pressed,
    button_face,
    button_hover,
    button_pressed,
    button_shadow,
    selected,
    chart_fill,
    text_selection,
    scrollbar,
    dim,
    transparent,
    count
};

inline constexpr float square_radius = 0;
inline constexpr float control_radius = 4;
inline constexpr float pane_radius = 6;
inline constexpr float outer_radius = 8;
inline constexpr float border_width = 1;
inline constexpr float selection_width = 2;
inline constexpr float focus_width = 2;

ImU32 packed(Color color);
ImVec4 rgba(Color color);
void draw_inset_frame(ImDrawList& draw, ImVec2 min, ImVec2 max);
void draw_tab_strip(ImVec2 min, ImVec2 max, Color background = Color::toolbar, float top_rounding = 0);
void draw_tab(ImDrawList& draw, ImVec2 min, ImVec2 max, bool selected, bool hovered,
              Color surface = Color::canvas);
void dim_tab_label(ImDrawList& draw, int first_vertex, int last_vertex);
bool begin_tab_bar(const char* id, ImGuiTabBarFlags flags = 0);
bool begin_tab_item(const char* label, ImGuiTabItemFlags flags = 0);
void apply(Appearance appearance);
void apply_text_scale(int viewport_width);
bool button(const char* label, const ImVec2& size = {});
bool small_button(const char* label);

} // namespace wave::theme
