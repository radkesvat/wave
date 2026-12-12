#pragma once

#include "auth.h"
#include "core_settings.h"
#include "waterwall_users.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string_view>

namespace wave {

inline constexpr std::size_t max_request_bytes = 8192;

enum class ActionTarget { panel, registry, core, graph, draft, saved_users, live_users, roster, stats, share };

struct WorkspaceAction {
    std::string_view name;
    ActionTarget target;
    bool write;
    std::size_t max_bytes = max_request_bytes;
    std::optional<WaterWallUsersOperation> live_operation = std::nullopt;

    bool uses_schematic() const
    {
        return target != ActionTarget::panel && target != ActionTarget::registry && target != ActionTarget::roster;
    }

    bool changes_workspace() const
    {
        return write && target != ActionTarget::panel && target != ActionTarget::live_users;
    }
};

// Keep routing, size exceptions and stale-form checks together. Roster
// subscription frames have their own scope verification and no HTTP equivalent.
inline WorkspaceAction workspace_action(std::string_view action)
{
    using enum ActionTarget;
    using Op = WaterWallUsersOperation;
    constexpr std::size_t account = 32 * 1024;
    constexpr std::size_t live_account = account + 2048;
    constexpr WorkspaceAction actions[] = {
        {"install_core", core, true},
        {"start_core", core, true},
        {"stop_core", panel, true},
        {"restart_core", core, true},
        {"start_panel", panel, true},
        {"stop_panel", panel, true},
        {"restart_panel", panel, true},
        {"update_core", core, true},
        {"check_core_updates", panel, true},
        {"check_panel_updates", panel, true},
        {"check_updates", panel, true},
        {"apply_tls_settings", panel, true},
        {"apply_panel_port", panel, true},
        {"apply_core_settings", core, true, core_settings::max_bytes + 256},
        {"apply_session_settings", panel, true},
        {"set_core_reboot_resume", panel, true},
        {"apply_theme", panel, true},
        {"apply_donation", panel, true},
        {"create_core_config", core, true},
        {"set_core_config_enabled", registry, true},
        {"remove_core_config", registry, true},
        {"get_core_config", graph, false},
        {"save_core_config", graph, true, max_workspace_action_bytes},
        {"save_core_config_draft", draft, true, max_workspace_action_bytes},
        {"discard_core_config_draft", draft, true},
        {"preflight_core_config_draft", draft, false},
        {"apply_core_config_draft", draft, true},
        {"recover_core_config_draft", draft, true},
        {"get_config_users", saved_users, false},
        {"get_config_user", saved_users, false},
        {"get_config_user_password", saved_users, false},
        {"create_config_user", saved_users, true, account},
        {"edit_config_user", saved_users, true, account},
        {"delete_config_user", saved_users, true},
        {"reset_config_user_traffic", saved_users, true},
        {"set_config_users_enabled", saved_users, true, account},
        {"get_live_config_user_status", live_users, false, max_request_bytes, Op::status},
        {"get_live_config_users", live_users, false, max_request_bytes, Op::list},
        {"get_live_config_user", live_users, false, max_request_bytes, Op::get},
        {"create_live_config_user", live_users, true, live_account, Op::create},
        {"edit_live_config_user", live_users, true, live_account, Op::update},
        {"change_live_config_user_password", live_users, true, live_account, Op::password},
        {"users_roster_subscribe", roster, false},
        {"users_roster_unsubscribe", roster, false},
        {"users_roster_refresh", roster, false},
        {"user_stats_get_options", stats, false},
        {"user_stats_set_options", stats, true},
        {"user_stats_copy_url", stats, false},
        {"user_share_get_options", share, false},
        // Includes JSON quoting for the syntax, 32 variable names and values, and action framing.
        {"user_share_set_options", share, true, 144 * 1024},
    };
    const auto found = std::ranges::find(actions, action, &WorkspaceAction::name);
    return found == std::end(actions) ? WorkspaceAction{action, panel, false} : *found;
}

} // namespace wave
