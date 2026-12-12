#include "panel_controls_view.h"

#include "browser_ui.h"
#include "config_workspace_view.h"
#include "dialog.h"
#include "view_helpers.h"
#include "waterwall_schematic.h"

#include <imgui_internal.h>

#include <array>
#include <format>
#include <iterator>
#include <utility>

namespace wave {
namespace {

using namespace view;
using theme::Color;
using ControlsDialog = PanelControlsState::Dialog;

constexpr char popup_id[] = "###ServerPanelControlsDialog";
constexpr std::string_view core_state_prefix = "WaterWall core ";
constexpr char target_label[] = "Target core version";
constexpr char check_updates_label[] = "Check for updates###check-updates";
constexpr char checking_updates_label[] = "Checking for updates###check-updates";
constexpr char change_core_version[] = "Change core version";
constexpr char stop_before_update[] = "Stop WaterWall before changing its version.";
constexpr char panel_update_title[] = "Panel update available";
constexpr char build_guide_label[] = "Open build guide";
constexpr char build_guide_url[] =
    "https://github.com/radkesvat/wave/blob/main/doc/building.md#native-backend";
constexpr char update_notice[] =
    "WaterWall will stay stopped. Open configuration forms will reload from their saved settings.";
constexpr char unsaved_config_warning[] = "Unsaved node changes will be lost.";
constexpr char start_saved_notice[] = "Start core uses the last saved configs.";
constexpr char managed_starter_notice[] = "Grants Wave all live user-management permissions for this config.";
constexpr char restore_message[] = "Choose a Wave backup ZIP.";
constexpr char restore_confirm_message[] =
    "Unsaved config edits will be discarded. WaterWall will stay stopped after the restore.";

const Json& server_snapshot(const PreviewSession& session)
{
    return field(session.data(), "server");
}

std::optional<std::uint64_t> panel_check_generation(const Json& panel)
{
    const auto& value = field(panel, "update_check_generation");
    return value.is_number_unsigned() ? std::optional{value.get<std::uint64_t>()} : std::nullopt;
}

bool update_check_pending(const Json& server, const PanelUpdateState& state)
{
    return state.check_generation || bool_field(server, "checking_updates") ||
           bool_field(field(server, "panel"), "checking_updates");
}

std::string panel_update_message(const PanelUpdateState& state)
{
    return std::format("Wave {} is available. Use the build and deployment guide to install this version.",
                       state.available_version);
}

bool supports(const Json& core, std::string_view capability)
{
    return bool_field(field(core, "capabilities"), capability);
}

bool can_edit_configs(const Json& core)
{
    return supports(core, "configs") && field(core, "configs").is_array();
}

bool draft_operation_pending(const Json& core)
{
    return field(core, "draft_apply").is_object();
}

bool draft_operation_includes(const Json& core, int config_id)
{
    const auto& apply = field(core, "draft_apply");
    const auto& configs = array_field(apply, "config_ids");
    return field(apply, "id") == config_id ||
           std::ranges::any_of(configs, [config_id](const Json& id) { return id == config_id; });
}

const char* backup_unavailable(const PreviewSession& session)
{
    if (!session.ready()) {
        return "The workspace connection is unavailable.";
    }
    const auto& core = field(server_snapshot(session), "core");
    if (!can_edit_configs(core)) {
        return "Workspace backup and restore are unavailable.";
    }
    if (draft_operation_pending(core)) {
        return "Finish the configuration apply or recovery before using backup or restore.";
    }
    const auto state = string_field(core, "state");
    if (state == "running") {
        return "Stop WaterWall before backing up or restoring the workspace.";
    }
    if ((state != "stopped" && state != "missing") || !string_field(core, "update_target").empty()) {
        return "Wait for the current WaterWall operation to finish.";
    }
    return nullptr;
}

bool can_stop(const Json& core)
{
    return supports(core, "lifecycle") && string_field(core, "state") == "running" &&
           !draft_operation_pending(core);
}

std::string_view panel_process_state(const PreviewSession& session)
{
    if (!session.ready()) {
        // A disconnected browser cannot know whether the server is stopped.
        return "unavailable";
    }
    return string_field(field(server_snapshot(session), "panel"), "state", "running");
}

std::string_view panel_process_unavailable(const PreviewSession& session)
{
    if (!session.ready()) {
        return "The panel connection is unavailable.";
    }
    const auto& panel = field(server_snapshot(session), "panel");
    if (!supports(panel, "lifecycle")) {
        return "Panel lifecycle controls are unavailable on this backend.";
    }
    if (const auto reason = string_field(panel, "lifecycle_blocked"); !reason.empty()) {
        return reason;
    }
    if (panel_process_state(session) != "running") {
        return "Wave is stopping or restarting.";
    }
    return {};
}

constexpr char panel_start_external[] =
    "A stopped panel must be started using the Wave terminal manager or its original launch command.";

bool has_core_version(const Json& core, std::string_view version)
{
    const auto& versions = array_field(core, "available_versions");
    return !version.empty() && std::ranges::find(versions, version, [](const Json& item) {
                                   return string_value(item);
                               }) != versions.end();
}

bool core_update_pending(const Json& core)
{
    return !string_field(core, "update_target").empty();
}

const char* start_unavailable(const PanelControlsState& state, const PreviewSession& session, const Json& core)
{
    if (!session.ready()) {
        return "The workspace connection is unavailable.";
    }
    if (draft_operation_pending(core)) {
        return "Finish the configuration apply or recovery before starting WaterWall.";
    }
    if (state.request_id || backup_request_pending() || !supports(core, "lifecycle") ||
        core_update_pending(core) || string_field(core, "state") != "stopped") {
        return "Start is unavailable in the current core state.";
    }
    return nullptr;
}

std::string_view core_update_unavailable(const Json& core)
{
    const auto current = string_field(core, "state");
    if (draft_operation_pending(core)) {
        return "Finish the configuration apply or recovery before changing the core version.";
    }
    if (current == "running") {
        return stop_before_update;
    }
    if (core_update_pending(core) || (current != "stopped" && current != "missing")) {
        return "Wait for the current core operation to finish.";
    }
    if (bool_field(core, "checking_updates")) {
        return "Wait for the update check to finish.";
    }
    return {};
}

const Json* find_config(const Json& core, int id)
{
    const auto& configs = array_field(core, "configs");
    const auto config =
        std::ranges::find_if(configs, [id](const Json& item) { return field(item, "id") == id; });
    return config == configs.end() ? nullptr : &*config;
}

std::string core_state_label(const Json& core)
{
    const auto state = string_field(core, "state", "unavailable");
    return std::format("{}{}.", core_state_prefix, state);
}

std::string controls_notice(const Json& core, const PreviewSession& session)
{
    if (!session.ready()) {
        return session.status() == PreviewStatus::unavailable
                   ? "Preview disconnected. Showing last reported values."
                   : "";
    }
    const bool lifecycle = supports(core, "lifecycle");
    const bool versions = field(core, "available_versions").is_array();
    const bool configs = can_edit_configs(core);
    if (!lifecycle && !versions && !configs) {
        return "Panel controls are unavailable in this preview.";
    }
    std::string notice;
    if (!lifecycle) {
        notice = "Lifecycle controls are unavailable. ";
    }
    if (!versions) {
        notice += "Core updates are unavailable. ";
    }
    if (!configs) {
        notice += "Config changes are unavailable.";
    }
    return notice;
}

void open_dialog(PanelControlsState& state, ControlsDialog dialog)
{
    state.dialog = dialog;
    state.open_dialog = true;
    state.action_config_id = 0;
    state.request_accepted.reset();
}

void close_dialog(PanelControlsState& state)
{
    ImGui::CloseCurrentPopup();
    state.dialog = ControlsDialog::none;
    state.start = {};
}

void submit(PanelControlsState& state, PreviewSession& session, Json request)
{
    if (state.request_id) {
        return;
    }
    state.action_config_id = 0;
    state.request_accepted.reset();
    state.request_id = session.submit(std::move(request), 5000);
    if (!state.request_id) {
        state.request_accepted = false;
    }
}

void submit_start(PanelControlsState& state, PreviewSession& session, bool restart = false)
{
    if (state.request_id) {
        return;
    }
    submit(state, session, {{"action", restart ? "restart_core" : "start_core"}});
    state.start_run.reset();
    state.awaiting_start_reply = state.request_id.has_value();
    state.restart_audio = restart && state.awaiting_start_reply;
    play_core_startup_cue(state.awaiting_start_reply ? CoreStartupCue::start : CoreStartupCue::stop);
}

bool core_transition_pending(const PreviewSession& session)
{
    const auto& core = field(server_snapshot(session), "core");
    const auto core_state = string_field(core, "state");
    return session.ready() && (core_update_pending(core) || core_state == "installing" ||
                               core_state == "starting" || core_state == "stopping");
}

bool dialog_pending(const PanelControlsState& state, const PreviewSession& session)
{
    if (state.dialog == ControlsDialog::start) {
        return state.start.saving.has_value();
    }
    if (state.dialog == ControlsDialog::restore) {
        return backup_request_pending();
    }
    const bool lifecycle = state.dialog == ControlsDialog::stop || state.dialog == ControlsDialog::restart;
    const bool updating = state.dialog == ControlsDialog::update && session.ready() &&
                          core_update_pending(field(server_snapshot(session), "core"));
    return state.request_id || (state.request_accepted.value_or(false) &&
                                (updating || (lifecycle && core_transition_pending(session))));
}

float control_height(float minimum = 40.0f)
{
    return std::max(minimum, ImGui::GetFrameHeight());
}

constexpr float lifecycle_padding = 6.f;

float lifecycle_height(float frame_height)
{
    return lifecycle_padding + ImGui::GetTextLineHeight() + ImGui::GetStyle().ItemSpacing.y + frame_height;
}

enum class LifecycleIcon { play, pause, restart };

bool lifecycle_icon_button(const char* label, LifecycleIcon icon, float width, float height, bool disabled,
                           std::string_view reason = {})
{
    ImGui::BeginDisabled(disabled);
    ImGui::PushID(label);
    const bool pressed = theme::button("##lifecycle", {width, height});
    if (ImGui::IsItemVisible()) {
        auto* draw = ImGui::GetWindowDrawList();
        const auto min = ImGui::GetItemRectMin();
        const auto max = ImGui::GetItemRectMax();
        const ImVec2 center{(min.x + max.x) * .5f, (min.y + max.y) * .5f};
        const float u = std::min({(max.x - min.x) / 26.f, (max.y - min.y) / 26.f, ImGui::GetFontSize() / 16.f});
        const auto at = [&](float x, float y) { return ImVec2{center.x + x * u, center.y + y * u}; };
        const auto ink = ImGui::GetColorU32(disabled ? ImGuiCol_TextDisabled : ImGuiCol_Text);
        switch (icon) {
        case LifecycleIcon::play:
            draw->AddTriangleFilled(at(-4, -7), at(8, 0), at(-4, 7), ink);
            break;
        case LifecycleIcon::pause:
            draw->AddRectFilled(at(-6, -7), at(-2, 7), ink, u);
            draw->AddRectFilled(at(2, -7), at(6, 7), ink, u);
            break;
        case LifecycleIcon::restart:
            draw->PathArcTo(center, 7 * u, -IM_PI * .25f, IM_PI * 1.5f, 20);
            draw->PathStroke(ink, ImDrawFlags_None, 2 * u);
            draw->AddTriangleFilled(at(-1, -11), at(6, -7), at(-1, -3), ink);
            break;
        }
        const auto flags = ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled;
        if (ImGui::IsItemHovered(flags) || (ImGui::GetIO().NavVisible && ImGui::IsItemFocused())) {
            ImGui::BeginTooltip();
            text(label);
            if (!reason.empty()) {
                help_text(reason);
            }
            ImGui::EndTooltip();
        }
    }
    ImGui::PopID();
    ImGui::EndDisabled();
    return pressed;
}

// Keep the two small groups in the same window for keyboard navigation and
// stacked-page scrolling. ImGui has no titled group box, so draw a rounded
// outline with a gap in its top edge for the legend (and busy indicator).
template<class Render>
void lifecycle_group(const char* title, float width, float frame_height, bool busy, Render render)
{
    const auto origin = ImGui::GetCursorScreenPos();
    const float height = lifecycle_height(frame_height);
    const float inner = std::max(1.f, width - 2 * lifecycle_padding);
    const float text_height = ImGui::GetTextLineHeight();
    const float legend_x = origin.x + 2 * lifecycle_padding;
    ImGui::BeginGroup();
    ImGui::PushID(title);
    ImGui::SetCursorScreenPos({legend_x, origin.y});
    text(title);
    if (busy) {
        ImGui::SameLine();
        draw_busy_spinner(text_height);
    }
    const float legend_end = ImGui::GetItemRectMax().x;
    ImGui::SetCursorScreenPos({origin.x + lifecycle_padding,
        origin.y + text_height + ImGui::GetStyle().ItemSpacing.y});
    render(inner);
    ImGui::PopID();
    ImGui::SetCursorScreenPos({origin.x, origin.y + height});
    ImGui::Dummy({width, 0});
    ImGui::EndGroup();

    const float left = origin.x + .5f;
    const float top = std::floor(origin.y + text_height * .5f) + .5f;
    const float right = origin.x + width - .5f;
    const float bottom = origin.y + height - .5f;
    const float radius = std::clamp(theme::control_radius, 0.f,
                                    std::max(0.f, (right - left) * .5f));
    auto* draw = ImGui::GetWindowDrawList();
    // Start just past the legend and go clockwise, leaving the title unobstructed.
    draw->PathLineTo({std::min(legend_end + 4.f, right - radius), top});
    draw->PathArcToFast({right - radius, top + radius}, radius, 9, 12);
    draw->PathArcToFast({right - radius, bottom - radius}, radius, 0, 3);
    draw->PathArcToFast({left + radius, bottom - radius}, radius, 3, 6);
    draw->PathArcToFast({left + radius, top + radius}, radius, 6, 9);
    draw->PathLineTo({std::max(legend_x - 4.f, left + radius), top});
    draw->PathStroke(theme::packed(Color::divider), theme::border_width);
}

template<class Render>
void lifecycle_row(float width, Render render)
{
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float available = std::max(3.f, width - 2 * gap);
    const float play = std::floor(available * .5f);
    const float pause = std::floor((available - play) * .5f);
    const std::array widths{play, pause, available - play - pause};
    for (int i = 0; i < 3; ++i) {
        if (i) {
            ImGui::SameLine();
        }
        render(i, widths[i]);
    }
}

struct ControlsLayout {
    float width;
    float frame_height;
    bool has_core;
    bool has_catalog;
    bool reconnect;
    std::string_view core_state;
    std::string_view startup_error;
    std::string notice;

