#pragma once

#include "panel_base_path.h"
#include "waterwall_schematic.h"

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace wave {

inline constexpr char user_stats_key[] = "user-stats";
inline constexpr std::string_view auth_server_type = "AuthenticationServer";

inline std::string lowercase_url_path(std::string_view path)
{
    std::string lower(path);
    std::ranges::transform(lower, lower.begin(), [](char ch) {
        return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch;
    });
    return lower;
}

inline std::optional<std::string> normalize_user_stats_base_path(std::string_view path)
{
    if (path.ends_with('/')) {
        path.remove_suffix(1);
    }
    if (path.size() > max_panel_base_path_bytes) {
        return std::nullopt;
    }
    auto normalized = lowercase_url_path(path);
    return valid_panel_base_path(normalized) ? std::optional(std::move(normalized)) : std::nullopt;
}

inline bool user_stats_paths_overlap(std::string_view first, std::string_view second)
{
    if (first.empty() || second.empty()) {
        return false;
    }
    const auto left = lowercase_url_path(first);
    const auto right = lowercase_url_path(second);
    return has_panel_prefix(left, right) || has_panel_prefix(right, left);
}

inline bool reserved_panel_route_path(std::string_view normalized_path)
{
    // Panel route suffixes are registered under a dynamic prefix. A reserved
    // segment can therefore occur anywhere in the request path.
    constexpr std::string_view reserved_segments[] = {
        "/panel", panel_setup_prefix, "/api", "/ws", "/metrics", "/setup", "/sign-in", "/base-path",
        "/assets", "/terminal", "/json-editor", "/licenses", "/index.html", "/index.js", "/index.wasm",
        "/console.js", "/json-editor.js",
    };
    for (auto start = normalized_path.find('/'); start != normalized_path.npos;) {
        const auto end = normalized_path.find('/', start + 1);
        const auto segment = normalized_path.substr(start, end - start);
        if (std::ranges::find(reserved_segments, segment) != std::end(reserved_segments)) {
            return true;
        }
        start = end;
    }
    return false;
}

inline bool reserved_user_stats_base_path(std::string_view path, std::string_view panel_base)
{
    return path == "/" || user_stats_paths_overlap(path, panel_base) ||
           reserved_panel_route_path(lowercase_url_path(path));
}

inline const nlohmann::json& user_stats_settings(const nlohmann::json& node)
{
    return schematic_field(schematic_field(node, "panel-settings"), user_stats_key);
}

inline std::string_view user_stats_base_path(const nlohmann::json& node)
{
    return schematic_text(schematic_field(user_stats_settings(node), "base-path"));
}

inline std::string_view user_stats_node_id(const nlohmann::json& node)
{
    return schematic_text(schematic_field(user_stats_settings(node), "node-id"));
}

inline bool valid_user_stats_node_id(std::string_view id)
{
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == id.npos;
}

inline void set_user_stats_settings(nlohmann::json& node, std::string_view path, std::string_view node_id)
{
    node["panel-settings"][user_stats_key] = {{"base-path", path}, {"node-id", node_id}};
}

inline bool remove_user_stats_settings(nlohmann::json& node)
{
    const auto panel = node.find("panel-settings");
    if (panel == node.end() || !panel->is_object() || panel->erase(user_stats_key) == 0) {
        return false;
    }
    if (panel->empty()) {
        node.erase(panel);
    }
    return true;
}

inline bool strip_user_stats_settings(nlohmann::json& config)
{
    const auto nodes = config.find("nodes");
    if (nodes == config.end() || !nodes->is_array()) {
        return false;
    }
    bool changed = false;
    for (auto& node : *nodes) {
        changed |= remove_user_stats_settings(node);
    }
    return changed;
}

struct UserStatsPaths {
    std::set<std::string, std::less<>> paths;
    std::set<std::string, std::less<>> node_ids;

    bool overlaps(std::string_view path) const
    {
        for (auto end = path.size(); end != 0 && end != path.npos; end = path.rfind('/', end - 1)) {
            if (paths.contains(path.substr(0, end))) {
                return true;
            }
        }
        const auto prefix = std::string(path) + '/';
        const auto descendant = paths.lower_bound(prefix);
        return descendant != paths.end() && descendant->starts_with(prefix);
    }
};

inline std::string validate_user_stats_config(const nlohmann::json& config, std::string_view panel_base,
                                              UserStatsPaths& seen)
{
    const auto& nodes = schematic_field(config, "nodes");
    if (!nodes.is_array()) {
        return {};
    }
    for (const auto& node : nodes) {
        const auto& panel = schematic_field(node, "panel-settings");
        if (!panel.contains(user_stats_key)) {
            continue;
        }
        const auto& settings = user_stats_settings(node);
        const auto path = user_stats_base_path(node);
        const auto id = user_stats_node_id(node);
        const auto normalized = normalize_user_stats_base_path(path);
        if (schematic_field(node, "type") != auth_server_type || !settings.is_object() || settings.size() != 2 ||
            !normalized || *normalized != path || !valid_user_stats_node_id(id)) {
            return "A config contains invalid User Stats settings.";
        }
        if (reserved_user_stats_base_path(path, panel_base)) {
            return "That User Stats path overlaps a reserved route.";
        }
        if (seen.overlaps(path) || !seen.node_ids.emplace(id).second) {
            return "That User Stats path or node identity overlaps another AuthenticationServer.";
        }
        seen.paths.emplace(path);
    }
    return {};
}

} // namespace wave
