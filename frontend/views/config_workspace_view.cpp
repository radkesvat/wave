#include "config_workspace_view.h"

#include "panel_controls_view.h"
#include "view_helpers.h"
#include "waterwall_schematic.h"

#include <imgui_internal.h>

#include <format>

namespace wave {

std::vector<std::string> config_user_nodes(const nlohmann::json& config)
{
    std::vector<std::string> nodes;
    if (!waterwall_version().empty()) {
        for (const auto& item : view::array_field(config, "auth_nodes")) {
            if (const auto name = view::string_value(item); !name.empty()) {
                nodes.emplace_back(name);
            }
        }
    }
    return nodes;
}

namespace {

using Tab = ConfigWorkspaceTab;
using TabKind = Tab::Kind;

void sync_node_tabs(ConfigWorkspaceState& state, PreviewSession& session, const view::Json& config)
{
    state.tabs.clear();
    state.tabs.emplace_back();
    for (auto& node : config_user_nodes(config)) {
        state.tabs.push_back({std::move(node), TabKind::users});
    }
    const auto& core = view::field(view::field(session.data(), "server"), "core");
    const auto core_state = view::string_field(core, "state");
    const auto& access = view::field(config, "users_access");
    for (auto it = state.users.begin(); it != state.users.end();) {
        if (std::ranges::find(state.tabs, Tab{it->first, TabKind::users}) == state.tabs.end()) {
            abandon_config_users(it->second, session);
            it = state.users.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& tab : state.tabs) {
        if (tab.kind == TabKind::users) {
            sync_config_users(state.users[tab.node], session, view::field(access, tab.node), core_state,
                              view::bool_field(config, "active"), view::bool_field(config, "live_users"));
        }
    }
    if (std::ranges::find(state.tabs, state.selected) == state.tabs.end()) {
        state.selected = {};
        state.requested = state.selected;
    }
    if (state.requested && std::ranges::find(state.tabs, *state.requested) == state.tabs.end()) {
        state.requested.reset();
    }
}

std::string users_id(std::string_view node)
{
    // Keep the ID independent from node names that contain ImGui's ## delimiters.
    std::string id = "###Users/";
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char byte : node) {
        id += hex[byte >> 4];
        id += hex[byte & 0x0f];
    }
    return id;
}

bool begin_tab(const ConfigWorkspaceState& state, const Tab& tab)
{
    const auto flags = state.requested == tab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
    if (tab.kind == TabKind::nodes) {
        return theme::begin_tab_item("Nodes", flags);
    }

    const auto id = users_id(tab.node);
    const auto label = tab.label();
    const auto* end = label.data() + label.size();
    const auto* tab_bar = ImGui::GetCurrentContext()->CurrentTabBar;
    const auto padding = tab_bar->FramePadding;
    ImGui::SetNextItemWidth(ImGui::CalcTextSize(label.data(), end).x + 2 * padding.x);
    const bool selected = theme::begin_tab_item(id.c_str(), flags);
    if (ImGui::IsItemVisible()) {
        const auto min = ImGui::GetItemRectMin();
        const auto max = ImGui::GetItemRectMax();
        auto* draw = ImGui::GetWindowDrawList();
        const float left = std::max(min.x, tab_bar->ScrollingRectMinX);
        const float right = std::min(max.x, tab_bar->ScrollingRectMaxX);
        draw->PushClipRect({left, min.y}, {right, max.y}, true);
        const auto color = selected ? theme::Color::primary_text : theme::Color::secondary_text;
        ImGui::PushStyleColor(ImGuiCol_Text, theme::packed(color));
        ImGui::RenderTextEllipsis(draw, {min.x + padding.x, min.y + padding.y}, {max.x - padding.x, max.y},
                                  max.x - padding.x, label.data(), end, nullptr);
        ImGui::PopStyleColor();
        draw->PopClipRect();
        ImGui::SetItemTooltip("%s", label.c_str());
    }
    return selected;
}

} // namespace

std::string ConfigWorkspaceTab::label() const
{
    switch (kind) {
    case Kind::nodes:
        return "Nodes";
    case Kind::users:
        return node;
    }
    return {};
}

std::string_view config_workspace_name(const ConfigWorkspaceState& state, std::string_view saved_name)
{
    // Preview the edited name on the Nodes tab, but keep the sidebar and other
    // tabs tied to the last saved/applied configuration.
    const auto& nodes = state.nodes;
    if (state.selected.kind == TabKind::nodes &&
        (nodes.dirty || (nodes.has_persistent_draft() && nodes.show_draft))) {
        const auto name = view::string_field(nodes.draft, "name");
        if (!name.empty()) {
            return name;
        }
    }
    return saved_name;
}

void sync_config_workspace(ConfigWorkspaceState& state, PreviewSession& session, const view::Json& config,
                           bool visible)
{
    sync_node_tabs(state, session, config);
    if (!visible || state.selected.kind != TabKind::nodes) {
        sync_hidden_config_nodes(state.nodes, session);
    }
    for (auto& [node, users] : state.users) {
        if (!visible || state.selected.kind != TabKind::users || state.selected.node != node) {
            hide_config_users(users, session);
        }
    }
}

ConfigUsersState* render_users_workspace(ConfigWorkspaceState& state, PreviewSession& session,
                                         const nlohmann::json& config, int config_id, bool narrow)
{
    sync_config_workspace(state, session, config, true);
    state.nodes.viewport = {};
    if (state.selected.kind != TabKind::users) {
        return nullptr;
    }
    const auto& node = state.selected.node;
    auto& users = state.users.at(node);
    if (theme::button("Switch node")) {
        hide_config_users(users, session);
        return nullptr;
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    view::wrapped(std::format("{} / {}", view::config_display_name(config), node));
    ImGui::Separator();
    ImGui::PushID(config_id);
    ImGui::PushID(users_id(node).c_str());
    render_config_users(users, session, config_id, node, narrow);
    ImGui::PopID();
    ImGui::PopID();
    return &users;
}

ConfigUsersState* render_config_workspace(ConfigWorkspaceState& state, PanelControlsState& controls,
                                          PreviewSession& session, const nlohmann::json& config,
                                          int config_id, bool narrow)
{
    sync_config_workspace(state, session, config, true);
    state.nodes.viewport = {};
    const auto name = config_workspace_name(state, view::config_display_name(config));
    if (state.selected.kind == TabKind::users) {
        // Keep configuration controls away from account actions, without shifting the tabs.
        const float height = narrow ? 44.0f : ImGui::GetTextLineHeight();
        ImGui::PushStyleVarY(ImGuiStyleVar_FramePadding, (height - ImGui::GetFontSize()) / 2);
        ImGui::AlignTextToFramePadding();
        view::wrapped(name);
        ImGui::PopStyleVar();
    } else {
        render_config_header(controls, session, config, config_id, state.nodes.dirty, narrow, name);
    }
    ImGui::PushID(config_id);
    if (!theme::begin_tab_bar("Config tabs", ImGuiTabBarFlags_FittingPolicyScroll)) {
        ImGui::PopID();
        return nullptr;
    }

    ConfigUsersState* active_users = nullptr;
    for (const auto& tab : state.tabs) {
        if (!begin_tab(state, tab)) {
            continue;
        }
        state.selected = tab;
        if (state.requested == tab) {
            state.requested.reset();
        }
        switch (tab.kind) {
        case TabKind::nodes:
            render_config_nodes(state.nodes, session, config_id, narrow);
            break;
        case TabKind::users:
            active_users = &state.users[tab.node];
            render_config_users(*active_users, session, config_id, tab.node, narrow);
            break;
        }
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
    ImGui::PopID();
    for (auto& [node, users] : state.users) {
        if (state.selected.kind != TabKind::users || state.selected.node != node) {
            hide_config_users(users, session);
        }
    }
    return active_users;
}

std::string describe_config_workspace(const ConfigWorkspaceState& state, const PreviewSession& session)
{
    auto description = state.selected.label() + " tab. ";
    switch (state.selected.kind) {
    case TabKind::nodes:
        return description + describe_config_nodes(state.nodes);
    case TabKind::users: {
        const auto users = state.users.find(state.selected.node);
        return description + (users == state.users.end() ? "Users." : describe_config_users(users->second, session));
    }
    }
    return description;
}

CanvasViewport config_workspace_scroll_bounds(const ConfigWorkspaceState& state)
{
    if (state.selected.kind == TabKind::users) {
        const auto users = state.users.find(state.selected.node);
        return users != state.users.end() ? users->second.scroll_bounds : CanvasViewport{};
    }
    return {};
}

void abandon_config_workspace(ConfigWorkspaceState& state, PreviewSession& session)
{
    session.abandon(state.nodes.request);
    for (auto& [_, users] : state.users) {
        abandon_config_users(users, session);
    }
}

} // namespace wave