    ControlsLayout(const PreviewSession& session, const Json& core, float width, bool compact)
        : width(width), frame_height(control_height(compact ? 32.0f : 40.0f)), has_core(core.is_object()),
          has_catalog(field(core, "available_versions").is_array()),
          reconnect(session.status() == PreviewStatus::unavailable), core_state(string_field(core, "state")),
          startup_error(string_field(core, "startup_error")),
          notice(controls_notice(core, session))
    {
    }

    bool show_install() const
    {
        return core_state == "missing" || core_state == "installing";
    }

    float height() const
    {
        float height = 0;
        const float gap = ImGui::GetStyle().ItemSpacing.y;
        const auto line = [&](std::string_view text) {
            if (!text.empty()) {
                height += ImGui::CalcTextSize(text.data(), text.data() + text.size(), false, width).y + gap;
            }
        };
        if (has_core) {
            height += lifecycle_height(frame_height) + gap;
            line(startup_error);
        }
        // The panel has its own lifecycle, independent of the selected core.
        height += lifecycle_height(frame_height) + gap;
        if (has_core) {
            height += frame_height + 2 * gap; // Backup and Restore.
        }
        if (has_catalog) {
            line(target_label);
            height += 3 * (frame_height + gap);
        }
        line(notice);
        if (reconnect) {
            height += frame_height + gap;
        }
        return std::max(0.0f, height - gap);
    }

