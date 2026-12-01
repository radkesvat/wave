#pragma once

#include "panel_base_path.h"
#include "waterwall_schematic.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <map>
#include <optional>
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
    return valid_panel_path_segments(path) ? std::optional(lowercase_url_path(path)) : std::nullopt;
}

inline bool canonical_user_stats_user_id(std::string_view id)
{
    if (id.empty() || id.size() > 20 || id.front() == '0') {
        return false;
    }
    std::uint64_t parsed{};
    const auto end = id.data() + id.size();
    const auto result = std::from_chars(id.data(), end, parsed);
    return result.ec == std::errc{} && result.ptr == end && parsed != 0;
}

inline std::optional<std::string_view> user_stats_route_base(std::string_view path)
{
    const auto slash = path.rfind('/');
    if (slash == path.npos || !canonical_user_stats_user_id(path.substr(slash + 1))) {
        return std::nullopt;
    }
    const auto base = path.substr(0, slash);
    if (!valid_panel_path_segments(base) || base.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") != base.npos) {
        return std::nullopt;
    }
    return base;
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
    // A stats base emits only one more segment, containing a canonical account ID.
    const auto covers_account = [path](std::string_view prefix) {
        return !prefix.empty() &&
               (has_panel_prefix(path, prefix) || (has_panel_prefix(prefix, path) &&
                canonical_user_stats_user_id(prefix.substr(path.size() + 1))));
    };
    return covers_account(panel_setup_prefix) || covers_account(lowercase_url_path(panel_base));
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

inline bool user_stats_enabled(const nlohmann::json& node)
{
    return schematic_field(user_stats_settings(node), "enabled") == true;
}

inline int user_stats_port(const nlohmann::json& node)
{
    const auto& port = schematic_field(user_stats_settings(node), "port");
    if (const auto* number = port.get_ptr<const nlohmann::json::number_unsigned_t*>()) {
        return *number > 0 && *number <= UINT16_MAX ? static_cast<int>(*number) : 0;
    }
    if (const auto* number = port.get_ptr<const nlohmann::json::number_integer_t*>()) {
        return *number > 0 && *number <= UINT16_MAX ? static_cast<int>(*number) : 0;
    }
    return 0;
}

inline bool valid_user_stats_node_id(std::string_view id)
{
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == id.npos;
}

inline void set_user_stats_settings(nlohmann::json& node, bool enabled, std::string_view path,
                                    int port, std::string_view node_id)
{
    auto& settings = node["panel-settings"][user_stats_key];
    settings = {{"enabled", enabled}, {"base-path", path}};
    if (port != 0) {
        settings["port"] = port;
    }
    if (enabled) {
        settings["node-id"] = node_id;
    }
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

struct UserStatsRouteMap {
    std::map<std::pair<int, std::string>, std::string> routes;
    std::map<std::string, std::string, std::less<>> node_ids;
};

inline bool valid_user_stats_settings(const nlohmann::json& node)
{
    const auto& settings = user_stats_settings(node);
    const auto path = user_stats_base_path(node);
    const auto normalized = normalize_user_stats_base_path(path);
    const auto id = user_stats_node_id(node);
    if (schematic_field(node, "type") != auth_server_type || !settings.is_object() ||
        !schematic_field(settings, "base-path").is_string() || (!path.empty() && (!normalized || *normalized != path))) {
        return false;
    }
    if (settings.size() == 2 && !settings.contains("enabled")) {
        // Legacy paths remain as form defaults. Their old identity never activates a route.
        return !path.empty() && valid_user_stats_node_id(id);
    }
    if (!schematic_field(settings, "enabled").is_boolean()) {
        return false;
    }
    const auto port = user_stats_port(node);
    if (user_stats_enabled(node)) {
        return settings.size() == 4 && !path.empty() && port != 0 && valid_user_stats_node_id(id);
    }
    return !settings.contains("node-id") && (settings.contains("port") ? settings.size() == 3 && port != 0
                                                                      : settings.size() == 2);
}

inline std::string validate_user_stats_config(const nlohmann::json& config, std::string_view config_name,
                                              int panel_port, std::string_view panel_base, UserStatsRouteMap& seen)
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
        const auto name = std::string(schematic_text(schematic_field(node, "name")));
        const auto label = config_name.empty() ? name : std::string(config_name) + " / " + name;
        if (!valid_user_stats_settings(node)) {
            return "Invalid User Stats options on AuthenticationServer " + label + '.';
        }
        if (!user_stats_enabled(node)) {
            continue;
        }
        const auto path = user_stats_base_path(node);
        const auto port = user_stats_port(node);
        const auto route = ':' + std::to_string(port) + std::string(path);
        if (panel_port == port && reserved_user_stats_base_path(path, panel_base)) {
            return "User Stats route " + route + " overlaps the panel or setup route on that port.";
        }
        const auto endpoint = std::pair(port, std::string(path));
        if (const auto other = seen.routes.find(endpoint); other != seen.routes.end()) {
            return "User Stats route " + route + " is requested by both " + other->second + " and " + label + '.';
        }
        const auto id = user_stats_node_id(node);
        if (const auto other = seen.node_ids.find(id); other != seen.node_ids.end()) {
            return "User Stats node identity is shared by " + other->second + " and " + label + '.';
        }
        seen.routes.emplace(endpoint, label);
        seen.node_ids.emplace(id, label);
    }
    return {};
}

} // namespace wave
