#pragma once

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <optional>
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
std::string new_user_stats_key();
std::optional<UserStatsAccount> user_stats_account(const nlohmann::json& account);

// The workspace serializes key changes and checks the key again after an account read.
class UserStatsLinks {
  public:
    explicit UserStatsLinks(PanelDatabase& database);

    void initialize(bool enable);
    void workspace_restored(std::string_view key);
    bool available() const { return !key_.empty(); }
    std::uint64_t revision() const { return revision_; }
    std::string issue(const UserStatsScope& scope, const UserStatsAccount& account) const;
    std::optional<UserStatsAccount> authenticate(const UserStatsScope& scope, std::string_view id,
                                                 std::string_view token) const;

  private:
    PanelDatabase& database_;
    std::string key_;
    std::uint64_t revision_ = 0;
};

} // namespace wave
