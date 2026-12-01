#pragma once

#include "preview.h"

#include <chrono>
#include <memory>

namespace wave {

class PanelListeners {
  public:
    using Configure = std::function<void(httplib::Server&, const PanelSettings&, int, bool admin)>;

    PanelListeners(std::unique_ptr<httplib::Server> listener, PanelSettings settings, Configure configure);
    ~PanelListeners();

    UserStatsListenerState active() const;
    UserStatsListeners user_stats();
    PanelListenerRestart prepare_restart(std::unique_ptr<httplib::Server> listener, PanelSettings settings);
    void request_restart(PanelListenerRestart restart);
    void activate_restart(PanelListenerRestart restart, const std::function<void(std::string)>& switched);

    void start();
    bool failed() const;
    std::optional<PanelListenerRestart> wait_for_restart(std::chrono::milliseconds timeout);
    void stop();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace wave
