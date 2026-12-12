#include "users_query.h"

#include "unicode_casefold.h"

#include <algorithm>
#include <charconv>
#include <limits>
#include <tuple>

namespace wave::users {

std::optional<std::uint64_t> parse_unsigned(std::string_view text)
{
    if (text.empty()) {
        return std::nullopt;
    }
    std::uint64_t value = 0;
    const auto* end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end ? std::optional(value) : std::nullopt;
}

std::string_view trim_query(std::string_view value)
{
    constexpr std::string_view whitespace = " \n\r\t\v\f";
    const auto first = value.find_first_not_of(whitespace);
    return first == value.npos ? std::string_view{}
                               : value.substr(first, value.find_last_not_of(whitespace) - first + 1);
}

std::uint64_t elapsed_since(double anchor, double now)
{
    return static_cast<std::uint64_t>(std::max(now - anchor, 0.0));
}

std::uint64_t saturating_subtract(std::uint64_t left, std::uint64_t right)
{
    return left > right ? left - right : 0;
}

std::uint64_t saturating_add(std::uint64_t left, std::uint64_t right)
{
    return left + std::min(right, std::numeric_limits<std::uint64_t>::max() - left);
}

Expiry effective_expiry(const UsersRosterRow& row, const UsersClockSamples& clock, bool live, double now)
{
    std::optional<std::uint64_t> remaining;
    bool unavailable = row.limited_detail || (live && (!row.absolute_expiry || !row.relative_expiry));
    bool pending = false;
    const auto elapsed = elapsed_since(clock.received_at, now);
    if (row.absolute_expiry.value_or(0) != 0) {
        if (clock.host) {
            remaining = saturating_subtract(*row.absolute_expiry, saturating_add(*clock.host, elapsed));
        } else {
            unavailable = true;
        }
    }
    if (row.relative_expiry.value_or(0) != 0) {
        if (row.first_use.value_or(0) == 0) {
            pending = true;
        } else if (clock.accounting && live) {
            const auto accounting_now = saturating_add(*clock.accounting, elapsed);
            const auto relative =
                *row.first_use > accounting_now
                    ? saturating_add(*row.relative_expiry, *row.first_use - accounting_now)
                    : saturating_subtract(*row.relative_expiry, accounting_now - *row.first_use);
            remaining = remaining ? std::min(*remaining, relative) : relative;
        } else {
            unavailable = true;
        }
    }
    if (remaining && (*remaining == 0 || !unavailable)) {
        return {ExpiryState::timed, *remaining};
    }
    if (unavailable) {
        return {ExpiryState::unavailable};
    }
    return {pending ? ExpiryState::pending : ExpiryState::unlimited};
}

namespace {

constexpr std::uint64_t week_ms = 7 * 86'400'000;

bool matches_quota(Filters::Quota filter, UserQuota quota)
{
    switch (filter) {
    case Filters::Quota::any:
        return true;
    case Filters::Quota::near_limit:
        return quota == UserQuota::near_limit;
    case Filters::Quota::reached:
        return quota == UserQuota::reached;
    case Filters::Quota::capped:
        return quota != UserQuota::unlimited;
    case Filters::Quota::unlimited:
        return quota == UserQuota::unlimited;
    case Filters::Quota::unavailable:
        return quota == UserQuota::unavailable;
    }
    return false;
}

bool matches_expiry(Filters::Deadline filter, Expiry expiry)
{
    switch (filter) {
    case Filters::Deadline::any:
        return true;
    case Filters::Deadline::expired:
        return expiry.state == ExpiryState::timed && expiry.remaining == 0;
    case Filters::Deadline::week:
        return expiry.state == ExpiryState::timed && expiry.remaining > 0 && expiry.remaining <= week_ms;
    case Filters::Deadline::pending:
        return expiry.state == ExpiryState::pending;
    case Filters::Deadline::unlimited:
        return expiry.state == ExpiryState::unlimited;
    case Filters::Deadline::unavailable:
        return expiry.state == ExpiryState::unavailable;
    }
    return false;
}

template <class T> int compare(const T& left, const T& right)
{
    return left < right ? -1 : right < left ? 1 : 0;
}

} // namespace

bool Query::filtered() const
{
    return !trim_query(search).empty() || filters != Filters{};
}

void Query::update(const UsersRoster* roster, double now)
{
    if (!roster) {
        ordered_ids.clear();
        dirty = true;
        return;
    }
    const bool uses_traffic = sort_column == Column::traffic_usage || sort_column == Column::upload_speed ||
                              sort_column == Column::download_speed || filters.quota != Filters::Quota::any;
    const auto revision = uses_traffic ? roster->generation : roster->profile_generation;
    const bool uses_expiry = sort_column == Column::expiry || filters.expiry != Filters::Deadline::any;
    if (!dirty && revision == generation &&
        (!uses_expiry || (now < next_expiry && sort_clock == roster->clock.received_at))) {
        return;
    }
    generation = revision;
    dirty = false;
    next_expiry = std::numeric_limits<double>::infinity();
    sort_clock = roster->clock.received_at;
    ordered_ids.clear();

    const auto& rows = roster->visible_rows();
    const auto input = trim_query(search);
    const bool numeric = !input.empty() && input.find_first_not_of("0123456789") == input.npos;
    const auto group = parse_unsigned(filters.group);
    const auto key = numeric ? std::string{} : unicode_casefold(input);
    struct SortRow {
        const UsersRosterRow* row;
        Expiry expiry;
    };
    std::vector<SortRow> matches;
    const auto collect = [&](const UsersRosterRow& row) {
        if ((!key.empty() && row.folded_name.find(key) == std::string::npos) ||
            (!filters.group.empty() && (!group || row.group.value_or(0) != *group)) ||
            (filters.status != Filters::Status::any &&
             row.enabled != (filters.status == Filters::Status::enabled)) ||
            !matches_quota(filters.quota, row.quota)) {
            return;
        }
        auto expiry = Expiry{ExpiryState::unavailable};
        if (uses_expiry) {
            expiry = effective_expiry(row, roster->clock, roster->live, now);
            if (expiry.state == ExpiryState::timed && expiry.remaining > 0) {
                auto wait = expiry.remaining;
                if (filters.expiry == Filters::Deadline::week && wait > week_ms) {
                    wait -= week_ms;
                }
                next_expiry = std::min(next_expiry, now + static_cast<double>(wait));
            }
            if (!matches_expiry(filters.expiry, expiry)) {
                return;
            }
        }
        if (sort_column == Column::id || numeric) {
            ordered_ids.push_back(row.id);
        } else {
            matches.push_back({&row, expiry});
        }
    };
    if (numeric) {
        if (const auto found = rows.find(parse_unsigned(input).value_or(0)); found != rows.end()) {
            collect(found->second);
        }
        return;
    }

    ordered_ids.reserve(rows.size());
    if (sort_column != Column::id) {
        matches.reserve(rows.size());
    }
    for (const auto& [id, row] : rows) {
        collect(row);
    }
    // The roster map already has ID order, including during progressive loading.
    if (sort_column == Column::id) {
        if (descending) {
            std::ranges::reverse(ordered_ids);
        }
        return;
    }
    std::ranges::sort(matches, [&](const SortRow& left, const SortRow& right) {
        const auto& a = *left.row;
        const auto& b = *right.row;
        int result = 0;
        switch (sort_column) {
        case Column::id:
            result = compare(a.id, b.id);
            break;
        case Column::name:
            result = compare(a.folded_name, b.folded_name);
            break;
        case Column::enabled:
            result = compare(a.enabled, b.enabled);
            break;
        case Column::group:
            result = compare(a.group.value_or(0), b.group.value_or(0));
            break;
        case Column::traffic_usage:
            if (a.traffic.has_value() != b.traffic.has_value()) {
                return a.traffic.has_value();
            }
            if (a.traffic) {
                result = compare(a.traffic->total(), b.traffic->total());
            }
            break;
        case Column::upload_speed:
        case Column::download_speed:
            if (a.rates.has_value() != b.rates.has_value()) {
                return a.rates.has_value();
            }
            if (a.rates) {
                result = sort_column == Column::upload_speed ? compare(a.rates->upload, b.rates->upload)
                                                             : compare(a.rates->download, b.rates->download);
            }
            break;
        case Column::expiry: {
            if ((left.expiry.state == ExpiryState::unavailable) !=
                (right.expiry.state == ExpiryState::unavailable)) {
                return right.expiry.state == ExpiryState::unavailable;
            }
            result = compare(std::tie(left.expiry.state, left.expiry.remaining),
                             std::tie(right.expiry.state, right.expiry.remaining));
            break;
        }
        case Column::options:
            break;
        }
        return result == 0 ? a.id < b.id : descending ? result > 0 : result < 0;
    });
    for (const auto& item : matches) {
        ordered_ids.push_back(item.row->id);
    }
}

} // namespace wave::users
