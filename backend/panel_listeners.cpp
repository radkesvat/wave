#include "panel_listeners.h"

#include "listener_socket.h"

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <future>
#include <iostream>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace wave {
namespace {

bool same_address(std::string_view first, std::string_view second)
{
    if (first == second) {
        return true;
    }
    in6_addr a{}, b{};
    return ::inet_pton(AF_INET6, std::string(first).c_str(), &a) == 1 &&
           ::inet_pton(AF_INET6, std::string(second).c_str(), &b) == 1 && std::memcmp(&a, &b, sizeof(a)) == 0;
}

void make_accept_nonblocking(socket_t descriptor)
{
#ifdef _WIN32
    u_long enabled = 1;
    ::ioctlsocket(descriptor, FIONBIO, &enabled);
#else
    const auto flags = ::fcntl(descriptor, F_GETFL);
    if (flags != -1) {
        ::fcntl(descriptor, F_SETFL, flags | O_NONBLOCK);
    }
#endif
}

struct RunningListener {
    explicit RunningListener(std::unique_ptr<httplib::Server> replacement)
        : server(std::move(replacement)), socket(dynamic_cast<ListenerSocket&>(*server))
    {
        // A transferred accept socket must stay open while the old workers drain.
        // Poll briefly and use nonblocking accept so they can observe its removal.
        server->set_idle_interval(std::chrono::milliseconds(25));
        server->set_socket_options([](socket_t descriptor) {
#ifdef _WIN32
            httplib::set_socket_opt(descriptor, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
            httplib::set_socket_opt(descriptor, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
            make_accept_nonblocking(descriptor);
        });
    }

    ~RunningListener() { stop(); }

    void bind(const std::string& host, int requested)
    {
        const auto bound = requested == 0 ? server->bind_to_any_port(host)
                                          : (server->bind_to_port(host, requested) ? requested : 0);
        if (bound <= 0) {
            throw std::runtime_error(requested == 0 ? "Could not allocate a port for the panel listener."
                : "Could not bind to port " + std::to_string(requested) + " on " + host + '.');
        }
        sockaddr_storage local{};
        socklen_t bytes = sizeof(local);
        char numeric_host[NI_MAXHOST];
        if (::getsockname(socket.bound_socket(), reinterpret_cast<sockaddr*>(&local), &bytes) != 0 ||
            ::getnameinfo(reinterpret_cast<const sockaddr*>(&local), bytes, numeric_host, sizeof(numeric_host), nullptr, 0,
                          NI_NUMERICHOST) != 0) {
            throw std::runtime_error("Could not identify the address of the bound Wave listener.");
        }
        address = numeric_host;
        port = bound;
    }

    // Reserve the entire request pool and park its accept worker before committing
    // a route. An abandoned plan can then release both without accepting a request.
    void prepare_worker()
    {
        if (worker.joinable()) {
            return;
        }
        try {
            if (!make_queue) {
                make_queue = server->new_task_queue;
                server->new_task_queue = [this] { return prepared_queue.release(); };
            }
            prepared_queue.reset(make_queue());
            if (!prepared_queue) {
                throw std::runtime_error("The HTTP request queue is unavailable.");
            }
            std::promise<void> ready;
            auto acknowledgement = ready.get_future();
            activation.emplace();
            worker = std::jthread([this, gate = activation->get_future(), ready = std::move(ready)]() mutable {
                ready.set_value();
                if (!gate.get()) {
                    return;
                }
                try {
                    if (!server->listen_after_bind() && available()) {
                        server->stop();
                    }
                } catch (const std::exception& error) {
                    server->stop();
                    std::cerr << "Could not serve Wave requests on port " << port << ". " << error.what() << '\n';
                }
            });
            acknowledgement.get();
        } catch (const std::exception& error) {
            throw std::runtime_error("Could not start the Wave listener on port " + std::to_string(port) +
                                     ". " + error.what());
        }
    }

    void start()
    {
        prepare_worker();
        if (activation) {
            activation->set_value(true);
            activation.reset();
        }
    }

    void stop()
    {
        if (activation) {
            activation->set_value(false);
            activation.reset();
        }
        server->stop();
    }

    void join()
    {
        if (worker.joinable()) {
            worker.join();
        }
    }

    bool available() const { return socket.bound_socket() != INVALID_SOCKET; }

    std::unique_ptr<httplib::Server> server;
    ListenerSocket& socket;
    std::string address;
    int port = 0;
    struct ShutdownQueue {
        void operator()(httplib::TaskQueue* queue) const
        {
            queue->shutdown();
            delete queue;
        }
    };
    std::function<httplib::TaskQueue*()> make_queue;
    std::unique_ptr<httplib::TaskQueue, ShutdownQueue> prepared_queue;
    std::optional<std::promise<bool>> activation;
    std::jthread worker;
};

using ActiveListeners = std::map<int, std::shared_ptr<RunningListener>>;

std::optional<in_addr> mapped_ipv4(const std::string& address)
{
    in_addr ipv4{};
    in6_addr ipv6{};
    if (::inet_pton(AF_INET, address.c_str(), &ipv4) == 1) {
        return ipv4;
    }
    if (::inet_pton(AF_INET6, address.c_str(), &ipv6) == 1 && IN6_IS_ADDR_V4MAPPED(&ipv6)) {
        std::memcpy(&ipv4, ipv6.s6_addr + 12, sizeof(ipv4));
        return ipv4;
    }
    return std::nullopt;
}

bool bind_addresses_overlap(const std::string& first, const std::string& second)
{
    if (first == second || first == "::" || second == "::") {
        return true; // Wave's IPv6 wildcard also accepts IPv4.
    }
    const auto left = mapped_ipv4(first);
    const auto right = mapped_ipv4(second);
    return left && right && (left->s_addr == right->s_addr || left->s_addr == 0 || right->s_addr == 0);
}

void prepare_bind(RunningListener& next, const std::string& host, int port,
                  const std::shared_ptr<RunningListener>& previous)
{
    if (previous && previous->available() && same_address(host, previous->address)) {
        next.address = previous->address;
        next.port = port;
        return;
    }
    try {
        next.bind(host, port);
    } catch (const std::runtime_error&) {
        if (!previous || !previous->available()) {
            throw;
        }
        // Wildcards and IPv4-mapped addresses can cover a socket Wave already
        // owns. Resolve the actual local address before deferring the bind.
        // A busy port belonging only to another process still fails now.
        next.server->stop();
        next.bind(host, 0);
        next.server->stop();
        if (!bind_addresses_overlap(next.address, previous->address)) {
            throw;
        }
        next.port = port;
    }
}

std::unique_ptr<httplib::Server> make_stats_listener(const RunningListener& active, bool tls)
{
#ifdef WAVE_ENABLE_AUTH
    if (tls) {
        return clone_tls_listener(*active.server);
    }
#else
    static_cast<void>(active);
    static_cast<void>(tls);
#endif
    return std::make_unique<TransferableListener<httplib::Server>>();
}

} // namespace

struct PreparedPanelListener {
    std::shared_ptr<RunningListener> admin;
    std::optional<ActiveListeners> stats;
};

struct PanelListeners::Impl {
    Impl(std::unique_ptr<httplib::Server> listener, PanelSettings settings, Configure configure)
        : configure(std::move(configure)), settings(std::move(settings)),
          admin(std::make_shared<RunningListener>(std::move(listener)))
    {
        try {
            admin->bind(this->settings.listen_host, this->settings.listen_port);
        } catch (const std::runtime_error&) {
            const auto& host = this->settings.listen_host;
            const auto endpoint = this->settings.tls ? "the authenticated HTTPS listener on port "
                                                    : (host.find(':') == host.npos ? host : '[' + host + ']') + ':';
            throw std::runtime_error("Could not bind to " + endpoint + std::to_string(this->settings.listen_port));
        }
        admin->prepare_worker();
    }

