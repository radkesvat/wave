#include "root_waterwall.h"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <utility>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace wave {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

class Socket {
  public:
    Socket() : fd(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0)) {}
    ~Socket()
    {
        if (fd >= 0) {
            ::close(fd);
        }
    }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    const int fd;
};

bool ready(int fd, short events, Clock::time_point deadline)
{
    struct pollfd socket{fd, events, 0};
    for (;;) {
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (remaining <= 0) {
            return false;
        }
        const int result = ::poll(&socket, 1, static_cast<int>(remaining));
        if (result >= 0 || errno != EINTR) {
            return result > 0 && (socket.revents & (events | POLLHUP));
        }
    }
}

std::string bridge_request(const std::string& path, const std::string& request)
{
    const Socket socket;
    if (socket.fd < 0) {
        return {};
    }
    struct sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    const auto deadline = Clock::now() + 2s;
    if (::connect(socket.fd, reinterpret_cast<const struct sockaddr*>(&address), sizeof(address)) < 0) {
        int error = 0;
        socklen_t length = sizeof(error);
        if (errno != EINPROGRESS || !ready(socket.fd, POLLOUT, deadline) ||
            ::getsockopt(socket.fd, SOL_SOCKET, SO_ERROR, &error, &length) != 0 || error != 0) {
            return {};
        }
    }
    struct ucred peer{};
    socklen_t length = sizeof(peer);
    if (::getsockopt(socket.fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) != 0 || peer.uid != 0) {
        return {};
    }
    const auto line = request + '\n';
    const char* cursor = line.data();
    const char* const end = cursor + line.size();
    while (cursor != end && ready(socket.fd, POLLOUT, deadline)) {
        const auto written = ::send(socket.fd, cursor, end - cursor, MSG_NOSIGNAL);
        if (written > 0) {
            cursor += written;
        } else if (written == 0 || (errno != EINTR && errno != EAGAIN)) {
            return {};
        }
    }
    if (cursor != end) {
        return {};
    }
    std::array<char, 32> buffer{};
    std::size_t used = 0;
    while (used < buffer.size() && ready(socket.fd, POLLIN, deadline)) {
        const auto received = ::recv(socket.fd, buffer.data() + used, buffer.size() - used, 0);
        if (received > 0) {
            used += static_cast<std::size_t>(received);
            if (const auto line_end = std::string_view(buffer.data(), used).find('\n'); line_end != std::string_view::npos) {
                return line_end + 1 == used ? std::string(buffer.data(), line_end) : std::string{};
            }
        } else if (received == 0 || (errno != EINTR && errno != EAGAIN)) {
            break;
        }
    }
    return {};
}

RootWaterWall::Status service_status(std::string state)
{
    if (state == "running" || state == "stopped" || state == "starting" || state == "stopping") {
        return {std::move(state), {}};
    }
    if (state == "failed") {
        return {std::move(state), "The WaterWall service failed. Check its systemd journal on the server."};
    }
    return {"unavailable", "The root-managed WaterWall service is unavailable. Check its bridge on the server."};
}

} // namespace

RootWaterWall::RootWaterWall(std::string socket_path) : socket_path_(std::move(socket_path))
{
    if (socket_path_.empty() || socket_path_.front() != '/' ||
        socket_path_.size() >= sizeof(sockaddr_un::sun_path)) {
        throw std::runtime_error("WAVE_WATERWALL_SOCKET must be an absolute Unix socket path.");
    }
    worker_ = std::jthread([this](std::stop_token stop) { run(stop); });
}

RootWaterWall::Status RootWaterWall::status() const
{
    std::lock_guard lock(mutex_);
    return status_;
}

std::string RootWaterWall::request(std::string_view action)
{
    std::lock_guard lock(mutex_);
    if (status_.state == "unavailable") {
        return "The root-managed WaterWall service is unavailable.";
    }
    if (status_.state == "starting" || status_.state == "stopping") {
        return "Wait for the current WaterWall service operation to finish.";
    }
    if (action == "start" && (status_.state == "stopped" || status_.state == "failed")) {
        status_.state = "starting";
    } else if ((action == "stop" || action == "restart") && status_.state == "running") {
        status_.state = action == "stop" ? "stopping" : "starting";
    } else {
        return "That operation is unavailable in the current WaterWall service state.";
    }
    pending_ = action;
    status_.error.clear();
    wake_.notify_one();
    return {};
}

void RootWaterWall::run(std::stop_token stop)
{
    std::string operation_error;
    std::unique_lock lock(mutex_);
    while (!stop.stop_requested()) {
        const auto action = std::exchange(pending_, {});
        lock.unlock();
        if (!action.empty()) {
            operation_error = bridge_request(socket_path_, action) == "OK"
                ? std::string{} : "Could not " + action + " the root-managed WaterWall service.";
        }
        auto next = service_status(bridge_request(socket_path_, "status"));
        lock.lock();
        if (pending_.empty()) {
            if (!operation_error.empty() && next.error.empty()) {
                next.error = operation_error;
            }
            status_ = std::move(next);
        }
        wake_.wait_for(lock, stop, 1s, [this] { return !pending_.empty(); });
    }
}

} // namespace wave