    bool button(const char* label, bool disabled = false, float button_width = 0) const
    {
        const bool compact_label = button_width > 0 && view::button_width(label) > button_width;
        if (compact_label) {
            const auto padding = ImGui::GetStyle().FramePadding;
            const auto text_width = ImGui::CalcTextSize(label, nullptr, true).x;
            const float scale = std::min(1.0f, std::max(1.0f, button_width - 4) / text_width);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {2, padding.y});
            ImGui::PushFont(nullptr, ImGui::GetFontSize() * scale);
        }
        ImGui::BeginDisabled(disabled);
        const bool pressed = theme::button(label, {button_width > 0 ? button_width : width, frame_height});
        ImGui::EndDisabled();
        if (compact_label) {
            ImGui::PopFont();
            ImGui::PopStyleVar();
        }
        return pressed;
    }
};

void draw_core_versions(PanelControlsState& state, PreviewSession& session, const Json& core,
                        const ControlsLayout& layout, bool disabled)
{
    if (!layout.has_catalog) {
        return;
    }
    wrapped(target_label, Color::secondary_text);
    help_marker("Checking for updates refreshes the available WaterWall releases.");
    const auto& versions = array_field(core, "available_versions");
    const auto active = string_field(core, "version");
    const auto selected = state.target_version.empty() ? active : std::string_view(state.target_version);
    const bool updating = core_update_pending(core);
    ImGui::BeginDisabled(disabled || updating || versions.empty());
    ImGui::SetNextItemWidth(layout.width);
    const auto padding = ImGui::GetStyle().FramePadding;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        {padding.x, (layout.frame_height - ImGui::GetFontSize()) * 0.5f});
    if (ImGui::BeginCombo("##target-core-version", selected.empty() ? "Choose version" : selected.data())) {
        std::string_view picked;
        for (const auto& item : versions) {
            const auto version = string_value(item);
            if (version.empty()) {
                continue;
            }
            if (ImGui::Selectable(version.data(), version == selected, 0, {0, 32})) {
                picked = version;
            }
            if (version == selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
        if (!picked.empty()) {
            state.target_version = picked == active ? std::string_view{} : picked;
        }
    }
    ImGui::PopStyleVar();
    ImGui::EndDisabled();
    const auto& server = server_snapshot(session);
    const auto generation = panel_check_generation(field(server, "panel"));
    const bool checking = session.ready() && update_check_pending(server, state.updates);
    const bool check_disabled = disabled || checking || !generation;
    if (layout.button(checking ? checking_updates_label : check_updates_label, check_disabled,
                      layout.width)) {
        state.updates.request_id = session.submit({{"action", "check_updates"}}, 5000);
        if (state.updates.request_id) {
            state.updates.check_generation = generation;
        }
    }
    const auto unavailable = core_update_unavailable(core);
    const auto update_label =
        updating ? std::format("Updating core to {}###update-core", string_field(core, "update_target"))
                 : "Change core version###update-core";
    if (layout.button(update_label.c_str(),
                      disabled || !unavailable.empty() || state.target_version == active ||
                          !has_core_version(core, state.target_version),
                      layout.width)) {
        open_dialog(state, ControlsDialog::update);
    }
    if (!unavailable.empty() &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", unavailable.data());
    }
}

bool config_enabled_switch(ImVec2 hit_size, ImVec2 track_size, bool enabled, const char* unavailable)
{
    const bool pressed = toggle_switch("##config-enabled", hit_size, track_size, enabled);
    if (ImGui::IsItemVisible() &&
        (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled) ||
         (ImGui::GetIO().NavVisible && ImGui::IsItemFocused()))) {
        ImGui::SetTooltip("%s%s%s", enabled ? "Config enabled" : "Config disabled", unavailable ? "\n" : "",
                          unavailable ? unavailable : "");
    }
    return pressed;
}

std::string_view starter_label()
{
    const auto& schematic = waterwall_schematic();
    return users_starter_management_slot(schematic).empty()
               ? std::string_view{} : string_field(field(field(schematic, "ui"), "users"), "starter_label");
}

void render_create(PanelControlsState& state, PreviewSession& session, const Json& core)
{
    const bool pending = state.request_id.has_value();
    const bool unavailable = !session.ready() || !can_edit_configs(core);
    Dialog frame(
        "Create new config###ServerPanelControlsDialog", 380,
        {{"Cancel", pending},
         {"Create config", pending || unavailable || core_config_name(state.config_name.data()).empty()}},
        {.busy = pending});
    if (!frame) {
        return;
    }
    ImGui::TextUnformatted("Config name");
    help_marker("Choose the visible configuration name. Wave assigns a separate immutable storage identifier.");
    ImGui::BeginDisabled(pending || unavailable);
    if (ImGui::IsWindowAppearing()) {
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##core-config-name", "Enter a name", state.config_name.data(),
                             state.config_name.size());
    const auto& users = field(field(waterwall_schematic(), "ui"), "users");
    const auto label = starter_label();
    if (!label.empty()) {
        const float checkbox_width = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x +
                                     ImGui::CalcTextSize(label.data()).x;
        const auto display = checkbox_width <= ImGui::GetContentRegionAvail().x
                                 ? label
                                 : string_field(users, "starter_compact_label", label);
        ImGui::Checkbox((std::string(display) + "###Add auth nodes").c_str(), &state.add_auth_nodes);
    }
    ImGui::EndDisabled();
    if (!label.empty()) {
        help_marker(string_field(users, "starter_help"));
        if (state.add_auth_nodes) {
            wrapped(managed_starter_notice, Color::secondary_text);
        }
    }
    const auto name = core_config_name(state.config_name.data());
    if (!name.empty() || state.config_name.front() == '\0') {
        wrapped("New configs start disabled.", Color::secondary_text);
    } else {
        wrapped("Enter a valid config name of up to 64 bytes.", Color::error);
    }
    if (unavailable && !pending) {
        wrapped(session.ready() ? "Config creation is unavailable."
                                : "The preview connection is unavailable.",
                Color::warning);
    }
    const int action = frame.footer();
    if (action == 0 || state.request_accepted.has_value()) {
        close_dialog(state);
    } else if (action == 1 && !name.empty()) {
        Json request{{"action", "create_core_config"}, {"name", state.config_name.data()}};
        if (!label.empty() && state.add_auth_nodes) {
            request["add_auth_nodes"] = true;
            // Older backends require this opt-in when their starter advertises the operation slot.
            request["allow_live_user_management"] = true;
        }
        submit(state, session, std::move(request));
    }
}

std::string describe_start_drafts(const PanelControlsState::StartConfirmation& start)
{
    if (start.drafts.empty()) {
        return "Configuration changes saved.";
    }
    std::string names;
    for (const auto& [_, name] : start.drafts) {
        if (!names.empty()) {
            names += ", ";
        }
        names += std::format("'{}'", name);
    }
    return start.drafts.size() == 1 ? std::format("Config {} has unsaved changes.", names)
                                    : std::format("Configs {} have unsaved changes.", names);
}

void render_start_confirmation(PanelControlsState& state, PreviewSession& session, const Json& core,
                               std::map<int, ConfigWorkspaceState>& workspaces)
{
    auto& start = state.start;
    bool pending = false;
    bool workspace_changed = false;
    for (auto it = start.drafts.begin(); it != start.drafts.end();) {
        const auto workspace = workspaces.find(it->first);
        if (workspace == workspaces.end()) {
            workspace_changed = true;
            ++it;
            continue;
        }
        auto& nodes = workspace->second.nodes;
        update_config_nodes(nodes, session);
        pending |= nodes.request.has_value();
        it = nodes.dirty && !nodes.has_persistent_draft() ? std::next(it) : start.drafts.erase(it);
    }

    const auto* unavailable = start_unavailable(state, session, core);
    bool continue_saving = false;
    if (start.saving && !pending) {
        // A draft is removed only after the editor has accepted the saved config and revision.
        const auto unsaved = start.drafts.find(*start.saving);
        if (unsaved != start.drafts.end()) {
            start.error = std::format("Could not save config '{}'. Check Logs before retrying.", unsaved->second);
        } else {
            continue_saving = !workspace_changed && !unavailable;
        }
        start.saving.reset();
    }
    if (workspace_changed) {
        start.error = "The config workspace changed. Reopen this dialog to review the current configs.";
    }

    const bool disabled = pending || workspace_changed || unavailable;
    Dialog frame("Start core###ServerPanelControlsDialog", 500,
                 {{"Cancel", start.saving.has_value()}, {"Start core", disabled},
                  {"Save and start core", disabled || start.drafts.empty()}},
                 {.busy = pending});
    if (!frame) {
        return;
    }
    wrapped(describe_start_drafts(start), start.drafts.empty() ? Color::primary_text : Color::warning);
    if (!start.drafts.empty()) {
        wrapped(start_saved_notice, Color::secondary_text);
    }
    if (unavailable && !pending) {
        wrapped(unavailable, Color::warning);
    }
    if (!start.error.empty()) {
        wrapped(start.error, Color::error);
    }

    const int action = frame.footer();
    if (action == 0 || (!start.saving && ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
        close_dialog(state);
    } else if (action == 1 || (continue_saving && start.drafts.empty())) {
        submit_start(state, session);
        close_dialog(state);
    } else if (action == 2 || continue_saving) {
        start.error.clear();
        start.saving = start.drafts.begin()->first;
        save_config_nodes(workspaces.at(*start.saving).nodes, session);
    }
}

void render_confirmation(PanelControlsState& state, PreviewSession& session, const Json& core)
{
    const bool remove = state.dialog == ControlsDialog::remove;
    const char* title;
    const char* label;
    std::string question;
    std::string_view unavailable;
    Json request;
    if (remove) {
        title = "Delete config###ServerPanelControlsDialog";
        label = "Delete config";
        question = std::format("Delete {} and its config.json file?", state.remove_name);
        const auto* config = find_config(core, state.remove_id);
        if (!can_edit_configs(core) || !config) {
            unavailable = "That config is unavailable.";
        } else if (draft_operation_includes(core, state.remove_id)) {
            unavailable = "Finish the configuration apply or recovery before deleting this config.";
        } else if (bool_field(*config, "active")) {
            unavailable = "Stop WaterWall before deleting an active config.";
        } else if (bool_field(*config, "has_draft")) {
            question += " This also deletes its saved draft.";
        }
        request = {{"action", "remove_core_config"}, {"id", state.remove_id}};
    } else if (state.dialog == ControlsDialog::update) {
        title = "Change core version###ServerPanelControlsDialog";
        label = change_core_version;
        question = std::format("Switch WaterWall to version {}?", state.target_version);
        unavailable = core_update_unavailable(core);
        if (unavailable.empty()) {
            if (!has_core_version(core, state.target_version)) {
                unavailable = "That version is unavailable.";
            } else if (state.target_version == string_field(core, "version")) {
                unavailable = "That version is already active.";
            }
        }
        request = {{"action", "update_core"}, {"version", state.target_version}};
    } else if (state.dialog == ControlsDialog::stop_panel || state.dialog == ControlsDialog::restart_panel) {
        const bool restart = state.dialog == ControlsDialog::restart_panel;
        title = restart ? "Restart panel###ServerPanelControlsDialog" : "Stop panel###ServerPanelControlsDialog";
        label = restart ? "Restart panel" : "Stop panel";
        question = restart
            ? "Restart Wave? All panel connections will close and WaterWall traffic will be interrupted. "
              "WaterWall resumes only according to the saved startup-resume setting. Reconnect after Wave starts; "
              "an automatic panel port may change."
            : "Stop Wave and its WaterWall process? All panel connections will close. "
              "Start Wave again from its terminal manager or original launch command.";
        unavailable = panel_process_unavailable(session);
        request = {{"action", restart ? "restart_panel" : "stop_panel"}};
    } else {
        const bool restart = state.dialog == ControlsDialog::restart;
        title =
            restart ? "Restart core###ServerPanelControlsDialog" : "Stop core###ServerPanelControlsDialog";
        label = restart ? "Restart core" : "Stop core";
        question = restart ? "Restart WaterWall with the saved settings and enabled configs?"
                           : "Stop the WaterWall core process?";
        if (!can_stop(core)) {
            unavailable = restart ? "Restart is unavailable in the current core state."
                                  : "Stop is unavailable in the current core state.";
        }
        request = {{"action", restart ? "restart_core" : "stop_core"}};
    }

    const bool pending = dialog_pending(state, session);
    Dialog frame(title, 380,
                 {{"Cancel", pending}, {label, pending || !session.ready() || !unavailable.empty()}},
                 {.busy = pending});
    if (!frame) {
        return;
    }
    wrapped(question);
    if (remove && state.remove_has_unsaved_changes) {
        wrapped(unsaved_config_warning, Color::warning);
    }
    if (state.dialog == ControlsDialog::stop_panel || state.dialog == ControlsDialog::restart_panel) {
        wrapped("Save any unsaved configuration edits before continuing.", Color::warning);
    }
    if (state.dialog == ControlsDialog::update) {
        wrapped(update_notice, Color::secondary_text);
    }
    if (!state.request_accepted && !pending) {
        if (!session.ready()) {
            wrapped("The preview connection is unavailable.", Color::warning);
        } else if (!unavailable.empty()) {
            wrapped(unavailable, Color::warning);
        }
    }
    const int action = frame.footer();
    if (action == 0 || (state.request_accepted.has_value() && !pending)) {
        close_dialog(state);
    } else if (action == 1) {
        if (state.dialog == ControlsDialog::restart) {
            submit_start(state, session, true);
        } else {
            submit(state, session, std::move(request));
        }
    }
}

std::string describe_restore_summary(const Json& reply)
{
    const auto version = string_field(reply, "waterwall_version");
    const auto current = string_field(reply, "current_waterwall_version");
    std::string summary = version == current
                              ? std::format("WaterWall {}.", version)
                              : std::format("WaterWall will change from {} to {}.", current, version);
    if (const auto source = string_field(reply, "wave_version"); !source.empty()) {
        summary += std::format("\nCreated by Wave {}.", source);
    }
    const auto& panel = field(reply, "panel_settings");
    if (panel.is_object()) {
        summary += std::format("\nPanel base path {}. Administrator {}.", string_field(panel, "base_path"),
                               string_field(panel, "administrator"));
        summary += "\nRestoring replaces panel settings and administrator credentials. "
                   "All active Wave sessions will be signed out.";
        if (bool_field(panel, "restart_required")) {
            summary += "\nWave will restart the panel to apply the restored listener and TLS settings.";
        }
    }
    const auto& configs = array_field(reply, "configs");
    const auto& replaced = array_field(reply, "replaced_configs");
    if (configs.empty()) {
        summary += "\nThis backup contains no configs.";
    }
    for (const auto& config : configs) {
        const auto name = string_field(config, "name");
        const bool replaces = std::ranges::any_of(
            replaced, [&](const Json& existing) { return string_value(existing) == name; });
        const auto change = replaces ? "Replace" : "Add";
        summary += std::format("\n{} {} ({}).", change, config_display_name(config),
                               bool_field(config, "enabled") ? "enabled" : "disabled");
    }
    for (const auto& name : array_field(reply, "removed_configs")) {
        summary += std::format("\nRemove {}.", string_value(name));
    }
    for (const auto* field_name : {"missing_dependencies", "compatibility_warnings"}) {
        for (const auto& warning : array_field(reply, field_name)) {
            summary += '\n';
            summary += string_value(warning);
        }
    }
    return summary;
}

void update_backup_request(PanelControlsState& state, PreviewSession& session)
{
    const auto content = take_workspace_backup_reply();
    if (!content) {
        return;
    }
    const auto reply = Json::parse(*content, nullptr, false);
    const auto operation = string_field(reply, "operation");
    const bool ok = bool_field(reply, "ok");
    if (operation == "download") {
        session.add_local_log(ok ? "success" : "error",
                              ok ? "Downloaded the Wave workspace backup."
                                 : string_field(reply, "error", "Could not download the backup."));
    } else if (state.dialog == ControlsDialog::restore) {
        if (operation == "apply" && ok) {
            state.restore_applied = true;
        } else if (operation == "prepare" && ok && !string_field(reply, "token").empty()) {
            state.restore_proposal = PanelControlsState::RestoreProposal{
                std::string(string_field(reply, "token")), describe_restore_summary(reply)};
        } else {
            if (operation != "apply" || !bool_field(reply, "retryable")) {
                state.restore_proposal.reset();
            }
            state.restore_error = string_field(reply, "error", "Could not read the backup restore response.");
        }
    }
}

void render_restore(PanelControlsState& state, const PreviewSession& session)
{
    const bool pending = backup_request_pending();
    const bool applying = backup_request_pending("apply");
    const auto* unavailable = backup_unavailable(session);
    Dialog frame("Restore backup###ServerPanelControlsDialog", 380,
                 {{"Cancel", applying}, {"Restore", pending || unavailable || !state.restore_proposal}},
                 {.busy = pending});
    if (!frame) {
        return;
    }
    wrapped(restore_message);
    ImGui::BeginDisabled(pending || unavailable);
    if (theme::button("Choose file", {-1, control_height()})) {
        state.restore_proposal.reset();
        state.restore_error.clear();
        choose_workspace_backup();
    }
    ImGui::EndDisabled();
    if (state.restore_proposal) {
        wrapped(state.restore_proposal->summary);
        wrapped(restore_confirm_message, Color::secondary_text);
    }
    if (unavailable && !pending) {
        wrapped(unavailable, Color::warning);
    }
    if (!state.restore_error.empty()) {
        wrapped(state.restore_error, Color::error);
    }
    const int action = frame.footer();
    if (action == 0 || state.restore_applied || (!applying && ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
        clear_workspace_backup_request();
        state.restore_proposal.reset();
        state.restore_error.clear();
        state.restore_applied = false;
        close_dialog(state);
    } else if (action == 1 && state.restore_proposal) {
        state.restore_error.clear();
        apply_workspace_backup(state.restore_proposal->token.c_str());
    }
}

} // namespace

void cancel_core_startup_audio(PanelControlsState& state)
{
    if (state.awaiting_start_reply || state.start_run) {
        state.awaiting_start_reply = false;
        state.restart_audio = false;
        state.start_run.reset();
        play_core_startup_cue(CoreStartupCue::stop);
    }
}

void update_panel_controls(PanelControlsState& state, PreviewSession& session)
{
    update_backup_request(state, session);
    if (auto reply = session.take_reply(state.request_id)) {
        state.request_accepted = reply->ok();
        if (std::exchange(state.awaiting_start_reply, false)) {
            const auto& revision = field(reply->result, "run_revision");
            if (reply->ok() && revision.is_number_unsigned()) {
                state.start_run = revision.get<std::uint64_t>();
            } else {
                state.restart_audio = false;
                play_core_startup_cue(reply->status == PreviewReply::Status::rejected
                                          ? CoreStartupCue::failure
                                          : CoreStartupCue::stop);
            }
        }
    }
    if (state.add_auth_nodes && starter_label().empty()) {
        state.add_auth_nodes = false;
    }
    const auto& core = field(server_snapshot(session), "core");
    if (state.start_run) {
        const auto status = string_field(core, "startup_status");
        const auto& revision = field(core, "run_revision");
        const bool waiting_for_replacement = state.restart_audio && *state.start_run > 0 &&
            revision == *state.start_run - 1 && string_field(core, "state") == "stopping";
        const bool restart_failed = state.restart_audio &&
            field(core, "restart_failed_run_revision") == *state.start_run;
        if (!session.ready()) {
            cancel_core_startup_audio(state);
        } else if (restart_failed) {
            state.start_run.reset();
            state.restart_audio = false;
            play_core_startup_cue(CoreStartupCue::failure);
        } else if (waiting_for_replacement) {
            // The old run's startup result is unrelated to this restart.
        } else if (revision != *state.start_run) {
            cancel_core_startup_audio(state);
        } else {
            state.restart_audio = false;
            if (status != "pending") {
                state.start_run.reset();
                const auto cue = status == "succeeded" ? CoreStartupCue::success
                                 : status == "failed"  ? CoreStartupCue::failure
                                                       : CoreStartupCue::stop;
                play_core_startup_cue(cue);
            }
        }
    }
    if (state.dialog != ControlsDialog::update && (state.target_version == string_field(core, "version") ||
                                                   !has_core_version(core, state.target_version))) {
        state.target_version.clear();
    }
}

void render_create_config_menu(PanelControlsState& state, const PreviewSession& session)
{
    const auto& core = field(server_snapshot(session), "core");
    const bool available = session.ready() && !state.request_id;
    if (ImGui::MenuItem("Create config", nullptr, false, available && can_edit_configs(core))) {
        state.config_name.fill('\0');
        state.add_auth_nodes = false;
        open_dialog(state, ControlsDialog::create);
    }
}

void render_config_header(PanelControlsState& state, PreviewSession& session, const Json& config,
                          int config_id, bool dirty, bool narrow, std::string_view name)
{
    constexpr char delete_label[] = "Delete config";
    const auto& style = ImGui::GetStyle();
    const float height = narrow ? 44.0f : ImGui::GetTextLineHeight();
    const ImVec2 switch_hit{narrow ? 44.0f : 50.0f, height};
    const ImVec2 switch_track = narrow ? ImVec2{38, 22} : ImVec2{44, std::min(height - 2, 22.0f)};
    const float delete_width = std::max(view::button_width(delete_label), narrow ? 44.0f : 0.0f);
    const auto start = ImGui::GetCursorScreenPos();
    const bool pending = config_action_pending(state, config_id);
    const float indicator = pending ? busy_spinner_width + style.ItemSpacing.x : 0;
    const float offset =
        ImGui::GetContentRegionAvail().x - switch_hit.x - style.ItemSpacing.x - delete_width - indicator;
    const float title_width = offset - style.ItemSpacing.x;
    if (title_width > 0) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + title_width);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            {style.FramePadding.x, (height - ImGui::GetFontSize()) / 2});
        ImGui::AlignTextToFramePadding();
        text(name);
        ImGui::PopStyleVar();
        ImGui::PopTextWrapPos();
        ImGui::SameLine();
        ImGui::SetCursorScreenPos({start.x + offset, start.y});
    } else {
        wrapped(name);
    }
    if (pending) {
        draw_busy_spinner(height);
        ImGui::SameLine();
    }

    const auto& core = field(server_snapshot(session), "core");
    const bool active = bool_field(config, "active");
    const bool in_draft_operation = draft_operation_includes(core, config_id);
    const char* unavailable = in_draft_operation
                                  ? "Finish the configuration apply or recovery before changing this config."
                              : active ? "Stop WaterWall before changing this config."
                                       : nullptr;
    const bool available = session.ready() && can_edit_configs(core) && !unavailable && !state.request_id;
    const bool enabled = bool_field(config, "enabled");
    ImGui::BeginDisabled(!available);
    if (config_enabled_switch(switch_hit, switch_track, enabled, unavailable)) {
        submit(state, session,
               {{"action", "set_core_config_enabled"}, {"id", config_id}, {"enabled", !enabled}});
        state.action_config_id = config_id;
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, theme::rgba(Color::error));
    const bool pressed_delete =
        narrow ? theme::button(delete_label, {delete_width, height}) : theme::small_button(delete_label);
    ImGui::PopStyleColor();
    if (pressed_delete) {
        state.remove_id = config_id;
        state.remove_name = config_display_name(config);
        state.remove_has_unsaved_changes = dirty;
        open_dialog(state, ControlsDialog::remove);
    }
    if (unavailable &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s",
                          in_draft_operation
                              ? "Finish the configuration apply or recovery before deleting this config."
                              : "Stop WaterWall before deleting this config.");
    }
    ImGui::EndDisabled();
}

