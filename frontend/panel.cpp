#include "panel.h"

#include "browser_ui.h"
#include "dialog.h"
#include "preview_session.h"
#include "theme.h"
#include "unicode_casefold.h"
#include "views/donation_face.h"
#include "views/server_status_view.h"
#include "views/view_helpers.h"
#include "wave_version.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#ifdef WAVE_ENABLE_UI_DEMOS
#include <implot.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>

namespace wave {
namespace {

using theme::Color;
using theme::packed;
using theme::pane_gap;

constexpr std::array navigation{
    PanelNavigationItem{"Server Status", PanelPage::server},
    PanelNavigationItem{"Users", PanelPage::users},
    PanelNavigationItem{"Console", PanelPage::console},
    PanelNavigationItem{"Settings", PanelPage::settings},
    PanelNavigationItem{"About", PanelPage::about},
};
constexpr auto footer_item_count = navigation.size() - 2;

constexpr float outer_gutter = pane_gap;
constexpr float sidebar_width = 168;
constexpr float wide_sidebar_width = 214;
constexpr float desktop_header = 48;
constexpr float secondary_header = 30;
constexpr float breakpoint = 760;
constexpr float nav_row = 34;
constexpr float wide_nav_row = 38;
constexpr float donation_box_height = 51;
constexpr float wide_donation_box_height = 58;
constexpr ImVec2 nav_inset{7, 5};
constexpr float nav_status_gap = 4;
constexpr float header_button_height = 34;
constexpr std::size_t narrow_config_rows = 3;
constexpr float narrow_work_height = 660;
constexpr float narrow_logs_height = 232;
constexpr float collapsed_logs_height = 54;
constexpr float desktop_logs_min_height = 195;
constexpr float server_min_work_height = 120;
constexpr char panel_connection_help[] = "Check your connection to the Wave server and try again.";

const char* entry_caption(EntryPage page)
{
    if (page == EntryPage::setup || page == EntryPage::base_path) {
        return "Setup";
    }
    return page == EntryPage::sign_in ? "Welcome" : nullptr;
}

struct PanelLayout {
    bool narrow;
    bool sidebar;
    bool wide;
    float navigation_width;
    float narrow_navigation_height;
    float donation_height;
    const char* entry_title;
    float header_height;
    ImVec2 workspace;

    PanelLayout(float width, const PanelState& state)
        : narrow(width < breakpoint),
          sidebar(state.navigation_open && state.entry.page == EntryPage::workspace),
          wide(width >= theme::workspace_font_breakpoint),
          navigation_width(wide ? wide_sidebar_width : sidebar_width),
          narrow_navigation_height((2 + std::min(state.config_items.size(), narrow_config_rows)) * nav_row +
                                   2 * nav_inset.y + nav_status_gap),
          donation_height(wide ? wide_donation_box_height : donation_box_height),
          entry_title(entry_caption(state.entry.page)),
          header_height(desktop_header + (narrow || entry_title ? secondary_header : 0)),
          workspace{outer_gutter + (sidebar && !narrow ? navigation_width + pane_gap : 0),
                    header_height +
                        (sidebar && narrow ? narrow_navigation_height + donation_height + 2 * pane_gap : 0)}
    {
    }

    float work_width(float canvas_width) const
    {
        return std::max(1.0f, canvas_width - workspace.x - outer_gutter);
    }

    bool stack_server_status(const PanelState& state, float viewport_width) const
    {
        const float font = wide ? theme::workspace_font_size : theme::secondary_font_size;
        // Choose columns independently of document scrolling. Allow for the pane's own scrollbar.
        const float content_width = work_width(viewport_width) - theme::scrollbar_size;
        return state.page == PanelPage::server && !server_status_has_columns(content_width, font);
    }
};

float compact_work_height(const PanelState& state, bool stacked_status)
{
    return stacked_status ? std::max(narrow_work_height, state.stacked_server_status_height)
                          : narrow_work_height;
}

bool begin_pane(const char* name, ImVec2 size, Color surface, Color border, ImGuiWindowFlags flags = 0,
                ImGuiChildFlags child_flags = 0)
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::rgba(surface));
    ImGui::PushStyleColor(ImGuiCol_Border, theme::rgba(border));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, theme::outer_radius);
    const bool visible = ImGui::BeginChild(name, size, ImGuiChildFlags_Borders | child_flags, flags);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    return visible;
}

std::string_view reported_core_state(const PreviewSession& session)
{
    return view::string_field(view::field(view::field(session.data(), "server"), "core"), "state");
}

float draw_header(const PanelLayout& layout, ImVec2 viewport, bool in_workspace,
                  const PreviewSession& session)
{
    auto& draw = *ImGui::GetWindowDrawList();
    draw.AddRectFilled({0, 0}, {viewport.x, theme::selection_width}, packed(Color::accent));
    draw.AddRectFilled({12, 10}, {40, 38}, packed(Color::raised), theme::control_radius);
    constexpr ImVec2 wave[] = {{17, 26}, {22, 21}, {25, 21}, {29, 27}, {31, 27}, {35, 22}};
    draw.AddPolyline(wave, IM_ARRAYSIZE(wave), packed(Color::accent), 2);
    const float title_size = layout.wide ? theme::title_font_size : theme::workspace_font_size;
    constexpr float title_x = 47;
    ImGui::PushFont(nullptr, title_size);
    draw.AddText({title_x, std::floor((desktop_header - title_size) / 2)}, packed(Color::primary_text),
                 "Wave");
    const float menu_x = title_x + ImGui::CalcTextSize("Wave").x + 8;
    ImGui::PopFont();

    if (!in_workspace) {
        if (layout.entry_title) {
            draw.AddRectFilled({0, desktop_header}, {viewport.x, layout.header_height},
                               packed(Color::toolbar));
            const float font = theme::secondary_font_size;
            const float text_y = std::floor((desktop_header + layout.header_height - font) / 2);
            draw.AddText(ImGui::GetFont(), font, {12, text_y}, packed(Color::primary_text),
                         layout.entry_title);
        }
        return menu_x;
    }
    const auto core_state = reported_core_state(session);
    constexpr std::string_view status_prefix = "WaterWall ";
    const bool connected = session.ready();
    const bool http = session.http_fallback();
    const bool has_status = connected && !core_state.empty();
    std::string status = "Wave disconnected";
    if (has_status) {
        status = std::format("{}{}{}", status_prefix, core_state, http ? " · HTTP" : "");
    } else if (connected) {
        status = http ? "Wave connected over HTTP" : "Wave connected";
    } else if (session.status() == PreviewStatus::loading) {
        status = http ? "Connecting over HTTP…" : "Connecting to Wave…";
    }
    const float status_size = theme::secondary_font_size;
    ImGui::PushFont(nullptr, status_size);
    const float status_width = ImGui::CalcTextSize(status.c_str()).x;
    const float status_x = layout.narrow ? 23 : viewport.x - 24 - status_width;
    const float center_y = layout.narrow ? 64 : desktop_header / 2;
    const float text_y = std::floor(center_y - status_size / 2);
    const auto dot_color = has_status ? view::core_status_color(core_state, Color::warning)
                                     : connected ? Color::success : Color::warning;
    draw.AddCircleFilled({status_x - 9, center_y}, 3, packed(dot_color));
    const auto state_color =
        has_status ? view::core_status_color(core_state, Color::secondary_text) : Color::secondary_text;
    if (state_color == Color::secondary_text) {
        draw.AddText({status_x, text_y}, packed(Color::secondary_text), status.c_str());
    } else {
        const auto* suffix = status.data() + status_prefix.size();
        draw.AddText({status_x, text_y}, packed(Color::secondary_text), status.data(), suffix);
        const float state_x = status_x + ImGui::CalcTextSize(status.data(), suffix).x;
        draw.AddText({state_x, text_y}, packed(state_color), suffix);
    }
    ImGui::PopFont();
    return menu_x;
}

