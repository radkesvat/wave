#pragma once

#include "user_stats_config.h"

namespace wave {

inline constexpr char user_share_key[] = "user-share";

inline const nlohmann::json& user_share_settings(const nlohmann::json& node)
{
    return schematic_field(schematic_field(node, "panel-settings"), user_share_key);
}

inline bool remove_user_share_settings(nlohmann::json& node)
{
    const auto panel = node.find("panel-settings");
    if (panel == node.end() || !panel->is_object() || panel->erase(user_share_key) == 0) {
        return false;
    }
    if (panel->empty()) {
        node.erase(panel);
    }
    return true;
}

inline bool strip_managed_user_settings(nlohmann::json& config)
{
    const auto nodes = config.find("nodes");
    if (nodes == config.end() || !nodes->is_array()) {
        return false;
    }
    bool changed = false;
    for (auto& node : *nodes) {
        changed |= remove_user_stats_settings(node);
        changed |= remove_user_share_settings(node);
    }
    return changed;
}

} // namespace wave
