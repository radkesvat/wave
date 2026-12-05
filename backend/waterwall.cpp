#include "waterwall.h"

#include "child_process.h"
#include "waterwall_install.h"
#include "waterwall_schematic.h"
#include "waterwall_schematic_file.h"

#include <nlohmann/json.hpp>

#include <cerrno>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace wave {
namespace {

using namespace std::chrono_literals;
namespace fs = std::filesystem;

constexpr auto startup_confirmation_delay = 1500ms;

bool trusted(const struct stat& info)
{
    return (info.st_uid == ::geteuid() || info.st_uid == 0) && !(info.st_mode & (S_IWGRP | S_IWOTH));
}

bool trusted_directory(const fs::path& path)
{
    struct stat info{};
    return ::lstat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode) && trusted(info);
}

bool prepare_directory(const fs::path& path)
{
    return (::mkdir(path.c_str(), 0700) == 0 || errno == EEXIST) && trusted_directory(path);
}

int core_input(const char* label, std::string_view json)
{
    const int fd = above_stdio(::memfd_create(label, MFD_CLOEXEC | MFD_ALLOW_SEALING));
    if (fd < 0) {
        return -1;
    }
    if (::fchmod(fd, S_IRUSR | S_IWUSR) != 0) {
        ::close(fd);
        return -1;
    }
    while (!json.empty()) {
        const auto written = ::write(fd, json.data(), json.size());
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            ::close(fd);
            return -1;
        }
        json.remove_prefix(static_cast<std::size_t>(written));
    }
    constexpr int seals = F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL;
    if (::lseek(fd, 0, SEEK_SET) < 0 || ::fcntl(fd, F_ADD_SEALS, seals) < 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

// Takes ownership of the configuration descriptor.
pid_t launch(const fs::path& executable, const fs::path& directory, int input, std::span<const int> configs)
{
    int result_pipe[2];
    if (::pipe2(result_pipe, O_CLOEXEC) != 0) {
        ::close(input);
        return -1;
    }
    result_pipe[1] = above_stdio(result_pipe[1]);
    if (result_pipe[1] < 0) {
        ::close(result_pipe[0]);
        ::close(input);
        return -1;
    }
    const auto descriptor_limit = open_file_limit();
    const auto parent = ::getpid();
    const char* program = executable.c_str();
    const char* working_dir = directory.c_str();
    const auto child = ::fork();
    if (child == 0) {
        // Keep the child tied to the sampler even when Wave is terminated by a signal.
        ::close(result_pipe[0]);
        if (::prctl(PR_SET_PDEATHSIG, SIGKILL) == 0 && ::getppid() == parent && ::chdir(working_dir) == 0 &&
            ::dup2(input, STDIN_FILENO) >= 0) {
            ::close(input);
            close_inherited_files(result_pipe[1], descriptor_limit, configs);
            // WaterWall opens these read-only copies by their /proc/self/fd paths.
            if (std::ranges::all_of(configs, [](int fd) { return ::fcntl(fd, F_SETFD, 0) == 0; })) {
                ::execl(program, program, "--config:stdin", static_cast<char*>(nullptr));
            }
        }
        const char failed = 1;
        const auto written = ::write(result_pipe[1], &failed, sizeof(failed));
        static_cast<void>(written);
        ::_exit(127);
    }
    ::close(input);
    ::close(result_pipe[1]);
    char failed;
    ssize_t received;
    do {
        received = ::read(result_pipe[0], &failed, sizeof(failed));
    } while (received < 0 && errno == EINTR);
    ::close(result_pipe[0]);
    // The close-on-exec pipe returns EOF when the program has been launched.
    if (child > 0 && received != 0) {
        ::kill(child, SIGKILL);
        while (::waitpid(child, nullptr, 0) < 0 && errno == EINTR) {
        }
        return -1;
    }
    return child;
}

} // namespace

struct WaterWall::PendingConfig {
    std::string settings;
    std::vector<int> files;

    ~PendingConfig()
    {
        for (const int file : files) {
            ::close(file);
        }
    }
};

WaterWall::WaterWall(const fs::path& directory, std::string_view version)
    : working_dir_(directory),
      release_dir_(waterwall_release_directory(waterwall_bin_directory(directory), version)),
      executable_(release_dir_ / "Waterwall")
{
    if (!prepare_directory(release_dir_.parent_path()) || !prepare_directory(release_dir_)) {
        error_ = "Cannot create or use the WaterWall release directory.";
    }
}

