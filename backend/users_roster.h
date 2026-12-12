#pragma once

#include "waterwall_users.h"

namespace wave {

inline constexpr std::size_t max_users_roster_rows = 100'000;
inline constexpr std::size_t max_users_roster_bytes = 32 * 1024 * 1024;

// Both readers encode rows as they validate them. Retaining a second JSON
// tree until the whole roster is ready costs considerably more than the wire data.
struct UsersRosterVersion {
    using Rows = std::map<std::string, std::shared_ptr<const std::string>, std::less<>>;
    std::uint64_t sequence = 0;
    std::size_t bytes = 0;
    Rows rows;

    bool insert(const nlohmann::json& row);
    void erase(std::string_view id);
};

// Project a validated saved account onto the summary shape returned by list-users.
nlohmann::json make_users_roster_row(const nlohmann::json& normalized);

struct UsersRosterClock {
    std::optional<std::uint64_t> accounting_time_ms;
    std::uint64_t wall_time_ms = 0;
};

enum class UsersRosterLoss { identity, permission };

struct LiveUsersRosterRead {
    std::shared_ptr<UsersRosterVersion> version;
    UsersRosterClock clock;
    std::string error;
    std::optional<UsersRosterLoss> loss;
};

class LiveUsersRosterReader {
  public:
    // A successful revision probe can update the clock without replacing rows.
    // The caller serializes reads and discards results from a retired scope.
    LiveUsersRosterRead read(const std::function<WaterWallUsersReply(const WaterWallUsersRequest&)>& request,
                            bool has_status, bool force, const std::function<bool()>& current);

  private:
    std::optional<WaterWallUsersRevisions> covered_;
    bool follow_up_ = false;
};

} // namespace wave