bool config_action_pending(const PanelControlsState& state, int config_id)
{
    return state.request_id && state.action_config_id == config_id;
}

float panel_controls_height(const PreviewSession& session, float width, bool compact)
{
    return ControlsLayout(session, field(server_snapshot(session), "core"), width, compact).height();
}

void render_panel_controls(PanelControlsState& state, PreviewSession& session, float width, bool compact)
{
    const auto& server = server_snapshot(session);
    const auto& core = field(server, "core");
    const ControlsLayout layout(session, core, width, compact);
    const bool lifecycle_busy = core_transition_pending(session);
    const bool backup_pending = backup_request_pending();
    const bool disabled = !session.ready() || state.request_id.has_value() || backup_pending ||
                          panel_process_state(session) != "running";
    const bool checking_core = session.ready() && bool_field(core, "checking_updates");
    const bool checking = session.ready() && update_check_pending(server, state.updates);
    const bool busy = state.dialog == ControlsDialog::none &&
                      (checking_core || checking || lifecycle_busy || backup_pending ||
                       (state.request_id && state.action_config_id == 0));
    const float button_space = std::max(2.0f, width - ImGui::GetStyle().ItemSpacing.x);
    const float primary_width = std::floor(button_space * 2.0f / 3.0f);
    const float secondary_width = button_space - primary_width;
    ImGui::BeginGroup();
    if (layout.has_core) {
        lifecycle_group("Core", width, layout.frame_height, busy, [&](float inner) {
            if (layout.show_install()) {
                const bool install_disabled = disabled || lifecycle_busy || !supports(core, "lifecycle") || checking_core;
                if (layout.button("Install core", install_disabled, inner)) {
                    submit(state, session, {{"action", "install_core"}});
                }
                return;
            }
            const auto* start_reason = start_unavailable(state, session, core);
            const bool stop_disabled = disabled || !can_stop(core);
            lifecycle_row(inner, [&](int i, float w) {
                if (i == 0) {
                    if (lifecycle_icon_button("Start core", LifecycleIcon::play, w, layout.frame_height,
                                              disabled || start_reason != nullptr, start_reason ? start_reason : "")) {
                        open_dialog(state, ControlsDialog::start);
                    }
                } else if (i == 1) {
                    if (lifecycle_icon_button("Stop core", LifecycleIcon::pause, w, layout.frame_height, stop_disabled)) {
                        open_dialog(state, ControlsDialog::stop);
                    }
                } else if (lifecycle_icon_button("Restart core", LifecycleIcon::restart, w, layout.frame_height,
                                                 stop_disabled)) {
                    open_dialog(state, ControlsDialog::restart);
                }
            });
        });
        if (!layout.startup_error.empty()) {
            wrapped(layout.startup_error, Color::error);
        }
    }
    const auto panel_reason = panel_process_unavailable(session);
    const bool panel_disabled = disabled || !panel_reason.empty();
    lifecycle_group("Panel", width, layout.frame_height, false, [&](float inner) {
        lifecycle_row(inner, [&](int i, float w) {
            if (i == 0) {
                lifecycle_icon_button("Start panel", LifecycleIcon::play, w, layout.frame_height, true,
                    session.ready() ? "Wave is already running." : panel_start_external);
            } else if (i == 1) {
                if (lifecycle_icon_button("Stop panel", LifecycleIcon::pause, w, layout.frame_height,
                                          panel_disabled, panel_reason)) {
                    open_dialog(state, ControlsDialog::stop_panel);
                }
            } else if (lifecycle_icon_button("Restart panel", LifecycleIcon::restart, w, layout.frame_height,
                                             panel_disabled, panel_reason)) {
                open_dialog(state, ControlsDialog::restart_panel);
            }
        });
    });
    draw_core_versions(state, session, core, layout, disabled);
    if (layout.has_core) {
        ImGui::Spacing();
        const auto* backup_reason = backup_unavailable(session);
        const bool backup_disabled = disabled || backup_reason;
        const auto show_backup_reason = [&] {
            if (backup_reason &&
                ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("%s", backup_reason);
            }
        };
        if (layout.button("Backup", backup_disabled, primary_width)) {
            download_workspace_backup();
        }
        show_backup_reason();
        ImGui::SameLine();
        if (layout.button("Restore", backup_disabled, secondary_width)) {
            open_dialog(state, ControlsDialog::restore);
        }
        show_backup_reason();
    }
    if (!layout.notice.empty()) {
        wrapped(layout.notice, Color::secondary_text);
    }
    if (layout.reconnect && layout.button("Reconnect")) {
        session.start(true);
    }
    ImGui::EndGroup();

    // On a stacked page, ImGui lays out the full canvas and the browser scrolls it.
    const auto& ui = *ImGui::GetCurrentContext();
    const auto* window = ImGui::GetCurrentWindowRead();
    const auto focus = ImGui::GetIO().NavVisible && ui.NavWindow == window ? ui.NavId : 0;
    if (focus && focus != state.keyboard_focus) {
        const auto& rect = window->NavRectRel[ImGuiNavLayer_Main];
        reveal_canvas_item(window->Pos.y + rect.Min.y, window->Pos.y + rect.Max.y);
    }
    state.keyboard_focus = focus;
}