WaterWall::~WaterWall()
{
    if (pid_ > 0) {
        ::kill(pid_, SIGKILL);
        while (::waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {
        }
    }
}

std::string_view WaterWall::state() const
{
    if (installation_.valid()) {
        return "installing";
    }
    if (pending_config_) {
        return "starting";
    }
    if (pid_ > 0) {
        return stop_deadline_ ? "stopping" : "running";
    }
    return installed() ? "stopped" : "missing";
}

const std::string& WaterWall::error() const
{
    return error_;
}

std::string_view WaterWall::startup_status() const
{
    return startup_status_;
}

pid_t WaterWall::running_pid() const
{
    return stop_deadline_ ? -1 : pid_;
}

bool WaterWall::installed() const
{
    struct stat info{};
    return trusted_directory(release_dir_.parent_path()) && trusted_directory(release_dir_) &&
           ::lstat(executable_.c_str(), &info) == 0 && S_ISREG(info.st_mode) && trusted(info) &&
           !(info.st_mode & (S_ISUID | S_ISGID)) && ::access(executable_.c_str(), X_OK) == 0;
}

void WaterWall::install_if_missing(const nlohmann::json& schematic)
{
    if (state() == "missing") {
        error_ = install(schematic);
    }
}

std::string WaterWall::install(const nlohmann::json& schematic)
{
    if (state() != "missing") {
        return "WaterWall is already installed or an operation is in progress.";
    }
    if (!prepare_directory(release_dir_.parent_path()) || !prepare_directory(release_dir_)) {
        return "Cannot create or use the WaterWall release directory.";
    }
    std::packaged_task<std::string(std::stop_token)> task(
        [directory = release_dir_, schematic](std::stop_token stop) {
            try {
                return install_waterwall(directory, schematic, stop);
            } catch (const std::exception&) {
                return std::string("WaterWall installation could not be completed.");
            }
        });
    auto result = task.get_future();
    try {
        installer_ = std::jthread(std::move(task));
    } catch (const std::system_error&) {
        return "Cannot start the WaterWall installer.";
    }
    installation_ = std::move(result);
    error_.clear();
    return {};
}

std::string WaterWall::start(const nlohmann::json& settings, std::string_view config_list_key,
                            std::span<const std::string> configs)
{
    if (state() != "stopped") {
        return "WaterWall must be installed and stopped before it can be started.";
    }
    auto pending = std::make_unique<PendingConfig>();
    pending->files.reserve(configs.size());
    auto effective = settings;
    auto& paths = effective[config_list_key] = nlohmann::json::array();
    for (const auto& config : configs) {
        const int file = core_input("config.json", config);
        if (file < 0) {
            return "Cannot prepare a WaterWall node configuration.";
        }
        pending->files.push_back(file);
        paths.push_back("/proc/self/fd/" + std::to_string(file));
    }
    pending->settings = effective.dump();
    error_.clear();
    pending_config_ = std::move(pending);
    startup_status_ = "pending";
    return {};
}

std::string WaterWall::stop()
{
    if (state() != "running") {
        return "WaterWall must be running before it can be stopped.";
    }
    if (::kill(pid_, SIGTERM) != 0 && errno != ESRCH) {
        return "Cannot signal the WaterWall process.";
    }
    stop_deadline_ = std::chrono::steady_clock::now() + 5s;
    if (startup_status_ == "pending") {
        startup_status_ = "cancelled";
    }
    return {};
}

void WaterWall::update()
{
    if (installation_.valid() && installation_.wait_for(0s) == std::future_status::ready) {
        error_ = installation_.get();
    }
    if (pending_config_) {
        if (!installed()) {
            error_ = "Cannot launch the WaterWall executable.";
        } else if (const int input = core_input("core.json", pending_config_->settings); input < 0) {
            error_ = "Cannot prepare the WaterWall core configuration.";
        } else if ((pid_ = launch(executable_, working_dir_, input, pending_config_->files)) < 0) {
            error_ = "Cannot launch the WaterWall executable.";
        }
        pending_config_.reset();
        if (pid_ <= 0) {
            startup_status_ = "failed";
            return;
        }
        startup_confirmation_at_ = std::chrono::steady_clock::now() + startup_confirmation_delay;
    }
    if (pid_ <= 0) {
        return;
    }
    const auto child = ::waitpid(pid_, nullptr, WNOHANG);
    if (child > 0 || (child < 0 && errno == ECHILD)) {
        if (!stop_deadline_) {
            error_ = "WaterWall exited. Check its configuration and logs.";
        }
        if (startup_status_ == "pending") {
            startup_status_ = "failed";
        }
        pid_ = -1;
        stop_deadline_.reset();
    } else if (stop_deadline_ && std::chrono::steady_clock::now() >= *stop_deadline_) {
        ::kill(pid_, SIGKILL);
    } else if (child == 0 && startup_status_ == "pending" &&
               std::chrono::steady_clock::now() >= startup_confirmation_at_) {
        startup_status_ = "succeeded";
    }
}

void WaterWall::shutdown()
{
    pending_config_.reset();
    installer_.request_stop();
    if (pid_ > 0 && !stop_deadline_ && !stop().empty()) {
        return;
    }
    while (pid_ > 0) {
        update();
        if (pid_ > 0) {
            std::this_thread::sleep_for(25ms);
        }
    }
}

} // namespace wave
