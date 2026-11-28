#pragma once

#include <condition_variable>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

namespace wave {

class RootWaterWall {
  public:
    struct Status {
        std::string state = "unavailable";
        std::string error;
    };

    explicit RootWaterWall(std::string socket_path);
    Status status() const;
    std::string request(std::string_view action);

  private:
    void run(std::stop_token stop);

    const std::string socket_path_;
    mutable std::mutex mutex_;
    std::condition_variable_any wake_;
    Status status_;
    std::string pending_;
    std::jthread worker_;
};

} // namespace wave
