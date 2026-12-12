#pragma once

#include "users_roster_stream.h"

#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace wave {

using RosterTime = std::chrono::steady_clock::time_point;

struct UsersRosterScope {
    int config;
    std::string node;
    bool live;
    std::string run;
    std::string generation;
    std::uint64_t schematic;

    auto operator<=>(const UsersRosterScope&) const = default;
};

struct UsersRosterPoll {
    std::shared_ptr<UsersRosterVersion> version;
    std::optional<UsersRosterDelta> delta;
    UsersRosterClock clock;
    std::string error;
    std::optional<UsersRosterLoss> loss;
};

// One target per shared scope. Workspace code serializes changes and
// rechecks the scope after I/O before accepting a poll or a saved edit.
struct UsersRosterTarget {
    UsersRosterScope scope;
    std::string config_name;
    std::string database;
    LiveUsersRosterReader reader;
    std::shared_ptr<const UsersRosterVersion> version;
    std::shared_ptr<const UsersRosterDelta> delta;
    UsersRosterClock clock;
    RosterTime sampled_at{};
    RosterTime due = RosterTime::min();
    std::uint64_t last_sequence = 0;
    std::uint64_t state_revision = 1;
    std::uint64_t loss_revision = 0;
    std::string_view loss_cause = "identity";
    std::string loss_message;
    std::uint64_t saved_write = 0;
    std::uint64_t saved_started_validation = 0;
    std::uint64_t saved_finished_validation = 0;
    std::uint64_t saved_validation = 0;
    std::uint64_t saved_loss_validation = 0;
    std::size_t viewers = 0;
    unsigned failures = 0;
    std::string_view state = "loading";
    std::string message;
    bool force = true;

    void set_state(std::string_view next, std::string detail = {});
    std::uint64_t schedule_saved_validation();
    UsersRosterClock current_clock() const;
    void invalidate(const std::string& reason, std::string_view cause = "identity", std::uint64_t validation = 0);
    void finish_poll(UsersRosterPoll result, RosterTime started, RosterTime finished, std::uint64_t validation);
    void apply_saved_changes(const nlohmann::json& changes);

  private:
    void publish(std::shared_ptr<UsersRosterVersion> next, std::optional<UsersRosterDelta> changes);
};

struct UsersRosterSubscription {
    std::string id;
    std::shared_ptr<UsersRosterTarget> target;
    std::shared_ptr<const UsersRosterVersion> delivered;
    std::optional<UsersRosterTransfer> transfer;
    std::uint64_t state_revision = 0;
    std::uint64_t loss_revision = 0;
    std::uint64_t required_saved_validation = 0;
    std::uint64_t attempt = 0;
    std::string notice;

    void clear_delivery();
};

struct UsersRosterFrame {
    std::string payload;
    bool completes_transfer = false;
};

} // namespace wave