void render_panel_control_dialog(PanelControlsState& state, PreviewSession& session,
                                 std::map<int, ConfigWorkspaceState>& workspaces)
{
    const auto& core = field(server_snapshot(session), "core");
    if (state.open_dialog) {
        state.open_dialog = false;
        if (state.dialog == ControlsDialog::start) {
            for (auto& [id, workspace] : workspaces) {
                auto& nodes = workspace.nodes;
                if (!nodes.dirty || nodes.has_persistent_draft()) {
                    continue;
                }
                update_config_nodes(nodes, session);
                if (const auto* config = find_config(core, id);
                    nodes.dirty && !nodes.has_persistent_draft() && config) {
                    state.start.drafts.emplace(id, config_display_name(*config));
                }
            }
            if (state.start.drafts.empty()) {
                state.dialog = ControlsDialog::none;
                submit_start(state, session);
                return;
            }
        }
        ImGui::OpenPopup(popup_id);
    }
    switch (state.dialog) {
    case ControlsDialog::none:
        break;
    case ControlsDialog::start:
        render_start_confirmation(state, session, core, workspaces);
        break;
    case ControlsDialog::create:
        render_create(state, session, core);
        break;
    case ControlsDialog::restore:
        render_restore(state, session);
        break;
    case ControlsDialog::stop:
    case ControlsDialog::restart:
    case ControlsDialog::stop_panel:
    case ControlsDialog::restart_panel:
    case ControlsDialog::update:
    case ControlsDialog::remove:
        render_confirmation(state, session, core);
        break;
    }
}

