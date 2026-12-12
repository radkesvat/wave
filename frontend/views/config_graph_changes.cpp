#include "config_graph_changes.h"

#include "view_helpers.h"
#include "waterwall_node_links.h"
#include "waterwall_node_settings.h"

#include <cctype>
#include <format>
#include <map>
#include <set>
#include <string_view>

namespace wave {
namespace {

using namespace view;

std::string_view node_name(const Json& node)
{
    return string_field(node, "name");
}

std::string node_label(const Json& node)
{
    return std::format("{} “{}”", string_field(node, "type", "Node"), node_name(node));
}

std::string setting_label(std::string_view key)
{
    std::string result(key);
    std::ranges::replace(result, '-', ' ');
    std::ranges::replace(result, '_', ' ');
    if (!result.empty()) {
        result[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(result[0])));
    }
    return result;
}

template <typename Change> void changed_members(const Json& previous, const Json& next, Change&& change)
{
    std::set<std::string_view> keys;
    if (previous.is_object()) {
        for (const auto& [key, _] : previous.items()) {
            keys.insert(key);
        }
    }
    if (next.is_object()) {
        for (const auto& [key, _] : next.items()) {
            keys.insert(key);
        }
    }
    for (const auto key : keys) {
        if (previous.contains(key) != next.contains(key) ||
            field(previous, key).dump() != field(next, key).dump()) {
            change(key);
        }
    }
}

bool sensitive(std::string_view key)
{
    constexpr std::string_view hidden[] = {"pass",       "secret", "token", "key",
                                           "credential", "auth",   "uuid",  "pin"};
    return std::ranges::any_of(hidden, [&](auto term) { return key.find(term) != std::string_view::npos; });
}

std::string display_value(const Json& settings, std::string_view key, const node_settings::Field* definition)
{
    if (!definition || sensitive(key)) {
        return {};
    }
    if (!settings.contains(key)) {
        return "the default";
    }
    const auto& value = field(settings, key);
    using enum node_settings::Kind;
    switch (definition->kind) {
    case port:
    case port_list:
    case port_range:
    case integer:
    case number:
    case integer_or_boolean:
    case boolean:
    case choice:
        return node_settings::valid_value(value, *definition) && value.size() <= 16 ? value.dump()
                                                                                    : std::string{};
    case text: {
        constexpr std::string_view address_fields[] = {
            "address",        "bind-address",   "listen-address",     "local-address",
            "remote-address", "source-address", "destination-address"};
        if (std::ranges::find(address_fields, std::string_view(definition->key)) ==
            std::end(address_fields)) {
            return {};
        }
        const auto address = string_value(value);
        constexpr std::string_view address_characters =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-_:[]%*";
        return !address.empty() && address.size() <= 253 &&
                       address.find_first_not_of(address_characters) == address.npos
                   ? std::string(address)
                   : std::string{};
    }
    default:
        return {};
    }
}

struct Connection {
    std::string label;
    std::string target;
};

using Connections = std::map<std::string, Connection, std::less<>>;

Connections extract_connections(Json& node)
{
    Connections result;
    std::map<std::string_view, std::size_t> route;
    visit_node_links(node, [&](Json& container, const NodeLinkField& link, const char* key) {
        const auto target = string_field(container, key);
        const auto row = link.collection ? ++route[link.key] : 0;
        if (target.empty() || !node_link_active(container, link)) {
            return;
        }
        std::string identity = link.key;
        std::string label = link.label;
        if (row) {
            identity += std::format("/{}", row);
            label += std::format(" in route {}", row);
        }
        result.emplace(std::move(identity), Connection{std::move(label), std::string(target)});
        container.erase(key);
    });
    return result;
}

void describe_node(ConfigGraphChanges& changes, const Json& previous, const Json& next)
{
    const auto label = node_label(next);
    const auto old_type = string_field(previous, "type");
    const auto new_type = string_field(next, "type");
    if (old_type != new_type) {
        changes.runtime.push_back(
            std::format("Node “{}” changed type from {} to {}.", node_name(next), old_type, new_type));
    }
    const auto old_next = string_field(previous, "next");
    const auto new_next = string_field(next, "next");
    if (old_next != new_next) {
        const auto& next_field = field(waterwall_node(new_type), "next_field");
        const auto next_label = string_field(next_field, "label", "Next connection");
        if (new_next.empty()) {
            changes.runtime.push_back(
                std::format("{} on {} no longer points to “{}”.", next_label, label, old_next));
        } else if (old_next.empty()) {
            changes.runtime.push_back(
                std::format("{} on {} now points to “{}”.", next_label, label, new_next));
        } else {
            changes.runtime.push_back(
                std::format("{} on {} changed from “{}” to “{}”.", next_label, label, old_next, new_next));
        }
    }

    auto old_node = previous;
    auto new_node = next;
    const auto old_links = extract_connections(old_node);
    const auto new_links = extract_connections(new_node);
    for (const auto& [key, link] : new_links) {
        const auto old = old_links.find(key);
        if (old != old_links.end() && old->second.target == link.target) {
            continue;
        }
        auto line = link.label == "Fallback"
                        ? std::format("{} now sends its fallback to “{}”", label, link.target)
                        : std::format("{} now uses “{}” for {}", label, link.target, link.label);
        if (old != old_links.end()) {
            line += std::format(" (previously “{}”)", old->second.target);
        }
        changes.runtime.push_back(std::move(line) + '.');
    }
    for (const auto& [key, link] : old_links) {
        if (!new_links.contains(key)) {
            changes.runtime.push_back(
                std::format("{} removed its {} connection to “{}”.", label, link.label, link.target));
        }
    }

    const auto& old_settings = field(old_node, "settings");
    const auto& new_settings = field(new_node, "settings");
    const auto definitions = node_settings::fields(new_type);
    changed_members(old_settings, new_settings, [&](std::string_view key) {
        const auto item = std::ranges::find_if(definitions, [&](const auto& candidate) {
            return candidate.key == key || std::ranges::any_of(candidate.aliases, [&](const char* alias) {
                       return alias && alias == key;
                   });
        });
        const auto* definition = item == definitions.end() ? nullptr : &*item;
        const auto setting = definition ? std::string(definition->label) : setting_label(key);
        const auto from = display_value(old_settings, key, definition);
        const auto to = display_value(new_settings, key, definition);
        changes.runtime.push_back(
            from.empty() || to.empty()
                ? std::format("{} on {} changed.", setting, label)
                : std::format("{} on {} changed from {} to {}.", setting, label, from, to));
    });
    if (old_settings != new_settings && (!old_settings.is_object() || !new_settings.is_object()) &&
        old_settings.empty() && new_settings.empty()) {
        changes.runtime.push_back(std::format("Settings on {} changed.", label));
    }
    changed_members(previous, next, [&](std::string_view key) {
        if (key != "type" && key != "name" && key != "settings" && key != "next" && key != "panel-settings") {
            changes.runtime.push_back(std::format("{} on {} changed.", setting_label(key), label));
        }
    });

    const auto& old_layout = field(previous, "panel-settings");
    const auto& new_layout = field(next, "panel-settings");
    bool moved = false;
    bool layout_changed = false;
    changed_members(old_layout, new_layout, [&](std::string_view key) {
        if (key == "x" || key == "y") {
            moved = true;
        } else {
            layout_changed = true;
        }
    });
    if (moved) {
        ++changes.moved;
        changes.layout.push_back(std::format("{} moved on the canvas.", label));
    }
    if (layout_changed) {
        changes.layout.push_back(std::format("Canvas options for {} changed.", label));
    }
}

} // namespace

