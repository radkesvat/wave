#include "user_stats_links.h"

#include "panel_settings.h"
#include "waterwall_users.h"

#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <stdexcept>

namespace wave {
namespace {

using Json = nlohmann::json;
constexpr std::size_t selector_size = 32;
constexpr std::size_t mac_size = 64;
constexpr auto confirmation_lifetime = std::chrono::minutes(5);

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

bool matching_scope(const Json& grant, const UserStatsScope& scope)
{
    return field(grant, "node") == scope.node_id && field(grant, "config") == scope.config &&
           field(grant, "database") == scope.database;
}

void erase_grants(Json& grants, const UserStatsScope& scope, std::string_view id)
{
    for (auto entry = grants.begin(); entry != grants.end();) {
        if (matching_scope(*entry, scope) && (id.empty() || field(*entry, "user") == id)) {
            entry = grants.erase(entry);
        } else {
            ++entry;
        }
    }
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

std::string link_signature(std::string_view key, std::string_view selector, const UserStatsScope& scope,
                           const UserStatsAccount& account)
{
    return signature(key, Json::array({"wave/user-stats/link/v1", selector, scope.node_id, scope.config,
                                       scope.database, account.id, account.created_at}));
}

std::string confirmation_signature(std::string_view key, const UserStatsScope& scope,
                                   const UserStatsAccount& account, int config_id, std::string_view path,
                                   std::string_view expiry)
{
    return signature(key, Json::array({"wave/user-stats/confirmation/v1", scope.node_id, scope.config,
                                       scope.database, config_id, path, account.id, account.created_at, expiry}));
}

auto confirmation_clock()
{
    return std::chrono::floor<std::chrono::seconds>(std::chrono::steady_clock::now());
}

} // namespace

std::string new_user_stats_id()
{
    return random_hex<16>();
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

UserStatsLinks::UserStatsLinks(PanelDatabase& database) : database_(database)
{
    const auto& contents = database.initial_contents();
    const auto saved = contents.find("user_stats_links");
    if (saved == contents.end()) {
        return;
    }
    const auto grants = saved->find("grants");
    const auto key = field(*saved, "key");
    available_ = valid_hex(key, mac_size) && grants != saved->end() && grants->is_object();
    if (available_) {
        key_ = key;
        grants_ = *grants;
    }
}

std::optional<UserStatsAccount> UserStatsLinks::authenticate(const UserStatsScope& scope, std::string_view token) const
{
    if (key_.empty() || token.size() != selector_size + 1 + mac_size || token[selector_size] != '.') {
        return std::nullopt;
    }
    const auto selector = token.substr(0, selector_size);
    const auto mac = token.substr(selector_size + 1);
    if (!valid_hex(selector, selector_size) || !valid_hex(mac, mac_size)) {
        return std::nullopt;
    }
    const auto grant = grants_.find(selector);
    if (grant == grants_.end() || !matching_scope(*grant, scope)) {
        return std::nullopt;
    }
    const auto id = field(*grant, "user");
    const auto created = field(*grant, "created");
    if (!valid_waterwall_user_id(id) || !valid_waterwall_user_id(created)) {
        return std::nullopt;
    }
    UserStatsAccount account{std::string(id), std::string(created)};
    const auto expected = link_signature(key_, selector, scope, account);
    if (CRYPTO_memcmp(mac.data(), expected.data(), mac_size) != 0) {
        return std::nullopt;
    }
    return account;
}

bool UserStatsLinks::active(const UserStatsScope& scope, std::string_view id) const
{
    for (const auto& grant : grants_) {
        if (matching_scope(grant, scope) && field(grant, "user") == id) {
            return true;
        }
    }
    return false;
}

std::set<std::string_view, std::less<>> UserStatsLinks::active_users(const UserStatsScope& scope) const
{
    std::set<std::string_view, std::less<>> users;
    for (const auto& grant : grants_) {
        if (matching_scope(grant, scope)) {
            users.insert(field(grant, "user"));
        }
    }
    return users;
}

std::string UserStatsLinks::confirm(const UserStatsScope& scope, const UserStatsAccount& account,
                                  int config_id, std::string_view path)
{
    if (confirmation_key_.empty()) {
        confirmation_key_ = random_hex<32>();
    }
    const auto expiry = std::to_string((confirmation_clock() + confirmation_lifetime).time_since_epoch().count());
    return expiry + '.' + confirmation_signature(confirmation_key_, scope, account, config_id, path, expiry);
}

bool UserStatsLinks::confirmed(const UserStatsScope& scope, const UserStatsAccount& account, int config_id,
                               std::string_view path, std::string_view confirmation) const
{
    const auto separator = confirmation.find('.');
    if (confirmation_key_.empty() || separator == confirmation.npos ||
        !valid_hex(confirmation.substr(separator + 1), mac_size)) {
        return false;
    }
    const auto expiry = confirmation.substr(0, separator);
    std::int64_t seconds = 0;
    const auto [end, error] = std::from_chars(expiry.data(), expiry.data() + expiry.size(), seconds);
    if (error != std::errc{} || end != expiry.data() + expiry.size() ||
        seconds <= confirmation_clock().time_since_epoch().count()) {
        return false;
    }
    const auto expected = confirmation_signature(confirmation_key_, scope, account, config_id, path, expiry);
    return CRYPTO_memcmp(confirmation.data() + separator + 1, expected.data(), mac_size) == 0;
}

std::string UserStatsLinks::issue(const UserStatsScope& scope, const UserStatsAccount& account)
{
    if (!available_) {
        throw std::runtime_error("The saved User Stats link store is invalid.");
    }
    if (key_.empty()) {
        key_ = random_hex<32>();
    }
    auto next = grants_;
    erase_grants(next, scope, account.id);
    auto selector = new_user_stats_id();
    while (next.contains(selector)) {
        selector = new_user_stats_id();
    }
    auto token = selector + '.' + link_signature(key_, selector, scope, account);
    next[selector] = {{"node", scope.node_id}, {"config", scope.config}, {"database", scope.database},
                      {"user", account.id}, {"created", account.created_at}};
    save(std::move(next));
    return token;
}

void UserStatsLinks::revoke(const UserStatsScope& scope, std::string_view id)
{
    if (active(scope, id)) {
        auto next = grants_;
        erase_grants(next, scope, id);
        save(std::move(next));
    }
}

void UserStatsLinks::retire(const UserStatsScope& scope)
{
    auto next = grants_;
    erase_grants(next, scope, {});
    if (next.size() != grants_.size()) {
        save(std::move(next));
    }
}

bool UserStatsLinks::retire_saved_account(std::string_view config, std::string_view database, std::string_view id)
{
    auto next = grants_;
    for (auto entry = next.begin(); entry != next.end();) {
        if (field(*entry, "config") == config && field(*entry, "database") == database &&
            field(*entry, "user") == id) {
            entry = next.erase(entry);
        } else {
            ++entry;
        }
    }
    if (next.size() == grants_.size()) {
        return false;
    }
    save(std::move(next));
    return true;
}

void UserStatsLinks::save_config_removal(std::string_view name, const Json& configs)
{
    auto next = grants_;
    for (auto entry = next.begin(); entry != next.end();) {
        if (field(*entry, "config") == name) {
            entry = next.erase(entry);
        } else {
            ++entry;
        }
    }
    if (next.size() == grants_.size()) {
        database_.save_core_configs(configs);
        return;
    }
    database_.save_core_configs_and_user_stats_links(configs, {{"key", key_}, {"grants", next}});
    grants_ = std::move(next);
}

void UserStatsLinks::save(Json next)
{
    database_.save_user_stats_links({{"key", key_}, {"grants", next}});
    grants_ = std::move(next);
}

void UserStatsLinks::workspace_restored()
{
    key_.clear();
    confirmation_key_.clear();
    grants_.clear();
    available_ = true;
}

} // namespace wave
