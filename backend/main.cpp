#include "auth.h"
#include "auth_store.h"
#include "console.h"
#include "core_config_files.h"
#include "host_metrics_recorder.h"
#include "local_cli.h"
#include "panel_listeners.h"
#include "panel_settings.h"
#include "preview.h"
#include "waterwall_schematic.h"
#include "waterwall_schematic_file.h"
#include "workspace_backup.h"

#include <httplib.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include <cerrno>
#include <unistd.h>

namespace {

std::atomic<bool> termination_requested = false;
static_assert(std::atomic<bool>::is_always_lock_free);

void request_termination(int) noexcept
{
    termination_requested.store(true, std::memory_order_relaxed);
}

struct Options {
    std::filesystem::path site_dir = "build/web-release/site";
    bool check_tls = false;
    bool check_settings = false;
    std::filesystem::path check_schematic;
    std::filesystem::path ready_file;
    std::filesystem::path metrics_root;
};

bool parse_options(int argc, char* argv[], Options& options)
{
    for (int i = 1; i < argc; ++i) {
        const std::string_view option = argv[i];
        if (option == "--check-tls") {
            options.check_tls = true;
            continue;
        }
        if (option == "--check-settings") {
            options.check_settings = true;
            continue;
        }
        if (option != "--site-dir" && option != "--check-schematic" && option != "--ready-file" &&
            option != "--metrics-root") {
            if (option.starts_with("--")) {
                std::cerr << "Unknown option: " << option.substr(0, option.find('=')) << '\n';
            } else {
                std::cerr << "Unexpected argument.\n";
            }
            return false;
        }

        const std::string_view value = ++i < argc ? argv[i] : "";
        if (value.empty() || value.starts_with("--")) {
            std::cerr << "Missing value for " << option << '\n';
            return false;
        }

        if (option == "--check-schematic") {
            options.check_schematic = value;
        } else if (option == "--ready-file") {
            options.ready_file = value;
        } else if (option == "--metrics-root") {
            options.metrics_root = value;
        } else {
            options.site_dir = value;
        }
    }
    if (options.check_tls && !options.check_schematic.empty()) {
        std::cerr << "Choose either --check-tls or --check-schematic.\n";
        return false;
    }
    if (options.check_settings && (options.check_tls || !options.check_schematic.empty())) {
        std::cerr << "Use --check-settings separately from other checks.\n";
        return false;
    }
    if (!options.ready_file.empty() && (options.check_tls || options.check_settings || !options.check_schematic.empty())) {
        std::cerr << "--ready-file requires starting the Wave listener.\n";
        return false;
    }
    if (options.metrics_root.empty()) {
        return true;
    }
    if (!options.metrics_root.is_absolute()) {
        std::cerr << "--metrics-root requires an absolute path.\n";
        return false;
    }
    for (const auto& component : options.metrics_root) {
        if (component == "." || component == "..") {
            std::cerr << "--metrics-root requires a path without '.' or '..' components.\n";
            return false;
        }
    }
    return true;
}

bool validate_site(const std::filesystem::path& site_dir, bool secure)
{
    std::error_code error;
    if (!std::filesystem::is_directory(site_dir, error)) {
        if (secure) {
            std::cerr << "Cannot access the authenticated site directory.\n";
        } else {
            std::cerr << "Cannot access site directory: " << site_dir << '\n';
        }
        return false;
    }

    for (const char* name : {"index.html", "index.js", "index.wasm"}) {
        const auto asset = site_dir / name;
        if (!std::filesystem::is_regular_file(asset, error)) {
            if (secure) {
                std::cerr << "Missing authenticated site asset " << name << '\n';
            } else {
                std::cerr << "Missing required site asset: " << asset << '\n';
            }
            return false;
        }
    }
    return true;
}

void configure_workspace_routes(httplib::Server& server, const std::shared_ptr<wave::AuthStore>& store,
                                const std::shared_ptr<wave::PanelDatabase>& database,
                                const wave::PreviewRoutes& preview, const std::string& listen_host)
{
    server.WebSocket(wave::panel_route("/ws"), [store, database](const httplib::Request& req, httplib::ws::WebSocket& socket) {
        using namespace std::chrono_literals;
        const auto session = wave::websocket_session(store, database, req);
        socket.set_read_timeout(1s);
        std::string message;
        while (const auto result = socket.read(message)) {
            if (!session()) {
                socket.close(httplib::ws::CloseStatus::PolicyViolation, "Session ended.");
                break;
            }
            if (result == httplib::ws::Text && !socket.send(message)) {
                break;
            }
        }
    });
    wave::configure_console_route(server, store, database);
    preview.configure(server, listen_host);
}

struct WorkspaceShutdown {
    const wave::PreviewRoutes& preview;
    wave::PanelDatabase& database;
    const std::filesystem::path& ready_file;

    ~WorkspaceShutdown()
    {
        if (!ready_file.empty()) {
            // In-flight requests must not republish readiness during a self-restart,
            // which keeps the service's main PID.
            database.observe_listener({});
            std::error_code ignored;
            std::filesystem::remove(ready_file, ignored);
        }
        preview.request_shutdown();
    }
};

} // namespace

