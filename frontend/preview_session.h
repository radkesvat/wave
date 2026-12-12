#pragma once

#include "host_metrics_minutes_cache.h"
#include "users_roster.h"

#include <emscripten/websocket.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace wave {

enum class PreviewStatus {
    loading,
    ready,
    unavailable
};

struct PreviewReply {
    enum class Status {
        accepted,
        rejected,
        disconnected,
        timed_out
    };

    Status status;
    std::string message;
    nlohmann::json result;
    bool feedback_in_logs_only = false;
    double received_at = 0;

    bool ok() const
    {
        return status == Status::accepted;
    }
};

struct MetricsHistoryReply {
    int status;
    std::string contents;
};

class PreviewSession {
  public:
    void start_for_sign_in(std::string_view session_id);
    void start(bool keep_snapshot = false);
    void stop();
    void update();
    void receive_http(int status, std::string_view payload);
    HostMetricsMinutesCache& metrics_cache()
    {
        return metrics_cache_;
    }
    bool refresh_metrics_minutes();
    bool metrics_detail_pending(MetricsTimeRange range) const;
    bool request_metrics_history(MetricsChart chart, std::int64_t from_ms, std::int64_t to_ms, int buckets,
                                 bool raw_only);
    void receive_metrics_history(std::size_t channel, int status, std::string_view payload);
    std::optional<MetricsHistoryReply> take_metrics_history_reply(MetricsChart chart);
    void cancel_metrics_history(MetricsChart chart);
    void cancel_all_metrics_history();
    std::optional<std::uint64_t> submit(nlohmann::json request, double timeout_ms = 0);
    std::optional<PreviewReply> take_reply(std::optional<std::uint64_t>& request_id);
    void abandon(std::optional<std::uint64_t>& request_id);
    void add_local_log(std::string_view level, std::string_view message);
    void clear_local_logs();
    bool take_schematic_change();
    bool supports_users_roster() const { return supports_users_roster_; }
    bool http_fallback() const { return http_fallback_; }
    const UsersRoster* users_roster(std::optional<std::uint64_t> subscription) const;
    bool lost_users_roster_identity(std::optional<std::uint64_t> subscription) const
    {
        return subscription && subscription == last_lost_roster_identity_;
    }
    std::optional<std::uint64_t> subscribe_users_roster(nlohmann::json target,
                                                        std::optional<std::uint64_t> previous, bool replace);
    void unsubscribe_users_roster(std::optional<std::uint64_t>& subscription);
    void refresh_users_roster(std::optional<std::uint64_t> subscription, bool resync = false);
    void set_document_visible(bool visible);
    bool document_visible() const { return document_visible_; }

    PreviewStatus status() const
    {
        return status_;
    }
    bool ready() const
    {
        return status_ == PreviewStatus::ready;
    }
    const nlohmann::json& data() const
    {
        return data_;
    }
    const nlohmann::json& logs() const
    {
        return logs_;
    }

  private:
    struct Request {
        std::string action;
        double deadline;
        std::optional<PreviewReply> reply;
        std::string queued_http_body;
    };

    struct LocalLog {
        nlohmann::json entry;
        std::size_t server_rows_before;
    };

    enum class PreviousSnapshot {
        keep,
        keep_logs,
        discard
    };

    void start(PreviousSnapshot previous_snapshot);
    void fail();
    void start_http_fallback();
    void update_http(double now);
    void discard_queued_http(std::string_view message);
    bool receive_websocket(const EmscriptenWebSocketMessageEvent& event);
    bool receive(std::string_view payload);
    bool send_users_roster(nlohmann::json request);
    bool send_roster_unsubscribe(std::uint64_t subscription);
    void expire(Request& request, double now);
    void log_transport_failure(std::string_view action, std::string_view message);
    void update_logs();
    void set_snapshot_data(nlohmann::json data);
    void update_metrics_cache();

    EMSCRIPTEN_WEBSOCKET_T socket_ = 0;
    double deadline_ = 0;
    std::string sign_in_id_;
    std::string http_workspace_id_;
    std::optional<std::uint64_t> http_request_;
    HostMetricsMinutesCache metrics_cache_;
    std::array<std::optional<MetricsTimeRange>, static_cast<std::size_t>(MetricsChart::count)>
        pending_metrics_ranges_;
    std::array<std::optional<MetricsHistoryReply>, static_cast<std::size_t>(MetricsChart::count)>
        metrics_history_replies_;
    double next_http_poll_ = 0;
    bool http_fallback_ = false;
    bool schematic_changed_ = false;
    bool supports_users_roster_ = false;
    bool document_visible_ = true;
    std::uint64_t schematic_revision_ = 0;
    PreviewStatus status_ = PreviewStatus::loading;
    nlohmann::json data_ = nlohmann::json::object();
    std::deque<LocalLog> local_logs_;
    nlohmann::json logs_ = nlohmann::json::array();
    std::map<std::uint64_t, Request> requests_;
    std::uint64_t next_request_id_ = 1;
    std::uint64_t next_subscription_ = 1;
    // A close or visibility event may drop the roster before a pending create's owner sees the loss.
    std::optional<std::uint64_t> last_lost_roster_identity_;
    std::optional<UsersRoster> users_roster_;
};

} // namespace wave