struct HeaderPopup {
    const char* label;
    const char* name;
    const char* longest_item;
    int control;
};

constexpr HeaderPopup menu{"Menu", "Wave menu", "Version information", panel_menu_control};
constexpr HeaderPopup tools{"Tools", "Wave tools", "Connection diagnostics", panel_tools_control};
constexpr std::array theme_names{"Default", "Light", "Classic", "Dark", "Darker"};
#ifdef WAVE_ENABLE_UI_DEMOS
constexpr char imgui_demo_title[] = "Dear ImGui Demo";
constexpr char implot_demo_title[] = "ImPlot Demo";
#endif

struct HeaderTrigger {
    ImVec2 anchor;
    bool close;
};

HeaderTrigger draw_header_trigger(const HeaderPopup& popup, const PanelState& state, int focus,
                                  bool header_popup_open)
{
    const bool open = ImGui::IsPopupOpen(popup.name);
    ImGui::PushStyleColor(ImGuiCol_Button, theme::rgba(open ? Color::selected : Color::header));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    const bool pressed = ImGui::Button(popup.label, {0, header_button_height});
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    if (open) {
        const float inset = ImGui::GetStyle().FramePadding.x;
        ImGui::GetWindowDrawList()->AddLineH(min.x + inset, max.x - inset, max.y - 3, packed(Color::accent),
                                             theme::selection_width);
    }
    if (focus == popup.control) {
        ImGui::GetWindowDrawList()->AddRect({min.x - 1, min.y - 1}, {max.x + 1, max.y + 1},
                                            packed(Color::focus), theme::control_radius, theme::focus_width);
    }

    // When a header popup owns hover, pressing either trigger should still toggle or switch it.
    const bool popup_click =
        header_popup_open && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup | ImGuiHoveredFlags_NoNavOverride);
    const bool activate = pressed || popup_click || state.browser_control == popup.control;
    if (activate && !open) {
        ImGui::OpenPopup(popup.name);
    }
    return {{min.x, max.y + 1}, activate && open};
}

bool begin_header_popup(const HeaderPopup& popup, HeaderTrigger trigger)
{
    if (!ImGui::IsPopupOpen(popup.name)) {
        return false;
    }
    const auto& style = ImGui::GetStyle();
    const float display_width = ImGui::GetIO().DisplaySize.x;
    const float safe_x = style.DisplaySafeAreaPadding.x;
    const float content_width = ImGui::CalcTextSize(popup.longest_item).x + ImGui::GetFontSize() * 1.2f +
                                style.ItemInnerSpacing.x + 2 * style.WindowPadding.x + 2;
    const float width = std::min(std::ceil(content_width), std::max(1.0f, display_width - 2 * safe_x));
    trigger.anchor.x = std::clamp(trigger.anchor.x, safe_x, std::max(safe_x, display_width - width - safe_x));
    ImGui::SetNextWindowPos(trigger.anchor);
    ImGui::SetNextWindowSize({width, 0});
    if (!ImGui::BeginPopup(popup.name)) {
        return false;
    }
    if (trigger.close) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return false;
    }
    return true;
}

void render_menus(PanelState& state, float x, int focus, PreviewSession& session)
{
    ImGui::PushFont(nullptr, theme::secondary_font_size);
    ImGui::SetCursorScreenPos({x, (desktop_header - header_button_height) / 2});
    const bool header_popup_open = ImGui::IsPopupOpen(menu.name) || ImGui::IsPopupOpen(tools.name);
    const auto menu_trigger = draw_header_trigger(menu, state, focus, header_popup_open);
    ImGui::SameLine(0, 2);
    const auto tools_trigger = draw_header_trigger(tools, state, focus, header_popup_open);
    if (begin_header_popup(menu, menu_trigger)) {
        render_create_config_menu(state.panel_controls, session);
        ImGui::Separator();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Theme");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        auto preset = static_cast<int>(state.appearance.preset);
        if (ImGui::Combo("##theme", &preset, theme_names.data(), static_cast<int>(theme_names.size()))) {
            state.appearance.preset = static_cast<theme::Preset>(preset);
        }
        if (ImGui::MenuItem("Show sidebar", nullptr, state.navigation_open)) {
            state.navigation_open = !state.navigation_open;
        }
        if (ImGui::MenuItem("High contrast", nullptr, state.appearance.high_contrast)) {
            state.appearance.high_contrast = !state.appearance.high_contrast;
        }
        if (ImGui::MenuItem("Version information")) {
            state.requested_dialog = PanelDialog::version;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Sign out")) {
            state.auth.clear_error();
            state.requested_dialog = PanelDialog::sign_out;
        }
        ImGui::EndPopup();
    }

    if (begin_header_popup(tools, tools_trigger)) {
        if (ImGui::MenuItem("Connection diagnostics")) {
            state.requested_dialog = PanelDialog::diagnostics;
        }
        ImGui::MenuItem("Renderer metrics", nullptr, &state.metrics_open);
        if (ImGui::MenuItem("Mini keyboard")) {
            state.requested_dialog = PanelDialog::input;
        }
#ifdef WAVE_ENABLE_UI_DEMOS
        ImGui::Separator();
        ImGui::MenuItem("ImGui Demo", nullptr, &state.imgui_demo_open);
        ImGui::MenuItem("ImPlot Demo", nullptr, &state.implot_demo_open);
#endif
        ImGui::EndPopup();
    }
    state.menu_open = ImGui::IsPopupOpen(menu.name);
    state.tools_open = ImGui::IsPopupOpen(tools.name);
    ImGui::PopFont();
}

