#pragma once

#include "views/host_metrics_history.h"

#include <deque>
#include <string_view>

namespace wave {

// All four readings travel together, even when only one chart needs detail.
struct HostMetricsMinutesCache {
    std::optional<HostMetricsTimeline> minutes;
    std::deque<HostMetricsTimeline> details;
    std::uint64_t detail_revision = 0;
    bool refresh_failed = false;

    void remember(HostMetricsTimeline timeline);
    HostMetricsTimeline overview(MetricsTimeRange range) const;
    HostMetricsTimeline zoomed(MetricsTimeRange range, std::optional<MetricsTimeRange>& missing) const;
    bool loading() const
    {
        return state_ == State::loading || state_ == State::refreshing;
    }
    MetricsTimeRange refresh();
    std::optional<MetricsTimeRange> update(const nlohmann::json& server);
    bool receive(std::string_view payload);

  private:
    enum class State {
        initial,
        loading,
        refreshing,
        tail,
        complete
    };
    State state_ = State::initial;
    MetricsTimeRange pending_;
    std::int64_t retry_at_ms_ = 0;
    bool paused_ = false;
};

} // namespace wave
