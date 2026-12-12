#pragma once

#include "users_roster.h"

#include <string_view>
#include <vector>

namespace wave::users {

enum class Column : unsigned {
    id = 1,
    name,
    enabled,
    options,
    traffic_usage,
    upload_speed,
    download_speed,
    expiry,
    group
};
enum class ExpiryState {
    timed,
    pending,
    unlimited,
    unavailable
};

struct Expiry {
    ExpiryState state;
    std::uint64_t remaining = 0;
};

std::optional<std::uint64_t> parse_unsigned(std::string_view text);
std::string_view trim_query(std::string_view value);
std::uint64_t elapsed_since(double anchor, double now);
std::uint64_t saturating_add(std::uint64_t left, std::uint64_t right);
std::uint64_t saturating_subtract(std::uint64_t left, std::uint64_t right);
Expiry effective_expiry(const UsersRosterRow& row, const UsersClockSamples& clock, bool live, double now);

struct Filters {
    enum class Status {
        any,
        enabled,
        disabled
    };
    enum class Deadline {
        any,
        expired,
        week,
        pending,
        unlimited,
        unavailable
    };
    enum class Quota {
        any,
        near_limit,
        reached,
        capped,
        unlimited,
        unavailable
    };

    Status status = Status::any;
    Deadline expiry = Deadline::any;
    Quota quota = Quota::any;
    std::string group;

    bool operator==(const Filters&) const = default;
};

struct Query {
    std::string search;
    Filters filters;
    Column sort_column = Column::id;
    bool descending = false;
    bool dirty = true;
    std::vector<std::uint64_t> ordered_ids;

    bool filtered() const;
    void update(const UsersRoster* roster, double now);

  private:
    std::size_t generation = 0;
    double sort_clock = 0;
    double next_expiry = 0;
};

} // namespace wave::users
