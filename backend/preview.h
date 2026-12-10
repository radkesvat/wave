#pragma once

#include "auth.h"
#include "panel_settings.h"

#include <functional>
#include <map>
#include <memory>
#include <set>

namespace httplib {
class Server;
}

namespace wave {

class AuthStore;
class PanelDatabase;
struct HostMetricsPaths;

struct PreparedPanelListener;

struct PanelListenerRestart {
    std::shared_ptr<PreparedPanelListener> prepared;
    PanelSettings settings;
    int port;
};

using PreparePanelRestart = std::function<PanelListenerRestart(std::unique_ptr<httplib::Server>, PanelSettings)>;
using RestartPanel = std::function<void(PanelListenerRestart)>;

struct UserStatsListenerState {
    PanelSettings settings;
    int port;
};

struct UserStatsListenerPlan {
    std::map<int, std::string> unavailable;
    std::function<void()> publish;
};

struct UserStatsListeners {
    std::function<UserStatsListenerState()> active;
    std::function<UserStatsListenerPlan(const std::set<int>& ports, bool tolerate_errors,
                                        const PanelListenerRestart* restart)> prepare;
    std::function<void()> pin_admin_port;
    std::function<bool(int port)> serving;
};

enum class PanelProcessAction { none, stop, restart };

struct PreviewRoutes {
    std::function<void(httplib::Server&, const std::string&)> configure;
    std::function<void(std::string)> finish_listener_restart;
    std::function<void()> request_shutdown;
    std::function<PanelProcessAction()> take_process_action;
    UserStatsRoutes user_stats;
};

PreviewRoutes make_preview_routes(std::shared_ptr<AuthStore> store, std::shared_ptr<PanelDatabase> database,
                                  PreparePanelRestart prepare_restart, RestartPanel restart_panel,
                                  bool log_panel_events, HostMetricsPaths metrics_paths,
                                  UserStatsListeners stats_listeners);

} // namespace wave