const view::Json& config_registry(const PreviewSession& session)
{
    const auto& server = view::field(session.data(), "server");
    return view::array_field(view::field(server, "core"), "configs");
}

const view::Json* draft_recovery_config(const PreviewSession& session)
{
    const auto& core = view::field(view::field(session.data(), "server"), "core");
    const auto& apply = view::field(core, "draft_apply");
    if (view::string_field(apply, "state") != "recovery_available") {
        return nullptr;
    }
    const auto& id = view::field(apply, "id");
    if (!id.is_number_integer()) {
        return nullptr;
    }
    const auto value = id.get<std::uint64_t>();
    if (value == 0 || value > std::numeric_limits<int>::max()) {
        return nullptr;
    }
    const auto& configs = config_registry(session);
    const auto config =
        std::ranges::find_if(configs, [&](const view::Json& row) { return view::field(row, "id") == id; });
    return config != configs.end() ? &*config : nullptr;
}

std::string draft_recovery_message(const view::Json& config)
{
    return std::format("Configuration recovery available for {}.", view::config_display_name(config));
}

void sync_configs(PanelState& state, PreviewSession& session)
{
    std::vector<PanelConfigItem> items;
    for (const auto& config : config_registry(session)) {
        const auto& key = view::field(config, "id");
        const auto name = view::string_field(config, "name");
        if (key.is_number_integer() && !name.empty()) {
            const auto id = key.get<std::uint64_t>();
            if (id > 0 && id <= std::numeric_limits<int>::max()) {
                items.push_back({static_cast<int>(id), std::string(view::config_display_name(config)),
                                 std::string(view::string_field(config, "storage_id", name)),
                                 config_user_nodes(config)});
            }
        }
    }
    const auto& configs = config_registry(session);
    for (auto& [id, workspace] : state.workspaces) {
        if ((state.page == PanelPage::config || state.page == PanelPage::users) && state.config_id == id) {
            continue;
        }
        const auto config = std::ranges::find_if(configs, [id](const view::Json& item) {
            return view::field(item, "id") == id;
        });
        if (config != configs.end()) {
            sync_config_workspace(workspace, session, *config, false);
        }
    }
    if (!session.ready() || state.config_items == items) {
        return;
    }
    if (state.page == PanelPage::config || state.page == PanelPage::users) {
        const auto previous = std::ranges::find(state.config_items, state.config_id, &PanelConfigItem::id);
        const auto selected = previous == state.config_items.end()
                                  ? items.end()
                                  : std::ranges::find(items, previous->storage_name, &PanelConfigItem::storage_name);
        // A replaced configuration must never silently select a different roster.
        if (state.page == PanelPage::users && (selected == items.end() || selected->id != state.config_id)) {
            state.config_id = 0;
        } else if (selected == items.end()) {
            state.page = PanelPage::server;
            state.config_id = 0;
        } else {
            state.config_id = selected->id;
        }
    }
    state.config_items = std::move(items);
    const auto exists = [&](int id) {
        return std::ranges::find(state.config_items, id, &PanelConfigItem::id) != state.config_items.end();
    };
    for (auto it = state.workspaces.begin(); it != state.workspaces.end();) {
        if (exists(it->first)) {
            ++it;
        } else {
            abandon_config_workspace(it->second, session);
            it = state.workspaces.erase(it);
        }
    }
}

void select_users(PanelState& state, int id, const std::string& node)
{
    state.config_id = id;
    state.workspaces[id].selected = {node, ConfigWorkspaceTab::Kind::users};
    state.users_filter.clear();
}

void open_users(PanelState& state)
{
    const auto* current = state.config_workspace();
    if (current && current->selected.kind == ConfigWorkspaceTab::Kind::users) {
        return;
    }
    state.config_id = 0;
    state.users_filter.clear();
    const PanelConfigItem* only = nullptr;
    for (const auto& source : state.config_items) {
        if (source.auth_nodes.empty()) {
            continue;
        }
        if (only || source.auth_nodes.size() > 1) {
            return;
        }
        only = &source;
    }
    if (only) {
        select_users(state, only->id, only->auth_nodes.front());
    }
}

void select_page(PanelState& state, int control)
{
    if (control < 0) {
        if (std::ranges::any_of(state.config_items,
                                [control](const auto& item) { return -item.id == control; })) {
            state.page = PanelPage::config;
            state.config_id = -control;
        }
        return;
    }
    const auto item =
        std::ranges::find(navigation, static_cast<PanelPage>(control), &PanelNavigationItem::page);
    if (item != navigation.end()) {
        if (item->page == PanelPage::users) {
            open_users(state);
        }
        state.page = item->page;
    }
}