int main(int argc, char* argv[])
{
    if (const auto result = wave::run_local_command(argc, argv)) {
        return *result;
    }
    Options options;
    if (!parse_options(argc, argv, options)) {
        std::cerr << "Usage: wave-backend [--site-dir PATH] [--metrics-root PATH] "
                     "[--check-settings | --check-tls | --check-schematic PATH]\n"
                     "       wave-backend --version\n";
        return EXIT_FAILURE;
    }

    wave::PanelSettings settings{};
    std::shared_ptr<wave::PanelDatabase> database;
    std::shared_ptr<wave::AuthStore> store;
    std::unique_ptr<httplib::Server> server;
    try {
        if (!options.check_schematic.empty()) {
            wave::load_waterwall_schematic_file(options.check_schematic);
            std::cout << "WaterWall schematic is valid.\n";
            return EXIT_SUCCESS;
        }
        const bool check_only = options.check_tls || options.check_settings;
        database = std::make_shared<wave::PanelDatabase>(argv[0], options.site_dir, check_only);
        if (!options.ready_file.empty()) {
            wave::validate_ready_file(options.ready_file, database->directory());
        }
        if (!check_only) {
            wave::recover_workspace_restore(*database);
        }
        settings = database->settings();
        if (!check_only && !validate_site(options.site_dir, settings.tls.has_value())) {
            return EXIT_FAILURE;
        }
        if (options.check_tls && !settings.tls) {
            throw std::runtime_error("TLS is disabled in wave-db.json.");
        }
        server = database->make_listener(settings);
        if (options.check_tls) {
            std::cout << "TLS configuration is valid.\n";
            return EXIT_SUCCESS;
        }
        if (options.check_settings) {
            const wave::AuthStore auth(database);
            // The editor stages the database without copying the release cache or configs.
            const auto& saved = database->initial_contents();
            if (const auto version = saved.find("waterwall_version"); version != saved.end() &&
                !wave::valid_waterwall_version(wave::schematic_text(*version))) {
                throw std::runtime_error("Invalid waterwall_version in wave-db.json.");
            }
            if (const auto configs = saved.find("core_configs"); configs != saved.end()) {
                if (const auto error = wave::core_config_registry_error(*configs); !error.empty()) {
                    throw std::runtime_error("core_configs in wave-db.json " + std::string(error));
                }
            }
            std::cout << "Wave settings are valid.\n";
            return EXIT_SUCCESS;
        }
        wave::select_waterwall_schematic(*database);
        store = std::make_shared<wave::AuthStore>(database);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }

    wave::PreviewRoutes preview;
    auto process_action = wave::PanelProcessAction::none;
    try {
        if (std::signal(SIGTERM, request_termination) == SIG_ERR) {
            throw std::runtime_error("Could not install the Wave shutdown signal handler.");
        }
        wave::PanelListeners listeners(std::move(server), std::move(settings),
            [&](httplib::Server& listener, const wave::PanelSettings& target, int port, bool admin) {
                const auto authority = target.tls ? wave::tls_authority(target.tls->domain, port) : "";
                wave::configure_authenticated_routes(listener, options.site_dir, store, database, target.tls.has_value(),
                                                     authority, target.listen_host, port, preview.user_stats, admin);
                if (admin) {
                    configure_workspace_routes(listener, store, database, preview, target.listen_host);
                }
                wave::configure_user_stats_post(listener, port, preview.user_stats);
            });
        const auto publish_active_listener = [&](std::string restart_error) {
            const auto active = listeners.active();
            database->finish_listener_restart(active.settings);
            if (!options.ready_file.empty()) {
                database->observe_listener([path = options.ready_file, port = active.port](const auto& saved, auto base_path) {
                    wave::publish_listener_ready(path, saved, port, base_path);
                });
            }
            if (active.settings.tls) {
                std::cout << "Authenticated HTTPS listening on port " << active.port << std::endl;
            } else {
                const auto& host = active.settings.listen_host;
                const auto authority = host.find(':') == host.npos ? host : '[' + host + ']';
                std::cout << "Listening on http://" << authority << ':' << active.port << '/' << std::endl;
            }
            preview.finish_listener_restart(std::move(restart_error));
        };
        const auto metrics_paths = options.metrics_root.empty()
                                       ? wave::default_host_metrics_paths()
                                       : wave::HostMetricsPaths{options.metrics_root / "run", options.metrics_root / "archive"};
        preview = wave::make_preview_routes(store, database,
            [&](std::unique_ptr<httplib::Server> listener, wave::PanelSettings next) {
                return listeners.prepare_restart(std::move(listener), std::move(next));
            },
            [&](wave::PanelListenerRestart restart) {
                listeners.request_restart(std::move(restart));
            }, !options.ready_file.empty(), metrics_paths, listeners.user_stats());
        // Stop the sampler before its listener callbacks expire, even on a listener failure.
        const WorkspaceShutdown shutdown{preview, *database, options.ready_file};
        publish_active_listener({});
        listeners.start();
        while (!termination_requested.load(std::memory_order_relaxed)) {
            process_action = preview.take_process_action();
            if (process_action != wave::PanelProcessAction::none) {
                break;
            }
            if (listeners.failed()) {
                throw std::runtime_error("Could not serve requests on the active panel listener.");
            }
            if (auto restart = listeners.wait_for_restart(std::chrono::milliseconds(100))) {
                listeners.activate_restart(std::move(*restart), publish_active_listener);
            }
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    // Destroy the preview and join its workers (including graceful WaterWall
    // shutdown), then release the database lock before replacing the process.
    preview = {};
    store.reset();
    database.reset();
    if (process_action == wave::PanelProcessAction::restart &&
        !termination_requested.load(std::memory_order_relaxed)) {
        // Re-execute only this executable with its original arguments, never a
        // user-supplied command. This works under systemd and for a manual launch.
        ::execv("/proc/self/exe", argv);
        std::cerr << "Could not restart Wave: " << std::system_category().message(errno) << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
