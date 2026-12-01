#include "settings_view.h"

#include "auth_session.h"
#include "browser_ui.h"
#include "dialog.h"
#include "panel_base_path.h"
#include "session_settings.h"
#include "view_helpers.h"

#include <emscripten.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <charconv>
#include <format>
#include <utility>

namespace wave {

namespace {

using namespace view;
using theme::Color;

constexpr char tls_dialog_title[] = "Apply TLS settings";
constexpr char tls_restart_notice[] = "Restart Wave to apply the saved TLS settings.";
constexpr char tls_unavailable[] = "TLS settings are unavailable on this backend.";
constexpr char port_dialog_title[] = "Change panel port";
constexpr char port_error[] = "Enter a whole number from 1 to 65535 for the panel port.";
constexpr char reboot_resume_label[] = "Resume WaterWall after reboot";
constexpr char reboot_resume_help[] = "Wave resumes WaterWall after a host reboot if you left it running. "
                                      "New installations enable this setting.";
const std::string administrator_password_help =
    std::string(new_password_requirements) +
    " Wave checks new passwords for common words and predictable patterns.";

EM_JS(bool, panel_uses_https, (), { return location.protocol === 'https:'; });

void sync_tls_settings(TlsSettingsDraft& draft, const Json& settings)
{
    draft.restart_required = bool_field(settings, "restart_required");
    if (draft.dirty || draft.request || settings == draft.source || !settings.is_object()) {
        return;
    }
    draft.enabled = bool_field(settings, "enabled");
    draft.domain = string_field(settings, "domain");
    draft.certificate_chain = string_field(settings, "certificate_chain");
    draft.private_key = string_field(settings, "private_key");
    draft.source = settings;
}

bool tls_settings_changed(const TlsSettingsDraft& draft)
{
    return draft.enabled != bool_field(draft.source, "enabled") ||
           (draft.enabled && (draft.domain != string_field(draft.source, "domain") ||
                              draft.certificate_chain != string_field(draft.source, "certificate_chain") ||
                              draft.private_key != string_field(draft.source, "private_key")));
}

bool edit_tls_field(const char* label, std::string& value, const char* hint, std::string_view help)
{
    ImGui::PushID(label);
    ImGui::TextUnformatted(label);
    help_marker(help);
    ImGui::SetNextItemWidth(-1);
    const bool changed = ImGui::InputTextWithHint("##value", hint, &value);
    ImGui::PopID();
    return changed;
}

void submit_tls_settings(TlsSettingsDraft& draft, PreviewSession& session)
{
    Json settings = {{"enabled", draft.enabled}};
    if (draft.enabled) {
        settings["domain"] = draft.domain;
        settings["certificate_chain"] = draft.certificate_chain;
        settings["private_key"] = draft.private_key;
    }
    auto request = Json{{"action", "apply_tls_settings"}, {"settings", std::move(settings)}};
    const bool activate = draft.enabled && !panel_uses_https();
    if (activate) {
        request["activate"] = true;
    }
    draft.request = session.submit(std::move(request), activate ? 0 : 5000);
}

void render_tls_settings(TlsSettingsDraft& draft, const Json& settings, bool narrow)
{
    if (!bool_field(settings, "supported")) {
        wrapped(tls_unavailable, Color::warning);
        return;
    }
    ImGui::BeginDisabled(draft.request.has_value());
    if (toggle_switch("Enable TLS", {48, std::max(26.0f, ImGui::GetFrameHeight())}, {42, 22},
                      draft.enabled)) {
        draft.enabled = !draft.enabled;
        draft.dirty = true;
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Enable TLS");
    help_marker("Enabling TLS on an HTTP panel restarts the panel listener and opens HTTPS.");

    ImGui::BeginDisabled(!draft.enabled);
    draft.dirty |= edit_tls_field("Domain", draft.domain, "panel.example.test",
                                  "Enter the lowercase DNS hostname that the certificate covers.");
    draft.dirty |= edit_tls_field("Certificate chain path", draft.certificate_chain, "",
                                  "Enter an absolute PEM path on this server. Put the server certificate "
                                  "first, followed by its intermediates.");
    draft.dirty |= edit_tls_field("Private key path", draft.private_key, "",
                                  "Enter the absolute path to the matching unencrypted PEM private key "
                                  "on this server.");
    ImGui::EndDisabled();

    const bool complete = !draft.enabled || (!draft.domain.empty() && !draft.certificate_chain.empty() &&
                                             !draft.private_key.empty());
    const bool pending_activation = draft.enabled && draft.restart_required && !panel_uses_https();
    ImGui::BeginDisabled((!tls_settings_changed(draft) && !pending_activation) || !complete);
    if (theme::button("Apply changes")) {
        ImGui::OpenPopup(tls_dialog_title);
    }
    ImGui::EndDisabled();
    if (draft.request && !ImGui::IsPopupOpen(tls_dialog_title)) {
        ImGui::SameLine();
        draw_busy_spinner(ImGui::GetFrameHeight());
    }
    if (draft.dirty) {
        if (!narrow) {
            ImGui::SameLine();
        }
        if (theme::button("Revert edits")) {
            draft.dirty = false;
            draft.source = nullptr;
            sync_tls_settings(draft, settings);
        }
    }
    ImGui::EndDisabled();
    if (draft.restart_required) {
        wrapped(tls_restart_notice, Color::secondary_text);
    }
}

void render_tls_dialog(TlsSettingsDraft& draft, PreviewSession& session)
{
    const auto reply = session.take_reply(draft.request);
    if (reply && reply->ok()) {
        draft.dirty = false;
        draft.source = nullptr;
    }
    const bool pending = draft.request.has_value();
    if (Dialog frame{
            tls_dialog_title,
            370,
            {{pending ? "Close" : "Cancel", pending}, {"Confirm apply", pending || !session.ready()}},
            {.busy = pending}};
        frame) {
        draft.confirming = true;
        if (draft.enabled && !panel_uses_https()) {
            wrapped("Wave will restart its panel listener and open HTTPS. Sign in again at the configured hostname.");
        } else if (draft.enabled) {
            wrapped("Restart Wave after saving, then reconnect over HTTPS using the configured hostname.");
        } else {
            wrapped("Restart Wave after saving, then reconnect over HTTP. Credentials and sessions will "
                    "travel without TLS.");
        }
        if (!session.ready() && !pending) {
            wrapped("The settings connection is unavailable.", Color::warning);
        }
        const int action = frame.footer();
        if (action == 0 || reply) {
            ImGui::CloseCurrentPopup();
            draft.confirming = false;
        } else if (action == 1) {
            submit_tls_settings(draft, session);
            if (!draft.request) {
                ImGui::CloseCurrentPopup();
                draft.confirming = false;
            }
        }
    }
}

void render_administrator_settings(SettingsViewState& state, AuthSession& auth)
{
    using PatternChange = SettingsViewState::PatternChange;
    if (state.administrator != auth.username()) {
        state.administrator = auth.username();
        fill(state.admin_username, state.administrator);
        state.current_password.fill('\0');
        state.new_password.fill('\0');
        state.current_pattern.reset();
        state.pattern_change = PatternChange::keep;
        state.new_pattern.reset();
    }

    const bool needs_password = !auth.password_configured();
    const auto pattern_state = auth.pattern_state();
    const bool has_pattern = pattern_state != PatternState::unavailable;
    const bool pattern_locked = pattern_state == PatternState::locked;
    ImGui::BeginDisabled(auth.pending());
    edit("Username", state.admin_username, "", 0,
         "Use up to 64 ASCII letters, digits, dots, underscores, or hyphens. Sign in with the updated "
         "username after saving.");
    if (needs_password) {
        ImGui::TextUnformatted("Current pattern");
        pattern_input("##Current pattern", state.current_pattern);
    } else {
        edit("Current password", state.current_password, "", ImGuiInputTextFlags_Password,
             "Enter the password you currently use to sign in, even when changing only the username.");
    }

    edit("New password", state.new_password, needs_password ? "Required" : "Optional",
         ImGuiInputTextFlags_Password, administrator_password_help);

    ImGui::TextUnformatted("Pattern sign-in");
    help_marker(needs_password ? "Sign in with your pattern alone. Wave allows five pattern attempts per "
                                 "minute. Set a password to add a fallback for this account. Wave will then "
                                 "lock pattern sign-in after 30 consecutive failed attempts."
                               : pattern_sign_in_help);
    if (pattern_locked) {
        wrapped("Pattern sign-in is locked. Use your password and set a pattern to re-enable it.",
                Color::warning);
    }
    const auto change_label = [&](PatternChange choice) {
        switch (choice) {
        case PatternChange::enroll:
            return pattern_locked ? "Re-enable pattern" : has_pattern ? "Replace pattern" : "Enable pattern";
        case PatternChange::remove:
            return "Remove pattern";
        default:
            return pattern_locked ? "Locked" : has_pattern ? "Enabled" : "Off";
        }
    };
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##Pattern sign-in", change_label(state.pattern_change))) {
        for (const auto choice : {PatternChange::keep, PatternChange::enroll, PatternChange::remove}) {
            if (choice == PatternChange::remove && !has_pattern) {
                continue;
            }
            const bool selected = choice == state.pattern_change;
            if (ImGui::Selectable(change_label(choice), selected) && !selected) {
                state.pattern_change = choice;
                state.new_pattern.reset();
                if (auth.action() == AuthSession::Action::update_administrator) {
                    auth.clear_error();
                }
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }

    const bool enrolling_pattern = state.pattern_change == PatternChange::enroll;
    if (enrolling_pattern) {
        render_pattern_enrollment(state.new_pattern);
    }

    const bool has_current_credential =
        needs_password ? state.current_pattern.ready() : state.current_password.front();
    const bool has_new_password = state.new_password.front();
    const bool changed = state.admin_username.data() != state.administrator || has_new_password ||
                         state.pattern_change != PatternChange::keep;
    const bool complete =
        (!needs_password || has_new_password) && (!enrolling_pattern || state.new_pattern.confirmed());
    ImGui::BeginDisabled(!state.admin_username.front() || !has_current_credential || !changed || !complete);
    if (theme::button("Save administrator")) {
        Json request{{"username", state.admin_username.data()}};
        if (needs_password) {
            request["current_pattern"] = state.current_pattern.pattern();
        } else {
            request["current_password"] = state.current_password.data();
        }
        if (has_new_password) {
            request["password"] = state.new_password.data();
        }
        if (enrolling_pattern) {
            request["pattern"] = state.new_pattern.input.pattern();
        } else if (state.pattern_change == PatternChange::remove) {
            request["pattern"] = nullptr;
        }
        auth.submit(AuthSession::Action::update_administrator, request);
        state.current_password.fill('\0');
        state.new_password.fill('\0');
        state.current_pattern.reset();
        state.new_pattern.reset();
    }
    ImGui::EndDisabled();
    if (enrolling_pattern) {
        ImGui::SameLine();
        ImGui::BeginDisabled(!state.new_pattern.can_reset());
        if (theme::button("Reset")) {
            state.new_pattern.reset();
        }
        ImGui::EndDisabled();
    }
    ImGui::EndDisabled();
    if (auth.pending() && auth.action() == AuthSession::Action::update_administrator) {
        ImGui::SameLine();
        draw_busy_spinner(ImGui::GetFrameHeight());
    }
    wrapped("Saving changes signs you out.", Color::secondary_text);
    if (auth.action() == AuthSession::Action::update_administrator && !auth.error().empty()) {
        wrapped(auth.error(), Color::error);
    }
}

std::optional<int> entered_number(std::string_view input, int maximum)
{
    const auto end = input.data() + input.size();
    int number = 0;
    const auto parsed = std::from_chars(input.data(), end, number);
    if (parsed.ec != std::errc{} || parsed.ptr != end || number < 1 || number > maximum) {
        return std::nullopt;
    }
    return number;
}

std::string expiry_error()
{
    return std::format("Enter a whole number from 1 to {} for session expiry.", max_session_expiry_days);
}

void update_session_settings(SessionSettingsDraft& draft, PreviewSession& session)
{
    bool accepted = false;
    if (auto reply = session.take_reply(draft.request)) {
        accepted = reply->ok();
    }
    const bool edited = draft.saved_days &&
                        entered_number(draft.expiry_days, max_session_expiry_days) != draft.saved_days;
    if (!accepted && (draft.request || !session.ready() || edited)) {
        return;
    }
    const auto& stored = field(field(session.data(), "settings"), "session_expiry_days");
    const int days = stored.is_number_integer() && stored >= 1 && stored <= max_session_expiry_days
                         ? stored.get<int>()
                         : default_session_expiry_days;
    if (accepted || draft.saved_days != days) {
        draft.saved_days = days;
        draft.expiry_days = std::to_string(days);
    }
}

void render_session_settings(SessionSettingsDraft& draft, PreviewSession& session)
{
    ImGui::BeginDisabled(!session.ready() || draft.request.has_value());
    ImGui::PushID("Session expiry (days)");
    ImGui::TextUnformatted("Session expiry (days)");
    static const auto help =
        std::format("Enter a whole number from 1 to {}. The default is {} days. Sessions that are already "
                    "active keep their original expiry.",
                    max_session_expiry_days, default_session_expiry_days);
    help_marker(help);
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##value", &draft.expiry_days);
    ImGui::PopID();
    const auto days = entered_number(draft.expiry_days, max_session_expiry_days);
    ImGui::BeginDisabled(!days || days == draft.saved_days);
    if (theme::button("Save session settings")) {
        draft.request =
            session.submit({{"action", "apply_session_settings"}, {"session_expiry_days", *days}}, 5000);
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (draft.request) {
        ImGui::SameLine();
        draw_busy_spinner(ImGui::GetFrameHeight());
    }
    wrapped("Applies to new sign-ins.", Color::secondary_text);
    if (!days) {
        wrapped(expiry_error(), Color::error);
    }
}

void sync_panel_port(PanelPortDraft& draft, PreviewSession& session)
{
    const auto& port = field(field(session.data(), "settings"), "panel_port");
    if (!session.ready() || draft.request || !port.is_number_integer() || port < 0 || port > 65535) {
        return;
    }
    const auto active = port.get<int>();
    if (draft.active_port != active) {
        draft.active_port = active;
        draft.input = active == 0 ? std::string{} : std::to_string(active);
    }
}

void render_panel_port(PanelPortDraft& draft, PreviewSession& session)
{
    const auto reply = session.take_reply(draft.request);
    const bool pending = draft.request.has_value();
    ImGui::BeginDisabled(!session.ready() || pending);
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##port", draft.active_port == 0 ? "Automatic" : "", &draft.input);
    const auto port = entered_number(draft.input, 65535);
    ImGui::BeginDisabled(!port || port == draft.active_port);
    if (theme::button("Save port")) {
        ImGui::OpenPopup(port_dialog_title);
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (!port && (draft.active_port != 0 || !draft.input.empty())) {
        wrapped(port_error, Color::error);
    }

    if (Dialog frame{
            port_dialog_title,
            370,
            {{"Cancel", pending}, {"Change port", pending || !session.ready() || !port}},
            {.busy = pending}};
        frame) {
        draft.confirming = true;
        if (port) {
            wrapped(std::format("Wave will open this tab on port {}. Save any open edits first.", *port));
        }
        const int action = frame.footer();
        if (action == 0 || reply) {
            ImGui::CloseCurrentPopup();
            draft.confirming = false;
        } else if (action == 1) {
            draft.request = session.submit({{"action", "apply_panel_port"}, {"port", *port}}, 0);
            if (!draft.request) {
                ImGui::CloseCurrentPopup();
                draft.confirming = false;
            }
        }
    }
}

void show_settings_connection(PreviewSession& session)
{
    if (session.status() == PreviewStatus::unavailable) {
        wrapped("Settings connection unavailable.", Color::warning);
        if (theme::button("Reconnect")) {
            session.start(true);
        }
    }
}

void render_base_path_settings(SettingsViewState& state, AuthSession& auth)
{
    if (!state.base_path) {
        state.base_path = auth.base_path();
    }
    auto& path = *state.base_path;
    ImGui::BeginDisabled(auth.pending());
    ImGui::TextUnformatted("Base path");
    help_marker("Start with a slash. Use letters, digits, hyphens, or underscores in each segment. "
                "Leave out the trailing slash.");
    ImGui::SetNextItemWidth(-1);
    const bool enter = ImGui::InputText("##base path", &path, ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemEdited() && auth.action() == AuthSession::Action::base_path) {
        auth.clear_error();
    }
    const bool valid = valid_panel_base_path(path);
    const bool can_save = !auth.pending() && valid && path != auth.base_path();
    ImGui::BeginDisabled(!can_save);
    const bool save = theme::button("Save base path");
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (can_save && (save || enter)) {
        auth.submit(AuthSession::Action::base_path, {{panel_base_path_key, path}});
    }
    if (auth.pending() && auth.action() == AuthSession::Action::base_path) {
        ImGui::SameLine();
        draw_busy_spinner(ImGui::GetFrameHeight());
    }
    wrapped("Connected Wave tabs will open the new address. Save any open edits first.",
            Color::secondary_text);
    if (!valid) {
        wrapped(base_path_format_error, Color::error);
    } else if (auth.action() == AuthSession::Action::base_path && !auth.error().empty()) {
        wrapped(auth.error(), Color::error);
    }
}

const Json& reboot_resume_snapshot(const PreviewSession& session)
{
    return field(field(field(session.data(), "server"), "core"), "reboot_resume");
}

std::string_view reboot_resume_outcome(const Json& resume)
{
    if (const auto message = string_field(resume, "message"); !message.empty()) {
        return message;
    }
    const auto status = string_field(resume, "status");
    if (status == "starting") {
        return "Wave is resuming WaterWall after the host reboot.";
    }
    if (status == "resumed") {
        return "Wave resumed WaterWall after the host reboot.";
    }
    if (status == "failed") {
        return "Wave could not resume WaterWall after the host reboot.";
    }
    if (status == "kept_stopped") {
        return "Wave kept WaterWall stopped after the host reboot.";
    }
    return {};
}

Color reboot_resume_outcome_color(const Json& resume)
{
    const auto status = string_field(resume, "status");
    if (status == "failed") {
        return Color::error;
    }
    if (status == "resumed") {
        return Color::success;
    }
    return status == "starting" ? Color::info : Color::secondary_text;
}

void render_reboot_resume(RebootResumeSettings& state, PreviewSession& session, const Json& resume,
                          bool core_request_pending)
{
    const bool enabled = bool_field(resume, "enabled");
    ImGui::BeginDisabled(!session.ready() || core_request_pending || backup_request_pending() ||
                         state.request.has_value());
    const bool toggled =
        toggle_switch(reboot_resume_label, {48, std::max(26.0f, ImGui::GetFrameHeight())}, {42, 22}, enabled);
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s", reboot_resume_help);
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    wrapped(reboot_resume_label);
    ImGui::SetItemTooltip("%s", reboot_resume_help);
    if (toggled) {
        state.error.clear();
        state.request = session.submit({{"action", "set_core_reboot_resume"}, {"enabled", !enabled}}, 5000);
        if (!state.request) {
            state.error = "The workspace connection is unavailable.";
        }
    }
    if (state.request) {
        draw_busy_spinner(ImGui::GetTextLineHeight());
        ImGui::SameLine();
        wrapped(busy_description, Color::secondary_text);
    }
    if (const auto outcome = reboot_resume_outcome(resume); !outcome.empty()) {
        wrapped(outcome, reboot_resume_outcome_color(resume));
    }
    if (!state.error.empty()) {
        wrapped(state.error, Color::error);
    }
}

void render_panel_settings(SettingsViewState& state, AuthSession& auth, PreviewSession& session, bool narrow,
                           bool core_request_pending)
{
    constexpr float min_column_width = 300;
    constexpr float max_card_width = 348;
    const float available = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const int columns = std::clamp(static_cast<int>((available + gap) / (min_column_width + gap)), 1, 4);
    const float width = std::min(max_card_width, (available - (columns - 1) * gap) / columns);
    int column_index = 0;
    const auto next_column = [&] {
        if (column_index++ % columns != 0) {
            ImGui::SameLine();
        }
    };
    const auto begin_card = [&](const char* title) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {9, 8});
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, theme::control_radius);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::rgba(Color::pane));
        ImGui::PushStyleColor(ImGuiCol_Border, theme::rgba(Color::divider));
        // Keep processing dialogs while their cards are scrolled out of view.
        const bool visible =
            ImGui::BeginChild(title, {width, 0},
                              ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened |
                                  ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysAutoResize,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);
        if (visible) {
            ImGui::PushStyleVar(ImGuiStyleVar_SeparatorTextPadding, {0, 3});
            ImGui::SeparatorText(title);
            ImGui::PopStyleVar();
        }
        return visible;
    };

    const auto& resume = reboot_resume_snapshot(session);
    const bool show_startup = field(resume, "enabled").is_boolean();
    const bool show_tls = session.status() != PreviewStatus::loading || state.tls.request.has_value();
    if (show_tls || show_startup) {
        next_column();
        ImGui::BeginGroup();
        if (show_tls) {
            if (begin_card("TLS")) {
                if (session.ready()) {
                    render_tls_settings(state.tls, field(field(session.data(), "settings"), "tls"), narrow);
                } else {
                    show_settings_connection(session);
                }
                render_tls_dialog(state.tls, session);
            }
            ImGui::EndChild();
        }
        if (show_startup) {
            if (begin_card("WaterWall startup")) {
                render_reboot_resume(state.reboot_resume, session, resume, core_request_pending);
            }
            ImGui::EndChild();
        }
        ImGui::EndGroup();
    }
    next_column();
    if (begin_card("Administrator")) {
        render_administrator_settings(state, auth);
    }
    ImGui::EndChild();
    if (state.sessions.saved_days || state.port.active_port) {
        next_column();
        ImGui::BeginGroup();
        if (state.sessions.saved_days) {
            if (begin_card("Sessions")) {
                render_session_settings(state.sessions, session);
            }
            ImGui::EndChild();
        }
        if (state.port.active_port) {
            if (begin_card("Panel port")) {
                render_panel_port(state.port, session);
            }
            ImGui::EndChild();
        }
        ImGui::EndGroup();
    }
    if (!auth.base_path().empty()) {
        next_column();
        if (begin_card("Panel base path")) {
            render_base_path_settings(state, auth);
        }
        ImGui::EndChild();
    }
}

} // namespace

void update_settings(SettingsViewState& state, PreviewSession& session)
{
    auto& resume = state.reboot_resume;
    if (auto reply = session.take_reply(resume.request); reply && !reply->ok()) {
        resume.error =
            reply->message.empty() ? "Wave did not confirm the reboot setting." : std::move(reply->message);
    }
}

void render_settings(SettingsViewState& state, AuthSession& auth, PreviewSession& session, bool narrow,
                     bool core_request_pending)
{
    update_core_settings(state.core, session);
    update_session_settings(state.sessions, session);
    sync_tls_settings(state.tls, field(field(session.data(), "settings"), "tls"));
    sync_panel_port(state.port, session);
    state.tls.confirming = false;
    state.port.confirming = false;
    if (!ImGui::BeginTabBar("Settings tabs")) {
        return;
    }
    using Tab = SettingsViewState::Tab;
    constexpr std::array tabs{std::pair{Tab::panel, "Panel"}, std::pair{Tab::core, "Core"},
                              std::pair{Tab::user_stats, "User Stats"}};
    for (const auto [tab, title] : tabs) {
        const auto flags = state.requested_tab == tab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        if (!ImGui::BeginTabItem(title, nullptr, flags)) {
            continue;
        }
        state.tab = tab;
        if (state.requested_tab == tab) {
            state.requested_tab.reset();
        }
        // Attach the top edge of the content frame to the tab bar.
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {6, 6});
        const bool visible =
            ImGui::BeginChild("Settings content", {}, ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
        ImGui::PopStyleVar();
        if (visible) {
            if (ImGui::GetScrollMaxY() > 0) {
                const auto position = ImGui::GetWindowPos();
                const auto size = ImGui::GetWindowSize();
                state.scroll_bounds = {position.x, position.y, size.x, size.y};
            }
            if (tab == Tab::panel) {
                render_panel_settings(state, auth, session, narrow, core_request_pending);
            } else if (tab == Tab::core) {
                render_core_settings(state.core, session);
            } else {
                render_user_stats_settings(state.user_stats);
            }
        }
        ImGui::EndChild();
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
}

std::string describe_settings(const SettingsViewState& state, const AuthSession& auth,
                              const PreviewSession& session)
{
    if (state.tab == SettingsViewState::Tab::core) {
        return "Core tab. " + describe_core_settings(state.core);
    }
    if (state.tab == SettingsViewState::Tab::user_stats) {
        return "User Stats tab.";
    }
    std::string description = "Panel tab. Administrator settings.";
    switch (auth.pattern_state()) {
    case PatternState::available:
        description += " Pattern sign-in enabled.";
        break;
    case PatternState::locked:
        description += " Pattern sign-in locked.";
        break;
    default:
        description += " Pattern sign-in off.";
        break;
    }
    if (!auth.password_configured()) {
        description += " Current pattern and new password required.";
    }
    if (state.pattern_change == SettingsViewState::PatternChange::enroll) {
        description += " Pattern enrollment.";
        description += ' ';
        description += state.new_pattern.description();
    }
    const auto& tls = state.tls;
    if (bool_field(tls.source, "supported")) {
        description += tls.enabled ? " TLS settings. Enable TLS on."
                                   : " TLS settings. Enable TLS off. Certificate fields locked.";
        if (tls.restart_required) {
            description += std::string(" ") + tls_restart_notice;
        }
    }
    if (tls.confirming) {
        description += std::string(" ") + tls_dialog_title + '.';
    }
    if (auth.action() == AuthSession::Action::update_administrator) {
        if (!auth.error().empty()) {
            description += ' ' + auth.error();
        }
    }
    const auto& sessions = state.sessions;
    if (sessions.saved_days) {
        description += std::format(" Session settings. Session expiry {} {}.", *sessions.saved_days,
                                   *sessions.saved_days == 1 ? "day" : "days");
        if (!entered_number(sessions.expiry_days, max_session_expiry_days)) {
            description += ' ' + expiry_error();
        }
    }
    const auto& port = state.port;
    if (port.active_port) {
        description += *port.active_port == 0 ? " Panel port. Automatic."
                                             : std::format(" Panel port. Current port {}.", *port.active_port);
        if (!entered_number(port.input, 65535) && (port.active_port != 0 || !port.input.empty())) {
            description += std::string(" ") + port_error;
        }
    }
    if (port.confirming) {
        description += std::string(" ") + port_dialog_title + '.';
    }
    if (!auth.base_path().empty()) {
        description += std::format(" Panel base path. Current path {}.", auth.base_path());
        if (state.base_path && !valid_panel_base_path(*state.base_path)) {
            description += std::string(" ") + base_path_format_error;
        } else if (auth.action() == AuthSession::Action::base_path && !auth.error().empty()) {
            description += ' ' + auth.error();
        }
    }
    const auto& resume = reboot_resume_snapshot(session);
    if (field(resume, "enabled").is_boolean()) {
        description += std::format(" WaterWall startup. {} {}. {}", reboot_resume_label,
                                   bool_field(resume, "enabled") ? "on" : "off", reboot_resume_help);
        if (const auto outcome = reboot_resume_outcome(resume); !outcome.empty()) {
            description += ' ';
            description += outcome;
        }
        if (!state.reboot_resume.error.empty()) {
            description += ' ' + state.reboot_resume.error;
        }
    }
    if (tls.request || sessions.request || port.request || state.reboot_resume.request ||
        (auth.pending() && (auth.action() == AuthSession::Action::update_administrator ||
                            auth.action() == AuthSession::Action::base_path))) {
        description += std::string(" ") + busy_description;
    }
    return description;
}

} // namespace wave
