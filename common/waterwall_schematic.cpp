#include "waterwall_schematic.h"

#include "bundled_waterwall_schematic.h"
#include "core_settings.h"
#include "schematic_rules.h"
#include "schematic_users_ui.h"
#include "waterwall_node_links.h"
#include "waterwall_node_settings.h"

#include <array>
#include <cmath>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <vector>

namespace wave {

struct WaterWallSchematic {
    struct Node {
        std::vector<node_settings::Field> fields;
        std::vector<NodeLinkField> links;
        bool legacy = false;
    };

    explicit WaterWallSchematic(nlohmann::json document) : data(std::move(document))
    {
    }

    nlohmann::json data;
    std::vector<std::string_view> types;
    std::map<std::string_view, Node> nodes;
    // Field choices must outlive the forms that read spans into them.
    std::deque<std::vector<const char*>> choice_lists;
};

namespace {

using Json = nlohmann::json;
using node_settings::Field;
using node_settings::Kind;

std::shared_ptr<const WaterWallSchematic> active;

void require(bool valid, std::string_view message)
{
    if (!valid) {
        throw std::runtime_error(std::string(message));
    }
}

const char* text(const Json& item)
{
    const auto* value = item.get_ptr<const std::string*>();
    require(value && value->find('\0') == std::string::npos, "Expected a string without NUL characters.");
    return value->c_str();
}

const char* optional_text(const Json& object, const char* key, const char* fallback = nullptr)
{
    const auto value = object.find(key);
    return value == object.end() ? fallback : text(*value);
}

std::array<const char*, 2> aliases(const Json& item)
{
    std::array<const char*, 2> result{};
    if (const auto list = item.find("aliases"); list != item.end()) {
        require(list->is_array() && list->size() <= result.size(), "Expected up to two aliases.");
        std::ranges::transform(*list, result.begin(), text);
    }
    return result;
}

Kind field_kind(std::string_view name)
{
    constexpr std::array kinds{
        "text",
        "boolean",
        "integer",
        "number",
        "choice",
        "string_list",
        "object",
        "object_list",
        "array",
        "text_or_list",
        "integer_or_boolean",
        "port",
        "port_list",
        "port_range",
        "json",
        "node_target",
    };
    const auto found = std::ranges::find(kinds, name);
    require(found != kinds.end(), "Unsupported node field kind.");
    return static_cast<Kind>(found - kinds.begin());
}

const Json& bundled_nodes_for_fields(const Json& document)
{
    static const auto bundled = Json::parse(bundled_waterwall_schematic_json);
    static const Json empty;
    return document.at("version") == bundled.at("version") &&
                   schematic_field(document, "source") == bundled.at("source")
               ? bundled.at("nodes")
               : empty;
}

const Json& matching_field(const Json& fields, const Json& item)
{
    for (const auto& candidate : fields) {
        if (candidate.at("key") == item.at("key") && candidate.at("kind") == item.at("kind")) {
            return candidate;
        }
    }
    static const Json empty;
    return empty;
}

bool valid_default(const Field& field, const Json& value)
{
    if (field.required) {
        return false;
    }
    switch (field.kind) {
    case Kind::boolean:
        return value.is_boolean();
    case Kind::choice:
        return node_settings::detail::choice_value(value, field);
    case Kind::port:
        return std::ranges::any_of(field.choices, [&](const char* option) { return value == option; });
    default:
        return false;
    }
}

void load_choice_aliases(WaterWallSchematic& source, Field& field, const Json& item, const Json& reference)
{
    const bool explicit_groups = item.contains("choice_aliases");
    const auto& groups = schematic_field(explicit_groups ? item : reference, "choice_aliases");
    if (!explicit_groups && groups.is_null()) {
        return;
    }
    require(groups.is_object(), "Expected an object of choice alias groups.");
    require(groups.empty() || field.kind == Kind::choice || field.kind == Kind::text || field.kind == Kind::port,
            "Choice aliases require a choice, text, or port field.");
    const auto accepted = [&](std::string_view name) {
        return std::ranges::any_of(field.choices, [&](const char* choice) { return name == choice; });
    };
    const auto current = [&](std::string_view name) {
        return !std::ranges::any_of(field.legacy_choices, [&](const char* choice) {
            return node_settings::detail::equal_choice(field, name, choice);
        });
    };
    std::vector<std::string_view> grouped_values;
    for (const auto& [canonical, aliases] : groups.items()) {
        require(!canonical.empty() && canonical.find('\0') == std::string::npos,
                "Choice alias groups need a nonempty canonical choice.");
        require(aliases.is_array() && !aliases.empty(), "Expected a nonempty array of choice aliases.");
        std::vector<const char*> names;
        std::set<std::string_view> spellings{canonical};
        bool available = accepted(canonical) && current(canonical);
        for (const auto& alias : aliases) {
            const auto* name = text(alias);
            require(*name && spellings.insert(name).second, "Choice aliases must be nonempty and distinct.");
            available = available && accepted(name) && current(name);
            names.push_back(name);
        }
        if (!available && !explicit_groups) {
            // Old caches can narrow the choices. Inherit only complete, current groups.
            continue;
        }
        require(available, "Choice aliases must reference accepted, non-legacy choices.");
        for (const auto spelling : spellings) {
            require(!std::ranges::any_of(grouped_values, [&](std::string_view previous) {
                        return node_settings::detail::equal_choice(field, spelling, previous);
                    }),
                    "Choice alias groups must not overlap.");
        }
        grouped_values.insert(grouped_values.end(), spellings.begin(), spellings.end());
        auto& stored = source.choice_lists.emplace_back(std::move(names));
        field.choice_aliases.push_back({canonical.c_str(), stored});
    }
}

std::vector<Field> fields(WaterWallSchematic& source, const Json& definitions, const Json& reference_fields,
                          unsigned depth = 0)
{
    require(definitions.is_array() && depth < 16, "Invalid node field list.");
    std::vector<Field> result;
    for (const auto& item : definitions) {
        Field field{
            .key = text(item.at("key")),
            .label = text(item.at("label")),
            .kind = field_kind(text(item.at("kind"))),
            .hint = optional_text(item, "hint", ""),
            .required = item.value("required", false),
            .aliases = aliases(item),
            .nullable = item.value("nullable", false),
            .case_insensitive = item.value("case_insensitive", false),
            .allow_random_port = item.value("allow_random_port", false),
            .string_alias_fallback = item.value("string_alias_fallback", false),
        };
        require(*field.key && *field.label, "Node field keys and labels must be nonempty.");
        field.minimum = item.value("minimum", field.minimum);
        field.maximum = item.value("maximum", field.maximum);
        require(std::isfinite(field.minimum) && std::isfinite(field.maximum) &&
                    field.minimum <= field.maximum,
                "Invalid node field bounds.");
        const auto& reference = matching_field(reference_fields, item);
        const auto load_choices = [&](const Json& choices) -> std::span<const char* const> {
            require(choices.is_array(), "Expected an array of field choices.");
            auto& values = source.choice_lists.emplace_back();
            std::ranges::transform(choices, std::back_inserter(values), text);
            return values;
        };
        if (const auto choices = item.find("choices"); choices != item.end()) {
            field.choices = load_choices(*choices);
        } else if (field.kind == Kind::text && schematic_field(reference, "choices").is_array()) {
            // Older caches of the bundled release omit these optional shortcuts.
            field.choices = load_choices(reference.at("choices"));
        }
        require(field.kind != Kind::choice || !field.choices.empty(),
                "A choice field must define at least one string option.");
        field.legacy = item.value("legacy", schematic_field(reference, "legacy") == true);
        const auto legacy_options = [&](const char* key, std::span<const char* const> accepted) {
            const bool explicit_options = item.contains(key);
            const auto& options = schematic_field(explicit_options ? item : reference, key);
            if (!explicit_options && options.is_null()) {
                return std::span<const char* const>{};
            }
            require(options.is_array(), "Expected an array of legacy options.");
            auto& values = source.choice_lists.emplace_back();
            for (const auto& option : options) {
                const auto* name = text(option);
                const bool present = std::ranges::any_of(accepted, [&](const char* candidate) {
                    return candidate && std::string_view(candidate) == name;
                });
                require(present || !explicit_options, "Legacy options must be accepted choices or aliases.");
                if (present) {
                    values.push_back(name);
                }
            }
            return std::span<const char* const>{values};
        };
        field.legacy_choices = legacy_options("legacy_choices", field.choices);
        field.legacy_aliases = legacy_options("legacy_aliases", field.aliases);
        load_choice_aliases(source, field, item, reference);
        if (const auto fallback = item.find("default"); fallback != item.end()) {
            require(valid_default(field, *fallback),
                    "Invalid default for node field " + std::string(field.key) + '.');
            field.default_value = &*fallback;
        } else if (const auto& bundled_default = schematic_field(reference, "default");
                   valid_default(field, bundled_default)) {
            // Older caches omit this metadata. Keep the received JSON intact for snapshot comparisons.
            field.default_value = &bundled_default;
        }
        if (const auto children = item.find("children"); children != item.end()) {
            field.children = fields(source, *children, schematic_field(reference, "children"), depth + 1);
        }
        result.push_back(std::move(field));
    }
    return result;
}

void retain_endpoint_fields(std::string_view type, std::vector<Field>& fields)
{
    constexpr std::array<std::string_view, 6> endpoint_types{
        "TcpListener", "UdpListener", "TcpUdpListener", "TcpConnector", "UdpConnector", "TcpUdpConnector"};
    if (std::ranges::find(endpoint_types, type) == endpoint_types.end()) {
        return;
    }
    // Wave keeps essential endpoint controls current, including when an older cached
    // schematic follows upstream wording that calls the single-destination form legacy.
    for (auto& field : fields) {
        const std::string_view key = field.key;
        if (key == "address" || key == "port" || key == "port-range") {
            field.legacy = false;
        } else if (key == "addresses" && field.kind == Kind::object_list) {
            for (auto& child : field.children) {
                const std::string_view child_key = child.key;
                if (child_key == "address" || child_key == "port") {
                    child.legacy = false;
                }
            }
        }
    }
}

std::vector<NodeLinkField> links(const Json& definitions, const Json& nodes)
{
    require(definitions.is_array(), "Invalid node link list.");
    std::vector<NodeLinkField> result;
    for (const auto& item : definitions) {
        const auto kind = schematic_text(item.at("kind"));
        const auto activation = schematic_text(schematic_field(item, "activation_kind"));
        require((kind == "branch" || kind == "reference") &&
                    (activation.empty() || activation == "true" || activation == "string"),
                "Unsupported node link kind or activation.");
        const auto* target = optional_text(item, "target_type");
        require(!target || nodes.contains(target), "A link references an unregistered node type.");
        result.push_back({
            .key = text(item.at("key")),
            .label = text(item.at("label")),
            .kind = kind == "branch" ? NodeLinkKind::branch : NodeLinkKind::reference,
            .target_type = target,
            .collection = optional_text(item, "collection"),
            .object = optional_text(item, "object"),
            .aliases = aliases(item),
            .string_alias_fallback = item.value("string_alias_fallback", false),
            .target_missing_setting = optional_text(item, "target_missing_setting"),
            .activation_setting = optional_text(item, "activation_setting"),
            .activation_is_boolean = activation == "true",
            .hint = optional_text(item, "hint", ""),
        });
    }
    return result;
}

void validate_ports(const Json& ports)
{
    for (const char* key : {"previous", "next", "dual_ended"}) {
        require(ports.at(key).is_boolean(), "Expected a Boolean node port capability.");
    }
    if (const auto excluded = ports.find("next_excluded_by"); excluded != ports.end()) {
        require(excluded->is_array() &&
                    std::ranges::all_of(*excluded,
                                        [](const Json& value) { return value.is_string() && *text(value); }),
                "Invalid next exclusion settings.");
    }
}

bool string_list(const Json& items)
{
    return items.is_array() &&
           std::ranges::all_of(items, [](const Json& value) { return value.is_string() && *text(value); });
}

void validate_metadata(const Json& document)
{
    const auto& ui = document.at("ui");
    require(ui.is_object(), "Invalid user editor metadata.");
    if (auto error = validate_schematic_users_ui(schematic_field(ui, "users")); !error.empty()) {
        throw std::runtime_error(std::move(error));
    }
    const auto& config = document.at("config");
    require(config.is_object() && string_list(config.at("version_keys")), "Invalid config version keys.");
    const auto& importer = config.at("import");
    require(importer.at("line_comments").is_boolean(), "Invalid config import metadata.");
    optional_text(importer, "variables_key");
    optional_text(importer, "commit_key");
    optional_text(importer, "confirm_notice");
    const auto& logs = document.at("runtime").at("logs");
    const auto& sources = logs.at("sources");
    require(sources.is_array(), "Expected a list of log sources.");
    std::set<std::string_view> names{"panel"};
    for (const auto& source : sources) {
        const auto* name = text(source.at("name"));
        require(*name && *text(source.at("label")) && names.insert(name).second, "Invalid log source.");
    }
}

} // namespace

bool valid_waterwall_version(std::string_view version)
{
    for (int component = 0; component < 3; ++component) {
        const auto dot = version.find('.');
        const auto number = version.substr(0, dot);
        if (number.empty() || number.size() > 6 || (number.size() > 1 && number.front() == '0') ||
            !std::ranges::all_of(number, [](char ch) { return ch >= '0' && ch <= '9'; })) {
            return false;
        }
        if (dot == std::string_view::npos) {
            return component == 2;
        }
        version.remove_prefix(dot + 1);
    }
    return false;
}

std::shared_ptr<const WaterWallSchematic> prepare_waterwall_schematic(Json document)
{
    require(document.at("schema_version").is_number_integer() && document.at("schema_version") == 1,
            "Unsupported schematic format.");
    require(valid_waterwall_version(text(document.at("version"))), "Invalid WaterWall release version.");
    require(core_settings::valid_schematic(document.at("core_settings")),
            "Invalid core settings schematic.");
    validate_metadata(document);
    auto next = std::make_shared<WaterWallSchematic>(std::move(document));
    const auto& definitions = next->data.at("nodes");
    const auto& reference_nodes = bundled_nodes_for_fields(next->data);
    require(definitions.is_object() && !definitions.empty(), "Expected a nonempty object of node types.");
    for (const auto& [name, definition] : definitions.items()) {
        require(!name.empty() && name.size() <= 128 && name.find('\0') == std::string::npos,
                "Invalid node type name.");
        try {
            validate_ports(definition.at("ports"));
            require(schematic_rules::valid(definition.at("rules")), "Invalid node setting rules.");
            require(schematic_rules::valid(definition.at("graph_rules")), "Invalid graph rules.");
            if (definition.value("user_database", false)) {
                require(*text(definition.at("database_key")), "Missing user database key.");
                const auto& controls =
                    schematic_field(schematic_field(next->data.at("ui"), "users"), "fields");
                require(controls.contains("id") && controls.contains("password"),
                        "The user database editor requires ID and password controls.");
                if (const auto defaults = definition.find("database_defaults");
                    defaults != definition.end()) {
                    require(defaults->is_object(), "Expected an object of user database defaults.");
                }
            }
            if (const auto next_field = definition.find("next_field"); next_field != definition.end()) {
                require(next_field->is_object(), "Invalid next field definition.");
                optional_text(*next_field, "label");
                optional_text(*next_field, "hint");
            }
            const auto& reference_node = schematic_field(reference_nodes, name);
            const bool legacy = definition.value("legacy", schematic_field(reference_node, "legacy") == true);
            if (!legacy) {
                next->types.push_back(name);
            }
            const auto& reference = schematic_field(reference_node, "fields");
            auto node_fields = fields(*next, definition.at("fields"), reference);
            if (!legacy) {
                retain_endpoint_fields(name, node_fields);
            }
            next->nodes.emplace(name,
                                WaterWallSchematic::Node{std::move(node_fields),
                                                         links(definition.at("links"), definitions), legacy});
        } catch (const std::exception& error) {
            throw std::runtime_error(name + ": " + error.what());
        }
    }
    return next;
}

void activate_waterwall_schematic(std::shared_ptr<const WaterWallSchematic> schematic) noexcept
{
    active = std::move(schematic);
}

const Json& waterwall_schematic(const WaterWallSchematic& schematic)
{
    return schematic.data;
}

std::string set_waterwall_schematic(Json document)
{
    try {
        activate_waterwall_schematic(prepare_waterwall_schematic(std::move(document)));
        return {};
    } catch (const std::exception& error) {
        return error.what();
    }
}

void clear_waterwall_schematic()
{
    active.reset();
}

const Json& waterwall_schematic()
{
    static const Json empty = Json::object();
    return active ? active->data : empty;
}

std::string_view waterwall_version()
{
    return schematic_text(schematic_field(waterwall_schematic(), "version"));
}

std::string_view users_starter_management_slot(const Json& schematic)
{
    if (schematic_field(schematic_field(schematic, "runtime"), "users_protocol") != "auth-json-and-api-v1") {
        return {};
    }
    const auto& starter = schematic_field(schematic_field(schematic, "config"), "users_starter");
    return schematic_text(schematic_field(starter, "management_operations_slot"));
}

std::span<const std::string_view> waterwall_node_types()
{
    return active ? std::span<const std::string_view>{active->types} : std::span<const std::string_view>{};
}

const Json& waterwall_node(std::string_view type)
{
    return schematic_field(schematic_field(waterwall_schematic(), "nodes"), type);
}

bool waterwall_node_is_legacy(std::string_view type)
{
    if (active) {
        if (const auto node = active->nodes.find(type); node != active->nodes.end()) {
            return node->second.legacy;
        }
    }
    return false;
}

std::span<const NodeLinkField> node_link_fields(std::string_view type)
{
    return active ? node_link_fields(*active, type) : std::span<const NodeLinkField>{};
}

std::span<const NodeLinkField> node_link_fields(const WaterWallSchematic& schematic, std::string_view type)
{
    if (const auto node = schematic.nodes.find(type); node != schematic.nodes.end()) {
        return node->second.links;
    }
    return {};
}

bool allows_node_previous(std::string_view type)
{
    return node_allows_previous(waterwall_node(type));
}

bool allows_node_next(std::string_view type, const Json& settings)
{
    return node_allows_next(waterwall_node(type), settings);
}

bool node_allows_previous(const Json& definition)
{
    return schematic_field(schematic_field(definition, "ports"), "previous") != false;
}

bool node_allows_next(const Json& definition, const Json& settings)
{
    const auto& ports = schematic_field(definition, "ports");
    if (schematic_field(ports, "next") == false) {
        return false;
    }
    return std::ranges::none_of(schematic_field(ports, "next_excluded_by"),
                                [&](const Json& key) { return settings.contains(schematic_text(key)); });
}

namespace node_settings {

std::span<const Field> fields(std::string_view type)
{
    if (active) {
        if (const auto node = active->nodes.find(type); node != active->nodes.end()) {
            return node->second.fields;
        }
    }
    return {};
}

std::string validate(std::string_view type, const Json& settings)
{
    if (!settings.is_object()) {
        return "Node settings must be a JSON object.";
    }
    if (auto issue = detail::validate_fields(fields(type), settings); !issue.empty()) {
        return issue;
    }
    return schematic_rules::validate(schematic_field(waterwall_node(type), "rules"), settings);
}

} // namespace node_settings
} // namespace wave