    std::shared_ptr<RunningListener> owned(int port) const
    {
        if (port == admin->port) {
            return admin;
        }
        const auto found = stats.find(port);
        return found == stats.end() ? nullptr : found->second;
    }

    void publish_stats_locked(ActiveListeners next)
    {
        for (auto& [port, previous] : stats) {
            const auto replace = next.find(port);
            if (replace == next.end() || replace->second != previous) {
                previous->stop();
                retired.push_back(std::move(previous));
            }
        }
        stats = std::move(next);
        for (auto& [port, listener] : stats) {
            listener->start();
        }
        event.notify_one();
    }

    UserStatsListenerPlan prepare_stats(const std::set<int>& ports, bool tolerate_errors,
                                       const PanelListenerRestart* restart)
    {
        std::lock_guard lock(mutex);
        if (stopping) {
            throw std::runtime_error("Wave is shutting down.");
        }
        const auto prepared = restart ? restart->prepared : nullptr;
        const auto& target_admin = prepared ? prepared->admin : admin;
        const auto& target_settings = restart ? restart->settings : settings;
        const bool secure = target_settings.tls.has_value();
        const bool supported = !user_stats_listener_origin(target_settings, target_admin->port).empty();
        ActiveListeners next;
        UserStatsListenerPlan result;
        for (const int port : ports) {
            try {
                if (!supported) {
                    throw std::runtime_error("Enable HTTPS on the panel before activating User Stats. HTTP requires a numeric loopback bind address.");
                }
                if (port == target_admin->port) {
                    continue;
                }
                const auto existing = owned(port);
                const bool transferable = existing && existing->available() && existing->address == target_admin->address;
                if (!restart && transferable) {
                    next.emplace(port, existing);
                    continue;
                }
                auto listener = std::make_shared<RunningListener>(make_stats_listener(*target_admin, secure));
                prepare_bind(*listener, target_admin->address, port, existing);
                // Public page and stats requests are independent. Avoid carrying an
                // idle connection into a later promotion of this socket to admin.
                listener->server->set_keep_alive_max_count(1);
                // Each dedicated port has its own queue. Bound the total cost per
                // port instead of scaling its worker count with machine CPUs.
                listener->server->new_task_queue = [] { return new httplib::ThreadPool(2, 8, 32); };
                configure(*listener->server, target_settings, port, false);
                listener->prepare_worker();
                next.emplace(port, std::move(listener));
            } catch (const std::exception& error) {
                if (!tolerate_errors) {
                    throw;
                }
                result.unavailable.emplace(port, error.what());
            }
        }
        result.publish = [this, prepared, next = std::move(next)]() mutable {
            std::lock_guard lock(mutex);
            if (!stopping) {
                if (prepared) {
                    if (!prepared->admin->available()) {
                        // Pause the old accept queue before acknowledging the new
                        // admin URL. An immediate reconnect must reach the new role.
                        const auto previous = owned(prepared->admin->port);
                        if (previous && previous->address == prepared->admin->address) {
                            prepared->admin->socket.adopt_socket(previous->socket.release_socket());
                            admin_socket_transferred = previous == admin && prepared->admin->available();
                        }
                    }
                    prepared->stats = std::move(next);
                } else {
                    publish_stats_locked(std::move(next));
                }
            }
        };
        return result;
    }

