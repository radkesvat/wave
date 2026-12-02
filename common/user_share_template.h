#pragma once

#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wave {

inline constexpr std::size_t user_share_variable_limit = 32;

struct UserShareVariable {
    std::string name;
    std::string value;

    bool operator==(const UserShareVariable&) const = default;
};

struct UserShareTemplate {
    std::string syntax;
    std::vector<UserShareVariable> variables;

    bool operator==(const UserShareTemplate&) const = default;
};

struct UserShareExpansion {
    std::string text;
    std::string error;
    bool uses_password = false;
};

std::optional<UserShareTemplate> read_user_share_template(const nlohmann::json& json);
nlohmann::json user_share_template_json(const UserShareTemplate& settings);
std::string validate_user_share_template(const UserShareTemplate& settings);
bool user_share_template_uses_password(const UserShareTemplate& settings);
UserShareExpansion expand_user_share_template(const UserShareTemplate& settings,
                                              std::optional<std::string_view> password, std::string_view name,
                                              std::string_view id);

} // namespace wave
