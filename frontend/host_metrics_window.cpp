#include "host_metrics_minutes_cache.h"

#include <algorithm>
#include <cmath>

namespace wave {
namespace {

constexpr std::int64_t minute_ms = 60'000;
constexpr std::int64_t gap_ms = 900;
// Even 32 full raw replies use less than 7 MiB of decoded points on wasm32.
constexpr std::size_t max_detail_ranges = 32;

bool separated(const HostMetricPoint& previous, const HostMetricPoint& point)
{
    return point.break_before || point.start_ms <= previous.end_ms ||
           point.start_ms - previous.end_ms > gap_ms;
}

bool append_interval(HostMetricsTimeline& output, const HostMetricsTimeline& source,
                     MetricsTimeRange interval)
{
    bool split = false;
    output.individual_samples &= source.individual_samples;
    output.resolution_ms = std::max(output.resolution_ms, source.resolution_ms);
    auto point = std::ranges::lower_bound(source.points, interval.from_ms, {}, &HostMetricPoint::end_ms);
    for (; point != source.points.end() && point->start_ms < interval.to_ms; ++point) {
        // A summary straddling a finer interval cannot be split into accurate
        // partial summaries. Never count its readings a second time.
        if ((point->start_ms < interval.from_ms && interval.from_ms != output.from_ms) ||
            (point->end_ms >= interval.to_ms && interval.to_ms != output.to_ms)) {
            split = true;
            continue;
        }
        const bool gap = !output.points.empty() && separated(output.points.back(), *point);
        output.points.push_back(*point);
        output.points.back().break_before |= gap;
    }
    return split;
}

} // namespace

void merge_host_metric_point(HostMetricPoint& bucket, const HostMetricPoint& point)
{
    if (!bucket.count) {
        bucket = point;
        return;
    }
    bucket.continuous &= point.continuous && !separated(bucket, point);
    bucket.end_ms = point.end_ms;
    bucket.count += point.count;
    for (std::size_t i = 0; i < bucket.values.size(); ++i) {
        auto& current = bucket.values[i];
        const auto& next = point.values[i];
        if (!current) {
            current = next;
        } else if (next) {
            current->min = std::min(current->min, next->min);
            current->max = std::max(current->max, next->max);
            current->count += next->count;
            current->avg =
                std::lerp(current->avg, next->avg, static_cast<double>(next->count) / current->count);
        }
    }
}

void HostMetricsMinutesCache::remember(HostMetricsTimeline timeline)
{
    std::erase_if(details, [&](const auto& entry) {
        return entry.from_ms >= timeline.from_ms && entry.to_ms <= timeline.to_ms &&
               entry.resolution_ms >= timeline.resolution_ms &&
               (!entry.individual_samples || timeline.individual_samples);
    });
    details.push_front(std::move(timeline));
    if (details.size() > max_detail_ranges) {
        details.pop_back();
    }
    ++detail_revision;
}

HostMetricsTimeline HostMetricsMinutesCache::overview(MetricsTimeRange range) const
{
    // Match the history endpoint's distribution of whole UTC minutes. Build a
    // small plot only on range changes, keeping full-month scans out of rendering.
    const auto first = range.from_ms / minute_ms;
    const auto count = (range.to_ms - 1) / minute_ms - first + 1;
    const auto width = (count + history_buckets - 1) / history_buckets * minute_ms;
    HostMetricsTimeline result{range.from_ms, range.to_ms, width, {}, false};
    result.points.reserve(history_buckets);
    auto point = std::ranges::lower_bound(minutes->points, range.from_ms, {}, &HostMetricPoint::end_ms);
    std::int64_t previous_index = -1;
    for (; point != minutes->points.end() && point->start_ms < range.to_ms; ++point) {
        const auto index = (point->start_ms / minute_ms - first) * history_buckets / count;
        if (index != previous_index) {
            result.points.push_back(*point);
            previous_index = index;
        } else {
            merge_host_metric_point(result.points.back(), *point);
        }
    }
    return result;
}

HostMetricsTimeline HostMetricsMinutesCache::zoomed(MetricsTimeRange range,
                                                    std::optional<MetricsTimeRange>& missing) const
{
    missing.reset();
    const auto span = range.to_ms - range.from_ms;
    const auto resolution = span <= inspect_duration_ms ? host_metrics_sample_interval.count()
                                                        : (span + history_buckets - 1) / history_buckets;
    if (resolution >= minute_ms) {
        return overview(range);
    }

    const auto sufficient = [&](const HostMetricsTimeline& data) {
        // A 500 ms bucket can contain multiple readings if the clock jumped.
        // A smaller selection can still recover the individual readings.
        return data.individual_samples || (span > inspect_duration_ms && data.resolution_ms <= resolution);
    };
    // Keep an intact matching range, including the neighbors that the plot
    // uses at the viewport edges. A nested selection must not cut holes in it.
    for (const auto& entry : details) {
        if (entry.from_ms <= range.from_ms && entry.to_ms >= range.to_ms &&
            (sufficient(entry) || (entry.from_ms == range.from_ms && entry.to_ms == range.to_ms))) {
            return entry;
        }
    }

    HostMetricsTimeline result{range.from_ms, range.to_ms, 0, {}, true};
    // Walk the boundaries of cached ranges. While detail is in flight, fill
    // uncovered areas from the next finest source, down to the minute archive.
    auto cursor = range.from_ms;
    bool split_summary = false;
    std::size_t pieces = 0;
    while (cursor < range.to_ms) {
        const auto* best = &*minutes;
        for (const auto& entry : details) {
            if (entry.from_ms <= cursor && cursor < entry.to_ms &&
                (entry.resolution_ms < best->resolution_ms ||
                 (entry.individual_samples && !best->individual_samples))) {
                best = &entry;
            }
        }
        auto end = best == &*minutes ? range.to_ms : std::min(best->to_ms, range.to_ms);
        if (!sufficient(*best)) {
            // Switch to a finer source only when the current one needs
            // refinement. Otherwise keep its consecutive buckets intact.
            for (const auto& entry : details) {
                if (entry.from_ms > cursor && (entry.resolution_ms < best->resolution_ms ||
                                               (entry.individual_samples && !best->individual_samples))) {
                    end = std::min(end, entry.from_ms);
                }
            }
            if (!missing) {
                missing = MetricsTimeRange{cursor, end};
            } else if (missing->to_ms == cursor) {
                missing->to_ms = end;
            }
        }
        split_summary |= append_interval(result, *best, {cursor, end});
        ++pieces;
        cursor = end;
    }
    // Reconcile incompatible bucket boundaries. At high fragmentation use
    // one bounded answer before fetching edges could evict the other side.
    if ((!missing && split_summary) || (missing && pieces > max_detail_ranges / 2)) {
        missing = range;
    }
    return result;
}

} // namespace wave
