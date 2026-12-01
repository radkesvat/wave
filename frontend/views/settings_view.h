#pragma once

#include "core_settings_view.h"
#include "pattern_enrollment.h"
#include "user_stats_settings_view.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace wave {

class AuthSession;

struct SessionSettingsDraft {
    std::optional<int> saved_days;
    std::string expiry_days;
    std::optional<std::uint64_t> request;
};

struct TlsSettingsDraft {
    nlohmann::json source;
    std::string domain;
    std::string certificate_chain;
    std::string private_key;
    bool enabled = false;
    bool dirty = false;
    bool restart_required = false;
    bool confirming = false;
    std::optional<std::uint64_t> request;
};

struct PanelPortDraft {
    std::optional<int> active_port;
    std::string input;
    std::optional<std::uint64_t> request;
    bool confirming = false;
};

struct RebootResumeSettings {
    std::optional<std::uint64_t> request;
    std::string error;
};

struct SettingsViewState {
    enum class Tab {
        panel,
        core,
        user_stats
    };

    enum class PatternChange {
        keep,
        enroll,
        remove
    };

    Tab tab = Tab::panel;
    std::optional<Tab> requested_tab;
    CanvasViewport scroll_bounds{};
    CoreSettingsDraft core;
    UserStatsSettings user_stats;
    SessionSettingsDraft sessions;
    TlsSettingsDraft tls;
    PanelPortDraft port;
    RebootResumeSettings reboot_resume;
    std::optional<std::string> base_path;
    std::string administrator;
    std::array<char, 65> admin_username{};
    std::array<char, 257> current_password{};
    std::array<char, 257> new_password{};
    view::PatternInput current_pattern;
    PatternChange pattern_change = PatternChange::keep;
    view::PatternEnrollment new_pattern;
};

void update_settings(SettingsViewState& state, PreviewSession& session);
void render_settings(SettingsViewState& state, AuthSession& auth, PreviewSession& session, bool narrow,
                     bool core_request_pending);
std::string describe_settings(const SettingsViewState& state, const AuthSession& auth,
                              const PreviewSession& session);

} // namespace wave