void render_panel_update_dialog(PanelUpdateState& state, PreviewSession& session)
{
    if (const auto reply = session.take_reply(state.request_id);
        !session.ready() || (reply && !reply->ok())) {
        state.check_generation.reset();
    }
    const auto& server = server_snapshot(session);
    const auto& panel = field(server, "panel");
    const auto generation = panel_check_generation(panel);
    if (state.check_generation && !state.request_id && generation && generation != state.check_generation &&
        !bool_field(server, "checking_updates") && !bool_field(panel, "checking_updates") &&
        !bool_field(field(server, "core"), "checking_updates")) {
        state.check_generation.reset();
        if (bool_field(panel, "update_available") && string_field(panel, "update_check_error").empty()) {
            state.available_version = string_field(panel, "latest_version");
            state.open_dialog = !state.available_version.empty();
        }
    }

    if (state.open_dialog) {
        if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
            return;
        }
        ImGui::OpenPopup(panel_update_title);
        state.open_dialog = false;
    }
    if (state.available_version.empty()) {
        return;
    }
    Dialog frame(panel_update_title, 380, {{"Close"}, {build_guide_label}});
    if (!frame) {
        state.available_version.clear();
        return;
    }
    wrapped(panel_update_message(state));
    const int action = frame.footer();
    if (action == 0) {
        state.available_version.clear();
        ImGui::CloseCurrentPopup();
    } else if (action == 1) {
        if (const auto open_link = ImGui::GetPlatformIO().Platform_OpenInShellFn) {
            open_link(ImGui::GetCurrentContext(), build_guide_url);
        }
    }
}

