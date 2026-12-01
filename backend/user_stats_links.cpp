#include "user_stats_links.h"

#include "panel_settings.h"
#include "waterwall_users.h"

#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <array>
#include <nlohmann/json.hpp>

#include <charconv>
#include <stdexcept>
#include <utility>

namespace wave {
namespace {

using Json = nlohmann::json;
constexpr std::size_t mac_size = 64;

std::string hex(const unsigned char* bytes, std::size_t size)
{
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        result += digits[bytes[i] >> 4];
        result += digits[bytes[i] & 15];
    }
    return result;
}

template <std::size_t Size>
std::string random_hex()
{
    std::array<unsigned char, Size> bytes{};
    if (RAND_bytes(bytes.data(), bytes.size()) != 1) {
        throw std::runtime_error("Could not generate User Stats link material.");
    }
    return hex(bytes.data(), bytes.size());
}

bool valid_hex(std::string_view value, std::size_t size)
{
    return value.size() == size && value.find_first_not_of("0123456789abcdef") == value.npos;
}

std::string_view field(const Json& value, std::string_view key)
{
    const auto item = value.find(key);
    const auto* string = item == value.end() ? nullptr : item->get_ptr<const std::string*>();
    return string ? std::string_view(*string) : std::string_view{};
}

std::string signature(std::string_view key, const Json& fields)
{
    const auto message = fields.dump();
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    if (!HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
              reinterpret_cast<const unsigned char*>(message.data()), message.size(), digest.data(), &size)) {
        throw std::runtime_error("Could not authenticate a User Stats link.");
    }
    return hex(digest.data(), size);
}

std::string link_signature(std::string_view key, const UserStatsScope& scope, const UserStatsAccount& account)
{
    return signature(key, Json::array({"wave/user-stats/link/v2", scope.node_id, scope.config,
                                      scope.database, account.id, account.created_at}));
}

} // namespace

std::string new_user_stats_id()
{
    return random_hex<16>();
}

std::string new_user_stats_key()
{
    return random_hex<32>();
}

std::optional<UserStatsAccount> user_stats_account(const Json& account)
{
    const auto id = field(account, "id");
    const auto time = account.find("time");
    const auto created_at = time == account.end() ? std::string_view{} : field(*time, "created-at-ms");
    if (!valid_waterwall_user_id(id) || !valid_waterwall_user_id(created_at)) {
        return std::nullopt;
    }
    return UserStatsAccount{std::string(id), std::string(created_at)};
}

UserStatsLinks::UserStatsLinks(PanelDatabase& database) : database_(database) {}

void UserStatsLinks::initialize(bool enable)
{
    workspace_restored(database_.prepare_user_stats_key(enable));
}

void UserStatsLinks::workspace_restored(std::string_view key)
{
    if (!key.empty() && !valid_hex(key, mac_size)) {
        throw std::runtime_error("The User Stats signing key in wave-db.json is invalid.");
    }
    std::string decoded;
    for (std::size_t i = 0; i < key.size(); i += 2) {
        unsigned int byte = 0;
        std::from_chars(key.data() + i, key.data() + i + 2, byte, 16);
        decoded += static_cast<char>(byte);
    }
    if (decoded != key_) {
        key_ = std::move(decoded);
        ++revision_;
    }
}

std::string UserStatsLinks::issue(const UserStatsScope& scope, const UserStatsAccount& account) const
{
    if (!available()) {
        throw std::runtime_error("The User Stats signing key is unavailable.");
    }
    return "v2." + account.created_at + '.' + link_signature(key_, scope, account);
}

std::optional<UserStatsAccount> UserStatsLinks::authenticate(const UserStatsScope& scope, std::string_view id,
                                                             std::string_view token) const
{
    if (!available() || !token.starts_with("v2.") || !valid_waterwall_user_id(id)) {
        return std::nullopt;
    }
    token.remove_prefix(3);
    const auto split = token.find('.');
    if (split == token.npos) {
        return std::nullopt;
    }
    const auto created_at = token.substr(0, split);
    const auto mac = token.substr(split + 1);
    if (!valid_waterwall_user_id(created_at) || !valid_hex(mac, mac_size)) {
        return std::nullopt;
    }
    UserStatsAccount account{std::string(id), std::string(created_at)};
    const auto expected = link_signature(key_, scope, account);
    return CRYPTO_memcmp(mac.data(), expected.data(), mac_size) == 0 ? std::optional(account) : std::nullopt;
}

} // namespace wave
