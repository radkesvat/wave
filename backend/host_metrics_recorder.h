#pragma once

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>

namespace wave {

struct HostMetricsPaths {
    std::filesystem::path runtime_dir;
    std::filesystem::path archive_dir;
    bool protect_managed_installs = false;
};

HostMetricsPaths default_host_metrics_paths();

struct HostMetricsRange {
    enum class Mode { history, raw, minutes };
    static constexpr std::size_t default_buckets = 720;
    static constexpr std::size_t max_buckets = 1200;
    static constexpr auto retention = std::chrono::days{30};
    static constexpr auto max_raw_duration = std::chrono::minutes{10};

    std::chrono::sys_time<std::chrono::milliseconds> from;
    std::chrono::sys_time<std::chrono::milliseconds> to;
    std::size_t buckets = default_buckets;
    Mode mode = Mode::history;
};

struct HostMetricsHistoryResult {
    std::string body;
    std::string error;
    bool raw_limit_exceeded = false;
};

class HostMetricsRecorder {
  public:
    explicit HostMetricsRecorder(HostMetricsPaths paths);
    ~HostMetricsRecorder();

    void update(nlohmann::json& server) const;
    void release();
    HostMetricsHistoryResult range(HostMetricsRange request) const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace wave