void navigation_link(PanelState& state, int control, std::string_view label, float left, float top,
                     float width, float item_height, bool narrow, float highlight_above = 0,
                     float highlight_below = 0)
{
    const float item_width = width - 2 * nav_inset.x;
    ImGui::SetCursorPos({left + nav_inset.x, top});
    const auto position = ImGui::GetCursorScreenPos();
    const bool selected = state.page_control() == control;
    const auto flags = ImGuiSelectableFlags_NoAutoClosePopups;
    ImGui::PushID(control);
    if (selected) {
        const auto background = theme::rgba(Color::transparent);
        ImGui::PushStyleColor(ImGuiCol_Header, background);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, background);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, background);
    }
    const bool pressed = ImGui::Selectable("##link", selected, flags, {item_width, item_height});
    if (selected) {
        ImGui::PopStyleColor(3);
    }
    if (pressed) {
        select_page(state, control);
    }
    auto& draw = *ImGui::GetWindowDrawList();
    if (selected) {
        const auto min = ImGui::GetItemRectMin();
        const auto max = ImGui::GetItemRectMax();
        draw.AddRectFilled({min.x, min.y - highlight_above}, {max.x, max.y + highlight_below},
                           ImGui::GetColorU32(packed(Color::canvas)));
        const float edge = std::min(max.x, draw.GetClipRectMax().x);
        draw.AddRectFilled({edge - theme::selection_width, min.y}, {edge, max.y}, packed(Color::accent));
    }
    const bool smaller_label =
        narrow && ImGui::CalcTextSize(label.data(), label.data() + label.size()).x > item_width;
    if (smaller_label) {
        ImGui::PushFont(nullptr, theme::annotation_font_size);
    }
    const ImVec2 start{position.x, position.y + std::floor((item_height - ImGui::GetFontSize()) / 2)};
    const float right = position.x + item_width;
    ImGui::RenderTextEllipsis(&draw, start, {right, position.y + item_height}, right, label.data(),
                              label.data() + label.size(), nullptr);
    if (smaller_label) {
        ImGui::PopFont();
    }
    ImGui::PopID();
}

void navigation_divider(float width, float top, float thickness = theme::border_width)
{
    const auto origin = ImGui::GetWindowPos();
    ImGui::GetWindowDrawList()->AddLineH(origin.x, origin.x + width, origin.y + top, packed(Color::divider),
                                         thickness);
}

struct DonationBadge {
    const char* label = "no donation";
    DonationFace face = DonationFace::cat_1;
};

DonationBadge donation_badge(const PreviewSession& session)
{
    const auto& donation = view::field(view::field(session.data(), "settings"), "donation");
    const auto* choice = find_donation_choice(view::string_field(donation, "answer"));
    if (choice && choice->is_donation()) {
        if (view::bool_field(donation, "reminder_due", true)) {
            return {"donation?", DonationFace::cat_1};
        }
        return {"Donator", choice->face};
    }
    return {};
}

void render_donation_badge(PanelState& state, ImVec2 position, float width, float height, DonationBadge badge)
{
    constexpr ImVec2 content_padding{12, 7};
    constexpr float face_gap = 8;
    if (width < height) {
        return;
    }

    const float left = position.x;
    const float right = left + width;
    const float top = position.y;
    const float bottom = top + height;
    ImGui::SetCursorScreenPos({left, top});
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    if (ImGui::InvisibleButton("Donation status", {width, height})) {
        select_page(state, static_cast<int>(PanelPage::about));
    }
    ImGui::PopItemFlag();

    auto& draw = *ImGui::GetWindowDrawList();
    const float center_y = top + height / 2;
    float label_left = left + content_padding.x;
    if (badge.face != DonationFace::none) {
        const float face_radius = std::floor(std::min(width * 0.30f, height - 2 * content_padding.y) / 2);
        const float face_size = 2 * face_radius;
        draw_donation_face(draw, {label_left, center_y - face_radius}, {face_size, face_size}, badge.face);
        label_left += face_size + face_gap;
    }
    const float label_right = right - content_padding.x;
    const auto text = std::string_view(badge.label);
    const auto size = ImGui::CalcTextSize(text.data(), text.data() + text.size());
    const float text_offset = std::max(0.0f, (label_right - label_left - size.x) / 2);
    const ImVec2 text_start{std::floor(label_left + text_offset), std::floor(center_y - size.y / 2)};
    ImGui::RenderTextEllipsis(&draw, text_start, {label_right, bottom}, label_right, text.data(),
                              text.data() + text.size(), nullptr);
}

void render_config_links(PanelState& state, float width, float top, float height, float row_height,
                         bool narrow)
{
    if (height <= 0 || state.config_items.empty()) {
        return;
    }
    ImGui::SetCursorPos({0, top});
    if (ImGui::BeginChild("Config links", {width, height}, ImGuiChildFlags_NavFlattened,
                          ImGuiWindowFlags_NoBackground)) {
        const auto position = ImGui::GetWindowPos();
        const auto size = ImGui::GetWindowSize();
        if (ImGui::GetScrollMaxY() > 0) {
            state.config_nav_scroll_bounds = {position.x, position.y, size.x, size.y};
        }
        const float content_width = ImGui::GetContentRegionAvail().x;
        for (std::size_t index = 0; index < state.config_items.size(); ++index) {
            const auto& item = state.config_items[index];
            const float y = index * row_height;
            navigation_link(state, -item.id, item.name, 0, y, content_width, row_height - 4, narrow);
            navigation_divider(content_width, y + row_height - 2 - ImGui::GetScrollY());
        }
    }
    ImGui::EndChild();
}