std::string describe_panel_update_dialog(const PanelUpdateState& state)
{
    if (state.available_version.empty() || state.open_dialog) {
        return {};
    }
    return std::format("{}. {} Close. {}.", panel_update_title, panel_update_message(state),
                       build_guide_label);
}

std::string describe_panel_controls(const PanelControlsState& state, const PreviewSession& session,
                                    bool include_status)
{
    const auto& server = server_snapshot(session);
    const auto& core = field(server, "core");
    const bool checking_updates = session.ready() && update_check_pending(server, state.updates);
    std::string description;
    if (include_status) {
        description = "Panel Controls. ";
        if (core.is_object()) {
            description += core_state_label(core) + ' ';
            if (const auto error = string_field(core, "startup_error"); !error.empty()) {
                description += error;
                description += ' ';
            }
        }
        if (const auto active = string_field(core, "version"); !active.empty()) {
            const auto target =
                state.target_version.empty() ? active : std::string_view(state.target_version);
            description += std::format("{} {}. ", target_label, target);
        }
        if (field(core, "available_versions").is_array()) {
            description += checking_updates ? "Checking for updates. " : "Check for updates. ";
            description += "Change core version. ";
        }
        if (const auto updating = string_field(core, "update_target"); session.ready() && !updating.empty()) {
            description += std::format("Updating core to {}. ", updating);
        } else if (!state.target_version.empty() && string_field(core, "state") == "running") {
            description += stop_before_update;
            description += ' ';
        }
        description += "Core. Start core. Stop core. Restart core. ";
        description += std::format("Panel. Wave panel {}. Start panel. Stop panel. Restart panel. ",
                                   panel_process_state(session));
        if (!session.ready()) {
            description += panel_start_external;
            description += ' ';
        }
        const auto notice = controls_notice(core, session);
        if (!notice.empty()) {
            description += notice + ' ';
        }
        if (session.ready() && core.is_object()) {
            if (const auto* reason = backup_unavailable(session)) {
                description += reason;
                description += ' ';
            }
        }
    }
    switch (state.dialog) {
    case ControlsDialog::none:
        break;
    case ControlsDialog::start:
        description += describe_start_drafts(state.start) + ' ';
        if (!state.start.drafts.empty()) {
            description += start_saved_notice;
            description += ' ';
        }
        description += "Cancel. Start core. Save and start core. ";
        if (!state.start.error.empty()) {
            description += state.start.error + ' ';
        }
        break;
    case ControlsDialog::stop:
        description += "Confirm stop. ";
        break;
    case ControlsDialog::restart:
        description += "Confirm restart. ";
        break;
    case ControlsDialog::stop_panel:
        description += "Confirm stop panel. All panel connections and WaterWall will stop. ";
        description += panel_start_external;
        description += ' ';
        break;
    case ControlsDialog::restart_panel:
        description += "Confirm restart panel. All panel connections will close and WaterWall traffic will be interrupted. ";
        break;
    case ControlsDialog::update:
        description +=
            std::format("Confirm core version change to {}. {} ", state.target_version, update_notice);
        break;
    case ControlsDialog::create:
        description += "Create new config. ";
        if (const auto label = starter_label(); !label.empty()) {
            description += label;
            description += state.add_auth_nodes ? " checked. " : " unchecked. ";
            if (state.add_auth_nodes) {
                description += managed_starter_notice;
                description += ' ';
            }
        }
        break;
    case ControlsDialog::remove:
        description += std::format("Confirm deletion of {} and its config.json file. ", state.remove_name);
        if (state.remove_has_unsaved_changes) {
            description += std::string(unsaved_config_warning) + ' ';
        }
        break;
    case ControlsDialog::restore:
        description += "Restore backup. ";
        if (state.restore_proposal) {
            description += state.restore_proposal->summary + ' ';
            description += restore_confirm_message;
            description += ' ';
        }
        if (!state.restore_error.empty()) {
            description += state.restore_error + ' ';
        }
        break;
    }
    const bool core_busy =
        include_status && state.dialog == ControlsDialog::none &&
        (checking_updates || core_transition_pending(session) || backup_request_pending() ||
         (session.ready() && bool_field(core, "checking_updates")));
    if (core_busy || (state.action_config_id == 0 && dialog_pending(state, session))) {
        description += busy_description;
    }
    return description;
}

} // namespace wave
