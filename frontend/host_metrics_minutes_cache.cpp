#include "host_metrics_minutes_cache.h"

#include "host_metrics_minutes.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <utility>

namespace wave {
namespace {

constexpr std::int64_t minute_ms = 60'000;
constexpr std::int64_t retention_ms = 30 * 24 * 60 * minute_ms;

std::int64_t now_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::optional<HostMetricsTimeline> decode_minutes(std::string_view bytes, MetricsTimeRange range)
{
    static_assert(std::endian::native == std::endian::little);
    HostMetricsMinutesHeader header;
    if (bytes.size() < sizeof(header)) {
        return {};
    }
    std::memcpy(&header, bytes.data(), sizeof(header));
    bytes.remove_prefix(sizeof(header));
    const auto count = bytes.size() / sizeof(HostMetricsMinuteRecord);
    const auto first_minute = header.from_ms / minute_ms;
    const auto last_minute = (header.to_ms - 1) / minute_ms;
    if (header.magic != host_metrics_minutes_magic || !std::cmp_equal(header.from_ms, range.from_ms) ||
        !std::cmp_equal(header.to_ms, range.to_ms) || bytes.size() % sizeof(HostMetricsMinuteRecord) != 0 ||
        count > last_minute - first_minute + 1) {
        return {};
    }
    HostMetricsTimeline result{range.from_ms, range.to_ms, minute_ms, {}, false};
    // Leave space for the next partial minute without doubling a near-full archive.
    constexpr std::size_t max_minutes = retention_ms / minute_ms + 1;
    result.points.reserve(count > max_minutes / 2 ? max_minutes : count);
    auto next_minute = first_minute;
    while (!bytes.empty()) {
        HostMetricsMinuteRecord record;
        std::memcpy(&record, bytes.data(), sizeof(record));
        bytes.remove_prefix(sizeof(record));
        if (record.start_ms < header.from_ms || record.end_ms < record.start_ms ||
            record.end_ms >= header.to_ms || record.start_ms / minute_ms < next_minute ||
            record.start_ms / minute_ms != record.end_ms / minute_ms || !record.count || record.flags > 3) {
            return {};
        }
        auto& point = result.points.emplace_back(HostMetricPoint{static_cast<std::int64_t>(record.start_ms),
                                                                 static_cast<std::int64_t>(record.end_ms),
                                                                 record.count,
                                                                 (record.flags & 1) != 0,
                                                                 (record.flags & 2) != 0,
                                                                 {}});
        next_minute = record.start_ms / minute_ms + 1;
        for (std::size_t i = 0; i < record.series.size(); ++i) {
            const auto& metric = record.series[i];
            if (!metric.count) {
                continue;
            }
            if (metric.count > point.count || !std::isfinite(metric.min) || !std::isfinite(metric.max) ||
                !std::isfinite(metric.avg) || metric.min < 0 || metric.max < metric.min || metric.avg < 0) {
                return {};
            }
            point.values[i] =
                HostMetricValues{metric.min, metric.max, metric.avg, static_cast<std::size_t>(metric.count)};
        }
    }
    return result;
}

void append_tail(HostMetricsTimeline& history, const HostMetricsTimeline& tail)
{
    history.from_ms = tail.to_ms - retention_ms;
    auto& points = history.points;
    points.erase(points.begin(),
                 std::ranges::lower_bound(points, history.from_ms, {}, &HostMetricPoint::end_ms));
    for (const auto& point : tail.points) {
        if (point.start_ms < history.to_ms) {
            continue;
        }
        if (!points.empty() && points.back().start_ms / minute_ms == point.start_ms / minute_ms) {
            merge_host_metric_point(points.back(), point);
        } else {
            const bool gap = !points.empty() && point.start_ms - points.back().end_ms > 900;
            points.push_back(point);
            points.back().break_before |= gap;
        }
        history.to_ms = point.end_ms + 1;
    }
    history.to_ms = tail.to_ms;
}

} // namespace

MetricsTimeRange HostMetricsMinutesCache::refresh()
{
    state_ = state_ == State::initial ? State::loading : State::refreshing;
    refresh_failed = false;
    retry_at_ms_ = 0;
    const auto now = now_ms();
    pending_ = {now - retention_ms, now};
    return pending_;
}

std::optional<MetricsTimeRange> HostMetricsMinutesCache::update(const nlohmann::json& server)
{
    if (!host_metrics_history_supported(server)) {
        return {};
    }
    const bool recording = server.at("metrics_recording") == true;
    paused_ |= !recording;
    if (state_ == State::initial) {
        return refresh();
    }
    if (!minutes || state_ != State::complete || !recording || now_ms() < retry_at_ms_) {
        return {};
    }
    const auto live = live_host_metrics(server);
    if (!live || live->points.empty() || live->to_ms <= minutes->to_ms) {
        return {};
    }
    // Live windows can include readings taken while recording was paused. Recover
    // these intervals and any missed windows from the recorder itself.
    if (paused_ || live->points.front().start_ms > minutes->to_ms) {
        state_ = State::tail;
        pending_ = {std::max(minutes->to_ms, live->to_ms - retention_ms), live->to_ms};
        paused_ = false;
        return pending_;
    }
    append_tail(*minutes, *live);
    return {};
}

bool HostMetricsMinutesCache::receive(std::string_view payload)
{
    if (!loading() && state_ != State::tail) {
        return false;
    }
    const auto request = std::exchange(state_, State::complete);
    auto result = decode_minutes(payload, pending_);
    if (!result) {
        if (request == State::tail) {
            paused_ = true;
            retry_at_ms_ = now_ms() + minute_ms;
        } else {
            refresh_failed = request == State::refreshing;
        }
        return false;
    }
    if (request == State::tail) {
        append_tail(*minutes, *result);
    } else {
        minutes = std::move(result);
        if (request == State::refreshing) {
            details.clear();
            ++detail_revision;
        }
    }
    return true;
}

} // namespace wave