void render_navigation(PanelState& state, const PanelLayout& layout, float canvas_width,
                       float viewport_height, DonationBadge badge)
{
    if (!layout.sidebar) {
        return;
    }
    const float width = layout.narrow ? canvas_width - 2 * outer_gutter : layout.navigation_width;
    const float row_height = layout.wide ? wide_nav_row : nav_row;
    const float item_height = row_height - 4;
    const float min_height =
        2 * nav_inset.y + (navigation.size() + !state.config_items.empty()) * row_height + nav_status_gap;
    const float height = layout.narrow
                             ? layout.narrow_navigation_height
                             : std::max(min_height, viewport_height - layout.header_height - outer_gutter -
                                                        pane_gap - layout.donation_height);
    const float footer_y = height - nav_inset.y - (layout.narrow ? 1 : footer_item_count) * row_height;
    const float footer_divider_y = footer_y - 2;
    const float status_divider_y = nav_inset.y + (layout.narrow ? 1 : 2) * row_height;
    constexpr float status_divider_thickness = 2 * theme::border_width;
    const float config_y = status_divider_y + nav_status_gap;
    const float config_height = std::min(state.config_items.size() * row_height, footer_divider_y - config_y);
    // At minimum height with no configs, the status divider also borders the footer.
    const bool separate_footer_divider = footer_divider_y > config_y;
    const float footer_highlight_top = separate_footer_divider ? footer_divider_y + theme::border_width
                                                               : status_divider_y + status_divider_thickness;
    const ImVec2 sidebar_origin{outer_gutter, layout.header_height};
    ImGui::SetCursorScreenPos(sidebar_origin);

    if (begin_pane("Navigation", {width, height}, Color::pane, Color::divider,
                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse,
                   ImGuiChildFlags_NavFlattened)) {
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        // Selectable expands its hitbox by half the item spacing around the label area.
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {2 * nav_inset.x, 0});
        const auto origin = ImGui::GetWindowPos();
        auto& draw = *ImGui::GetWindowDrawList();
        const auto pinned_link = [&](const PanelNavigationItem& item, float left, float top, float item_width,
                                     float highlight_above, float highlight_below) {
            // Keep the highlight inside the border while preserving the full row hitbox.
            constexpr float paint_inset = 3;
            draw.PushClipRect({origin.x + paint_inset, origin.y},
                              {origin.x + width - paint_inset, origin.y + height}, true);
            navigation_link(state, static_cast<int>(item.page), item.label, left, top, item_width,
                            item_height, layout.narrow, highlight_above, highlight_below);
            draw.PopClipRect();
        };
        const float header_width = layout.narrow ? std::floor(width / 2) : width;
        pinned_link(navigation[0], 0, nav_inset.y, header_width, 0, row_height - item_height);
        if (layout.narrow) {
            pinned_link(navigation[1], header_width, nav_inset.y, width - header_width, 0,
                        row_height - item_height);
            draw.AddLineV(origin.x + header_width, origin.y + nav_inset.y, origin.y + status_divider_y,
                          packed(Color::divider), theme::border_width);
        } else {
            pinned_link(navigation[1], 0, nav_inset.y + row_height, width, 0, row_height - item_height);
            navigation_divider(width, nav_inset.y + row_height);
        }
        navigation_divider(width, status_divider_y, status_divider_thickness);

        render_config_links(state, width, config_y, config_height, row_height, layout.narrow);
        if (separate_footer_divider) {
            navigation_divider(width, footer_divider_y);
        }
        for (std::size_t row = 0; row < footer_item_count; ++row) {
            const auto& item = navigation[row + 2];
            if (layout.narrow) {
                const float left = std::floor(row * width / footer_item_count);
                const float right = std::floor((row + 1) * width / footer_item_count);
                pinned_link(item, left, footer_y, right - left, footer_y - footer_highlight_top, 0);
                if (row != 0) {
                    draw.AddLineV(origin.x + left, origin.y + footer_highlight_top,
                                  origin.y + footer_y + item_height, packed(Color::divider),
                                  theme::border_width);
                }
            } else {
                const float y = footer_y + row * row_height;
                constexpr float divider_gap = 1;
                const float highlight_above =
                    row == 0 ? y - footer_highlight_top
                             : row_height - item_height - divider_gap - theme::border_width;
                const bool has_divider_below = row + 1 < footer_item_count;
                pinned_link(item, 0, y, width, highlight_above, has_divider_below ? divider_gap : 0);
                if (has_divider_below) {
                    navigation_divider(width, y + item_height + divider_gap);
                }
            }
        }
        ImGui::PopStyleVar();
        ImGui::PopItemFlag();
    }
    ImGui::EndChild();
    render_donation_badge(state, {sidebar_origin.x, sidebar_origin.y + height + pane_gap}, width,
                          layout.donation_height, badge);
}

std::string_view displayed_panel_version(const PreviewSession& session)
{
    return view::string_field(view::field(session.data(), "server"), "version", wave::version);
}

const char* dialog_title(PanelDialog dialog)
{
    switch (dialog) {
    case PanelDialog::sign_out:
        return "Sign out of Wave";
    case PanelDialog::version:
        return "Version";
    case PanelDialog::diagnostics:
        return "Connection diagnostics";
    case PanelDialog::input:
        return "Mini keyboard";
    case PanelDialog::none:
        return "";
    }
    return "";
}

