#pragma once

#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#include <sys/types.h>

namespace wave {

// The workspace serializes calls. The sampler calls update from one long-lived thread.
class WaterWall {
  public:
    WaterWall(const std::filesystem::path& directory, std::string_view version);
    ~WaterWall();

    bool installed() const;
    std::string_view state() const;
    std::string_view startup_status() const;
    pid_t running_pid() const;
    const std::string& error() const;
    void install_if_missing(const nlohmann::json& schematic);
    std::string install(const nlohmann::json& schematic);
    std::string start(const nlohmann::json& settings, std::string_view config_list_key,
                      std::span<const std::string> configs);
    std::string stop();
    void update();
    void shutdown();

  private:
    struct PendingConfig;
    std::filesystem::path working_dir_;
    std::filesystem::path release_dir_;
    std::filesystem::path executable_;
    std::future<std::string> installation_;
    std::jthread installer_;
    std::string error_;
    std::string_view startup_status_ = "idle";
    std::chrono::steady_clock::time_point startup_confirmation_at_;
    pid_t pid_ = -1;
    std::unique_ptr<PendingConfig> pending_config_;
    std::optional<std::chrono::steady_clock::time_point> stop_deadline_;
};

} // namespace wave
