#pragma once

#include "user_stats_config.h"

namespace wave {

inline constexpr char user_share_key[] = "user-share";

inline const nlohmann::json& user_share_settings(const nlohmann::json& node)
{
    return schematic_field(schematic_field(node, "panel-settings"), user_share_key);
}

inline bool remove_user_panel_setting(nlohmann::json& node, const char* key)
{
    const auto panel = node.find("panel-settings");
    if (panel == node.end() || !panel->is_object() || panel->erase(key) == 0) {
        return false;
    }
    if (panel->empty()) {
        node.erase(panel);
    }
    return true;
}

inline bool remove_user_share_settings(nlohmann::json& node)
{
    return remove_user_panel_setting(node, user_share_key);
}

inline bool strip_node_user_settings(nlohmann::json& node)
{
    bool changed = remove_user_panel_setting(node, user_stats_key);
    changed |= remove_user_share_settings(node);
    return changed;
}

inline bool strip_managed_user_settings(nlohmann::json& config)
{
    const auto nodes = config.find("nodes");
    if (nodes == config.end() || !nodes->is_array()) {
        return false;
    }
    bool changed = false;
    for (auto& node : *nodes) {
        changed |= strip_node_user_settings(node);
    }
    return changed;
}

} // namespace wave