void mini_keyboard(PanelState& state)
{
    state.mini_keyboard_open = true;
    ImGui::TextWrapped("Type text, then copy it into a panel field.");
    if (ImGui::IsWindowAppearing()) {
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##scratch", state.input_sample, sizeof(state.input_sample));
    if (theme::button("Copy")) {
        ImGui::SetClipboardText(state.input_sample);
    }
}

#ifdef WAVE_ENABLE_UI_DEMOS
void render_demo(const char* title, void (*show)(bool*), bool& open, const CanvasViewport& viewport)
{
    if (!open) {
        return;
    }
    const auto* window = ImGui::FindWindowByName(title);
    // The ImPlot demo can also open Dear ImGui's demo through its own Tools menu.
    if (!window || !window->Active) {
        show(&open);
        window = ImGui::FindWindowByName(title);
    }
    if (!window || !window->Appearing) {
        return;
    }

    constexpr float demo_margin = 10;
    const ImVec2 min{viewport.left + demo_margin, std::max(viewport.top, desktop_header) + demo_margin};
    const ImVec2 max{viewport.left + viewport.width - demo_margin,
                     viewport.top + viewport.height - demo_margin};
    const ImVec2 size{std::min(window->SizeFull.x, std::max(1.0f, max.x - min.x)),
                      std::min(window->SizeFull.y, std::max(1.0f, max.y - min.y))};
    ImGui::SetWindowSize(title, size);
    ImGui::SetWindowPos(title, {std::clamp(window->Pos.x, min.x, std::max(min.x, max.x - size.x)),
                                std::clamp(window->Pos.y, min.y, std::max(min.y, max.y - size.y))});
}
#endif

void render_dialogs(PanelState& state, PreviewSession& session)
{
    session.take_reply(state.refresh_request);
    if (state.requested_dialog != PanelDialog::none) {
        ImGui::OpenPopup(dialog_title(state.requested_dialog));
        state.requested_dialog = PanelDialog::none;
    }
    for (const auto dialog :
         {PanelDialog::sign_out, PanelDialog::version, PanelDialog::diagnostics, PanelDialog::input}) {
        const char* title = dialog_title(dialog);
        if (!ImGui::IsPopupOpen(title)) {
            continue;
        }
        const bool sign_out = dialog == PanelDialog::sign_out;
        const bool diagnostics = dialog == PanelDialog::diagnostics;
        const float width = sign_out ? 350 : (diagnostics || dialog == PanelDialog::input ? 440 : 365);
        const bool pending =
            (sign_out && state.auth.pending()) ||
            (diagnostics && (state.refresh_request || session.status() == PreviewStatus::loading));
        const std::array actions = {DialogAction{sign_out ? "Cancel" : "Close", pending},
                                    DialogAction{sign_out ? "Sign out" : "Refresh workspace", pending}};
        const auto count = sign_out || diagnostics ? 2 : 1;
        Dialog frame(title, width, std::span(actions).first(count),
                     {.busy = sign_out || diagnostics ? std::optional(pending) : std::nullopt});
        if (!frame) {
            continue;
        }
        switch (dialog) {
        case PanelDialog::sign_out:
            ImGui::TextWrapped("End this session and return to sign-in?");
            if (state.auth.action() == AuthSession::Action::sign_out && !state.auth.error().empty()) {
                session.add_local_log("error", state.auth.error());
                state.auth.clear_error();
                ImGui::CloseCurrentPopup();
            }
            break;
        case PanelDialog::version: {
            const auto version = displayed_panel_version(session);
            ImGui::Text("Wave %.*s", static_cast<int>(version.size()), version.data());
            const auto core_version =
                view::string_field(view::field(view::field(session.data(), "server"), "core"), "version");
            if (!core_version.empty()) {
                ImGui::Text("WaterWall %.*s", static_cast<int>(core_version.size()), core_version.data());
            }
            ImGui::TextWrapped("Dear ImGui %s / WebAssembly / WebGL 2", IMGUI_VERSION);
            ImGui::TextLinkOpenURL("Project releases", "https://github.com/radkesvat/wave/releases");
            break;
        }
        case PanelDialog::diagnostics: {
            if (session.ready()) {
                ImGui::TextWrapped("Workspace connected over %s.", session.http_fallback() ? "HTTP" : "WebSocket");
            } else if (session.status() == PreviewStatus::loading) {
                ImGui::TextWrapped("Connecting to the workspace over %s…",
                                   session.http_fallback() ? "HTTP" : "WebSocket");
            } else {
                ImGui::TextWrapped("Workspace connection unavailable.");
                ImGui::TextWrapped("%s", panel_connection_help);
            }
            if (session.http_fallback() && session.ready()) {
                ImGui::TextWrapped("Account lists require the workspace WebSocket. "
                                   "The terminal opens its own connection.");
            }
            const auto core_state = reported_core_state(session);
            if (core_state.empty()) {
                ImGui::TextWrapped("WaterWall state: Unavailable");
            } else {
                ImGui::TextWrapped("%s: %.*s", session.ready() ? "WaterWall state" : "Last WaterWall state",
                                   static_cast<int>(core_state.size()), core_state.data());
            }
            ImGui::TextWrapped("Renderer: %.0f frames/s, %.2f× scale", ImGui::GetIO().Framerate,
                               ImGui::GetIO().DisplayFramebufferScale.x);
            break;
        }
        case PanelDialog::input:
            mini_keyboard(state);
            break;
        case PanelDialog::none:
            break;
        }
        const int action = frame.footer();
        if (action == 0) {
            ImGui::CloseCurrentPopup();
        } else if (action == 1 && sign_out) {
            state.auth.submit(AuthSession::Action::sign_out, nlohmann::json::object());
        } else if (action == 1 && diagnostics) {
            if (session.ready()) {
                state.refresh_request = session.submit({{"action", "refresh"}}, 5000);
            } else {
                session.start(true);
            }
        }
    }
    if (state.metrics_open) {
        ImGui::SetNextWindowSize({std::min(520.0f, ImGui::GetIO().DisplaySize.x - 24), 350},
                                 ImGuiCond_Appearing);
        ImGui::ShowMetricsWindow(&state.metrics_open);
    }
#ifdef WAVE_ENABLE_UI_DEMOS
    if (state.imgui_demo_open || state.implot_demo_open) {
        const auto viewport = visible_canvas();
        render_demo(implot_demo_title, ImPlot::ShowDemoWindow, state.implot_demo_open, viewport);
        render_demo(imgui_demo_title, ImGui::ShowDemoWindow, state.imgui_demo_open, viewport);
    }
#endif
}

void render_users_directory(PanelState& state)
{
    ImGui::SeparatorText("Users");
    ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x, 420.0f));
    const bool submitted =
        ImGui::InputTextWithHint("##find-roster", "Find configuration or node", &state.users_filter,
                                 ImGuiInputTextFlags_EnterReturnsTrue);
    const auto query = unicode_casefold(state.users_filter);
    if (!ImGui::BeginTable("User directories", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY)) {
        return;
    }
    if (ImGui::GetScrollMaxY() > 0) {
        const auto position = ImGui::GetWindowPos();
        const auto size = ImGui::GetWindowSize();
        state.users_directory_scroll_bounds = {position.x, position.y, size.x, size.y};
    }
    ImGui::TableSetupColumn("Configuration", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Node", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("##open", ImGuiTableColumnFlags_WidthFixed, view::button_width("Open"));
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();
    int matches = 0;
    for (const auto& item : state.config_items) {
        const bool include_all =
            query.empty() || unicode_casefold(item.name).find(query) != std::string::npos;
        for (const auto& node : item.auth_nodes) {
            if (!include_all && unicode_casefold(node).find(query) == std::string::npos) {
                continue;
            }
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            view::wrapped(item.name);
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            view::wrapped(node);
            ImGui::TableNextColumn();
            ImGui::PushID(matches);
            if (theme::button("Open") || (submitted && matches == 0)) {
                select_users(state, item.id, node);
            }
            ImGui::PopID();
            ++matches;
        }
    }
    if (matches == 0) {
        ImGui::TableNextColumn();
        view::wrapped(query.empty() ? "No authentication nodes are available." : "No matching nodes.",
                      Color::secondary_text);
    }
    ImGui::EndTable();
}

