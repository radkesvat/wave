#pragma once

#include <nlohmann/json.hpp>

#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>

namespace wave {

class PanelDatabase;

struct UserStatsScope {
    std::string node_id;
    std::string config;
    std::string database;

    bool operator==(const UserStatsScope&) const = default;
};

struct UserStatsAccount {
    std::string id;
    std::string created_at;

    bool operator==(const UserStatsAccount&) const = default;
};

std::string new_user_stats_id();
std::optional<UserStatsAccount> user_stats_account(const nlohmann::json& account);

// The workspace serializes access, including revalidation after a live WaterWall read.
class UserStatsLinks {
  public:
    explicit UserStatsLinks(PanelDatabase& database);

    std::optional<UserStatsAccount> authenticate(const UserStatsScope& scope, std::string_view token) const;
    bool active(const UserStatsScope& scope, std::string_view id) const;
    std::set<std::string_view, std::less<>> active_users(const UserStatsScope& scope) const;
    std::string confirm(const UserStatsScope& scope, const UserStatsAccount& account, int config_id,
                        std::string_view path);
    bool confirmed(const UserStatsScope& scope, const UserStatsAccount& account, int config_id,
                   std::string_view path, std::string_view confirmation) const;
    std::string issue(const UserStatsScope& scope, const UserStatsAccount& account);
    void revoke(const UserStatsScope& scope, std::string_view id);
    void retire(const UserStatsScope& scope);
    bool retire_saved_account(std::string_view config, std::string_view database, std::string_view id);
    void save_config_removal(std::string_view name, const nlohmann::json& configs);
    void workspace_restored();

  private:
    void save(nlohmann::json next);

    PanelDatabase& database_;
    std::string key_;
    std::string confirmation_key_;
    nlohmann::json grants_ = nlohmann::json::object();
    bool available_ = true;
};

} // namespace wave
