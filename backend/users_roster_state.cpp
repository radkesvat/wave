#include "users_roster_state.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace wave {

void UsersRosterTarget::set_state(std::string_view next, std::string detail)
{
    if (state != next || message != detail) {
        state = next;
        message = std::move(detail);
        ++state_revision;
    }
}

std::uint64_t UsersRosterTarget::schedule_saved_validation()
{
    due = RosterTime::min();
    // A read already in progress reserved its snapshot before this entry.
    return saved_started_validation + 1;
}

UsersRosterClock UsersRosterTarget::current_clock() const
{
    auto result = clock;
    if (result.wall_time_ms == 0) {
        return result;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - sampled_at).count();
    const auto advance = [elapsed](std::uint64_t time) {
        const auto duration = static_cast<std::uint64_t>(std::max<std::int64_t>(0, elapsed));
        return time + std::min(duration, std::numeric_limits<std::uint64_t>::max() - time);
    };
    result.wall_time_ms = advance(result.wall_time_ms);
    if (result.accounting_time_ms) {
        result.accounting_time_ms = advance(*result.accounting_time_ms);
    }
    return result;
}

void UsersRosterTarget::invalidate(const std::string& reason, std::string_view cause, std::uint64_t validation)
{
    version.reset();
    delta.reset();
    clock = {};
    due = RosterTime::max();
    saved_validation = 0;
    saved_finished_validation = 0;
    saved_loss_validation = validation;
    ++loss_revision;
    loss_cause = cause;
    loss_message = reason;
    set_state("lost", reason);
}

void UsersRosterTarget::publish(std::shared_ptr<UsersRosterVersion> next, std::optional<UsersRosterDelta> changes)
{
    if (!next || (changes && changes->changed.empty() && changes->removed.empty())) {
        return;
    }
    next->sequence = ++last_sequence;
    version = std::move(next);
    delta = changes ? std::make_shared<const UsersRosterDelta>(std::move(*changes)) : nullptr;
}

void UsersRosterTarget::finish_poll(UsersRosterPoll result, RosterTime started, RosterTime finished,
                                    std::uint64_t validation)
{
    constexpr auto interval = std::chrono::milliseconds(500);
    saved_finished_validation = validation;
    if (!result.error.empty()) {
        set_state(version ? "stale" : "error", std::move(result.error));
        if (scope.live && due == RosterTime::max()) {
            failures = std::min(failures + 1, 4u);
            due = finished + interval * (1u << failures);
        }
        return;
    }
    failures = 0;
    if (result.clock.wall_time_ms) {
        const auto previous = current_clock();
        if (scope.live && !result.clock.accounting_time_ms) {
            result.clock.accounting_time_ms = previous.accounting_time_ms;
        }
        if (previous.wall_time_ms != 0 &&
            std::max(previous.wall_time_ms, result.clock.wall_time_ms) -
                    std::min(previous.wall_time_ms, result.clock.wall_time_ms) > 1000) {
            ++state_revision;
        }
        clock = result.clock;
        sampled_at = finished;
    }
    publish(std::move(result.version), std::move(result.delta));
    saved_validation = validation;
    set_state("ready");
    if (scope.live && due == RosterTime::max()) {
        const auto tick = started + interval;
        due = tick > finished ? tick : finished + interval;
    }
}

void UsersRosterTarget::apply_saved_changes(const nlohmann::json& changes)
{
    if (!version) {
        return;
    }
    // A bulk edit is one publication. Keep the entire old version if any
    // summary no longer fits, including for viewers mid-transfer.
    auto next = std::make_shared<UsersRosterVersion>(*version);
    UsersRosterDelta edits{version->sequence};
    for (const auto& row : changes) {
        const auto& id = row.at("user_id").get_ref<const std::string&>();
        const auto& user = row.at("user");
        const auto old = version->rows.find(id);
        if (user.is_null()) {
            if (old != version->rows.end()) {
                next->erase(id);
                edits.removed.push_back(id);
            }
        } else if (!next->insert(user)) {
            set_state("stale", "The user list exceeds Wave's roster size limit.");
            return;
        } else if (old == version->rows.end() || *old->second != *next->rows.at(id)) {
            edits.changed.push_back(id);
        }
    }
    publish(std::move(next), std::move(edits));
}

void UsersRosterSubscription::clear_delivery()
{
    delivered.reset();
    transfer.reset();
}

} // namespace wave