ConfigUsersState* render_view(PanelState& state, PreviewSession& session, bool narrow, bool stacked_status)
{
    switch (state.page) {
    case PanelPage::server: {
        const float start = ImGui::GetCursorScreenPos().y;
        if (session.status() == PreviewStatus::unavailable) {
            view::wrapped("Panel connection unavailable.", Color::warning);
            view::wrapped(panel_connection_help, Color::secondary_text);
            if (theme::button("Reconnect")) {
                session.start(true);
            }
        }
        const auto& server = view::field(session.data(), "server");
        if (server.is_null()) {
            break;
        }
        if (const auto* recovery = draft_recovery_config(session)) {
            view::wrapped(draft_recovery_message(*recovery), Color::warning);
            ImGui::BeginDisabled(!session.ready());
            if (theme::button("Open failed draft")) {
                const auto id = view::field(*recovery, "id").get<int>();
                select_page(state, -id);
                state.workspaces[id].requested = ConfigWorkspaceTab{};
            }
            ImGui::EndDisabled();
            ImGui::Spacing();
        }
        const float banner_height = ImGui::GetCursorScreenPos().y - start;
        const float height =
            render_server_status(server, state.panel_controls, state.host_metrics, session, stacked_status);
        if (narrow && stacked_status) {
            state.stacked_server_status_height = banner_height + height;
        }
        break;
    }
    case PanelPage::settings:
        render_settings(state.settings, state.auth, session, narrow,
                        state.panel_controls.request_id.has_value());
        break;
    case PanelPage::console:
        state.console = render_console();
        break;
    case PanelPage::users:
    case PanelPage::config: {
        if (state.page == PanelPage::users && state.config_id == 0) {
            render_users_directory(state);
            break;
        }
        const auto& configs = config_registry(session);
        const auto config = std::ranges::find_if(
            configs, [&](const view::Json& item) { return view::field(item, "id") == state.config_id; });
        if (config != configs.end()) {
            auto& workspace = state.workspaces[state.config_id];
            if (state.page == PanelPage::users) {
                auto* users = render_users_workspace(workspace, session, *config, state.config_id, narrow);
                if (!users) {
                    state.config_id = 0;
                }
                return users;
            }
            return render_config_workspace(workspace, state.panel_controls, session, *config, state.config_id,
                                           narrow);
        } else {
            view::wrapped("Config unavailable.", Color::warning);
            if (!session.ready() && session.status() != PreviewStatus::loading &&
                theme::button("Reconnect")) {
                session.start(true);
            }
        }
        break;
    }
    case PanelPage::about:
        render_about(state.about, session, displayed_panel_version(session));
        break;
    }
    return nullptr;
}

} // namespace

const char* panel_page_name(PanelPage page)
{
    const auto item = std::ranges::find(navigation, page, &PanelNavigationItem::page);
    return item == navigation.end() ? "Config" : item->label;
}

const char* panel_donation_label(const PreviewSession& session)
{
    return donation_badge(session).label;
}

std::span<const PanelNavigationItem> panel_navigation()
{
    return navigation;
}

int PanelState::page_control() const
{
    return page == PanelPage::config ? -config_id : static_cast<int>(page);
}

ConfigWorkspaceState* PanelState::config_workspace()
{
    const auto config = workspaces.find(config_id);
    return (page == PanelPage::config || page == PanelPage::users) && config != workspaces.end()
               ? &config->second
               : nullptr;
}

bool panel_tool_window_at(const PanelState& state, float x, float y)
{
    const auto contains = [x, y](const char* title) {
        const auto* window = ImGui::FindWindowByName(title);
        return window && window->Active && window->Rect().Contains({x, y});
    };
    if (state.metrics_open && contains("Dear ImGui Metrics/Debugger")) {
        return true;
    }
#ifdef WAVE_ENABLE_UI_DEMOS
    return (state.imgui_demo_open && contains(imgui_demo_title)) ||
           (state.implot_demo_open && (contains(implot_demo_title) || contains(imgui_demo_title)));
#else
    return false;
#endif
}

float panel_height(float viewport_width, const PanelState& state)
{
    const PanelLayout layout(viewport_width, state);
    if (state.entry.page != EntryPage::workspace) {
        return layout.header_height;
    }
    if (layout.narrow) {
        const float work_height =
            compact_work_height(state, layout.stack_server_status(state, viewport_width));
        return layout.workspace.y + work_height + pane_gap +
               (state.logs.collapsed ? collapsed_logs_height : narrow_logs_height) + outer_gutter;
    }
    return state.page == PanelPage::server
               ? layout.workspace.y + server_min_work_height + pane_gap +
                     (state.logs.collapsed ? collapsed_logs_height : desktop_logs_min_height) + outer_gutter
               : 666;
}