ConfigGraphChanges describe_graph_changes(const nlohmann::json& running, const nlohmann::json& draft)
{
    ConfigGraphChanges changes;
    // JSON's numeric equality can treat UINT64_MAX and -1 as the same value.
    changes.identical = running.dump() == draft.dump();
    if (changes.identical) {
        return changes;
    }
    std::map<std::string_view, const Json*> previous;
    std::set<std::string_view> remaining;
    std::vector<std::string_view> old_order;
    std::vector<std::string_view> new_order;
    for (const auto& node : array_field(running, "nodes")) {
        previous.emplace(node_name(node), &node);
    }
    for (const auto& node : array_field(draft, "nodes")) {
        const auto name = node_name(node);
        if (const auto old = previous.find(name); old != previous.end()) {
            remaining.insert(name);
            new_order.push_back(name);
            describe_node(changes, *old->second, node);
        } else {
            changes.runtime.push_back(std::format("Added {}.", node_label(node)));
        }
    }
    for (const auto& node : array_field(running, "nodes")) {
        if (remaining.contains(node_name(node))) {
            old_order.push_back(node_name(node));
        } else {
            changes.runtime.push_back(std::format("Removed {}.", node_label(node)));
        }
    }
    if (old_order != new_order) {
        changes.runtime.emplace_back("Node order changed.");
    }
    changed_members(running, draft, [&](std::string_view key) {
        if (key == "panel-settings") {
            changes.layout.emplace_back("Configuration canvas options changed.");
        } else if (key == "name") {
            changes.runtime.push_back(std::format("Configuration name changed from “{}” to “{}”.",
                                                  string_field(running, "name"), string_field(draft, "name")));
        } else if (key != "nodes") {
            changes.runtime.push_back(std::format("Configuration setting “{}” changed.", key));
        }
    });
    return changes;
}

std::string describe_node_moves(std::size_t count)
{
    return std::format("{} {} moved on the canvas.", count, count == 1 ? "node" : "nodes");
}

} // namespace wave
