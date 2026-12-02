#include "user_share_template.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <map>
#include <utility>

namespace wave {
namespace {

constexpr std::size_t text_limit = 2'048;
constexpr std::size_t name_limit = 64;

using Variables = std::map<std::string_view, std::string_view>;

bool has_control_character(std::string_view text)
{
    return std::ranges::any_of(text, [](unsigned char ch) { return ch < 0x20 || ch == 0x7f; });
}

bool valid_name(std::string_view name)
{
    return !name.empty() && name.size() <= name_limit && name.front() != ' ' && name.back() != ' ' &&
           name.find_first_of("{}\\") == name.npos && !has_control_character(name);
}

std::string collect_variables(const UserShareTemplate& settings, Variables& variables)
{
    if (settings.syntax.size() > text_limit || has_control_character(settings.syntax)) {
        return "Use a single line of up to 2,048 bytes for the QR code syntax.";
    }
    if (settings.variables.size() > user_share_variable_limit) {
        return "Use up to 32 variables.";
    }
    for (const auto& variable : settings.variables) {
        if (!valid_name(variable.name)) {
            return "Use a name of 1 to 64 bytes with no surrounding spaces, braces, or backslashes.";
        }
        if (variable.name == "password" || variable.name == "name" || variable.name == "id") {
            return "The names password, name, and id are reserved for account fields.";
        }
        if (variable.value.size() > text_limit || has_control_character(variable.value)) {
            return "Use a single line of up to 2,048 bytes for each variable value.";
        }
        if (!variables.try_emplace(variable.name, variable.value).second) {
            return "Give each variable a unique name.";
        }
    }
    return {};
}

UserShareExpansion expand(std::string_view syntax, const Variables& variables,
                          std::optional<std::string_view> password, std::string_view name,
                          std::string_view id)
{
    UserShareExpansion result;
    for (std::size_t cursor = 0; cursor < syntax.size();) {
        auto value = syntax.substr(cursor++, 1);
        const char ch = value.front();
        if (ch == '\\' && cursor < syntax.size() &&
            std::string_view("{}\\:").find(syntax[cursor]) != syntax.npos) {
            value = syntax.substr(cursor++, 1);
        } else if (ch == '{') {
            const auto end = syntax.find('}', cursor);
            if (end == syntax.npos || !valid_name(syntax.substr(cursor, end - cursor))) {
                return {{}, "Use matching braces around each variable name, such as {password}."};
            }
            const auto key = syntax.substr(cursor, end - cursor);
            cursor = end + 1;
            if (key == "password") {
                if (!password || password->empty()) {
                    return {{}, "The saved password is unavailable for this account.", true};
                }
                result.uses_password = true;
                value = *password;
            } else if (key == "name") {
                value = name;
            } else if (key == "id") {
                value = id;
            } else if (const auto variable = variables.find(key); variable != variables.end()) {
                value = variable->second;
            } else {
                return {{}, "Define a value for {" + std::string(key) + "}."};
            }
        } else if (ch == '}') {
            return {{}, "Use matching braces around each variable name, such as {password}."};
        }
        if (value.size() > text_limit - result.text.size()) {
            return {{}, "The generated link exceeds 2,048 bytes."};
        }
        result.text.append(value);
    }
    if (result.text.find_first_not_of(' ') == result.text.npos) {
        return {{}, "The generated link is empty."};
    }
    if (has_control_character(result.text)) {
        return {{}, "The generated link contains a control character."};
    }
    return result;
}

} // namespace

std::optional<UserShareTemplate> read_user_share_template(const nlohmann::json& json)
{
    if (!json.is_object() || json.size() != 2 || !json.contains("syntax") || !json.contains("variables")) {
        return std::nullopt;
    }
    const auto* syntax = json.at("syntax").get_ptr<const std::string*>();
    const auto& variables = json.at("variables");
    if (!syntax || !variables.is_array() || variables.size() > user_share_variable_limit) {
        return std::nullopt;
    }
    UserShareTemplate settings;
    settings.syntax = *syntax;
    for (const auto& variable : variables) {
        if (!variable.is_object() || variable.size() != 2 || !variable.contains("name") ||
            !variable.contains("value")) {
            return std::nullopt;
        }
        const auto* name = variable.at("name").get_ptr<const std::string*>();
        const auto* value = variable.at("value").get_ptr<const std::string*>();
        if (!name || !value) {
            return std::nullopt;
        }
        settings.variables.push_back({*name, *value});
    }
    return settings;
}

nlohmann::json user_share_template_json(const UserShareTemplate& settings)
{
    auto variables = nlohmann::json::array();
    for (const auto& variable : settings.variables) {
        variables.push_back({{"name", variable.name}, {"value", variable.value}});
    }
    return {{"syntax", settings.syntax}, {"variables", std::move(variables)}};
}

std::string validate_user_share_template(const UserShareTemplate& settings)
{
    Variables variables;
    const auto error = collect_variables(settings, variables);
    if (!error.empty() || settings.syntax.empty()) {
        return error;
    }
    return expand(settings.syntax, variables, "x", "x", "1").error;
}

bool user_share_template_uses_password(const UserShareTemplate& settings)
{
    Variables variables;
    if (!collect_variables(settings, variables).empty()) {
        return false;
    }
    return expand(settings.syntax, variables, "x", "x", "1").uses_password;
}

UserShareExpansion expand_user_share_template(const UserShareTemplate& settings,
                                              std::optional<std::string_view> password, std::string_view name,
                                              std::string_view id)
{
    Variables variables;
    auto error = collect_variables(settings, variables);
    if (!error.empty()) {
        return {{}, std::move(error)};
    }
    return expand(settings.syntax, variables, password, name, id);
}

} // namespace wave