void render_panel(PanelState& state, PreviewSession& session, ImVec2 browser_viewport, int browser_focus)
{
    state.console = {};
    state.mini_keyboard_open = false;
    state.config_nav_scroll_bounds = {};
    state.users_directory_scroll_bounds = {};
    state.settings.scroll_bounds = {};
    state.settings.core.scroll_bounds = {};
    for (auto& chart : state.host_metrics) {
        chart.plot_target.reset();
    }
    const bool in_workspace = state.entry.page == EntryPage::workspace;
    if (in_workspace) {
        sync_configs(state, session);
        update_about(state.about, session);
        update_panel_controls(state.panel_controls, session);
        update_settings(state.settings, session);
        update_logs_view(state.logs, session);
    }
    const ImVec2 viewport = ImGui::GetIO().DisplaySize;
    if (state.browser_control && state.navigation_open && in_workspace) {
        select_page(state, state.browser_control);
    }

    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(viewport);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::Begin("Wave workspace", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar(2);

    PanelLayout layout(browser_viewport.x, state);
    const float menu_x = draw_header(layout, viewport, in_workspace, session);
    if (in_workspace) {
        render_menus(state, menu_x, browser_focus, session);
    }
    state.browser_control = 0;
    layout = PanelLayout(browser_viewport.x, state);
    if (!in_workspace) {
        render_config_users_confirmation(nullptr, session);
        render_entry(state.entry, state.auth, layout.header_height);
    } else {
        render_navigation(state, layout, viewport.x, browser_viewport.y, donation_badge(session));
        const float width = layout.work_width(viewport.x);
        const bool stacked_status = layout.stack_server_status(state, browser_viewport.x);
        const float logs_height =
            state.logs.collapsed ? collapsed_logs_height
            : layout.narrow ? narrow_logs_height
                            : std::floor(std::clamp(viewport.y * 0.25f, desktop_logs_min_height, 244.0f));
        const float work_height =
            layout.narrow
                ? compact_work_height(state, stacked_status)
                : std::max(1.0f, viewport.y - layout.workspace.y - logs_height - pane_gap - outer_gutter);
        ImGui::PushID(state.page_control());
        ImGui::SetCursorScreenPos(layout.workspace);
        const auto view_flags = layout.narrow && stacked_status
                                    ? ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
                                    : 0;
        ConfigUsersState* active_users = nullptr;
        float view_content_width = 0;
        // Server Status only needs a scroll viewport. The cards draw their own frames.
        const bool visible = state.page == PanelPage::server
                                 ? ImGui::BeginChild("View", {width, work_height}, ImGuiChildFlags_None,
                                                     view_flags | ImGuiWindowFlags_NoBackground)
                                 : begin_pane("View", {width, work_height}, Color::canvas, Color::divider);
        if (visible) {
            view_content_width = ImGui::GetContentRegionAvail().x;
            active_users = render_view(state, session, layout.narrow, stacked_status);
        }
        ImGui::EndChild();
        ImGui::PopID();

        ImGui::SetCursorScreenPos({layout.workspace.x, layout.workspace.y + work_height + pane_gap});
        if (begin_pane("Logs pane", {width, logs_height}, Color::pane, Color::divider)) {
            render_logs(state.logs, session, layout.narrow);
        }
        ImGui::EndChild();
        if (active_users && view_content_width > 0) {
            const float desktop_drawer_width = std::floor(view_content_width * 0.4f);
            const float drawer_width =
                layout.narrow || desktop_drawer_width < 320 ? width : desktop_drawer_width;
            render_config_users_drawer(*active_users, session, layout.workspace.x + width, drawer_width);
        }
        render_config_users_confirmation(active_users, session);
        render_panel_control_dialog(state.panel_controls, session, state.workspaces);
        render_dialogs(state, session);
        render_panel_update_dialog(state.panel_controls.updates, session);
    }
    const bool popup_open = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    if (popup_open) {
        state.console = {};
        if (auto* workspace = state.config_workspace()) {
            workspace->nodes.viewport = {};
        }
    }
    bool tool_window_open = state.metrics_open;
#ifdef WAVE_ENABLE_UI_DEMOS
    tool_window_open = tool_window_open || state.imgui_demo_open || state.implot_demo_open;
#endif
    finish_node_stats_controls(popup_open || tool_window_open);
    if (tool_window_open) {
        state.console = {};
    }
    ImGui::End();
}

namespace {

std::string describe_workspace_page(const PanelState& state, const PreviewSession& session)
{
    if (state.page == PanelPage::console) {
        return "Wave Console. WaterWall terminal.";
    }
    auto description = std::format("Wave {}.", panel_page_name(state.page));
    if (state.page == PanelPage::server) {
        if (const auto* recovery = draft_recovery_config(session)) {
            description += ' ' + draft_recovery_message(*recovery) + " Open failed draft.";
        }
    } else if (state.page == PanelPage::settings) {
        description += ' ' + describe_settings(state.settings, state.auth, session);
    } else if (state.page == PanelPage::about) {
        description += ' ' + describe_about(state.about, session);
    } else if (state.page == PanelPage::users) {
        const auto item = std::ranges::find(state.config_items, state.config_id, &PanelConfigItem::id);
        const auto workspace = state.workspaces.find(state.config_id);
        if (item == state.config_items.end() || workspace == state.workspaces.end()) {
            description += " Find configuration or node.";
        } else {
            description +=
                std::format(" {}. {}", item->name, describe_config_workspace(workspace->second, session));
        }
    } else if (state.page == PanelPage::config) {
        const auto item = std::ranges::find(state.config_items, state.config_id, &PanelConfigItem::id);
        const auto workspace = state.workspaces.find(state.config_id);
        if (item != state.config_items.end() && workspace != state.workspaces.end()) {
            description =
                std::format("Wave Config {}. {}", config_workspace_name(workspace->second, item->name),
                            describe_config_workspace(workspace->second, session));
            if (config_action_pending(state.panel_controls, state.config_id)) {
                description += std::string(" ") + busy_description;
            }
        }
    }
    const bool controls_dialog = state.panel_controls.dialog != PanelControlsState::Dialog::none;
    const bool has_server = state.page == PanelPage::server && session.data().contains("server");
    if (session.status() == PreviewStatus::unavailable) {
        description += " Panel connection unavailable. ";
        description += panel_connection_help;
    }
    if (!session.ready() && !has_server) {
        auto result = description + (session.status() == PreviewStatus::loading ? " Loading panel data." : "");
        if (controls_dialog) {
            result += ' ' + describe_panel_controls(state.panel_controls, session, false);
        }
        if (!session.logs().empty()) {
            result += ' ' + describe_logs(state.logs, session.logs());
        }
        return result;
    }

    if (session.ready() && session.http_fallback()) {
        description += " Workspace connected over HTTP.";
    }
    std::string result = description + ' ' + describe_logs(state.logs, session.logs());
    if (state.refresh_request || state.logs.clear_request ||
        (state.auth.pending() && state.auth.action() == AuthSession::Action::sign_out)) {
        result += std::string(" ") + busy_description;
    }
    if (state.page == PanelPage::server) {
        result += ' ' + describe_server_status(session.data()["server"]);
        if (const auto history = describe_host_metrics_history(state.host_metrics, session.data()["server"]);
            !history.empty()) {
            result += ' ' + history;
        }
    }
    if (has_server || controls_dialog) {
        result += ' ' + describe_panel_controls(state.panel_controls, session, has_server);
    }
    return result;
}

} // namespace

std::string describe_panel(const PanelState& state, const PreviewSession& session)
{
    if (state.entry.page != EntryPage::workspace) {
        auto description = describe_entry(state.entry);
        if (const auto* caption = entry_caption(state.entry.page)) {
            description += std::format(" {}.", caption);
        }
        return description;
    }
    auto description = describe_workspace_page(state, session);
    if (const auto updates = describe_panel_update_dialog(state.panel_controls.updates); !updates.empty()) {
        description += ' ' + updates;
    }
    return description;
}

} // namespace wave