    mutable std::mutex mutex;
    std::condition_variable event;
    Configure configure;
    PanelSettings settings;
    std::shared_ptr<RunningListener> admin;
    ActiveListeners stats;
    std::vector<std::shared_ptr<RunningListener>> retired;
    std::optional<PanelListenerRestart> pending_restart;
    bool stopping = false;
    bool admin_socket_transferred = false;
};

PanelListeners::PanelListeners(std::unique_ptr<httplib::Server> listener, PanelSettings settings, Configure configure)
    : impl_(std::make_unique<Impl>(std::move(listener), std::move(settings), std::move(configure)))
{
}

PanelListeners::~PanelListeners() { stop(); }

UserStatsListenerState PanelListeners::active() const
{
    std::lock_guard lock(impl_->mutex);
    return {impl_->settings, impl_->admin->port};
}

UserStatsListeners PanelListeners::user_stats()
{
    return {[this] { return active(); },
            [this](const std::set<int>& ports, bool tolerate_errors, const PanelListenerRestart* restart) {
                return impl_->prepare_stats(ports, tolerate_errors, restart);
            },
            [this] {
                std::lock_guard lock(impl_->mutex);
                impl_->settings.listen_port = impl_->admin->port;
            },
            [this](int port) {
                std::lock_guard lock(impl_->mutex);
                if (port == impl_->admin->port) {
                    return true;
                }
                const auto found = impl_->stats.find(port);
                return found != impl_->stats.end() && found->second->available();
            }};
}

PanelListenerRestart PanelListeners::prepare_restart(std::unique_ptr<httplib::Server> listener, PanelSettings settings)
{
    std::lock_guard lock(impl_->mutex);
    if (impl_->stopping) {
        throw std::runtime_error("Wave is shutting down.");
    }
    auto replacement = std::make_shared<RunningListener>(std::move(listener));
    const auto existing = impl_->owned(settings.listen_port);
    const auto& host = existing && settings.listen_host == impl_->settings.listen_host
                           ? existing->address : settings.listen_host;
    try {
        prepare_bind(*replacement, host, settings.listen_port, existing);
    } catch (const std::runtime_error&) {
        if (settings.listen_port == 0) {
            throw;
        }
        throw std::runtime_error("Could not bind the panel listener to port " + std::to_string(settings.listen_port) + '.');
    }
    const int port = replacement->port;
    impl_->configure(*replacement->server, settings, port, true);
    replacement->prepare_worker();
    auto prepared = std::make_shared<PreparedPanelListener>();
    prepared->admin = std::move(replacement);
    return {std::move(prepared), std::move(settings), port};
}

void PanelListeners::request_restart(PanelListenerRestart restart)
{
    std::lock_guard lock(impl_->mutex);
    if (!impl_->stopping) {
        impl_->pending_restart.emplace(std::move(restart));
        impl_->event.notify_one();
    }
}

void PanelListeners::activate_restart(PanelListenerRestart restart, const std::function<void(std::string)>& switched)
{
    auto& next_admin = restart.prepared->admin;
    auto next_stats = restart.prepared->stats ? std::move(*restart.prepared->stats) : ActiveListeners{};
    std::shared_ptr<RunningListener> previous_admin;
    ActiveListeners previous_stats;
    {
        std::lock_guard lock(impl_->mutex);
        previous_admin = impl_->admin;
        if (restart.prepared->stats) {
            previous_stats = impl_->stats;
        } else if (const auto previous = impl_->stats.find(next_admin->port); previous != impl_->stats.end()) {
            previous_stats.emplace(previous->first, previous->second);
        }
        const auto stop_or_transfer = [&](RunningListener& previous) {
            const auto stats = next_stats.find(previous.port);
            const auto next = next_admin->port == previous.port ? next_admin
                            : stats != next_stats.end() ? stats->second : nullptr;
            if (next && !next->available() && next->address == previous.address) {
                next->socket.adopt_socket(previous.socket.release_socket());
            }
            previous.stop();
        };
        stop_or_transfer(*previous_admin);
        for (const auto& [port, previous] : previous_stats) {
            stop_or_transfer(*previous);
        }
    }

    // Request workers can take workspace locks while their server stops.
    previous_admin->join();
    for (const auto& [port, previous] : previous_stats) {
        previous->join();
    }

    std::string failure;
    try {
        const auto finish_bind = [](RunningListener& listener) {
            if (!listener.available()) {
                listener.bind(listener.address, listener.port);
            }
        };
        finish_bind(*next_admin);
        for (const auto& [port, listener] : next_stats) {
            finish_bind(*listener);
        }
    } catch (const std::runtime_error& error) {
        // The workspace has committed. Restore the old admin endpoint and let
        // Wave reconcile the restored routes against that surviving listener.
        const auto undo = [&](RunningListener& listener) {
            if (listener.available() && listener.port == previous_admin->port &&
                listener.address == previous_admin->address) {
                previous_admin->socket.adopt_socket(listener.socket.release_socket());
            }
            listener.stop();
        };
        undo(*next_admin);
        for (const auto& [port, listener] : next_stats) {
            undo(*listener);
        }
        next_stats.clear();
        next_admin.reset();
        if (!previous_admin->available()) {
            previous_admin->bind(previous_admin->address, previous_admin->port);
        }
        previous_admin->prepare_worker();
        failure = "Could not activate the restored listeners. " + std::string(error.what()) +
                  " Wave resumed the previous panel listener on " + previous_admin->address +
                  " port " + std::to_string(previous_admin->port) + ". The saved settings are pending.";
    }

    {
        std::lock_guard lock(impl_->mutex);
        impl_->admin_socket_transferred = false;
        if (failure.empty()) {
            impl_->settings = std::move(restart.settings);
            impl_->admin = std::move(next_admin);
            if (restart.prepared->stats) {
                impl_->stats = std::move(next_stats);
            } else {
                impl_->stats.erase(impl_->admin->port);
            }
        } else {
            for (const auto& [port, listener] : previous_stats) {
                impl_->stats.erase(port);
            }
        }
    }
    switched(std::move(failure));
    std::lock_guard lock(impl_->mutex);
    impl_->admin->start();
    for (const auto& [port, listener] : impl_->stats) {
        listener->start();
    }
}

void PanelListeners::start()
{
    std::lock_guard lock(impl_->mutex);
    impl_->configure(*impl_->admin->server, impl_->settings, impl_->admin->port, true);
    impl_->admin->start();
}

bool PanelListeners::failed() const
{
    std::lock_guard lock(impl_->mutex);
    return !impl_->admin_socket_transferred && !impl_->admin->available();
}

std::optional<PanelListenerRestart> PanelListeners::wait_for_restart(std::chrono::milliseconds timeout)
{
    std::vector<std::shared_ptr<RunningListener>> retired;
    std::unique_lock lock(impl_->mutex);
    impl_->event.wait_for(lock, timeout, [&] {
        return impl_->pending_restart.has_value() || !impl_->retired.empty();
    });
    retired.swap(impl_->retired);
    return std::exchange(impl_->pending_restart, std::nullopt);
}

void PanelListeners::stop()
{
    std::vector<std::shared_ptr<RunningListener>> retired;
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->stopping) {
            return;
        }
        impl_->stopping = true;
        impl_->admin->stop();
        retired.push_back(impl_->admin);
        for (auto& [port, listener] : impl_->stats) {
            listener->stop();
            retired.push_back(std::move(listener));
        }
        impl_->stats.clear();
        retired.insert(retired.end(), std::make_move_iterator(impl_->retired.begin()),
                       std::make_move_iterator(impl_->retired.end()));
        impl_->retired.clear();
        impl_->pending_restart.reset();
    }
    for (const auto& listener : retired) {
        listener->join();
    }
}

} // namespace wave
