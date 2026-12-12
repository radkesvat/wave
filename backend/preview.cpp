#include "preview.h"

#include "auth.h"
#include "auth_store.h"
#include "core_config_files.h"
#include "core_config_graph.h"
#include "core_config_json.h"
#include "core_config_name.h"
#include "core_config_users.h"
#include "core_settings.h"
#include "host_metrics_recorder.h"
#include "panel_base_path.h"
#include "panel_settings.h"
#include "panel_update.h"
#include "session_settings.h"
#include "user_panel_config.h"
#include "user_share_template.h"
#include "user_stats_links.h"
#include "user_stats_page.h"
#include "users_roster_stream.h"
#include "waterwall.h"
#include "waterwall_logs.h"
#include "waterwall_schematic.h"
#include "waterwall_schematic_catalog.h"
#include "waterwall_schematic_file.h"
#include "waterwall_users.h"
#include "wave_version.h"
#include "workspace_backup.h"
#include "workspace_snapshot.h"

#include <brotli/encode.h>
#include <httplib.h>
#include <nlohmann/json.hpp>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <compare>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <syncstream>
#include <thread>
#include <utility>
#include <vector>

#include <sys/stat.h>

namespace wave {
namespace {

using Json = nlohmann::json;
using UtcTime = std::chrono::sys_seconds;
using namespace std::chrono_literals;

constexpr auto workspace_update_interval = 500ms;
constexpr auto users_roster_poll_interval = 500ms;
constexpr auto core_startup_observation = 5s;
constexpr int max_core_resume_attempts = 5;
constexpr auto core_update_check_interval = 24h;
constexpr auto donation_reminder_interval = std::chrono::days{30};
constexpr std::size_t max_request_bytes = 8192;
constexpr std::size_t max_user_request_bytes = 32 * 1024;
constexpr std::size_t max_live_user_request_bytes = 32 * 1024 + 2048;
// Includes JSON quoting for the syntax, 32 variable names and values, and action framing.
constexpr std::size_t max_user_share_request_bytes = 144 * 1024;

bool send_workspace_snapshot(httplib::ws::WebSocket& socket, const std::string& payload, bool accepts_brotli)
{
    constexpr std::size_t min_compressed_snapshot_bytes = 1024;
    if (!accepts_brotli || payload.size() < min_compressed_snapshot_bytes || payload.size() > max_snapshot_bytes) {
        return socket.send(payload);
    }

    // Leave room for the length prefix and use binary only when it saves bytes.
    std::vector<std::uint8_t> encoded(payload.size() - 1);
    auto encoded_size = encoded.size() - snapshot_length_bytes;
    if (!BrotliEncoderCompress(5, BROTLI_DEFAULT_WINDOW, BROTLI_MODE_TEXT, payload.size(),
                               reinterpret_cast<const std::uint8_t*>(payload.data()), &encoded_size,
                               encoded.data() + snapshot_length_bytes)) {
        return socket.send(payload);
    }

    auto length = static_cast<std::uint32_t>(payload.size());
    for (auto i = snapshot_length_bytes; i > 0; --i) {
        encoded[i - 1] = static_cast<std::uint8_t>(length);
        length >>= 8;
    }
    return socket.send(reinterpret_cast<const char*>(encoded.data()), snapshot_length_bytes + encoded_size);
}

class WorkspaceBackupBusy : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

class WorkspaceBackupSessionEnded : public std::runtime_error {
  public:
    WorkspaceBackupSessionEnded() : std::runtime_error("Sign in to restore a workspace backup.") {}
};

std::string new_workspace_token()
{
    std::array<unsigned char, 16> bytes{};
    if (RAND_bytes(bytes.data(), bytes.size()) != 1) {
        throw std::runtime_error("Could not generate a random workspace identifier.");
    }
    constexpr char digits[] = "0123456789abcdef";
    std::string token;
    token.reserve(bytes.size() * 2);
    for (const auto byte : bytes) {
        token += digits[byte >> 4];
        token += digits[byte & 0xf];
    }
    return token;
}

std::string_view registered_config_label(const Json& row)
{
    const auto label = schematic_text(schematic_field(row, "display_name"));
    return label.empty() ? schematic_text(schematic_field(row, "name")) : label;
}

bool core_in_use(std::string_view state)
{
    return state == "starting" || state == "running" || state == "stopping";
}

std::optional<WaterWallUsersOperation> live_users_operation(std::string_view action)
{
    using Op = WaterWallUsersOperation;
    constexpr std::pair<std::string_view, Op> actions[] = {
        {"get_live_config_user_status", Op::status},
        {"get_live_config_users", Op::list},
        {"get_live_config_user", Op::get},
        {"create_live_config_user", Op::create},
        {"edit_live_config_user", Op::update},
        {"change_live_config_user_password", Op::password},
    };
    const auto found = std::ranges::find(actions, action, &std::pair<std::string_view, Op>::first);
    return found == std::end(actions) ? std::nullopt : std::optional(found->second);
}

bool live_users_write(WaterWallUsersOperation operation)
{
    using Op = WaterWallUsersOperation;
    return operation == Op::create || operation == Op::update || operation == Op::password;
}

bool workspace_mutation(std::string_view action)
{
    constexpr std::string_view actions[] = {
        "install_core",        "start_core",
        "stop_core",           "restart_core",
        "start_panel",         "stop_panel", "restart_panel",
        "update_core",         "check_core_updates",
        "check_panel_updates", "check_updates",
        "create_core_config",  "set_core_config_enabled",
        "remove_core_config",  "apply_tls_settings",
        "apply_panel_port",
        "apply_core_settings", "apply_session_settings",
        "set_core_reboot_resume",
        "apply_theme",         "apply_donation",
        "save_core_config",    "create_config_user",
        "save_core_config_draft", "discard_core_config_draft",
        "apply_core_config_draft", "recover_core_config_draft",
        "edit_config_user",    "delete_config_user",
        "reset_config_user_traffic", "user_stats_set_options",
    };
    return action == "user_share_set_options" || std::ranges::find(actions, action) != std::end(actions);
}

bool user_share_options_action(std::string_view action)
{
    return action == "user_share_get_options" || action == "user_share_set_options";
}

bool uses_core_schematic(std::string_view action)
{
    constexpr std::string_view actions[] = {
        "start_core",
        "restart_core",
        "install_core",
        "update_core",
        "apply_core_settings",
        "create_core_config",
        "get_core_config",
        "save_core_config",
        "save_core_config_draft",
        "discard_core_config_draft",
        "preflight_core_config_draft",
        "apply_core_config_draft",
        "recover_core_config_draft",
        "get_config_users",
        "get_config_user",
        "get_config_user_password",
        "create_config_user",
        "edit_config_user",
        "delete_config_user",
        "reset_config_user_traffic",
        "user_stats_get_options", "user_stats_set_options", "user_stats_copy_url",
    };
    return live_users_operation(action).has_value() || user_share_options_action(action) ||
           std::ranges::find(actions, action) != std::end(actions);
}

Json make_core()
{
    return {{"version", waterwall_version()},
            {"available_versions", Json::array({waterwall_version()})},
            {"checking_updates", false},
            {"capabilities", {{"lifecycle", true}, {"configs", true}}},
            {"configs", Json::array()}};
}

Json make_server()
{
    return {{"version", version},
            {"checking_updates", false},
            {"panel", {{"state", "running"}, {"capabilities", {{"lifecycle", true}}},
                       {"checking_updates", false}, {"update_check_generation", 0u}, {"update_available", false}}},
            {"core", make_core()}};
}

void sync_core_available_version(Json& core)
{
    const auto& available = core.at("available_versions");
    if (available.empty()) {
        core.erase("latest_version");
        core["update_available"] = false;
        return;
    }
    const auto latest = schematic_text(available.front());
    core["update_available"] = is_newer_waterwall_version(latest, waterwall_version());
    core["latest_version"] = latest;
}

Json make_data()
{
    return {{"logs", Json::array()}, {"server", make_server()}, {"settings", Json::object()}};
}

bool text_value(const Json& value, std::size_t limit, bool required = false)
{
    const auto* text = value.get_ptr<const std::string*>();
    return text && text->size() <= limit && text->find('\0') == std::string::npos &&
           (!required || text->find_first_not_of(" \t\r\n") != std::string::npos);
}

struct Donation {
    std::string answer;
    std::string answered_at;
    UtcTime time;
};

bool valid_donation_answer(std::string_view answer)
{
    constexpr std::string_view answers[] = {"no", "1", "3", "5", "10", "15", "30", "50_plus",
                                           "below_5", "more_than_5"};
    return std::ranges::find(answers, answer) != std::end(answers);
}

UtcTime utc_now()
{
    return std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
}

std::string format_utc_timestamp(UtcTime time)
{
    const auto seconds = std::chrono::system_clock::to_time_t(time);
    std::tm date{};
    char timestamp[21];
    if (!gmtime_r(&seconds, &date) ||
        std::strftime(timestamp, sizeof(timestamp), "%Y-%m-%dT%H:%M:%SZ", &date) != 20) {
        return {};
    }
    return timestamp;
}

bool valid_boot_id(std::string_view id)
{
    constexpr std::string_view pattern = "00000000-0000-0000-0000-000000000000";
    return id.size() == pattern.size() && std::ranges::equal(id, pattern, [](char ch, char expected) {
        return expected == '-' ? ch == '-' : (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
    });
}

struct HostBoot {
    std::string id;
    std::string timestamp;
};

HostBoot read_host_boot()
{
    std::ifstream boot_id("/proc/sys/kernel/random/boot_id");
    HostBoot boot;
    if (!std::getline(boot_id, boot.id) || !valid_boot_id(boot.id)) {
        return {};
    }
    std::ifstream stats("/proc/stat");
    for (std::string line; std::getline(stats, line);) {
        if (line.starts_with("btime ")) {
            const auto value = std::string_view(line).substr(6);
            std::int64_t seconds{};
            const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), seconds);
            if (error == std::errc{} && end == value.data() + value.size() && seconds > 0 &&
                UtcTime(std::chrono::seconds(seconds)) <= utc_now()) {
                boot.timestamp = format_utc_timestamp(UtcTime(std::chrono::seconds(seconds)));
            }
            break;
        }
    }
    return boot;
}

std::optional<UtcTime> parse_utc_timestamp(std::string_view timestamp)
{
    if (timestamp.size() != 20 || timestamp[4] != '-' || timestamp[7] != '-' || timestamp[10] != 'T' ||
        timestamp[13] != ':' || timestamp[16] != ':' || timestamp[19] != 'Z') {
        return std::nullopt;
    }
    const auto decimal = [&](std::size_t first, std::size_t count) {
        int result = 0;
        for (const auto digit : timestamp.substr(first, count)) {
            if (digit < '0' || digit > '9') {
                return -1;
            }
            result = 10 * result + (digit - '0');
        }
        return result;
    };
    const int year = decimal(0, 4);
    const int month = decimal(5, 2);
    const int day = decimal(8, 2);
    const int hour = decimal(11, 2);
    const int minute = decimal(14, 2);
    const int second = decimal(17, 2);
    const auto date = std::chrono::year{year} / month / day;
    if (year <= 0 || !date.ok() || hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 ||
        second > 59) {
        return std::nullopt;
    }
    return std::chrono::sys_days{date} + std::chrono::hours{hour} + std::chrono::minutes{minute} +
           std::chrono::seconds{second};
}

std::optional<Donation> read_donation(const Json& saved)
{
    const auto response = saved.find("answer");
    const auto stamp = saved.find("answered_at");
    const auto* answer = response == saved.end() ? nullptr : response->get_ptr<const std::string*>();
    const auto* timestamp = stamp == saved.end() ? nullptr : stamp->get_ptr<const std::string*>();
    if (!answer || !valid_donation_answer(*answer) || !timestamp) {
        return std::nullopt;
    }
    const auto time = parse_utc_timestamp(*timestamp);
    if (!time) {
        return std::nullopt;
    }
    return Donation{*answer, *timestamp, *time};
}

Json donation_settings(const std::optional<Donation>& donation)
{
    if (!donation) {
        return {{"reminder_due", true}};
    }
    const auto reminder_at = donation->time + donation_reminder_interval;
    const bool donated = donation->answer != "no";
    const bool due = donated && utc_now() >= reminder_at;
    Json settings = {{"answer", donation->answer}, {"answered_at", donation->answered_at}, {"reminder_due", due}};
    if (donated && !due) {
        settings["next_reminder_at"] = format_utc_timestamp(reminder_at);
    }
    return settings;
}

bool integer_value(const Json& value, int minimum, int maximum)
{
    if (!value.is_number_integer()) {
        return false;
    }
    const double number = value.get<double>();
    return minimum <= number && number <= maximum;
}

Json panel_tls_settings(const Json& saved, const std::optional<TlsSettings>& active)
{
#ifdef WAVE_ENABLE_AUTH
    constexpr bool supported = true;
#else
    constexpr bool supported = false;
#endif
    auto string_field = [&](const char* key) {
        const auto field = saved.find(key);
        return field != saved.end() && field->is_string() ? field->get<std::string>() : std::string{};
    };
    const auto flag = saved.find("enabled");
    const bool enabled = flag != saved.end() && *flag == true;
    const auto domain = string_field("domain");
    const auto chain = string_field("certificate_chain");
    const auto key = string_field("private_key");
    const bool restart_required = enabled != active.has_value() ||
                                  (enabled && (domain != active->domain ||
                                               chain != active->certificate_chain.string() ||
                                               key != active->private_key.string()));
    return {{"enabled", enabled}, {"domain", domain}, {"certificate_chain", chain}, {"private_key", key},
            {"supported", supported}, {"restart_required", restart_required}};
}

bool panel_restore_needs_restart(const Json& panel, const PanelSettings& active)
{
    const auto& listen = panel.at("listen");
    return listen.at("host") != active.listen_host || listen.at("port") != active.listen_port ||
           panel_tls_settings(panel.at("tls"), active.tls).at("restart_required") == true;
}

struct Reply {
    bool ok;
    std::string feedback;
    bool changed = false;
    Json result = nullptr;
    bool feedback_in_logs_only = false;
};

struct WorkspaceReply {
    std::string payload;
    std::optional<PanelListenerRestart> listener_restart;
    PanelProcessAction process_action = PanelProcessAction::none;
};

struct RestoreReply {
    Json data = {{"ok", true}};
    std::optional<PanelListenerRestart> listener_restart;
};

struct CoreCatalogResult {
    std::vector<std::string> versions;
    std::string error;
};

struct CoreUpdate {
    std::shared_ptr<const WaterWallSchematic> schematic;
    std::unique_ptr<WaterWall> candidate;
};

struct DraftRestart {
    enum class Phase { restarting, checking_startup, recovery_available, recovering };

    int id;
    Json plan;
    CoreConfigDocument previous;
    Phase phase = Phase::restarting;
    std::string error;
    std::optional<std::chrono::steady_clock::time_point> observe_until;
};

struct PendingWorkspaceBackup {
    WorkspaceBackup backup;
    WorkspaceRestoreFiles existing;
    std::string session;
    std::string token;
    std::chrono::steady_clock::time_point expires;
};

struct LiveUsersAccess {
    std::map<WaterWallUsersOperation, std::vector<WaterWallUsersEndpoint>> endpoints;
    std::string reason;
    std::uint64_t database_generation = 0;
};

struct UserStatsTarget {
    int config;
    std::string node;
    std::string path;
    int port;
    std::string saved_database;
    UserStatsScope scope;
    std::filesystem::path database_path;

    bool operator==(const UserStatsTarget&) const = default;
};

using UserStatsTargets = std::map<int, std::vector<UserStatsTarget>>;
using UserStatsRegistry = std::vector<std::pair<int, std::string>>;
using UserStatsDatabasePaths = std::set<std::filesystem::path>;
using UserStatsFileRevision = CoreConfigUsers::StatsFileRevision;

struct SavedUserStatsSources {
    std::map<std::string, UserStatsFileRevision, std::less<>> graphs;
    UserStatsDatabasePaths other_databases;
};

std::optional<UserStatsFileRevision> user_stats_file_revision(const std::filesystem::path& path)
{
    struct stat info{};
    if (::lstat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode)) {
        return UserStatsFileRevision(info);
    }
    return std::nullopt;
}

bool user_stats_distinct_files(const std::filesystem::path& path, const UserStatsFileRevision& expected,
                              const UserStatsDatabasePaths& other_databases)
{
    struct stat info{};
    if (::stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || UserStatsFileRevision(info) != expected) {
        return false;
    }
    return std::ranges::all_of(other_databases, [&](const std::filesystem::path& other) {
        if (::stat(other.c_str(), &info) != 0) {
            return errno == ENOENT;
        }
        return S_ISREG(info.st_mode) && !UserStatsFileRevision(info).same_file(expected);
    });
}

using RosterTime = std::chrono::steady_clock::time_point;

struct UsersRosterScope {
    int config;
    std::string node;
    bool live;
    std::string run;
    std::string generation;
    std::uint64_t schematic;

    auto operator<=>(const UsersRosterScope&) const = default;
};

struct UsersRosterTarget {
    UsersRosterScope scope;
    std::string config_name;
    std::string database;
    LiveUsersRosterReader reader;
    std::shared_ptr<const UsersRosterVersion> version;
    std::shared_ptr<const UsersRosterDelta> delta;
    UsersRosterClock clock;
    RosterTime sampled_at{};
    RosterTime due = RosterTime::min();
    std::uint64_t last_sequence = 0;
    std::uint64_t state_revision = 1;
    std::uint64_t loss_revision = 0;
    std::string_view loss_cause = "identity";
    std::string loss_message;
    std::uint64_t saved_write = 0;
    std::uint64_t saved_started_validation = 0;
    std::uint64_t saved_finished_validation = 0;
    std::uint64_t saved_validation = 0;
    std::uint64_t saved_loss_validation = 0;
    std::size_t viewers = 0;
    unsigned failures = 0;
    std::string_view state = "loading";
    std::string message;
    bool force = true;
};

struct UsersRosterSubscription {
    std::string id;
    std::shared_ptr<UsersRosterTarget> target;
    std::shared_ptr<const UsersRosterVersion> delivered;
    std::optional<UsersRosterTransfer> transfer;
    std::uint64_t state_revision = 0;
    std::uint64_t loss_revision = 0;
    std::uint64_t required_saved_validation = 0;
    std::uint64_t attempt = 0;
    std::string notice;
};

struct UsersRosterFrame {
    std::string payload;
    bool completes_transfer = false;
};

struct UsersRosterPoll {
    std::shared_ptr<UsersRosterVersion> version;
    std::optional<UsersRosterDelta> delta;
    UsersRosterClock clock;
    std::string error;
    std::optional<UsersRosterLoss> loss;
};

class Preview {
  public:
    Preview(std::shared_ptr<PanelDatabase> database, PreparePanelRestart prepare_restart, bool log_panel_events,
            HostMetricsPaths metrics_paths, UserStatsListeners stats_listeners)
        : host_(std::move(metrics_paths)), database_(std::move(database)), prepare_restart_(std::move(prepare_restart)),
          config_files_(database_->directory()),
          config_users_(database_->directory()),
          user_stats_links_(*database_), stats_listeners_(std::move(stats_listeners)),
          core_(std::make_unique<WaterWall>(database_->directory(), waterwall_version())),
          core_logs_(database_->directory()),
          waterwall_bin_(waterwall_bin_directory(database_->directory())), log_panel_events_(log_panel_events)
    {
        data_["settings"]["session_expiry_days"] = database_->session_expiry_days();
        const auto& stored = database_->initial_contents();
        const auto active = database_->settings();
        data_["settings"]["panel_port"] = active.listen_port;
        data_["settings"]["tls"] = panel_tls_settings(stored.value("tls", Json::object()), active.tls);
        data_["settings"]["theme"] = theme::preset_key(database_->theme_preset());
        if (const auto donation = stored.find("donation"); donation != stored.end()) {
            donation_ = read_donation(*donation);
        }
        saved_core_settings_ = stored.value("core_settings", Json::object());
        reload_core_settings();
        load_core_configs(stored.value("core_configs", Json::array()));
        load_draft_restart();
        auto& core = data_["server"]["core"];
        core["available_versions"] = cached_waterwall_versions(waterwall_bin_);
        sync_core_available_version(core);
        if (database_->claim_waterwall_install()) {
            core_->install_if_missing(waterwall_schematic());
        }
        host_.update(data_["server"]);
        log("info", "Wave started.");
        load_core_reboot_resume(stored);
        sync_core();
        for (auto& worker : roster_workers_) {
            worker = std::jthread([this](std::stop_token stop) { poll_users_rosters(stop); });
        }
        sampler_ = std::jthread([this](std::stop_token stop) {
            std::unique_lock lock(mutex_);
            auto updated_at = std::chrono::steady_clock::now();
            while (!stop.stop_requested()) {
                timer_.wait_until(lock, stop, updated_at + workspace_update_interval, [] { return false; });
                if (stop.stop_requested() || shutting_down_) {
                    break;
                }
                updated_at = std::chrono::steady_clock::now();
                expire_workspace_backup();
                host_.update(data_["server"]);
                update_core();
                finish_panel_update_check();
                if (!panel_update_result_.valid() && !catalog_result_.valid() && !queued_catalog_check_) {
                    data_["server"]["checking_updates"] = false;
                }
                ++revision_;
            }
            // Linux ties WaterWall's parent-death signal to the thread that started it.
            core_->shutdown();
        });
    }

    void request_shutdown()
    {
        {
            std::lock_guard lock(mutex_);
            shutting_down_ = true;
        }
        sampler_.request_stop();
        host_.release();
    }

    void confirm_process_action(PanelProcessAction action)
    {
        std::lock_guard lock(mutex_);
        if (panel_process_action_ == action) {
            panel_process_action_ready_ = true;
        }
    }

    PanelProcessAction take_process_action()
    {
        std::lock_guard lock(mutex_);
        if (!panel_process_action_ready_) {
            return PanelProcessAction::none;
        }
        panel_process_action_ready_ = false;
        return panel_process_action_;
    }

    std::string download_workspace_backup()
    {
        BackupEntries files;
        {
            std::lock_guard lock(mutex_);
            require_workspace_backup_idle();
            auto panel = database_->capture_panel_backup();
            if (!read_donation(panel.at("donation"))) {
                panel["donation"] = nullptr;
            }
            files = capture_workspace_backup(*database_, std::move(panel), saved_core_settings_,
                                             saved_config_registry(data_["server"]["core"]["configs"]));
        }
        return write_backup_archive(files);
    }

    Json stage_workspace_backup(std::string_view archive, std::string session)
    {
        auto backup = prepare_workspace_backup(*database_, read_backup_archive(archive), stats_listeners_.active().port);
        const auto version = schematic_text(backup.manifest.at("waterwall_version"));
        const auto& configs = backup.manifest.at("configs");
        Json restored_panel;
        if (const auto panel = backup.manifest.find("panel_settings"); panel != backup.manifest.end()) {
            const auto& donation = panel->at("donation");
            if (!donation.is_null() && !read_donation(donation)) {
                throw std::runtime_error("The backup contains an invalid donation response or UTC timestamp.");
            }
            if (const auto error = database_->panel_backup_tls_error(*panel); !error.empty()) {
                backup.missing_dependencies.push_back(
                    "The current listener will stay active if Wave cannot load the restored TLS settings. " + error);
            }
            restored_panel = {{"base_path", panel->at(panel_base_path_key)},
                              {"administrator", panel->at("admin").front().at("username")},
                              {"restart_required", panel_restore_needs_restart(*panel, database_->settings())}};
        }
        auto token = new_workspace_token();

        std::lock_guard lock(mutex_);
        require_workspace_backup_idle();
        auto existing = existing_workspace_restore_files(database_->directory(), backup);
        auto replaced = Json::array();
        std::set<std::string> replaced_names;
        auto removed = Json::array();
        for (const auto& row : data_["server"]["core"]["configs"]) {
            const auto& name = row.at("name");
            if (std::ranges::any_of(configs, [&](const Json& config) { return config.at("name") == name; })) {
                replaced_names.insert(name.get<std::string>());
            } else {
                removed.push_back(registered_config_label(row));
            }
        }
        for (const auto& [path, stamp] : existing) {
            replaced_names.insert(std::filesystem::path(path).parent_path().filename().string());
        }
        for (const auto& name : replaced_names) {
            replaced.push_back(name);
        }
        auto dependencies = std::move(backup.missing_dependencies);
        if (!WaterWall(database_->directory(), version).installed()) {
            dependencies.push_back("Install WaterWall " + std::string(version) + " before starting the core.");
        }
        Json result = {{"ok", true}, {"token", token}, {"waterwall_version", version},
                       {"current_waterwall_version", waterwall_version()}, {"configs", configs},
                       {"replaced_configs", std::move(replaced)}, {"removed_configs", std::move(removed)},
                       {"missing_dependencies", std::move(dependencies)},
                       {"compatibility_warnings", std::move(backup.compatibility_warnings)}};
        for (auto& config : result["configs"]) {
            const auto key = schematic_text(config.at("name"));
            const auto path = CoreConfigFiles::relative_path(key).generic_string();
            if (const auto found = backup.files.find(path); found != backup.files.end()) {
                std::string error;
                const auto graph = parse_plain_core_config_json(found->second, "Invalid config file.", error);
                const auto label = schematic_text(schematic_field(graph, "name"));
                if (error.empty() && valid_core_node_name(label)) {
                    config["display_name"] = label;
                }
            }
        }
        if (!restored_panel.is_null()) {
            result["wave_version"] = backup.manifest.at("wave_version");
            result["panel_settings"] = std::move(restored_panel);
        }
        pending_backup_ = {std::move(backup), std::move(existing), std::move(session), std::move(token),
                           std::chrono::steady_clock::now() + 5min};
        return result;
    }

    RestoreReply restore_workspace_backup(std::string_view token, std::string_view session, AuthStore& store)
    {
        std::lock_guard lock(mutex_);
        if (listener_restart_pending_) {
            throw WorkspaceBackupBusy("Wait for the panel listener to restart before restoring a backup.");
        }
        expire_workspace_backup();
        if (!pending_backup_ || pending_backup_->token != token || pending_backup_->session != session) {
            throw std::runtime_error("Choose and validate the workspace backup again before restoring it.");
        }
        require_workspace_backup_idle();
        if (catalog_result_.valid()) {
            throw WorkspaceBackupBusy("Wait for the WaterWall release check to finish before restoring.");
        }

        auto pending = std::move(*pending_backup_);
        pending_backup_.reset();
        auto& backup = pending.backup;
        if (existing_workspace_restore_files(database_->directory(), backup) != pending.existing) {
            throw std::runtime_error("Workspace files changed. Validate the backup again before restoring it.");
        }
        const auto version = schematic_text(backup.manifest.at("waterwall_version"));
        const auto schematic = prepare_waterwall_release_schematic(waterwall_bin_, version);
        if (waterwall_schematic(*schematic) != waterwall_schematic(*backup.schematic)) {
            throw std::runtime_error("The WaterWall schematic changed. Validate the backup again before restoring it.");
        }
        auto candidate = std::make_unique<WaterWall>(database_->directory(), version);
        const auto panel = backup.manifest.find("panel_settings");
        RestoreReply reply;
        std::string listener_error;
        const auto active = database_->settings();
        if (panel != backup.manifest.end() && panel_restore_needs_restart(*panel, active)) {
            try {
                auto settings = database_->panel_backup_listener_settings(*panel);
                auto listener = database_->make_listener(settings);
                reply.listener_restart.emplace(prepare_restart_(std::move(listener), std::move(settings)));
            } catch (const std::runtime_error& error) {
                listener_error = error.what();
            }
        }
        const auto bound = stats_listeners_.active();
        const auto admin_port = reply.listener_restart ? reply.listener_restart->port : bound.port;
        const auto& settings = reply.listener_restart ? reply.listener_restart->settings : bound.settings;
        const auto admin_path = panel == backup.manifest.end() ? database_->panel_base_path()
                                                              : panel->at(panel_base_path_key).get<std::string>();
        std::set<int> stats_ports;
        for (const auto& [endpoint, node] : backup.stats_routes.routes) {
            const auto& [port, path] = endpoint;
            if (port == admin_port && reserved_user_stats_base_path(path, admin_path)) {
                if (listener_error.empty()) {
                    throw std::runtime_error("User Stats route " + path + " for " + node + " overlaps the panel or setup route on port " +
                                             std::to_string(port) + '.');
                }
                continue;
            }
            if (!user_stats_listener_origin(settings, port).empty()) {
                stats_ports.insert(port);
            }
        }
        auto stats_plan = stats_listeners_.prepare(stats_ports, !listener_error.empty(),
                                                  reply.listener_restart ? &*reply.listener_restart : nullptr);
        const auto restored_stats_key = new_user_stats_key();
        try {
            if (panel == backup.manifest.end()) {
                apply_workspace_backup(*database_, backup, pending.token, restored_stats_key);
            } else {
                const auto& restored_path = panel->at(panel_base_path_key).get_ref<const std::string&>();
                reply.data["base_path"] = restored_path;
                if (const auto& restart = reply.listener_restart) {
                    auto destination = Json::object();
                    if (const auto& tls = restart->settings.tls) {
                        destination["protocol"] = "https:";
                        destination["hostname"] = tls->domain;
                    } else if (active.tls) {
                        destination["protocol"] = "http:";
                    }
                    destination["port"] = restart->port;
                    reply.data["restart"] = std::move(destination);
                    database_->begin_listener_restart();
                }
                if (!store.restore_admin(panel->at("admin"), session, restored_path, [&](const Json& auth_state) {
                        apply_workspace_backup(*database_, backup, pending.token, restored_stats_key, auth_state);
                    })) {
                    throw WorkspaceBackupSessionEnded();
                }
            }
        } catch (...) {
            if (reply.listener_restart) {
                database_->finish_listener_restart(std::nullopt);
            }
            std::error_code error;
            workspace_recovery_required_ = std::filesystem::exists(database_->directory() / ".wave-restore", error) ||
                                           static_cast<bool>(error);
            throw;
        }

        if (panel != backup.manifest.end()) {
            auto& settings = data_["settings"];
            settings["session_expiry_days"] = panel->at("session_expiry_days");
            settings["theme"] = panel->at("theme");
            settings["tls"] = panel_tls_settings(panel->at("tls"), active.tls);
            donation_ = read_donation(panel->at("donation"));
            if (!listener_error.empty()) {
                log("error", "Could not activate the restored panel listener. Wave kept the previous listener. " +
                                 listener_error);
            }
        }
        saved_core_settings_ = std::move(backup.manifest.at("core_settings"));
        data_["server"]["core"]["available_versions"] = cached_waterwall_versions(waterwall_bin_);
        publish_core_release({std::move(backup.schematic), std::move(candidate)});
        for (const auto& [scope, target] : roster_targets_) {
            ++target->saved_write;
            invalidate_users_roster(*target, "The saved workspace was restored.");
        }
        offline_users_bindings_.clear();
        offline_users_config_errors_.clear();
        user_stats_targets_.clear();
        stats_logged_errors_.clear();
        stats_key_error_.clear();
        user_stats_links_.workspace_restored(restored_stats_key);
        stats_routes_restoring_ = true;
        listener_restart_pending_ = reply.listener_restart.has_value();
        next_config_id_ = 1;
        remove_unregistered_drafts(data_["server"]["core"]["configs"], backup.manifest.at("configs"));
        data_["server"]["core"]["configs"].clear();
        load_core_configs(backup.manifest.at("configs"));
        core_reboot_resume_.erase("launch");
        core_reboot_resume_.erase("outcome");
        core_reboot_resume_.erase("attempts");
        workspace_restored_ = true;
        sync_core();
        log("success", "Restored the WaterWall workspace backup.");
        if (listener_restart_pending_) {
            stats_plan.publish();
        } else {
            stats_routes_restoring_ = false;
            publish_user_stats_listeners(std::move(stats_plan));
        }
        ++revision_;
        return reply;
    }

    bool matches_user_stats(int port, std::string_view path)
    {
        std::lock_guard lock(mutex_);
        const auto base = user_stats_route_base(path);
        return base && user_stats_route(port, *base);
    }

    bool guard_panel_path(std::string_view path, const std::function<void()>& save)
    {
        std::lock_guard lock(mutex_);
        if (!panel_stats_conflict(stats_listeners_.active().port, path).empty()) {
            return false;
        }
        save();
        reconcile_user_stats();
        return true;
    }

    Json public_user_stats(int port, std::string_view path, std::string_view token)
    {
        std::unique_lock lock(mutex_);
        const auto base = user_stats_route_base(path);
        const auto* route = base ? user_stats_route(port, *base) : nullptr;
        if (!route) {
            return nullptr;
        }
        const auto target = *route;
        const auto account = user_stats_links_.authenticate(target.scope, path.substr(base->size() + 1), token);
        if (!account || !current_user_stats_target(target)) {
            return nullptr;
        }
        const auto result = read_user_stats_account(target, account->id, lock);
        const auto* current = user_stats_route(port, *base);
        if (!current || *current != target || !current_user_stats_target(target) ||
            user_stats_links_.authenticate(target.scope, account->id, token) != account) {
            return nullptr;
        }
        if (!result.ok && schematic_field(result.result, "code") != "not_found") {
            throw std::runtime_error("User Stats source unavailable.");
        }
        const auto& user = schematic_field(result.result, "user");
        if (user_stats_account(user) != account) {
            return nullptr;
        }
        return user_stats_data(user, account->id, result.result.at("source") == "live");
    }

    std::string overview()
    {
        std::lock_guard lock(mutex_);
        const auto& server = data_["server"];
        const auto& downloads = server["download_history"];
        const auto count = std::min<std::size_t>(13, downloads.size());
        return Json{{"cpu_percent", server["cpu_percent"]},
                    {"memory_used_gib", server["memory_used_gib"]},
                    {"memory_total_gib", server["memory_total_gib"]},
                    {"uptime_minutes", server["uptime_minutes"]},
                    {"download_mib_per_second", Json(downloads.end() - count, downloads.end())}}
            .dump();
    }

    HostMetricsHistoryResult metrics_history(HostMetricsRange range) const { return host_.range(range); }

    std::string_view workspace_id() const { return users_session_id_; }

    std::string http_snapshot(std::string_view known_workspace, std::uint64_t sent_schematic,
                              const std::function<bool()>& session)
    {
        std::lock_guard lock(mutex_);
        if (!session()) {
            return {};
        }
        auto frame = snapshot(false);
        if (known_workspace != workspace_id()) {
            sent_schematic = 0;
        }
        attach_schematic(frame, sent_schematic);
        return frame.dump(-1, ' ', false, Json::error_handler_t::replace);
    }

    WorkspaceReply http_action(std::string_view message, const std::function<bool()>& session,
                               bool secure_stats_transport)
    {
        std::uint64_t sent_revision = 0;
        std::uint64_t sent_schematic = 0;
        return handle_message(message, sent_revision, sent_schematic, nullptr, session, secure_stats_transport);
    }

    void finish_listener_restart(std::string error)
    {
        std::lock_guard lock(mutex_);
        listener_restart_pending_ = false;
        if (error.empty()) {
            const auto active = stats_listeners_.active();
            auto& settings = data_["settings"];
            settings["panel_port"] = active.settings.listen_port;
            settings["tls"] = panel_tls_settings(settings.at("tls"), active.settings.tls);
            log("info", active.settings.tls ? "Panel HTTPS is active." : "Panel HTTP is active.");
        } else {
            log("error", std::move(error));
        }
        stats_listeners_ready_ = true;
        stats_routes_restoring_ = false;
        reconcile_user_stats();
        ++revision_;
    }

    void serve(httplib::ws::WebSocket& socket, const std::function<bool()>& session,
               const RestartPanel& restart_panel, bool accepts_brotli, bool secure_stats_transport)
    {
        // Only this handler writes to its socket. A short read timeout lets it
        // publish shared state changes while the current browser is idle.
        socket.set_read_timeout(100ms);
        UsersRosterSubscription roster;
        const auto release = [this](UsersRosterSubscription* sub) {
            std::lock_guard lock(mutex_);
            release_users_roster(*sub);
        };
        const std::unique_ptr<UsersRosterSubscription, decltype(release)> lease(&roster, release);
        std::uint64_t sent_revision = 0;
        std::uint64_t sent_schematic = 0;
        if (!session() ||
            !send_workspace_snapshot(socket, changed_snapshot(sent_revision, sent_schematic), accepts_brotli)) {
            return;
        }
        std::string message;
        while (const auto result = socket.read(message)) {
            if (!session()) {
                socket.close(httplib::ws::CloseStatus::PolicyViolation, "Session ended.");
                return;
            }
            const bool publishing_snapshot = result == httplib::ws::Timeout;
            auto frame = publishing_snapshot
                             ? WorkspaceReply{changed_snapshot(sent_revision, sent_schematic), {}}
                             : handle_message(result == httplib::ws::Text ? std::string_view(message)
                                                                         : std::string_view{},
                                              sent_revision, sent_schematic, &roster, session, secure_stats_transport);
            if (frame.process_action != PanelProcessAction::none) {
                // Acknowledge the authenticated request before the main thread shuts down.
                if (session()) {
                    socket.send(frame.payload);
                }
                confirm_process_action(frame.process_action);
                return;
            }
            if (frame.listener_restart) {
                // The change is saved even if the client has already disconnected.
                if (session()) {
                    socket.send(frame.payload);
                }
                restart_panel(std::move(*frame.listener_restart));
                return;
            }
            if (!frame.payload.empty()) {
                if (!session()) {
                    socket.close(httplib::ws::CloseStatus::PolicyViolation, "Session ended.");
                    return;
                }
                if (!send_workspace_snapshot(socket, frame.payload, accepts_brotli && publishing_snapshot)) {
                    return;
                }
            }
            if (roster.id.empty()) {
                continue;
            }
            // Yield to incoming commands after the first chunk, then after
            // every 1 MiB or a slow send. A small delta can finish in one pass.
            const int burst = roster.transfer ? 8 : 2;
            const auto deadline = std::chrono::steady_clock::now() + 20ms;
            for (int sent = 0; sent < burst || (roster.transfer && roster.transfer->will_end()); ++sent) {
                auto update = next_users_roster_frame(roster);
                if (update.payload.empty()) {
                    break;
                }
                if (!session()) {
                    socket.close(httplib::ws::CloseStatus::PolicyViolation, "Session ended.");
                    return;
                }
                if (!socket.send(update.payload)) {
                    return;
                }
                if (update.completes_transfer) {
                    roster.delivered = roster.transfer->version();
                    roster.transfer.reset();
                    break;
                }
                if (!roster.transfer || std::chrono::steady_clock::now() >= deadline) {
                    break;
                }
            }
        }
    }

  private:
    void require_workspace_backup_idle() const
    {
        if (panel_process_action_ != PanelProcessAction::none || shutting_down_) {
            throw WorkspaceBackupBusy("Wave is stopping or restarting.");
        }
        if (workspace_recovery_required_) {
            throw std::runtime_error("Restart Wave to finish workspace restore recovery.");
        }
        if (draft_restart_ || draft_journal_error_) {
            throw WorkspaceBackupBusy("Resolve the configuration draft restart before using workspace backups.");
        }
        if (core_in_use(core_->state()) || restarting_or_installing()) {
            throw WorkspaceBackupBusy("Stop WaterWall and wait for any installation to finish first.");
        }
    }

    bool restarting_or_installing() const
    {
        return restart_pending_ || core_update_.has_value() || core_->state() == "installing";
    }

    void expire_workspace_backup()
    {
        if (pending_backup_ && pending_backup_->expires <= std::chrono::steady_clock::now()) {
            pending_backup_.reset();
        }
    }

    void reload_core_settings()
    {
        auto normalized = core_settings::normalize(saved_core_settings_);
        data_.erase("core_settings_notice");
        if (!normalized.issue.empty()) {
            data_["core_settings_notice"] =
                "Review the settings shown here before saving. Saving replaces the previous core settings. " +
                normalized.issue;
        }
        data_["core_settings"] = std::move(normalized.settings);
    }

    void load_core_configs(const Json& saved_configs)
    {
        if (const auto error = core_config_registry_error(saved_configs); !error.empty()) {
            throw std::runtime_error("core_configs in wave-db.json " + std::string(error));
        }
        auto& configs = data_["server"]["core"]["configs"];
        for (const auto& row : saved_configs) {
            const auto& name = row.at("name").get_ref<const std::string&>();
            const auto id = row.at("id").get<int>();
            configs.push_back({{"id", id}, {"name", name}, {"enabled", row.at("enabled")}, {"active", false}});
            if (config_files_.recover(name)) {
                log("warning", "Recovered " + name + " from its private JSON backup. Review it before starting WaterWall.");
            }
            if (config_files_.has_draft(name)) {
                configs.back()["has_draft"] = true;
            }
            update_read_config_tabs(configs.back(), config_files_.read(name));
            next_config_id_ = std::max(next_config_id_, id + 1);
        }
    }

    static Json saved_config_registry(const Json& configs)
    {
        auto stored = configs;
        for (auto& config : stored) {
            config.erase("active");
            config.erase("display_name");
            config.erase("auth_nodes");
            config.erase("live_users");
            config.erase("has_draft");
        }
        return stored;
    }

    bool store_configs(const Json& configs)
    {
        try {
            database_->save_core_configs(saved_config_registry(configs));
        } catch (const std::runtime_error&) {
            return false;
        }
        return true;
    }

    void remove_unregistered_drafts(const Json& previous, const Json& next)
    {
        for (const auto& row : previous) {
            const auto& name = row.at("name").get_ref<const std::string&>();
            const bool registered = std::ranges::any_of(next, [&](const Json& config) { return config.at("name") == name; });
            if (!registered && !config_files_.remove_draft(name)) {
                log("warning", "Could not remove the draft for the unregistered configuration " +
                               std::string(registered_config_label(row)) + '.');
            }
        }
    }

    Json snapshot(bool users_roster) const
    {
        Json snapshot = {{"type", "snapshot"}, {"data", data_}};
        snapshot["users_roster"] = users_roster;
        if (!users_roster) {
            snapshot["workspace_id"] = workspace_id();
        }
        snapshot["data"]["settings"]["donation"] = donation_settings(donation_);
        auto& core = snapshot["data"]["server"]["core"];
        const auto state = core["state"].get_ref<const std::string&>();
        for (auto& config : core["configs"]) {
            if (schematic_text(config.at("name")).starts_with("cfg-")) {
                config["storage_id"] = config.at("name");
            }
            if (const auto display = config.find("display_name"); display != config.end()) {
                config["storage_id"] = config.at("name");
                config["name"] = *display;
                config.erase("display_name");
            }
            if (const auto nodes = config.find("auth_nodes"); nodes != config.end()) {
                auto access = Json::object();
                const auto id = config["id"].get<int>();
                for (const auto& node : *nodes) {
                    const auto& name = node.get_ref<const std::string&>();
                    access[name] = users_access(id, name, state);
                }
                config["users_access"] = std::move(access);
            }
        }
        return snapshot;
    }

    void attach_schematic(Json& frame, std::uint64_t& sent_schematic) const
    {
        frame["schematic_revision"] = schematic_revision_;
        if (sent_schematic != schematic_revision_) {
            frame["schematic"] = waterwall_schematic();
            sent_schematic = schematic_revision_;
        }
    }

    std::string changed_snapshot(std::uint64_t& sent_revision, std::uint64_t& sent_schematic)
    {
        std::lock_guard lock(mutex_);
        if (revision_ == sent_revision) {
            return {};
        }
        auto frame = snapshot(true);
        attach_schematic(frame, sent_schematic);
        sent_revision = revision_;
        return frame.dump(-1, ' ', false, Json::error_handler_t::replace);
    }

    const Json* roster_config(int config) const
    {
        const auto& configs = data_["server"]["core"]["configs"];
        const auto found = std::ranges::find_if(configs, [&](const Json& row) { return row["id"] == config; });
        return found == configs.end() ? nullptr : &*found;
    }

    std::string roster_database_generation(std::uint64_t generation) const
    {
        return generation == 0 ? std::string{} : users_session_id_ + '/' + std::to_string(generation);
    }

    std::optional<UsersRosterScope> roster_scope(int config, const std::string& node, bool live) const
    {
        const auto state = core_->state();
        if (live) {
            const auto access = live_users_access_.find({config, node});
            if (state != "running" || !live_configs_.contains(config) || access == live_users_access_.end() ||
                !access->second.endpoints.contains(WaterWallUsersOperation::list)) {
                return std::nullopt;
            }
            return UsersRosterScope{config, node, true, users_run_id(config, node),
                                    roster_database_generation(access->second.database_generation), schematic_revision_};
        }
        const auto* binding = offline_users_binding(config, node);
        if (core_in_use(state) || !binding || binding->database.empty() || !roster_config(config)) {
            return std::nullopt;
        }
        return UsersRosterScope{config, node, false, offline_users_run_id(config, node, *binding),
                                roster_database_generation(binding->generation), schematic_revision_};
    }

    void wake_roster_workers()
    {
        ++roster_schedule_;
        roster_timer_.notify_all();
    }

    bool roster_is_current(const UsersRosterTarget& target) const
    {
        return target.viewers != 0 &&
               roster_scope(target.scope.config, target.scope.node, target.scope.live) == target.scope;
    }

    bool roster_can_read(const UsersRosterTarget& target) const
    {
        return roster_is_current(target) &&
               (target.scope.live || !offline_users_config_errors_.contains(target.scope.config));
    }

    static void clear_users_roster_delivery(UsersRosterSubscription& sub)
    {
        sub.delivered.reset();
        sub.transfer.reset();
    }

    void leave_users_roster(UsersRosterSubscription& sub)
    {
        if (!sub.target) {
            return;
        }
        if (--sub.target->viewers == 0) {
            roster_targets_.erase(sub.target->scope);
            wake_roster_workers();
        }
        sub.target.reset();
        clear_users_roster_delivery(sub);
    }

    void release_users_roster(UsersRosterSubscription& sub)
    {
        leave_users_roster(sub);
        sub = {};
    }

    void lose_users_roster(UsersRosterSubscription& sub, std::string message)
    {
        leave_users_roster(sub);
        sub.notice = std::move(message);
    }

    bool refresh_roster_binding(int config)
    {
        auto& configs = data_["server"]["core"]["configs"];
        const auto found = std::ranges::find_if(configs, [&](const Json& row) { return row["id"] == config; });
        if (found == configs.end() || core_in_use(core_->state())) {
            return false;
        }
        const auto document = config_files_.read((*found)["name"].get_ref<const std::string&>());
        if (update_read_config_tabs(*found, document)) {
            ++revision_;
        }
        return !offline_users_config_errors_.contains(config);
    }

    std::uint64_t schedule_saved_roster_validation(UsersRosterTarget& target)
    {
        target.due = RosterTime::min();
        // A read already in progress reserved its snapshot before this entry.
        return target.saved_started_validation + 1;
    }

    void handle_users_roster(std::string_view action, const Json& input, UsersRosterSubscription& sub)
    {
        const auto& raw_subscription = schematic_field(input, "subscription");
        if (!text_value(raw_subscription, 64, true)) {
            return;
        }
        const auto& subscription = raw_subscription.get_ref<const std::string&>();
        if (action == "users_roster_unsubscribe") {
            if (sub.id == subscription) {
                release_users_roster(sub);
            }
            return;
        }
        if (action == "users_roster_refresh") {
            if (!sub.target || sub.id != subscription) {
                return;
            }
            auto& target = *sub.target;
            if (schematic_field(input, "resync") == true) {
                clear_users_roster_delivery(sub);
                sub.state_revision = 0;
            } else if (target.scope.live) {
                set_roster_state(target, "loading");
                target.force = true;
                target.due = RosterTime::min();
                wake_roster_workers();
            } else if (refresh_roster_binding(target.scope.config) && roster_is_current(target)) {
                // A transfer or disk read started before this refresh cannot confirm it.
                sub.transfer.reset();
                sub.required_saved_validation = schedule_saved_roster_validation(target);
                set_roster_state(target, "loading");
                wake_roster_workers();
            }
            return;
        }

        const auto& config = schematic_field(input, "config_id");
        const auto& node = schematic_field(input, "node");
        const auto& source = schematic_field(input, "source");
        const auto& revision = schematic_field(input, "schematic_revision");
        const auto& run = schematic_field(input, "run_id");
        const auto run_id = schematic_text(run);
        const auto& generation = schematic_field(input, "database_generation");
        const bool live = source == "live";
        std::optional<UsersRosterScope> scope;
        if (integer_value(config, 1, std::numeric_limits<int>::max()) && text_value(node, 128, true) &&
            (live || source == "offline") && text_value(run, 256, true) &&
            (generation.is_null() || text_value(generation, 128)) &&
            (revision == schematic_revision_ ||
             (revision.is_null() && schematic_revision_ == 1 && waterwall_version() == bundled_waterwall_version))) {
            const auto id = config.get<int>();
            const auto& node_name = node.get_ref<const std::string&>();
            scope = roster_scope(id, node_name, live);
            if (sub.id == subscription && sub.target && scope && *scope == sub.target->scope &&
                scope->run == run_id && scope->generation == schematic_text(generation)) {
                return;
            }
            if (!live) {
                refresh_roster_binding(id);
                scope = roster_scope(id, node_name, false);
            }
        }
        if (!scope || scope->run != run_id || scope->generation != schematic_text(generation) ||
            (sub.id == subscription && sub.target && sub.target->scope != *scope)) {
            release_users_roster(sub);
            sub.id = subscription;
            lose_users_roster(sub, "The user list is unavailable for this config, node or run.");
            return;
        }
        release_users_roster(sub);
        auto& target = roster_targets_[*scope];
        if (!target) {
            target = std::make_shared<UsersRosterTarget>();
            target->scope = *scope;
            if (!live) {
                target->config_name = roster_config(scope->config)->at("name").get<std::string>();
                target->database = offline_users_binding(scope->config, scope->node)->database;
            }
        }
        ++target->viewers;
        sub.id = subscription;
        sub.target = target;
        if (!live) {
            if (const auto error = offline_users_config_errors_.find(scope->config);
                error != offline_users_config_errors_.end()) {
                if (target->state != "lost") {
                    invalidate_users_roster(*target, error->second, "config_unverified");
                }
            } else {
                if (target->state == "lost") {
                    set_roster_state(*target, "loading");
                }
                sub.required_saved_validation = schedule_saved_roster_validation(*target);
            }
        } else if (target->state == "lost") {
            set_roster_state(*target, "loading");
            target->force = true;
            target->due = RosterTime::min();
        }
        sub.loss_revision = target->loss_revision;
        wake_roster_workers();
    }

    static void set_roster_state(UsersRosterTarget& target, std::string_view state, std::string message = {})
    {
        if (target.state != state || target.message != message) {
            target.state = state;
            target.message = std::move(message);
            ++target.state_revision;
        }
    }

    static UsersRosterClock current_roster_clock(const UsersRosterTarget& target)
    {
        auto clock = target.clock;
        if (clock.wall_time_ms == 0) {
            return clock;
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - target.sampled_at).count();
        const auto advance = [elapsed](std::uint64_t time) {
            const auto duration = static_cast<std::uint64_t>(std::max<std::int64_t>(0, elapsed));
            return time + std::min(duration, std::numeric_limits<std::uint64_t>::max() - time);
        };
        clock.wall_time_ms = advance(clock.wall_time_ms);
        if (clock.accounting_time_ms) {
            clock.accounting_time_ms = advance(*clock.accounting_time_ms);
        }
        return clock;
    }

    UsersRosterFrame next_users_roster_frame(UsersRosterSubscription& sub)
    {
        std::unique_lock lock(mutex_);
        if (sub.target && !roster_is_current(*sub.target)) {
            lose_users_roster(sub, "The user database scope changed. Reopen the Users tab.");
        }
        const auto state_frame = [&](std::string_view state, std::string_view message, UsersRosterClock clock,
                                     std::string_view cause = {}) {
            Json frame{{"type", "users_roster"}, {"subscription", sub.id}, {"event", "state"},
                       {"state", state}, {"message", message}};
            if (!cause.empty()) {
                frame["cause"] = cause;
            }
            add_users_roster_clock(frame, clock);
            return UsersRosterFrame{frame.dump(-1, ' ', false, Json::error_handler_t::replace)};
        };
        if (!sub.notice.empty()) {
            auto frame = state_frame("lost", sub.notice, {}, "identity");
            sub = {};
            return frame;
        }
        if (!sub.target) {
            return {};
        }
        const auto& target = *sub.target;
        if (target.loss_revision != sub.loss_revision) {
            clear_users_roster_delivery(sub);
            sub.loss_revision = target.loss_revision;
            sub.state_revision = target.state == "lost" ? target.state_revision : 0;
            if (target.saved_loss_validation == 0 || sub.required_saved_validation <= target.saved_loss_validation) {
                return state_frame("lost", target.loss_message, {}, target.loss_cause);
            }
        }
        if (target.state == "lost") {
            clear_users_roster_delivery(sub);
        }
        const bool awaiting_validation = sub.required_saved_validation > target.saved_validation;
        const auto can_deliver = [&] {
            return roster_is_current(target) && target.loss_revision == sub.loss_revision && target.state != "lost";
        };
        if (!awaiting_validation && !sub.transfer && target.version && target.version != sub.delivered) {
            auto destination = target.version;
            std::shared_ptr<const UsersRosterDelta> delta;
            if (sub.delivered) {
                if (target.delta && target.delta->base_sequence == sub.delivered->sequence) {
                    delta = target.delta;
                } else {
                    // A slow socket only retains its delivered version and the version it is sending.
                    lock.unlock();
                    delta = std::make_shared<const UsersRosterDelta>(compare_users_rosters(*sub.delivered, *destination));
                    lock.lock();
                    if (!can_deliver()) {
                        clear_users_roster_delivery(sub);
                        return {};
                    }
                }
            }
            sub.transfer.emplace(std::move(destination), std::move(delta), ++sub.attempt);
        }
        if (!sub.transfer && sub.state_revision != target.state_revision) {
            if (awaiting_validation && sub.required_saved_validation > target.saved_finished_validation &&
                target.state != "lost" && target.state != "loading") {
                return {};
            }
            sub.state_revision = target.state_revision;
            const auto state = awaiting_validation && !sub.delivered && target.state == "stale" ? "error" : target.state;
            const auto cause = state == "lost" ? target.loss_cause : std::string_view{};
            return state_frame(state, target.message, current_roster_clock(target), cause);
        }
        if (!sub.transfer) {
            return {};
        }
        if (sub.transfer->will_end()) {
            const auto stale = target.state == "stale" ? std::optional<std::string_view>(target.message) : std::nullopt;
            auto frame = sub.transfer->next(sub.id, current_roster_clock(target), stale);
            if (stale) {
                sub.state_revision = target.state_revision;
            }
            return {std::move(frame), true};
        }
        lock.unlock();
        auto frame = sub.transfer->next(sub.id);
        lock.lock();
        if (!can_deliver()) {
            clear_users_roster_delivery(sub);
            return {};
        }
        return {std::move(frame)};
    }

    UsersRosterPoll read_users_roster(UsersRosterTarget& target, bool force,
                                     const std::shared_ptr<const UsersRosterVersion>& previous)
    {
        using Op = WaterWallUsersOperation;
        const auto current = [&] {
            std::lock_guard lock(mutex_);
            return roster_can_read(target);
        };
        UsersRosterPoll result;
        auto reader = target.reader;
        if (target.scope.live) {
            bool has_status = false;
            {
                std::lock_guard lock(mutex_);
                if (!roster_can_read(target)) {
                    return {.loss = UsersRosterLoss::identity};
                }
                has_status = live_users_access_.at({target.scope.config, target.scope.node}).endpoints.contains(Op::status);
            }
            const auto request = [&](const WaterWallUsersRequest& input) -> WaterWallUsersReply {
                std::vector<WaterWallUsersEndpoint> endpoints;
                pid_t pid;
                {
                    std::lock_guard lock(mutex_);
                    if (!roster_can_read(target)) {
                        return {{{"code", "run_changed"}}, "The live user database scope changed.",
                                WaterWallUsersOutcome::not_sent};
                    }
                    const auto& operations = live_users_access_.at({target.scope.config, target.scope.node}).endpoints;
                    endpoints = operations.at(input.operation);
                    pid = core_->running_pid();
                }
                return request_waterwall_users(pid, endpoints, target.scope.node, input, false, current);
            };
            auto read = reader.read(request, has_status, force, current);
            result.clock = read.clock;
            result.error = std::move(read.error);
            result.loss = read.loss;
            if (!read.version) {
                return result;
            }
            result.version = std::move(read.version);
        } else {
            result.version = std::make_shared<UsersRosterVersion>();
            const auto read = config_users_.load_roster(target.config_name, target.database, *result.version);
            if (!read.success) {
                return {.error = read.message,
                        .loss = read.database_unavailable ? std::optional(UsersRosterLoss::identity) : std::nullopt};
            }
            const auto wall = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            result.clock.wall_time_ms = static_cast<std::uint64_t>(std::max<std::int64_t>(0, wall));
        }
        if (previous) {
            result.delta = compare_and_share_users_rosters(*previous, *result.version);
        }
        target.reader = std::move(reader);
        return result;
    }

    static void publish_users_roster(UsersRosterTarget& target, std::shared_ptr<UsersRosterVersion> version,
                                     std::optional<UsersRosterDelta> delta)
    {
        if (!version || (delta && delta->changed.empty() && delta->removed.empty())) {
            return;
        }
        version->sequence = ++target.last_sequence;
        target.version = std::move(version);
        target.delta = delta ? std::make_shared<const UsersRosterDelta>(std::move(*delta)) : nullptr;
    }

    static void invalidate_users_roster(UsersRosterTarget& target, const std::string& message,
                                        std::string_view cause = "identity", std::uint64_t saved_validation = 0)
    {
        target.version.reset();
        target.delta.reset();
        target.clock = {};
        target.due = RosterTime::max();
        target.saved_validation = 0;
        target.saved_finished_validation = 0;
        target.saved_loss_validation = saved_validation;
        ++target.loss_revision;
        target.loss_cause = cause;
        target.loss_message = message;
        set_roster_state(target, "lost", message);
    }

    void invalidate_saved_rosters(std::string_view config, std::string_view database, const std::string& message,
                                   const UsersRosterTarget* read_target = nullptr, std::uint64_t validation = 0)
    {
        for (const auto& [scope, target] : roster_targets_) {
            if (!scope.live && target->config_name == config && target->database == database) {
                ++target->saved_write;
                const bool follow_up = target.get() == read_target && target->due != RosterTime::max();
                invalidate_users_roster(*target, message, "identity", follow_up ? validation : 0);
                if (follow_up) {
                    // An entry queued after this read still needs its own validation.
                    set_roster_state(*target, "loading");
                    target->due = RosterTime::min();
                }
            }
        }
    }

    void poll_users_rosters(std::stop_token stop)
    {
        using Clock = std::chrono::steady_clock;
        std::unique_lock lock(mutex_);
        while (!stop.stop_requested()) {
            std::shared_ptr<UsersRosterTarget> target;
            auto due = RosterTime::max();
            for (const auto& [scope, candidate] : roster_targets_) {
                if (candidate->due < due && !rosters_in_flight_.contains(scope) && roster_can_read(*candidate)) {
                    target = candidate;
                    due = candidate->due;
                }
            }
            const auto started = Clock::now();
            if (!target || due > started) {
                const auto expected = roster_schedule_;
                roster_timer_.wait_until(lock, stop, due, [&] { return roster_schedule_ != expected; });
                continue;
            }

            rosters_in_flight_.insert(target->scope);
            // Keep the scope busy even if its last viewer leaves during the read.
            target->due = RosterTime::max();
            const auto force = std::exchange(target->force, false);
            const auto saved_write = target->saved_write;
            const auto saved_validation = target->scope.live ? 0 : ++target->saved_started_validation;
            auto previous = target->version;
            lock.unlock();
            UsersRosterPoll result;
            try {
                result = read_users_roster(*target, force, previous);
            } catch (const std::exception&) {
                result.error = "Wave could not load the user list. Retry the list.";
            }
            previous.reset();
            const auto finished = Clock::now();
            lock.lock();
            rosters_in_flight_.erase(target->scope);
            wake_roster_workers();
            if (!roster_can_read(*target) || saved_write != target->saved_write) {
                continue;
            }
            if (result.loss) {
                if (target->scope.live) {
                    target->reader = {};
                    const auto cause = *result.loss == UsersRosterLoss::permission ? "permission" : "identity";
                    invalidate_users_roster(*target, result.error, cause);
                } else {
                    invalidate_saved_rosters(target->config_name, target->database, result.error, target.get(),
                                             saved_validation);
                }
                continue;
            }
            target->saved_finished_validation = saved_validation;
            if (!result.error.empty()) {
                set_roster_state(*target, target->version ? "stale" : "error", std::move(result.error));
                if (target->scope.live && target->due == RosterTime::max()) {
                    target->failures = std::min(target->failures + 1, 4u);
                    target->due = finished + users_roster_poll_interval * (1u << target->failures);
                }
                continue;
            }
            target->failures = 0;
            if (result.clock.wall_time_ms) {
                const auto previous_clock = current_roster_clock(*target);
                if (target->scope.live && !result.clock.accounting_time_ms) {
                    result.clock.accounting_time_ms = previous_clock.accounting_time_ms;
                }
                if (previous_clock.wall_time_ms != 0 &&
                    std::max(previous_clock.wall_time_ms, result.clock.wall_time_ms) -
                            std::min(previous_clock.wall_time_ms, result.clock.wall_time_ms) > 1000) {
                    ++target->state_revision;
                }
                target->clock = result.clock;
                target->sampled_at = finished;
            }
            publish_users_roster(*target, std::move(result.version), std::move(result.delta));
            target->saved_validation = saved_validation;
            set_roster_state(*target, "ready");
            if (target->scope.live && target->due == RosterTime::max()) {
                const auto tick = started + users_roster_poll_interval;
                target->due = tick > finished ? tick : finished + users_roster_poll_interval;
            }
        }
    }

    void mark_live_roster_due(int config, const std::string& node)
    {
        if (const auto scope = roster_scope(config, node, true)) {
            const auto found = roster_targets_.find(*scope);
            if (found != roster_targets_.end() && found->second->state != "lost") {
                found->second->due = RosterTime::min();
                wake_roster_workers();
            }
        }
    }

    void publish_saved_roster_change(std::string_view name, std::string_view database, const Json& change)
    {
        const auto& id = change.at("user_id").get_ref<const std::string&>();
        const auto& user = change.at("user");
        for (const auto& [scope, target] : roster_targets_) {
            if (scope.live || target->config_name != name || target->database != database ||
                !roster_can_read(*target)) {
                continue;
            }
            // A file read started before the atomic write cannot replace the newer roster.
            ++target->saved_write;
            if (!target->version || rosters_in_flight_.contains(scope)) {
                target->due = RosterTime::min();
                wake_roster_workers();
            }
            if (!target->version) {
                continue;
            }
            auto version = std::make_shared<UsersRosterVersion>(*target->version);
            UsersRosterDelta delta{target->version->sequence};
            if (user.is_null()) {
                if (version->rows.contains(id)) {
                    version->erase(id);
                    delta.removed.push_back(id);
                }
            } else if (!version->insert(user)) {
                set_roster_state(*target, "stale", "The user list exceeds Wave's roster size limit.");
                continue;
            } else {
                const auto old = target->version->rows.find(id);
                if (old == target->version->rows.end() || *old->second != *version->rows.at(id)) {
                    delta.changed.push_back(id);
                }
            }
            publish_users_roster(*target, std::move(version), std::move(delta));
        }
    }

    WorkspaceReply handle_message(std::string_view message, std::uint64_t& sent_revision,
                                  std::uint64_t& sent_schematic, UsersRosterSubscription* roster,
                                  const std::function<bool()>& session, bool secure_stats_transport)
    {
        const bool invalid_frame =
            message.size() > max_workspace_action_bytes || message.find('\0') != std::string_view::npos;
        bool too_deep = false;
        auto request = invalid_frame ? Json{}
                                     : Json::parse(
                                           message,
                                           [&too_deep](int depth, auto, auto&) {
                                               too_deep |= depth > max_core_config_depth + 1;
                                               return !too_deep;
                                           },
                                           false);
        if (too_deep) {
            request = nullptr;
        }
        const auto action_value = request.find("action");
        const std::string_view action = action_value != request.end() && text_value(*action_value, 48, true)
                                            ? action_value->get_ref<const std::string&>()
                                            : std::string_view{};
        const auto bytes = message.size();
        const auto live_operation = live_users_operation(action);
        const bool live_write = live_operation && live_users_write(*live_operation);
        const bool too_large =
            bytes > max_request_bytes &&
            !(action == "save_core_config" || action == "save_core_config_draft" ||
              (action == "user_share_set_options" && bytes <= max_user_share_request_bytes) ||
              (action == "apply_core_settings" && bytes <= core_settings::max_bytes + 256) ||
              ((action == "create_config_user" || action == "edit_config_user") &&
               bytes <= max_user_request_bytes) ||
              (live_write && bytes <= max_live_user_request_bytes));

        std::unique_lock lock(mutex_);
        if (!session()) {
            return {};
        }
        const bool roster_action = action == "users_roster_subscribe" || action == "users_roster_unsubscribe" ||
                                   action == "users_roster_refresh";
        if (roster && roster_action && !too_large) {
            handle_users_roster(action, request, *roster);
            return {};
        }
        const auto revision = request.find("schematic_revision");
        if (!roster && revision != request.end() && revision->is_number_unsigned()) {
            sent_schematic = revision->get<std::uint64_t>();
        }
        const bool allow_missing_revision =
            schematic_revision_ == 1 && waterwall_version() == bundled_waterwall_version;
        const bool edits_config_registry = action == "set_core_config_enabled" || action == "remove_core_config";
        const bool stale = (uses_core_schematic(action) || (workspace_restored_ && edits_config_registry)) &&
                           (revision == request.end()
                                ? !allow_missing_revision
                                : !revision->is_number_unsigned() || *revision != schematic_revision_);
        const bool stats_action = action.starts_with("user_stats_");
        const bool share_options_action = user_share_options_action(action);
        const bool changes_workspace =
            workspace_mutation(action) && (uses_core_schematic(action) || edits_config_registry);
        std::optional<PanelListenerRestart> listener_restart;
        auto reply = action.empty()  ? Reply{false, "Send a JSON panel action."}
                     : too_large     ? Reply{false, "That panel request is too large."}
                     : roster_action ? Reply{false, "The account roster requires a WebSocket connection."}
                     : panel_process_action_ != PanelProcessAction::none || shutting_down_
                         ? Reply{false, "Wave is stopping or restarting."}
                     : workspace_recovery_required_ &&
                             (changes_workspace || live_write || stats_action || share_options_action)
                         ? Reply{false, "Restart Wave to finish workspace restore recovery."}
                     : stale ? Reply{false, "WaterWall changed version. Reload the form and retry."}
                     : stats_action
                         ? manage_user_stats(action, request, lock, session, secure_stats_transport)
                     : share_options_action ? manage_user_share_options(action, request)
                     : live_operation       ? live_config_users(*live_operation, request, lock)
                                            : dispatch(action, request, listener_restart);
        if (reply.ok && changes_workspace && action != "save_core_config_draft" &&
            action != "discard_core_config_draft") {
            pending_backup_.reset();
        }
        if (live_write && reply.result.is_null()) {
            reply.result = {{"outcome", "not_sent"}};
        }
        if (!reply.ok && !reply.feedback.empty() && (live_write || workspace_mutation(action))) {
            log("error", reply.feedback);
            reply.changed = true;
            reply.feedback_in_logs_only = !live_write;
        }
        sync_core();
        if (reply.changed) {
            ++revision_;
        }
        auto frame = snapshot(roster != nullptr);
        attach_schematic(frame, sent_schematic);
        frame["action"] = action;
        frame["ok"] = reply.ok;
        frame["feedback"] = reply.feedback;
        if (reply.feedback_in_logs_only) {
            frame["feedback_in_logs_only"] = true;
        }
        if (!reply.result.is_null()) {
            frame["result"] = std::move(reply.result);
        }
        if (const auto id = request.find("request_id");
            id != request.end() && (id->is_number_integer() || text_value(*id, 80))) {
            frame["request_id"] = *id;
        }
        sent_revision = revision_;
        const auto process_action = reply.ok && (action == "stop_panel" || action == "restart_panel")
                                        ? panel_process_action_ : PanelProcessAction::none;
        return {frame.dump(-1, ' ', false, Json::error_handler_t::replace), std::move(listener_restart), process_action};
    }

    void add_log(std::string_view source, std::string_view timestamp, std::string_view level,
                 std::string_view message)
    {
        auto& logs = data_["logs"];
        const auto same_source = [&](const Json& row) { return row["source"] == source; };
        if (std::ranges::count_if(logs, same_source) == log_history_per_source) {
            logs.erase(std::ranges::find_if(logs, same_source));
        }
        logs.push_back({{"source", source}, {"ts", timestamp}, {"level", level}, {"message", message}});
    }

    void log(std::string_view level, const std::string& message)
    {
        const auto now = std::time(nullptr);
        std::tm date{};
        localtime_r(&now, &date);
        char timestamp[9];
        const auto length = std::strftime(timestamp, sizeof(timestamp), "%H:%M:%S", &date);
        add_log("panel", {timestamp, length}, level, message);
        if (log_panel_events_) {
            auto line = message;
            std::ranges::replace_if(line, [](unsigned char ch) { return ch < ' ' || ch == 0x7f; }, ' ');
            std::osyncstream(std::cerr) << '[' << level << "] " << line << '\n';
        }
    }

    Reply complete(std::string feedback, std::string_view level = "success")
    {
        log(level, feedback);
        return {.ok = true,
                .feedback = std::move(feedback),
                .changed = true,
                .feedback_in_logs_only = level == "success" || level == "info"};
    }

    void update_core()
    {
        core_->update();
        for (const auto& entry : core_logs_.read()) {
            add_log(entry.source, entry.timestamp.substr(11, 8), entry.level, entry.message);
        }
        update_core_reboot_resume();
        if (restart_pending_ && !core_in_use(core_->state())) {
            restart_pending_ = false;
            const auto reply = start_core();
            if (!reply.ok) {
                restart_error_ = "Could not restart WaterWall. " + reply.feedback;
                // The deferred launch failed before it could acquire its run revision.
                data_["server"]["core"]["restart_failed_run_revision"] = live_run_ + 1;
            }
        }
        update_draft_restart();
        sync_core();
        update_release_installation();
        update_catalog();
    }

    void sync_core()
    {
        auto& panel = data_["server"]["panel"];
        const auto unavailable = panel_process_unavailable();
        if (unavailable.empty()) {
            panel.erase("lifecycle_blocked");
        } else {
            panel["lifecycle_blocked"] = unavailable;
        }
        auto& core = data_["server"]["core"];
        const auto& outcome = schematic_field(core_reboot_resume_, "outcome");
        core["reboot_resume"] = outcome.is_object() ? outcome : Json::object();
        core["reboot_resume"]["enabled"] = core_reboot_resume_.at("enabled");
        const auto state = core_->state();
        if (!core_in_use(state)) {
            core_logs_.stop();
            live_configs_.clear();
            live_core_settings_ = nullptr;
            live_users_access_.clear();
            for (auto& config : core["configs"]) {
                config["active"] = false;
            }
        }
        if (draft_restart_) {
            const auto& restart = *draft_restart_;
            std::string_view phase;
            switch (restart.phase) {
            case DraftRestart::Phase::restarting: phase = "restarting"; break;
            case DraftRestart::Phase::checking_startup: phase = "checking_startup"; break;
            case DraftRestart::Phase::recovery_available: phase = "recovery_available"; break;
            case DraftRestart::Phase::recovering: phase = "recovering"; break;
            }
            auto config_ids = Json::array();
            for (const auto& row : restart.plan.at("configs")) {
                config_ids.push_back(row.at("id"));
            }
            core["draft_apply"] = {{"id", restart.id}, {"config_ids", std::move(config_ids)},
                                   {"state", phase}, {"error", restart.error}};
        } else {
            core.erase("draft_apply");
        }
        core["run_revision"] = live_run_;
        core["startup_status"] = core_->startup_status();
        if (startup_error_.empty()) {
            core.erase("startup_error");
        } else {
            core["startup_error"] = startup_error_;
        }
        const auto& error = core_error();
        if (error.empty()) {
            if (const auto previous = core.find("state"); previous != core.end()) {
                if (*previous == "installing" && state == "stopped") {
                    log("success", "WaterWall installed.");
                    next_catalog_check_ = {};
                } else if (*previous == "starting" && state == "running") {
                    log("success", "WaterWall started.");
                } else if (*previous == "stopping" && state == "stopped") {
                    log("success", "WaterWall stopped.");
                }
            }
            core.erase("error");
        } else if (!core.contains("error") || core["error"] != error) {
            core["error"] = error;
            log("error", error);
        }
        core["state"] = state;
    }

    const std::string& core_error() const
    {
        return restart_error_.empty() ? core_->error() : restart_error_;
    }

    Reply apply_tls_settings(const Json& input, std::optional<PanelListenerRestart>& activation)
    {
        if (listener_restart_pending_) {
            return {false, "The panel listener is already restarting."};
        }
        const auto values = input.find("settings");
        if (values == input.end() || !values->is_object()) {
            return {false, "Choose whether to enable panel HTTPS."};
        }
        const auto enabled = values->find("enabled");
        if (enabled == values->end() || !enabled->is_boolean()) {
            return {false, "Choose whether to enable panel HTTPS."};
        }
        const auto activate = input.find("activate");
        if (activate != input.end() && !activate->is_boolean()) {
            return {false, "Choose whether to activate HTTPS after saving."};
        }

        std::optional<TlsSettings> selected;
        if (*enabled == true) {
            const auto domain = values->find("domain");
            const auto chain = values->find("certificate_chain");
            const auto key = values->find("private_key");
            if (domain == values->end() || !text_value(*domain, max_request_bytes, true) ||
                chain == values->end() || !text_value(*chain, max_request_bytes, true) ||
                key == values->end() || !text_value(*key, max_request_bytes, true)) {
                return {false, "Enter the HTTPS hostname, certificate chain path, and private key path."};
            }
            selected = TlsSettings{domain->get<std::string>(), chain->get<std::string>(), key->get<std::string>()};
        }

        auto active = database_->settings();
        const bool schedule = selected && !active.tls && activate != input.end() && *activate == true;
        std::unique_ptr<httplib::Server> listener;
        try {
            const auto saved = database_->save_tls_settings(selected, schedule ? &listener : nullptr);
            data_["settings"]["tls"] = panel_tls_settings(saved, active.tls);
            if (schedule) {
                active.tls = std::move(selected);
                auto restart = prepare_restart_(std::move(listener), std::move(active));
                auto plan = stats_listeners_.prepare(user_stats_ports(user_stats_targets_, {restart.settings, restart.port}),
                                                     true, &restart);
                plan.publish();
                activation.emplace(std::move(restart));
            }
        } catch (const std::runtime_error& error) {
            if (schedule) {
                database_->finish_listener_restart(std::nullopt);
            }
            return {false, error.what()};
        }
        if (schedule) {
            const auto url = "https://" + tls_authority(activation->settings.tls->domain, activation->port) +
                database_->panel_base_path() + '/';
            listener_restart_pending_ = true;
            auto reply = complete("Saved panel TLS settings. Restarting the panel on HTTPS.");
            reply.result = {{"https_url", std::move(url)}};
            return reply;
        }
        const bool restart = data_["settings"]["tls"]["restart_required"] == true;
        return complete(restart ? "Saved panel TLS settings. Restart Wave to apply them."
                                : "Saved panel TLS settings.");
    }

    Reply apply_panel_port(const Json& input, std::optional<PanelListenerRestart>& activation)
    {
        if (listener_restart_pending_) {
            return {false, "The panel listener is already restarting."};
        }
        const auto value = input.find("port");
        if (value == input.end() || !integer_value(*value, 1, 65535)) {
            return {false, "Enter a whole number from 1 to 65535 for the panel port."};
        }
        const auto port = value->get<int>();
        auto settings = database_->settings();
        if (settings.listen_port == port) {
            return complete("Wave already uses that panel port.");
        }
        if (stats_listeners_.active().port == port) {
            try {
                database_->save_panel_port(port, false);
            } catch (const std::exception& error) {
                return {false, error.what()};
            }
            stats_listeners_.pin_admin_port();
            data_["settings"]["panel_port"] = port;
            return complete("Saved the current listener port as the fixed panel port.");
        }
        if (auto conflict = panel_stats_conflict(port, database_->panel_base_path()); !conflict.empty()) {
            return {false, std::move(conflict)};
        }
        settings.listen_port = port;
        try {
            auto listener = database_->make_listener(settings);
            auto restart = prepare_restart_(std::move(listener), std::move(settings));
            auto plan = stats_listeners_.prepare(user_stats_ports(user_stats_targets_, {restart.settings, restart.port}),
                                                 true, &restart);
            database_->save_panel_port(port, true);
            plan.publish();
            activation.emplace(std::move(restart));
        } catch (const std::exception& error) {
            return {false, error.what()};
        }
        listener_restart_pending_ = true;
        auto reply = complete("Saved panel port " + std::to_string(port) + ". Restarting the panel listener.");
        reply.result = {{"port", port}, {"base_path", database_->panel_base_path()}};
        return reply;
    }

    Reply apply_session_settings(const Json& input)
    {
        const auto days = input.find("session_expiry_days");
        if (days == input.end() || !integer_value(*days, 1, max_session_expiry_days)) {
            return {false, "Enter a whole number from 1 to " + std::to_string(max_session_expiry_days) +
                               " for session expiry."};
        }
        const auto selected = days->get<int>();
        try {
            database_->save_session_expiry_days(selected);
        } catch (const std::runtime_error&) {
            return {false, "Could not save session expiry in wave-db.json."};
        }
        data_["settings"]["session_expiry_days"] = selected;
        return complete("Saved session expiry for future sign-ins.");
    }

    Reply apply_theme(const Json& input)
    {
        const auto value = input.find("theme");
        const auto* key = value == input.end() ? nullptr : value->get_ptr<const std::string*>();
        const auto preset = key ? theme::parse_preset(*key) : std::nullopt;
        if (!preset) {
            return {false, "Choose a valid panel theme."};
        }
        auto& current = data_["settings"]["theme"];
        if (current == *key) {
            return {true, "The panel theme is already selected."};
        }
        try {
            database_->save_theme(*preset);
        } catch (const std::runtime_error&) {
            return {false, "Could not save the panel theme in wave-db.json."};
        }
        current = *key;
        return complete("Saved panel theme.");
    }

    Reply apply_donation(const Json& input)
    {
        const auto value = input.find("answer");
        const auto* answer = value == input.end() ? nullptr : value->get_ptr<const std::string*>();
        if (!answer || !valid_donation_answer(*answer)) {
            return {false, "Choose a donation response."};
        }
        const auto now = utc_now();
        auto timestamp = format_utc_timestamp(now);
        if (timestamp.empty()) {
            return {false, "Could not read the UTC date for the donation response."};
        }
        try {
            database_->save_donation(*answer, timestamp);
        } catch (const std::runtime_error&) {
            return {false, "Could not save the donation response in wave-db.json."};
        }
        donation_ = Donation{*answer, std::move(timestamp), now};
        return complete("Saved donation response.");
    }

    Reply apply_core_settings(const Json& input)
    {
        const auto settings = input.find("settings");
        if (settings == input.end()) {
            return {false, "Send a core settings object."};
        }
        auto normalized = core_settings::normalize(*settings);
        if (!normalized.issue.empty()) {
            return {false, std::move(normalized.issue)};
        }
        try {
            database_->save_core_settings(normalized.settings);
        } catch (const std::runtime_error&) {
            return {false, "Could not save core settings in wave-db.json."};
        }
        saved_core_settings_ = normalized.settings;
        data_["core_settings"] = std::move(normalized.settings);
        data_.erase("core_settings_notice");
        return complete("Saved core settings for the next launch.");
    }

    bool store_core_reboot_resume(Json next)
    {
        try {
            database_->save_core_reboot_resume(next);
        } catch (const std::runtime_error&) {
            return false;
        }
        core_reboot_resume_ = std::move(next);
        return true;
    }

    Json reboot_outcome(std::string_view status, std::string message) const
    {
        Json outcome = {{"status", status}, {"message", std::move(message)}};
        if (resume_after_host_reboot_ && !host_boot_.timestamp.empty()) {
            outcome["booted_at"] = host_boot_.timestamp;
        }
        return outcome;
    }

    int core_resume_attempts() const
    {
        const auto& attempts = schematic_field(core_reboot_resume_, "attempts");
        return integer_value(attempts, 0, max_core_resume_attempts) ? attempts.get<int>() : 0;
    }

    std::string core_resume_attempt_label(int attempt) const
    {
        return "attempt " + std::to_string(attempt) + " of " + std::to_string(max_core_resume_attempts);
    }

    void finish_reboot_resume(std::string_view status, std::string message, bool retryable = false)
    {
        observe_reboot_until_.reset();
        auto next = core_reboot_resume_;
        next["outcome"] = reboot_outcome(status, message);
        if (retryable) {
            next["outcome"]["retryable"] = true;
        }
        if (status == "resumed" || !next.contains("launch")) {
            next.erase("attempts");
        }
        if (!store_core_reboot_resume(next)) {
            core_reboot_resume_ = std::move(next);
            log("error", "Could not save the WaterWall startup outcome in wave-db.json.");
        }
        log(status == "resumed" ? "success" : status == "failed" ? "error" : "info", message);
    }

    void reboot_resume_failed(std::string reason)
    {
        finish_reboot_resume("failed", "Automatic WaterWall start failed because " + std::move(reason) + '.');
    }

    void retryable_reboot_resume_failed(std::string reason)
    {
        const int attempts = core_resume_attempts();
        if (attempts >= max_core_resume_attempts) {
            finish_reboot_resume("failed", "Automatic WaterWall startup failed after " +
                std::to_string(max_core_resume_attempts) + " attempts: " + std::move(reason) +
                ". Start WaterWall manually to try again.");
        } else {
            finish_reboot_resume("failed", "Automatic WaterWall start failed (" +
                core_resume_attempt_label(attempts) + "): " + std::move(reason) +
                ". Wave will retry when it next starts.", true);
        }
    }

    void load_core_reboot_resume(const Json& database)
    {
        const auto& stored = schematic_field(database, "core_reboot_resume");
        if (database.contains("core_reboot_resume")) {
            core_reboot_resume_["enabled"] = schematic_field(stored, "enabled") == true;
        }
        if (host_boot_.id.empty()) {
            if (core_reboot_resume_["enabled"] == true) {
                core_reboot_resume_["outcome"] = reboot_outcome(
                    "failed", "Automatic WaterWall start is unavailable because Wave could not identify this boot.");
            }
            return;
        }
        core_reboot_resume_["boot_id"] = host_boot_.id;
        const auto last_boot = schematic_text(schematic_field(stored, "boot_id"));
        if (!valid_boot_id(last_boot)) {
            return;
        }
        if (const auto& launch = schematic_field(stored, "launch"); !launch.is_null()) {
            core_reboot_resume_["launch"] = launch;
        }
        resume_after_host_reboot_ = last_boot != host_boot_.id;
        if (core_reboot_resume_["enabled"] == false) {
            core_reboot_resume_.erase("launch");
            if (!store_core_reboot_resume(core_reboot_resume_)) {
                log("error", "Could not save the WaterWall startup state in wave-db.json.");
            }
            return;
        }
        if (!core_reboot_resume_.contains("launch")) {
            finish_reboot_resume("kept_stopped", "WaterWall stayed stopped when Wave started.");
            return;
        }
        if (!resume_after_host_reboot_) {
            const auto& outcome = schematic_field(stored, "outcome");
            const auto status = schematic_text(schematic_field(outcome, "status"));
            const auto message = schematic_text(schematic_field(outcome, "message"));
            const auto& attempts = schematic_field(stored, "attempts");
            // Older versions persisted an interrupted or failed process as a final
            // outcome without a counter. Carry it forward as one spent attempt.
            const bool legacy_process_failure = !stored.contains("attempts") && status == "failed" &&
                (message == "Automatic WaterWall start failed because Wave stopped before confirming WaterWall startup." ||
                 message == "Automatic WaterWall start failed because the WaterWall process did not stay running during startup.");
            const bool retryable = status == "starting" || (status == "failed" &&
                (schematic_field(outcome, "retryable") == true || legacy_process_failure));
            if (stored.contains("attempts") && !integer_value(attempts, 0, max_core_resume_attempts)) {
                reboot_resume_failed("the saved startup attempt counter is invalid");
                return;
            }
            if (integer_value(attempts, 1, max_core_resume_attempts)) {
                core_reboot_resume_["attempts"] = attempts;
            } else if (retryable) {
                core_reboot_resume_["attempts"] = 1;
            }
            if (status == "failed" && !retryable) {
                // Validation and other non-retryable failures still require intervention.
                if (text_value(schematic_field(outcome, "message"), 1024, true)) {
                    auto& previous = core_reboot_resume_["outcome"];
                    previous = {{"status", status}, {"message", outcome.at("message")}};
                    const auto& timestamp = schematic_field(outcome, "booted_at");
                    if (parse_utc_timestamp(schematic_text(timestamp))) {
                        previous["booted_at"] = timestamp;
                    }
                } else {
                    reboot_resume_failed("a previous automatic start failed");
                }
                return;
            }
            if (core_resume_attempts() >= max_core_resume_attempts) {
                retryable_reboot_resume_failed(status == "starting" ?
                    "Wave stopped before confirming WaterWall startup" :
                    "the previous startup was not confirmed");
                return;
            }
            if (status == "starting") {
                log("warning", "Wave stopped before confirming the previous automatic WaterWall startup.");
            }
        }
        auto next = core_reboot_resume_;
        const int attempt = core_resume_attempts() + 1;
        next["attempts"] = attempt;
        next["outcome"] = reboot_outcome("starting", "Starting WaterWall automatically (" +
            core_resume_attempt_label(attempt) + ")...");
        // Persist the increment before attempting a launch, so even abrupt process
        // termination consumes an attempt. Never retry within the same Wave session.
        if (!store_core_reboot_resume(std::move(next))) {
            reboot_resume_failed("Wave could not save the startup attempt in wave-db.json");
            return;
        }
        log("info", core_reboot_resume_["outcome"].at("message").get_ref<const std::string&>());
        auto error = resume_last_core_launch();
        if (!error.empty()) {
            finish_reboot_resume("failed", "Automatic WaterWall start failed. " + std::move(error));
        }
    }

    std::string resume_last_core_launch()
    {
        if (draft_restart_ || draft_journal_error_) {
            return "A configuration draft restart still needs attention.";
        }
        if (core_->state() != "stopped") {
            return "The WaterWall executable is missing or unavailable.";
        }
        const auto& launch = core_reboot_resume_.at("launch");
        if (schematic_field(launch, "version") != waterwall_version()) {
            return "The selected WaterWall version changed since the last launch.";
        }
        const auto& settings = schematic_field(launch, "settings");
        const auto& files = schematic_field(launch, "configs");
        if (!files.is_array() || files.empty() || files.size() > max_workspace_configs || !settings.is_object() ||
            core_settings::normalize(settings).settings != settings) {
            return "The saved WaterWall launch record is invalid.";
        }
        std::vector<std::string> missing;
        check_core_settings_dependencies(missing, database_->directory(), settings);
        CoreConfigDocuments documents;
        for (const auto& file : files) {
            const auto& id = schematic_field(file, "id");
            if (!integer_value(id, 1, std::numeric_limits<int>::max())) {
                return "The saved WaterWall launch record is invalid.";
            }
            const auto config_id = id.get<int>();
            const auto* config = roster_config(config_id);
            if (!config || config->at("name") != schematic_field(file, "name")) {
                return "A configuration from the last WaterWall launch is no longer registered.";
            }
            const auto& name = config->at("name").get_ref<const std::string&>();
            const auto saved_label = schematic_text(schematic_field(file, "display_name"));
            const std::string label(valid_core_node_name(saved_label) ? saved_label : registered_config_label(*config));
            if (config_files_.recovered(name)) {
                return "Review the recovered configuration for " + label + " before starting WaterWall.";
            }
            if (!config_files_.available(name)) {
                return "The configuration file for " + label + " is missing or unsafe.";
            }
            auto document = config_files_.read_for_launch(name);
            if (auto error = core_config_syntax_error(label, document); !error.empty()) {
                startup_error_ = std::move(error);
                return startup_error_;
            }
            if (!document.error.empty()) {
                log("error", label + " could not be read. " + document.error);
                return "Wave could not read the configuration file for " + label + '.';
            }
            if (schematic_field(file, "revision") != document.revision) {
                return "The configuration file for " + label + " changed since the last launch.";
            }
            check_config_dependencies(missing, database_->directory(), document.config, name);
            if (!documents.emplace(config_id, std::move(document)).second) {
                return "The saved WaterWall launch record is invalid.";
            }
        }
        if (!missing.empty()) {
            log("error", missing.front());
            return "A file or directory required by the last launch is missing.";
        }
        auto reply = launch_core(settings, std::move(documents), launch);
        if (!reply.ok) {
            log("error", reply.feedback);
            return "Wave could not prepare the saved configuration. See the panel logs for details.";
        }
        return {};
    }

    Reply set_core_reboot_resume(const Json& input)
    {
        const auto& enabled = schematic_field(input, "enabled");
        if (!enabled.is_boolean()) {
            return {false, "Choose whether to resume WaterWall when Wave starts."};
        }
        if (enabled == true && host_boot_.id.empty()) {
            return {false, "Wave cannot identify this boot, so it cannot resume WaterWall when Wave starts."};
        }
        if (core_reboot_resume_["enabled"] != enabled) {
            auto next = core_reboot_resume_;
            next["enabled"] = enabled;
            if (!store_core_reboot_resume(std::move(next))) {
                return {false, "Could not save the WaterWall startup setting in wave-db.json."};
            }
        }
        return complete(enabled == true ? "Enabled WaterWall resume when Wave starts." :
                         "Disabled WaterWall resume when Wave starts.");
    }

    void remember_core_launch()
    {
        if (!pending_launch_record_) {
            return;
        }
        auto next = core_reboot_resume_;
        next["launch"] = pending_launch_record_->plan;
        // A confirmed manual launch (including draft recovery) supersedes the
        // previous automatic startup outcome and re-arms startup resume.
        next.erase("outcome");
        next.erase("attempts");
        if (!store_core_reboot_resume(std::move(next))) {
            if (!pending_launch_record_->warned) {
                log("error", "Could not save the last WaterWall launch for startup resume in wave-db.json.");
                pending_launch_record_->warned = true;
            }
            return;
        }
        pending_launch_record_.reset();
    }

    bool update_panel_settings_launch_revision(int config, std::string_view previous, std::string_view saved)
    {
        const auto update_record = [&](Json& launch) {
            const auto entries = launch.find("configs");
            if (entries == launch.end() || !entries->is_array()) {
                return false;
            }
            bool changed = false;
            for (auto& entry : *entries) {
                if (schematic_field(entry, "id") == config &&
                    schematic_field(entry, "revision") == previous) {
                    entry["revision"] = saved;
                    changed = true;
                }
            }
            return changed;
        };
        if (core_reboot_resume_.contains("launch")) {
            auto next = core_reboot_resume_;
            if (update_record(next.at("launch")) && !store_core_reboot_resume(std::move(next))) {
                return false;
            }
        }
        if (pending_launch_record_) {
            update_record(pending_launch_record_->plan);
        }
        return true;
    }

    void update_core_reboot_resume()
    {
        const auto state = core_->state();
        if (schematic_field(schematic_field(core_reboot_resume_, "outcome"), "status") == "starting") {
            if (state == "running") {
                const auto now = std::chrono::steady_clock::now();
                if (!observe_reboot_until_) {
                    observe_reboot_until_ = now + core_startup_observation;
                } else if (now >= *observe_reboot_until_) {
                    std::string message = resume_after_host_reboot_ ? "WaterWall resumed after the host restarted"
                                                                   : "WaterWall resumed when Wave started";
                    if (resume_after_host_reboot_ && !host_boot_.timestamp.empty()) {
                        message += " on " + host_boot_.timestamp.substr(0, 10) + " at " +
                                   host_boot_.timestamp.substr(11, 5) + " UTC";
                    }
                    finish_reboot_resume("resumed", message + '.');
                }
            } else if (state == "stopping") {
                finish_reboot_resume("kept_stopped", "An operator action interrupted the automatic WaterWall start.");
            } else if (state != "starting") {
                retryable_reboot_resume_failed("the WaterWall process did not stay running during startup");
            }
        }
        if (!core_in_use(state)) {
            pending_launch_record_.reset();
        } else if (state == "running" && pending_launch_record_ && !draft_restart_) {
            auto& deadline = pending_launch_record_->observe_until;
            const auto now = std::chrono::steady_clock::now();
            if (!deadline) {
                deadline = now + core_startup_observation;
            } else if (now >= *deadline) {
                remember_core_launch();
            }
        }
    }

    Reply change_core_state(std::string_view action)
    {
        if (shutting_down_) {
            return {false, "Wave is shutting down."};
        }
        if (core_update_) {
            return {false, "Wait for the WaterWall update to finish."};
        }
        const bool install_for_recovery = action == "install_core" && draft_restart_ &&
            draft_restart_->phase == DraftRestart::Phase::recovery_available;
        if (draft_journal_error_ || (draft_restart_ && !install_for_recovery)) {
            return {false, "Resolve the configuration draft restart before changing the core state."};
        }
        if (action == "install_core") {
            if (catalog_result_.valid()) {
                return {false, "Wait for the core update check to finish."};
            }
            auto error = core_->install(waterwall_schematic());
            if (!error.empty()) {
                return {false, std::move(error)};
            }
            restart_error_.clear();
            return complete("Installing WaterWall.", "info");
        }
        if (action == "start_core") {
            return start_core();
        }
        const bool restart = action == "restart_core";
        if (core_->state() != "running") {
            return {false, restart ? "WaterWall must be running before it can be restarted."
                                   : "WaterWall must be running before it can be stopped."};
        }
        if (restart) {
            if (!core_->installed()) {
                return {false, "The WaterWall executable must be installed before it can be restarted."};
            }
        } else if (core_reboot_resume_.contains("launch") || core_reboot_resume_.contains("outcome") ||
                   core_reboot_resume_.contains("attempts")) {
            auto next = core_reboot_resume_;
            const bool interrupted = schematic_field(schematic_field(next, "outcome"), "status") == "starting";
            next.erase("launch");
            next.erase("outcome");
            next.erase("attempts");
            // Record the manual stop before signaling WaterWall in case the host loses power.
            if (!store_core_reboot_resume(std::move(next))) {
                return {false, "Could not record the WaterWall stop in wave-db.json."};
            }
            observe_reboot_until_.reset();
            if (interrupted) {
                log("info", "The operator stopped WaterWall during the automatic start.");
            }
        }
        pending_launch_record_.reset();
        if (auto error = core_->stop(); !error.empty()) {
            return {false, std::move(error)};
        }
        restart_pending_ = restart;
        auto reply = complete(restart ? "Restarting WaterWall." : "Stopping WaterWall.", "info");
        if (restart) {
            // The replacement run is launched only after the current process exits.
            reply.result = {{"run_revision", live_run_ + 1}};
        }
        return reply;
    }

    Reply start_core()
    {
        if (core_->state() != "stopped") {
            return {false, "WaterWall must be installed and stopped before it can be started."};
        }
        startup_error_.clear();
        if (data_.contains("core_settings_notice")) {
            return {false, "Review and save the core settings in Settings → Core before starting WaterWall."};
        }
        CoreConfigDocuments documents;
        auto& configs = data_["server"]["core"]["configs"];
        for (auto& config : configs) {
            if (config["enabled"] == true) {
                const auto& name = config["name"].get_ref<const std::string&>();
                if (!config_files_.available(name)) {
                    if (unverify_saved_binding(config["id"].get<int>(), "The config file is missing or unsafe.")) {
                        ++revision_;
                    }
                    return {false, "Configuration file is missing or unsafe for " + std::string(registered_config_label(config)) + '.'};
                }
                documents.emplace(config["id"].get<int>(), config_files_.read_for_launch(name));
            }
        }
        if (documents.empty()) {
            return {false, "Enable at least one config before starting WaterWall."};
        }
        auto reply = launch_core(data_["core_settings"], std::move(documents));
        if (reply.ok) {
            reply.result = {{"run_revision", live_run_}};
        }
        return reply;
    }

    Reply launch_core(Json settings, CoreConfigDocuments documents, const Json& resume_launch = nullptr)
    {
        auto& configs = data_["server"]["core"]["configs"];
        auto files = Json::array();
        if (resume_launch.is_null()) {
            for (const auto& config : configs) {
                if (const auto document = documents.find(config.at("id").get<int>()); document != documents.end()) {
                    files.push_back({{"id", config.at("id")}, {"name", config.at("name")},
                                     {"revision", document->second.revision}});
                    // A missing or unreadable file cannot supply its name for startup diagnostics.
                    const auto label = schematic_text(schematic_field(document->second.config, "name"));
                    if (valid_core_node_name(label) && label != schematic_text(config.at("name"))) {
                        files.back()["display_name"] = label;
                    }
                }
            }
        } else {
            files = resume_launch.at("configs");
        }
        std::vector<std::string> launch_configs;
        launch_configs.reserve(files.size());
        for (const auto& file : files) {
            const auto id = file.at("id").get<int>();
            const auto& name = file.at("name").get_ref<const std::string&>();
            const auto& document = documents.at(id);
            const auto* registered = roster_config(id);
            const auto label = registered ? registered_config_label(*registered) : std::string_view(name);
            if (auto error = core_config_syntax_error(label, document); !error.empty()) {
                startup_error_ = std::move(error);
                return {false, startup_error_};
            }
            if (!document.error.empty()) {
                return {false, std::string(label) + ": Cannot safely snapshot the saved configuration. " + document.error};
            }
            launch_configs.push_back(core_runtime_config(document));
        }
        for (const auto& file : files) {
            const auto id = file.at("id").get<int>();
            const auto& name = file.at("name").get_ref<const std::string&>();
            auto config = std::ranges::find_if(configs, [&](const Json& row) { return row.at("id") == id; });
            if (update_read_config_tabs(*config, documents.at(id))) {
                ++revision_;
            }
            if (const auto bindings = offline_users_bindings_.find(id);
                !offline_users_config_errors_.contains(id) && bindings != offline_users_bindings_.end()) {
                for (const auto& [node, binding] : bindings->second) {
                    if (!binding.database.empty()) {
                        bool created;
                        if (auto error = config_users_.prepare(name, binding.database, created); !error.empty()) {
                            return {false, std::string(registered_config_label(*config)) + ": " + error};
                        }
                    }
                }
            }
        }
        const auto config_list_key = schematic_text(waterwall_schematic().at("core_settings").at("config_list_key"));
        if (auto error = core_->start(settings, config_list_key, launch_configs); !error.empty()) {
            return {false, std::move(error)};
        }
        startup_error_.clear();
        restart_error_.clear();
        core_logs_.start(settings);
        live_configs_ = std::move(documents);
        if (resume_launch.is_null() && !host_boot_.id.empty()) {
            pending_launch_record_ = PendingLaunchRecord{
                {{"version", waterwall_version()}, {"settings", settings}, {"configs", std::move(files)}}};
        }
        live_core_settings_ = std::move(settings);
        ++live_run_;
        resolve_live_users_access();
        for (auto& config : configs) {
            config["active"] = live_configs_.contains(config["id"].get<int>());
        }
        return complete("Starting WaterWall.", "info");
    }

    bool draft_restart_contains(int id) const
    {
        return draft_restart_ && std::ranges::any_of(draft_restart_->plan.at("configs"),
            [id](const Json& row) { return row.at("id") == id; });
    }

    void load_draft_restart()
    {
        const auto stored = config_files_.read_apply_journal();
        if (!stored) {
            return;
        }
        const auto& plan = *stored;
        const auto& id = schematic_field(plan, "id");
        const auto& rows = schematic_field(plan, "configs");
        const auto& settings = schematic_field(plan, "settings");
        const auto contents = schematic_text(schematic_field(plan, "previous"));
        const auto valid_revision = [](const Json& revision) {
            const auto hash = schematic_text(revision);
            return hash.size() == 64 && std::ranges::all_of(hash, [](char ch) {
                return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
            });
        };
        if (plan.is_object() && schematic_field(plan, "format") == 1 &&
            schematic_field(plan, "version") == waterwall_version() &&
            integer_value(id, 1, std::numeric_limits<int>::max()) &&
            valid_revision(schematic_field(plan, "draft_revision")) &&
            valid_revision(schematic_field(plan, "candidate_revision")) &&
            settings.is_object() && core_settings::normalize(settings).settings == settings &&
            rows.is_array() && !rows.empty() && rows.size() <= max_workspace_configs &&
            !contents.empty() && contents.size() <= max_core_config_bytes) {
            const auto target = id.get<int>();
            std::set<int> seen;
            const auto valid_row = [&](const Json& row) {
                const auto& number = schematic_field(row, "id");
                if (!integer_value(number, 1, std::numeric_limits<int>::max()) ||
                    !valid_revision(schematic_field(row, "revision"))) {
                    return false;
                }
                const auto value = number.get<int>();
                const auto* config = roster_config(value);
                return config && config->at("name") == schematic_field(row, "name") && seen.insert(value).second;
            };
            if (std::ranges::all_of(rows, valid_row) && seen.contains(target)) {
                const auto row = std::ranges::find_if(rows, [target](const Json& row) { return row["id"] == target; });
                const auto revision = CoreConfigFiles::revision_of(contents);
                std::string error;
                auto config = parse_plain_core_config_json(contents, "Invalid preceding config.", error);
                if (error.empty() && config.is_object() && row->at("revision") == revision) {
                    draft_restart_ = DraftRestart{target, plan,
                        {std::move(config), revision, {}, std::string(contents)},
                        DraftRestart::Phase::recovery_available,
                        "Wave restarted before it could confirm the draft restart."};
                    return;
                }
            }
        }
        draft_journal_error_ = true;
        restart_error_ = "The configuration draft recovery record is invalid. Review it before starting WaterWall.";
    }

    std::string read_draft_launch(const DraftRestart& restart, CoreConfigDocuments& documents, bool returning) const
    {
        for (const auto& row : restart.plan.at("configs")) {
            const auto id = row.at("id").get<int>();
            const auto& name = row.at("name").get_ref<const std::string&>();
            const auto* registered = roster_config(id);
            const auto label = registered ? registered_config_label(*registered) : std::string_view(name);
            auto file = id == restart.id ? config_files_.read(name) : config_files_.read_for_launch(name);
            if (auto error = core_config_syntax_error(label, file); !error.empty()) {
                return error;
            }
            if (!file.error.empty()) {
                return std::string(label) + ": " + file.error;
            }
            const bool candidate = returning && id == restart.id &&
                                   restart.plan.at("candidate_revision") == file.revision;
            if (!candidate && row.at("revision") != file.revision) {
                return std::string(label) + ": The saved config changed after this WaterWall run started.";
            }
            documents.emplace(id, std::move(file));
        }
        return {};
    }

    std::string check_draft_databases(std::string_view name, const Json& config) const
    {
        for (const auto& node : schematic_field(config, "nodes")) {
            if (uses_auth_database(node)) {
                const auto database = auth_database_name(node, name, database_->directory());
                if (!database.empty()) {
                    if (auto error = config_users_.check_prepare(name, database); !error.empty()) {
                        const auto label = schematic_text(schematic_field(config, "name"));
                        return std::string(valid_core_node_name(label) ? label : name) + ": " + error;
                    }
                }
            }
        }
        return {};
    }

    static std::string draft_graph_error(const Json& row, const CoreConfigDocument& draft, const Json& base)
    {
        if (auto error = core_config_syntax_error(registered_config_label(row), draft); !error.empty()) {
            return error;
        }
        if (auto error = validate_config_graph(draft.config, base); !error.empty()) {
            return error;
        }
        // JSON numeric equality can treat UINT64_MAX and -1 as the same value.
        return draft.config.dump() == base.dump() ? "The draft has no changes to apply." : "";
    }

    static std::string dependency_errors(const std::vector<std::string>& dependencies)
    {
        std::string message;
        for (const auto& dependency : dependencies) {
            if (!message.empty()) {
                message += '\n';
            }
            message += dependency;
        }
        return message;
    }

    bool check_draft_without_restart(const Json& row, const CoreConfigDraft& draft,
                                     const CoreConfigDocument* live_layout, Json& result) const
    {
        const int id = row.at("id").get<int>();
        const auto& name = row.at("name").get_ref<const std::string&>();
        const auto mode = live_layout ? "layout" : "save";
        result = {{"apply_mode", mode}, {"affected_configs", Json::array()},
                  {"checks", Json::array()}, {"token", nullptr}};
        auto& checks = result["checks"];
        const auto add_check = [&](std::string_view check_id, std::string_view label, const std::string& error) {
            checks.push_back({{"id", check_id}, {"label", label},
                              {"status", error.empty() ? "passed" : "failed"}, {"message", error}});
        };
        const auto state = core_->state();
        const bool available = live_layout ? state == "running" && row.at("active") == true
                                           : (state == "running" || state == "stopped" || state == "missing") &&
                                                 row.at("active") != true && !live_configs_.contains(id);
        const bool ready = available && !restart_pending_ && !draft_restart_ && !draft_journal_error_ &&
                           !core_update_ && !shutting_down_;
        add_check(live_layout ? "layout" : "inactive", "Configuration can be saved without restarting WaterWall",
                  ready ? "" : "Wait for any core operation to finish and resolve any draft recovery first.");
        if (!ready) {
            return false;
        }
        const auto base = config_files_.read(name);
        const std::string base_error = !base.error.empty() ? base.error :
            draft.base_revision != base.revision || (live_layout && live_layout->revision != base.revision) ?
                "The saved configuration changed since this draft was created. Review it before replacing the draft." : "";
        add_check("base", "Draft matches the saved configuration", base_error);
        if (!base_error.empty()) {
            return false;
        }
        const auto graph_error = draft_graph_error(row, draft.document, base.config);
        add_check("graph", "Wave graph and references", graph_error);
        if (!graph_error.empty()) {
            return false;
        }
        if (!live_layout) {
            const auto database_error = check_draft_databases(name, draft.document.config);
            add_check("databases", "Authentication database paths", database_error);
            std::vector<std::string> dependencies;
            check_config_dependencies(dependencies, database_->directory(), draft.document.config, name);
            add_check("dependencies", "Known WaterWall file dependencies", dependency_errors(dependencies));
            checks.push_back({{"id", "startup"}, {"label", "WaterWall settings and chain compatibility"},
                              {"status", "pending"}, {"message", "WaterWall checks these when the config is next started."}});
            if (!database_error.empty() || !dependencies.empty()) {
                return false;
            }
        }
        // Bind the token to the exact draft, saved base, selected release and run.
        // A later live restart or a different draft cannot reuse a save-only token.
        const Json plan{{"mode", mode}, {"id", id}, {"name", name}, {"version", waterwall_version()},
                        {"base_revision", base.revision}, {"draft_revision", draft.document.revision},
                        {"state", state}};
        result["token"] = CoreConfigFiles::revision_of(users_session_id_ + '/' + std::to_string(live_run_) + '/' +
                                                       plan.dump());
        return true;
    }

    Reply apply_draft_without_restart(Json& row, const CoreConfigDraft& draft, CoreConfigDocument* live_layout)
    {
        const auto& name = row.at("name").get_ref<const std::string&>();
        std::vector<std::string> created;
        if (!live_layout) {
            if (auto error = prepare_auth_databases(name, draft.document.config, created); !error.empty()) {
                remove_created_auth_databases(name, created);
                return {false, std::move(error)};
            }
        }
        const auto saved = config_files_.save(name, draft.document.contents);
        if (!saved) {
            remove_created_auth_databases(name, created);
            return {false, "Could not publish the draft configuration file."};
        }
        if (live_layout) {
            if (!update_panel_settings_launch_revision(row.at("id").get<int>(), live_layout->revision, *saved)) {
                if (config_files_.save(name, live_layout->contents)) {
                    return {false, "Could not update the WaterWall startup resume record. The previous layout was kept."};
                }
                return {false, "Could not update the WaterWall startup resume record or restore the previous layout. "
                               "Review the saved configuration.", true};
            }
            *live_layout = draft.document;
            live_layout->revision = *saved;
        } else {
            update_config_tabs(row, draft.document.config);
        }
        if (!config_files_.remove_draft(name)) {
            // The new base is already saved. Keep the draft if cleanup fails.
            sync_draft_flag(row);
            return complete("Applied the draft for " + std::string(registered_config_label(row)) +
                            ", but could not remove the saved draft file.",
                            "warning");
        }
        sync_draft_flag(row);
        const auto action = live_layout ? "Saved the layout for " : "Applied the draft for ";
        return complete(action + std::string(registered_config_label(row)) + " without restarting WaterWall.");
    }

    std::optional<DraftRestart> check_draft_restart(const Json& row, const CoreConfigDraft& draft, Json& result) const
    {
        const int id = row.at("id").get<int>();
        auto& checks = result["checks"];
        checks = Json::array();
        result["apply_mode"] = "restart";
        result["affected_configs"] = Json::array();
        result["token"] = nullptr;
        auto active = Json::array();
        for (const auto& config : data_.at("server").at("core").at("configs")) {
            if (const auto document = live_configs_.find(config.at("id").get<int>()); document != live_configs_.end()) {
                active.push_back({{"id", config.at("id")}, {"name", config.at("name")},
                                  {"revision", document->second.revision}});
                result["affected_configs"].push_back(registered_config_label(config));
            }
        }
        const auto add_check = [&](std::string_view check_id, std::string_view label, const std::string& error) {
            checks.push_back({{"id", check_id}, {"label", label},
                              {"status", error.empty() ? "passed" : "failed"}, {"message", error}});
        };
        const auto running = live_configs_.find(id);
        const bool ready = core_->state() == "running" && core_->installed() && !restart_pending_ && !draft_restart_ &&
                           !draft_journal_error_ && !core_update_ && !shutting_down_ &&
                           running != live_configs_.end();
        add_check("running", "Running configuration ready for restart",
                  ready ? "" : "Wait for any core operation to finish before applying the running draft.");
        const bool current = ready && running->second.error.empty() &&
                             running->second.contents.size() <= max_core_config_bytes &&
                             draft.base_revision == running->second.revision;
        if (!current) {
            if (ready) {
                add_check("base", "Draft matches the running configuration",
                          "The draft was based on a different version. Review it before replacing the draft.");
            }
            checks.push_back({{"id", "startup"}, {"label", "WaterWall settings and chain compatibility"},
                              {"status", "pending"}, {"message", "WaterWall checks these when it starts."}});
            return std::nullopt;
        }
        const auto graph_error = draft_graph_error(row, draft.document, running->second.config);
        add_check("graph", "Wave graph and references", graph_error);
        DraftRestart restart{id,
            {{"format", 1}, {"id", id}, {"version", waterwall_version()}, {"configs", std::move(active)},
             {"settings", live_core_settings_}, {"previous", running->second.contents},
             {"draft_revision", draft.document.revision},
             {"candidate_revision", CoreConfigFiles::revision_of(draft.document.contents)}},
            running->second};
        CoreConfigDocuments documents;
        const auto file_error = read_draft_launch(restart, documents, false);
        add_check("files", "Saved files match the running configurations", file_error);
        std::string database_error;
        std::vector<std::string> dependencies;
        if (file_error.empty() && graph_error.empty()) {
            const auto& directory = database_->directory();
            check_core_settings_dependencies(dependencies, directory, live_core_settings_);
            for (const auto& config : restart.plan.at("configs")) {
                const auto current_id = config.at("id").get<int>();
                const auto& graph = current_id == id ? draft.document.config : documents.at(current_id).config;
                const auto& name = config.at("name").get_ref<const std::string&>();
                check_config_dependencies(dependencies, directory, graph, name);
                if (database_error.empty()) {
                    database_error = check_draft_databases(name, graph);
                }
            }
            add_check("databases", "Authentication database paths", database_error);
            add_check("dependencies", "Known WaterWall file dependencies", dependency_errors(dependencies));
        }
        checks.push_back({{"id", "startup"}, {"label", "WaterWall settings and chain compatibility"},
                          {"status", "pending"}, {"message", "WaterWall checks these when it starts."}});
        if (!graph_error.empty() || !file_error.empty() || !database_error.empty() || !dependencies.empty()) {
            return std::nullopt;
        }
        result["token"] = CoreConfigFiles::revision_of(users_session_id_ + '/' + std::to_string(live_run_) + '/' +
                                                       restart.plan.dump());
        return restart;
    }

    void draft_restart_failed(std::string message)
    {
        auto& restart = *draft_restart_;
        restart.phase = DraftRestart::Phase::recovery_available;
        restart.error = std::move(message);
        restart.observe_until.reset();
        log("error", restart.error);
    }

    Reply launch_draft_restart(bool returning)
    {
        auto& restart = *draft_restart_;
        const auto* row = roster_config(restart.id);
        const auto& name = row->at("name").get_ref<const std::string&>();
        if (core_->state() != "stopped") {
            return {false, "WaterWall must be installed and stopped before launching the configuration."};
        }
        CoreConfigDocuments documents;
        if (auto error = read_draft_launch(restart, documents, returning); !error.empty()) {
            return {false, std::move(error)};
        }
        auto& target = documents.at(restart.id);
        if (returning) {
            if (auto error = core_config_syntax_error(registered_config_label(*row), restart.previous); !error.empty()) {
                return {false, std::move(error)};
            }
            if (target.revision != restart.previous.revision &&
                !config_files_.save(name, restart.previous.contents)) {
                return {false, "Could not restore the previous configuration file."};
            }
            target = restart.previous;
        } else {
            auto draft = config_files_.read_draft(name);
            if (!draft || !draft->document.error.empty() ||
                draft->document.revision != restart.plan.at("draft_revision")) {
                return {false, "The draft changed before Wave could restart WaterWall."};
            }
            std::vector<std::string> created;
            if (auto error = prepare_auth_databases(name, draft->document.config, created); !error.empty()) {
                remove_created_auth_databases(name, created);
                return {false, std::move(error)};
            }
            const auto published = config_files_.save(name, draft->document.contents);
            if (!published) {
                remove_created_auth_databases(name, created);
                return {false, "Could not publish the draft configuration file."};
            }
            target = std::move(draft->document);
            target.revision = *published;
        }
        auto reply = launch_core(restart.plan.at("settings"), std::move(documents));
        if (reply.ok) {
            restart.phase = returning ? DraftRestart::Phase::recovering : DraftRestart::Phase::checking_startup;
            restart.error.clear();
        }
        return reply;
    }

    void update_draft_restart()
    {
        if (!draft_restart_) {
            return;
        }
        auto& restart = *draft_restart_;
        const auto state = core_->state();
        using Phase = DraftRestart::Phase;
        if (restart.phase == Phase::restarting) {
            if (!core_in_use(state)) {
                const auto reply = launch_draft_restart(false);
                if (!reply.ok) {
                    draft_restart_failed("Could not start WaterWall with the draft. " + reply.feedback);
                }
            }
            return;
        }
        if (restart.phase == Phase::recovery_available) {
            return;
        }
        const bool returning = restart.phase == Phase::recovering;
        if (!core_in_use(state)) {
            const auto feedback = returning ? "WaterWall exited after returning to the previous configuration. "
                                            : "WaterWall exited during draft startup. ";
            draft_restart_failed(feedback + core_->error());
            return;
        }
        if (state != "running") {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (!restart.observe_until) {
            restart.observe_until = now + core_startup_observation;
        } else if (now >= *restart.observe_until) {
            if (pending_launch_record_) {
                pending_launch_record_->observe_until = now;
            }
            remember_core_launch();
            if (!config_files_.remove_apply_journal()) {
                if (restart.error.empty()) {
                    restart.error = "WaterWall is running, but Wave could not remove the draft recovery record. "
                                    "Wave will retry cleanup.";
                    log("warning", restart.error);
                }
                return;
            }
            if (returning) {
                log("success", "WaterWall is running the previous configuration. The draft is still saved.");
            } else {
                auto& configs = data_["server"]["core"]["configs"];
                const auto row = std::ranges::find_if(configs, [&](const Json& row) { return row["id"] == restart.id; });
                const auto& name = row->at("name").get_ref<const std::string&>();
                const auto draft = config_files_.read_draft(name);
                if (draft && draft->document.revision == restart.plan.at("draft_revision") &&
                    !config_files_.remove_draft(name)) {
                    log("warning", "Applied the draft for " + std::string(registered_config_label(*row)) +
                                   ", but could not remove the saved draft file.");
                } else {
                    log("success", "WaterWall is running the applied draft for " + std::string(registered_config_label(*row)) + '.');
                }
                if (!config_files_.has_draft(name)) {
                    row->erase("has_draft");
                }
            }
            draft_restart_.reset();
        }
    }

    bool installing_core() const
    {
        return core_update_.has_value() || core_->state() == "installing";
    }

    std::string check_catalog(bool manual)
    {
        std::packaged_task<CoreCatalogResult(std::stop_token)> task(
            [directory = waterwall_bin_, selected = std::string(waterwall_version()),
             packages = waterwall_schematic().at("packages")](std::stop_token stop) {
                try {
                    auto error = fetch_waterwall_schematics(directory, selected, packages, stop);
                    return CoreCatalogResult{cached_waterwall_versions(directory), std::move(error)};
                } catch (const std::exception&) {
                    return CoreCatalogResult{{}, "Could not read the WaterWall schematic catalog."};
                }
            });
        next_catalog_check_ = std::chrono::steady_clock::now() + core_update_check_interval;
        auto result = task.get_future();
        try {
            catalog_worker_ = std::jthread(std::move(task));
        } catch (const std::system_error&) {
            return "Could not start the WaterWall update check.";
        }
        catalog_result_ = std::move(result);
        manual_catalog_check_ = manual;
        auto& status = data_["server"]["core"];
        status["checking_updates"] = true;
        status.erase("update_check_error");
        return {};
    }

    Reply check_core_updates(bool queue_during_install = false)
    {
        if (data_["server"]["checking_updates"] == true) {
            return {true, "Wave is already checking for updates."};
        }
        if (catalog_result_.valid()) {
            manual_catalog_check_ = true;
            return {true, "Wave is already checking for core updates."};
        }
        if (installing_core()) {
            if (!queue_during_install) {
                return {false, "Wait for WaterWall installation to finish before checking for updates."};
            }
            queued_catalog_check_ = true;
            auto& status = data_["server"]["core"];
            status["checking_updates"] = true;
            status.erase("update_check_error");
            return {true, "WaterWall update check queued until installation finishes.", true};
        }
        auto error = check_catalog(true);
        return error.empty() ? Reply{true, "Checking for core updates.", true}
                             : Reply{false, std::move(error)};
    }

    void update_catalog()
    {
        auto& status = data_["server"]["core"];
        if (catalog_result_.valid() && catalog_result_.wait_for(0s) == std::future_status::ready) {
            auto result = catalog_result_.get();
            status["checking_updates"] = false;
            if (!result.versions.empty()) {
                status["available_versions"] = std::move(result.versions);
                sync_core_available_version(status);
            }
            if (!result.error.empty()) {
                status["update_check_error"] = result.error;
                log("error", result.error);
            } else if (manual_catalog_check_) {
                log("success", "WaterWall update check completed.");
            }
        }
        if (!catalog_result_.valid() && !installing_core() &&
            (queued_catalog_check_ || std::chrono::steady_clock::now() >= next_catalog_check_)) {
            const bool manual = std::exchange(queued_catalog_check_, false);
            if (auto error = check_catalog(manual); !error.empty()) {
                status["checking_updates"] = false;
                status["update_check_error"] = error;
                log("error", error);
            }
        }
    }

    Reply check_panel_updates()
    {
        if (panel_update_result_.valid() || data_["server"]["checking_updates"] == true) {
            return {true, "Wave is already checking for panel updates."};
        }
        std::packaged_task<PanelUpdateCheck(std::stop_token)> task([](std::stop_token stop) {
            try {
                return check_panel_update(release_version, stop);
            } catch (const std::exception&) {
                return PanelUpdateCheck{.error = "Could not check for Wave panel updates."};
            }
        });
        auto result = task.get_future();
        try {
            panel_update_worker_ = std::jthread(std::move(task));
        } catch (const std::system_error&) {
            return {false, "Could not start the Wave panel update check."};
        }
        panel_update_result_ = std::move(result);
        auto& status = data_["server"]["panel"];
        status["checking_updates"] = true;
        status.erase("update_check_error");
        return {true, "Checking for panel updates.", true};
    }

    Reply check_updates()
    {
        auto& checking = data_["server"]["checking_updates"];
        if (checking == true) {
            return {true, "Wave is already checking for updates."};
        }
        const auto core = check_core_updates(true);
        auto panel = check_panel_updates();
        checking = core.ok || panel.ok;
        if (!core.ok) {
            data_["server"]["core"]["update_check_error"] = core.feedback;
            log("error", core.feedback);
        }
        return panel.ok ? Reply{true, "Checking for updates.", true} : std::move(panel);
    }

    void finish_panel_update_check()
    {
        if (!panel_update_result_.valid() || panel_update_result_.wait_for(0s) != std::future_status::ready) {
            return;
        }
        const auto result = panel_update_result_.get();
        auto& status = data_["server"]["panel"];
        status["checking_updates"] = false;
        status["update_check_generation"] = status["update_check_generation"].get<std::uint64_t>() + 1;
        if (!result.error.empty()) {
            status["update_check_error"] = result.error;
            log("error", result.error);
            return;
        }
        status["update_available"] = result.update_available;
        if (result.latest_version.empty()) {
            status.erase("latest_version");
            log("info", "Wave has no version tags on GitHub yet.");
            return;
        }
        status["latest_version"] = result.latest_version;
        if (result.update_available) {
            log("info", "Wave " + result.latest_version + " is available.");
        } else {
            log("info", "No newer Wave panel version is available.");
        }
    }

    Reply update_core_release(const Json& input)
    {
        if (core_in_use(core_->state()) || restart_pending_ || draft_restart_ || draft_journal_error_) {
            return {false, "Stop WaterWall before changing its version."};
        }
        if (installing_core() || catalog_result_.valid()) {
            return {false, "Wait for the current WaterWall operation to finish."};
        }
        const auto target = schematic_text(schematic_field(input, "version"));
        if (!valid_waterwall_version(target)) {
            return {false, "Choose an available WaterWall version."};
        }
        if (target == waterwall_version()) {
            return {false, "That WaterWall version is already active."};
        }
        auto& status = data_["server"]["core"];
        const auto& available = status["available_versions"];
        if (std::ranges::find(available, target, schematic_text) == available.end()) {
            return {false, "That WaterWall version is unavailable."};
        }
        status.erase("update_error");
        try {
            auto schematic = prepare_waterwall_release_schematic(waterwall_bin_, target);
            auto candidate = std::make_unique<WaterWall>(database_->directory(), target);
            if (candidate->installed()) {
                if (auto error = activate_release({std::move(schematic), std::move(candidate)});
                    !error.empty()) {
                    return {false, std::move(error)};
                }
                return {true, "Selected WaterWall " + std::string(target) + '.', true, {}, true};
            }
            if (auto error = candidate->install(waterwall_schematic(*schematic)); !error.empty()) {
                return {false, std::move(error)};
            }
            core_update_ = CoreUpdate{std::move(schematic), std::move(candidate)};
            status["update_target"] = target;
            return complete("Installing WaterWall " + std::string(target) + '.', "info");
        } catch (const std::exception& error) {
            return {false, error.what()};
        }
    }

    std::string activate_release(CoreUpdate next)
    {
        const auto target = schematic_text(waterwall_schematic(*next.schematic).at("version"));
        try {
            database_->save_waterwall_version(target);
        } catch (const std::runtime_error&) {
            return "Could not save the selected WaterWall version in wave-db.json.";
        }
        pending_backup_.reset();
        publish_core_release(std::move(next));
        auto& status = data_["server"]["core"];
        for (auto& config : status["configs"]) {
            const auto& name = config["name"].get_ref<const std::string&>();
            update_read_config_tabs(config, config_files_.read(name));
        }
        log("success", "Selected WaterWall " + std::string(waterwall_version()) + '.');
        sync_core();
        return {};
    }

    void publish_core_release(CoreUpdate next)
    {
        activate_waterwall_schematic(std::move(next.schematic));
        core_ = std::move(next.candidate);
        core_logs_.stop();
        startup_error_.clear();
        restart_error_.clear();
        ++schematic_revision_;
        ++live_run_;
        reload_core_settings();
        auto& status = data_["server"]["core"];
        status["version"] = waterwall_version();
        sync_core_available_version(status);
        next_catalog_check_ = {};
    }

    void update_release_installation()
    {
        if (!core_update_) {
            return;
        }
        core_update_->candidate->update();
        if (core_update_->candidate->state() == "installing") {
            return;
        }
        auto next = std::move(*core_update_);
        core_update_.reset();
        auto& status = data_["server"]["core"];
        status.erase("update_target");
        std::string error;
        if (next.candidate->installed()) {
            error = activate_release(std::move(next));
        } else {
            error = next.candidate->error();
            if (error.empty()) {
                error = "The target binary is missing or unsafe.";
            }
        }
        if (!error.empty()) {
            status["update_error"] = "Could not update WaterWall. " + error;
            log("error", status["update_error"].get_ref<const std::string&>());
        }
    }

    std::string prepare_auth_databases(std::string_view name, const Json& config,
                                       std::vector<std::string>& created)
    {
        for (const auto& node : config["nodes"]) {
            if (!uses_auth_database(node)) {
                continue;
            }
            const auto db = auth_database_name(node, name, database_->directory());
            if (db.empty()) {
                continue;
            }
            bool new_file;
            auto error = config_users_.prepare(name, db, new_file);
            if (new_file) {
                created.push_back(db);
            }
            if (!error.empty()) {
                return error;
            }
        }
        return {};
    }

    void remove_created_auth_databases(std::string_view name, const std::vector<std::string>& created)
    {
        for (const auto& db : created) {
            config_users_.remove(name, db);
        }
    }

    Reply create_core_config(const Json& input)
    {
        const auto value = input.find("name");
        const auto* text = value == input.end() ? nullptr : value->get_ptr<const std::string*>();
        const auto name = text ? core_config_name(*text) : std::string_view{};
        if (name.empty()) {
            return {false, "Enter a valid config name of up to 64 bytes."};
        }
        const auto add_auth_nodes = input.find("add_auth_nodes");
        if (add_auth_nodes != input.end() && !add_auth_nodes->is_boolean()) {
            return {false, "Choose whether to add API and authentication database nodes."};
        }
        const auto management = input.find("allow_live_user_management");
        if (management != input.end() && !management->is_boolean()) {
            return {false, "Choose whether to allow live user management."};
        }
        const bool add_starter = add_auth_nodes != input.end() && *add_auth_nodes == true;
        const bool allow_management = management == input.end() ? add_starter : management->get<bool>();
        if (allow_management && (!add_starter || users_starter_management_slot(waterwall_schematic()).empty())) {
            return {false, "Live user management is unavailable for this starter."};
        }

        auto& configs = data_["server"]["core"]["configs"];
        if (configs.size() >= max_workspace_configs || next_config_id_ == std::numeric_limits<int>::max()) {
            return {false, "The config list is full."};
        }
        if (std::ranges::any_of(configs, [&](const Json& config) { return registered_config_label(config) == name; })) {
            return {false, "A config already uses that name."};
        }
        // The immutable on-disk key is independent of the editable JSON name.
        // Generate it once, never derive it from a mutable label or config bytes.
        const auto storage = "cfg-" + new_workspace_token();
        if (std::ranges::any_of(configs, [&](const Json& row) { return row.at("name") == storage; }) ||
            std::filesystem::exists(database_->directory() / "configs" / storage)) {
            return {false, "Could not allocate a unique config storage identifier. Try again."};
        }
        Json config;
        if (add_starter) {
            if (!schematic_field(waterwall_schematic().at("config"), "users_starter").is_object()) {
                return {false, "This WaterWall schematic does not define user starter nodes."};
            }
            std::vector<Json> existing;
            existing.reserve(configs.size() + live_configs_.size());
            for (auto& row : configs) {
                auto file = config_files_.read(row["name"].get_ref<const std::string&>());
                if (!live_configs_.contains(row["id"].get<int>()) && update_read_config_tabs(row, file)) {
                    ++revision_;
                }
                if (file.error.empty()) {
                    existing.push_back(std::move(file.config));
                }
            }
            for (const auto& [id, running] : live_configs_) {
                existing.push_back(running.config);
            }
            const auto port = available_waterwall_api_port(existing);
            if (!port) {
                return {false, "Could not find an available loopback TCP port in the range 49152–65535."};
            }
            config = make_users_starter_config(name, *port, allow_management);
            if (config.is_null()) {
                return {false, "Could not generate credentials for the starter nodes."};
            }
            if (auto error = validate_config_graph(config, {}); !error.empty()) {
                return {false, std::move(error)};
            }
            if (auto error = configure_auth_databases(config, {}, storage, database_->directory());
                !error.empty()) {
                return {false, std::move(error)};
            }
        } else {
            config = make_empty_core_config(name);
        }
        auto changed = configs;
        changed.push_back({{"id", next_config_id_}, {"name", storage}, {"enabled", false}, {"active", false}});
        if (!config_files_.create(storage, config)) {
            return {false, "Could not create the config folder and file."};
        }
        std::vector<std::string> created_databases;
        if (auto error = prepare_auth_databases(storage, config, created_databases); !error.empty()) {
            remove_created_auth_databases(storage, created_databases);
            config_files_.remove(storage);
            return {false, std::move(error)};
        }
        if (!store_configs(changed)) {
            remove_created_auth_databases(storage, created_databases);
            config_files_.remove(storage);
            return {false, "Could not save the new config in wave-db.json."};
        }
        update_config_tabs(changed.back(), config);
        configs = std::move(changed);
        ++next_config_id_;
        return complete("Created config " + std::string(name) + " (disabled).");
    }

    Reply change_core_config(std::string_view action, const Json& input)
    {
        const auto id = input.find("id");
        if (id == input.end() || !integer_value(*id, 1, std::numeric_limits<int>::max())) {
            return {false, "Choose a config."};
        }
        auto& configs = data_["server"]["core"]["configs"];
        auto changed = configs;
        const auto config =
            std::ranges::find_if(changed, [&](const Json& item) { return item["id"] == *id; });
        if (config == changed.end()) {
            return {false, "That config is unavailable."};
        }
        if ((*config)["active"] == true) {
            return {false, "The running core is using this config. Stop it before making changes."};
        }
        if (draft_restart_contains(id->get<int>())) {
            return {false, "Resolve the configuration draft restart before changing this config."};
        }

        const auto name = (*config)["name"].get<std::string>();
        const std::string label(registered_config_label(*config));
        if (action == "remove_core_config") {
            changed.erase(config);
            if (!store_configs(changed)) {
                return {false, "Could not update configs in wave-db.json."};
            }
            offline_users_bindings_.erase(id->get<int>());
            offline_users_config_errors_.erase(id->get<int>());
            if (user_stats_targets_.erase(id->get<int>())) {
                reconcile_user_stats();
            }
            configs = std::move(changed);
            if (!config_files_.remove(name)) {
                return complete("Unregistered config " + label + ". Its file could not be removed.",
                                "warning");
            }
            return complete("Removed config " + label + '.');
        }
        const auto enabled = input.find("enabled");
        if (enabled == input.end() || !enabled->is_boolean()) {
            return {false, "Choose whether to enable the config."};
        }
        if ((*config)["enabled"] == *enabled) {
            return {true, "The config already has that setting."};
        }
        (*config)["enabled"] = *enabled;
        if (!store_configs(changed)) {
            return {false, "Could not save config changes in wave-db.json."};
        }
        configs = std::move(changed);
        return complete(std::string(*enabled == true ? "Enabled" : "Disabled") + " config " + label + '.');
    }

    bool unverify_saved_binding(int config, const std::string& error)
    {
        if (user_stats_targets_.erase(config)) {
            reconcile_user_stats();
        }
        if (const auto found = offline_users_config_errors_.find(config);
            found != offline_users_config_errors_.end() && found->second == error) {
            return false;
        }
        offline_users_config_errors_.insert_or_assign(config, error);
        for (const auto& [scope, target] : roster_targets_) {
            if (!scope.live && scope.config == config) {
                ++target->saved_write;
                invalidate_users_roster(*target, error, "config_unverified");
            }
        }
        return true;
    }

    bool update_read_config_tabs(Json& row, const CoreConfigDocument& document)
    {
        if (document.contents.size() > max_core_config_bytes) {
            return unverify_saved_binding(row["id"].get<int>(), core_config_editor_size_error);
        }
        if (!document.error.empty()) {
            return unverify_saved_binding(row["id"].get<int>(), document.error);
        }
        return update_config_tabs(row, document.config);
    }

    bool update_config_tabs(Json& row, const Json& config)
    {
        const int id = row["id"].get<int>();
        const auto& nodes = schematic_field(config, "nodes");
        if (!nodes.is_array()) {
            return unverify_saved_binding(id, "The config must contain a nodes array.");
        }
        const auto& config_name = row["name"].get_ref<const std::string&>();
        OfflineUsersBindings bindings;
        std::set<std::string_view> seen;
        auto names = Json::array();
        for (const auto& node : nodes) {
            const auto name = schematic_text(schematic_field(node, "name"));
            const auto type = schematic_text(schematic_field(node, "type"));
            if (!valid_core_node_name(name) || !valid_core_node_name(type)) {
                return unverify_saved_binding(id, "Each node must have a valid name and type.");
            }
            if (!seen.insert(name).second) {
                return unverify_saved_binding(id, "Duplicate node name: " + std::string(name));
            }
            const auto& definition = waterwall_node(type);
            if (schematic_field(definition, "user_database") == true) {
                const auto& settings = schematic_field(node, "settings");
                if (node.contains("settings") && !settings.is_object()) {
                    return unverify_saved_binding(id,
                        "The settings for " + std::string(name) + " must be an object.");
                }
                const auto key = schematic_text(schematic_field(definition, "database_key"));
                if (const auto path = settings.find(key); path != settings.end() && schematic_text(*path).empty()) {
                    return unverify_saved_binding(id,
                        "The database path for " + std::string(name) + " must be a nonempty string.");
                }
                names.push_back(name);
                auto database = auth_database_name(node, config_name, database_->directory());
                const auto* previous = offline_users_binding(id, name);
                const auto generation = previous && previous->database == database ? previous->generation
                                                                                   : ++offline_users_generation_;
                bindings.emplace(name, OfflineUsersBinding{std::move(database), generation});
            }
        }

        const bool live = has_waterwall_users_api(config);
        bool changed = offline_users_config_errors_.erase(id) != 0 || row.contains("live_users") != live;
        // The registry name identifies a storage directory, not the editable
        // WaterWall configuration name. Never move databases for a display rename.
        const auto display_name = schematic_text(schematic_field(config, "name"));
        if (valid_core_node_name(display_name) && display_name != config_name) {
            if (schematic_field(row, "display_name") != display_name) {
                row["display_name"] = display_name;
                changed = true;
            }
        } else {
            changed |= row.erase("display_name") != 0;
        }
        update_user_stats_targets(id, config_name, config);
        if (live) {
            row["live_users"] = true;
        } else {
            row.erase("live_users");
        }
        if (bindings.empty()) {
            changed |= offline_users_bindings_.erase(id) != 0;
        } else if (const auto previous = offline_users_bindings_.find(id);
                   previous == offline_users_bindings_.end() || previous->second != bindings) {
            offline_users_bindings_.insert_or_assign(id, std::move(bindings));
            changed = true;
        }
        if (names.empty()) {
            return row.erase("auth_nodes") != 0 || changed;
        }
        if (!row.contains("auth_nodes") || row["auth_nodes"] != names) {
            row["auth_nodes"] = std::move(names);
            changed = true;
        }
        return changed;
    }

    const OfflineUsersBinding* offline_users_binding(int config, std::string_view node) const
    {
        const auto found = offline_users_bindings_.find(config);
        if (found == offline_users_bindings_.end()) {
            return nullptr;
        }
        const auto binding = found->second.find(node);
        return binding == found->second.end() ? nullptr : &binding->second;
    }

    std::string users_run_id(int config, std::string_view node) const
    {
        return users_session_id_ + '/' + std::to_string(live_run_) + '/' + std::to_string(config) + '/' +
               std::string(node);
    }

    std::string offline_users_run_id(int config, std::string_view node, const OfflineUsersBinding& binding) const
    {
        return users_run_id(config, node) + '/' + std::to_string(binding.generation);
    }

    void resolve_live_users_access()
    {
        live_users_access_.clear();
        for (const auto& [id, document] : live_configs_) {
            const auto& config = document.config;
            const auto nodes = config_auth_nodes(config);
            if (nodes.empty()) {
                continue;
            }
            const auto listeners = waterwall_users_listeners(live_configs_, id);
            const auto logical_name = schematic_text(schematic_field(config, "name"));
            for (const auto& value : nodes) {
                const auto& node = value.get_ref<const std::string&>();
                auto& access = live_users_access_[{id, node}];
                if (const auto* binding = offline_users_binding(id, node)) {
                    access.database_generation = binding->generation;
                }
                bool ambiguous_port = false;
                for (const auto operation : waterwall_users_operations) {
                    auto candidates =
                        waterwall_users_endpoints(listeners, logical_name, node, operation, ambiguous_port);
                    if (!candidates.empty()) {
                        access.endpoints.emplace(operation, std::move(candidates));
                    }
                }
                if (access.endpoints.empty()) {
                    if (ambiguous_port) {
                        access.reason = "Use a dedicated listener port for the WaterWall API.";
                    } else if (!listeners.empty()) {
                        access.reason = "Grant the local APIServer client an operation for this config and node, "
                                        "then restart WaterWall.";
                    } else {
                        access.reason = "Configure a loopback TcpListener connected to an APIServer, "
                                        "then restart WaterWall.";
                    }
                }
            }
        }
    }

    Json users_access(int config, const std::string& node, std::string_view state) const
    {
        Json operations = Json::array();
        std::string_view source = "blocked";
        std::string reason;
        std::uint64_t database_generation = 0;
        if (state == "starting" || state == "stopping") {
            source = "transition";
            reason = "WaterWall is " + std::string(state) + ". User actions will resume when it finishes.";
        } else if (state != "running") {
            source = "offline";
        } else if (const auto access = live_users_access_.find({config, node});
                   access != live_users_access_.end()) {
            reason = access->second.reason;
            if (!access->second.endpoints.empty()) {
                source = "live";
                database_generation = access->second.database_generation;
                for (const auto& [operation, _] : access->second.endpoints) {
                    operations.push_back(waterwall_users_operation_name(operation));
                }
            }
        } else {
            reason = "This config is inactive. Stop WaterWall to use the saved database.";
        }
        auto run_id = users_run_id(config, node);
        Json access{{"source", source}, {"reason", std::move(reason)}, {"operations", std::move(operations)}};
        if (source == "offline") {
            if (const auto error = offline_users_config_errors_.find(config);
                error != offline_users_config_errors_.end()) {
                access["binding_error"] = error->second;
            }
            if (const auto* binding = offline_users_binding(config, node)) {
                run_id = offline_users_run_id(config, node, *binding);
                database_generation = binding->generation;
            }
        }
        if (database_generation != 0) {
            access["database_generation"] = users_session_id_ + '/' + std::to_string(database_generation);
        }
        access["run_id"] = std::move(run_id);
        return access;
    }

    std::filesystem::path user_stats_database_path(const Json& node, std::string_view database_key) const
    {
        const auto raw = schematic_text(schematic_field(schematic_field(node, "settings"), database_key));
        if (raw.empty() || raw.find('\0') != raw.npos) {
            return {};
        }
        // Preserve the actual path WaterWall opens. Collapsing ".." can change the target after a symlink.
        return database_->directory() / std::filesystem::path(raw);
    }

    UserStatsTarget make_user_stats_target(int id, std::string_view config_name, const Json& node) const
    {
        const auto database = auth_database_name(node, config_name, database_->directory());
        const auto name = schematic_text(schematic_field(node, "name"));
        const auto key = schematic_text(schematic_field(waterwall_node(auth_server_type), "database_key"));
        auto database_path = user_stats_database_path(node, key);
        return {id, std::string(name), std::string(user_stats_base_path(node)), user_stats_port(node), database,
                {std::string(user_stats_node_id(node)), std::string(config_name),
                 !database.empty() ? database : database_path.lexically_normal().generic_string()},
                std::move(database_path)};
    }

    bool unique_user_stats_database(const UserStatsTarget& target, const Json& graph) const
    {
        return std::ranges::none_of(schematic_field(graph, "nodes"), [&](const Json& node) {
            return schematic_field(node, "type") == auth_server_type &&
                   schematic_field(node, "name") != target.node &&
                   make_user_stats_target(target.config, target.scope.config, node).scope.database ==
                       target.scope.database;
        });
    }

    void collect_user_stats_targets(UserStatsTargets& all, int id, std::string_view name, const Json& config) const
    {
        std::vector<UserStatsTarget> targets;
        for (const auto& node : schematic_field(config, "nodes")) {
            if (user_stats_enabled(node) && valid_user_stats_settings(node)) {
                targets.push_back(make_user_stats_target(id, name, node));
            }
        }
        if (targets.empty()) {
            all.erase(id);
        } else {
            all.insert_or_assign(id, std::move(targets));
        }
    }

    void update_user_stats_targets(int id, std::string_view name, const Json& config)
    {
        const auto before = user_stats_targets_.contains(id) ? user_stats_targets_.at(id) : std::vector<UserStatsTarget>{};
        collect_user_stats_targets(user_stats_targets_, id, name, config);
        if ((user_stats_targets_.contains(id) && user_stats_targets_.at(id) != before) ||
            (!user_stats_targets_.contains(id) && !before.empty())) {
            reconcile_user_stats();
        }
    }

    UserStatsTargets saved_user_stats_targets(int except = 0) const
    {
        UserStatsTargets targets;
        for (const auto& row : data_.at("server").at("core").at("configs")) {
            const int id = row.at("id").get<int>();
            if (id == except) {
                continue;
            }
            const auto& name = row.at("name").get_ref<const std::string&>();
            const auto document = config_files_.read(name);
            if (document.error.empty()) {
                collect_user_stats_targets(targets, id, name, document.config);
            }
        }
        return targets;
    }

    std::string user_stats_label(const UserStatsTarget& target) const
    {
        const auto* row = roster_config(target.config);
        const auto name = row ? registered_config_label(*row) : std::string_view(target.scope.config);
        return std::string(name) + " / " + target.node;
    }

    std::string panel_stats_conflict(int port, std::string_view path) const
    {
        for (const auto& [id, targets] : saved_user_stats_targets()) {
            for (const auto& target : targets) {
                if (target.port == port && reserved_user_stats_base_path(target.path, path)) {
                    return "The panel or setup route conflicts with User Stats on port " + std::to_string(port) +
                           " at " + target.path + " for " + user_stats_label(target) + '.';
                }
            }
        }
        return {};
    }

    std::string user_stats_route_conflict(const UserStatsTargets& all, const UserStatsTarget& target,
                                          int admin_port, std::string_view admin_path) const
    {
        if (target.port == admin_port && reserved_user_stats_base_path(target.path, admin_path)) {
            return "The route at " + target.path + " on port " + std::to_string(target.port) +
                   " overlaps the panel or setup route.";
        }
        for (const auto& [id, targets] : all) {
            for (const auto& other : targets) {
                if (id == target.config && other.node == target.node) {
                    continue;
                }
                if (other.port == target.port && other.path == target.path) {
                    return "The User Stats route at " + target.path + " on port " + std::to_string(target.port) +
                           " is already used by " + user_stats_label(other) + '.';
                }
                if (other.scope.node_id == target.scope.node_id) {
                    return "The User Stats node identity is already used by " + user_stats_label(other) + '.';
                }
            }
        }
        return {};
    }

    std::set<int> user_stats_ports(const UserStatsTargets& targets, const UserStatsListenerState& active) const
    {
        std::set<int> ports;
        const auto admin_path = database_->panel_base_path();
        for (const auto& [id, entries] : targets) {
            for (const auto& target : entries) {
                if (user_stats_route_conflict(targets, target, active.port, admin_path).empty()) {
                    ports.insert(target.port);
                }
            }
        }
        return ports;
    }

    void publish_user_stats_listeners(UserStatsListenerPlan plan)
    {
        if (plan.publish) {
            plan.publish();
        }
        stats_ports_unavailable_ = std::move(plan.unavailable);
        for (const auto& [id, targets] : user_stats_targets_) {
            for (const auto& target : targets) {
                const auto error = user_stats_route_error(target);
                const auto key = std::pair(target.scope.config, target.node);
                if (error.empty()) {
                    stats_logged_errors_.erase(key);
                } else if (stats_logged_errors_[key] != error) {
                    stats_logged_errors_[key] = error;
                    log("warning", "User Stats for " + user_stats_label(target) + " (port " +
                                   std::to_string(target.port) + "): " + error);
                }
            }
        }
    }

    void initialize_user_stats_key(bool enable)
    {
        try {
            user_stats_links_.initialize(enable);
            stats_key_error_.clear();
        } catch (const std::runtime_error& error) {
            stats_key_error_ = error.what();
        }
    }

    void reconcile_user_stats()
    {
        if (!stats_listeners_ready_ || listener_restart_pending_ || stats_routes_restoring_) {
            return;
        }
        const auto active = stats_listeners_.active();
        const bool transport = !user_stats_listener_origin(active.settings, active.port).empty();
        initialize_user_stats_key(transport && !user_stats_targets_.empty());
        const auto ports = transport && stats_key_error_.empty() ? user_stats_ports(user_stats_targets_, active)
                                                                 : std::set<int>{};
        publish_user_stats_listeners(stats_listeners_.prepare(ports, true, nullptr));
    }

    std::string user_stats_route_error(const UserStatsTarget& target) const
    {
        const auto active = stats_listeners_.active();
        if (user_stats_listener_origin(active.settings, target.port).empty()) {
            return "Enable panel HTTPS to use per-user stats on this address.";
        }
        if (!stats_key_error_.empty()) {
            return stats_key_error_;
        }
        if (auto conflict = user_stats_route_conflict(user_stats_targets_, target, active.port,
                                                     database_->panel_base_path()); !conflict.empty()) {
            return conflict;
        }
        if (const auto port = stats_ports_unavailable_.find(target.port); port != stats_ports_unavailable_.end()) {
            return port->second;
        }
        if (!stats_listeners_.serving(target.port)) {
            return "The User Stats listener on port " + std::to_string(target.port) +
                   " is unavailable. Save Options to retry.";
        }
        return {};
    }

    const UserStatsTarget* user_stats_route(int port, std::string_view base) const
    {
        if (workspace_recovery_required_ || !stats_listeners_ready_ || stats_routes_restoring_ ||
            !user_stats_links_.available()) {
            return nullptr;
        }
        for (const auto& [id, targets] : user_stats_targets_) {
            for (const auto& target : targets) {
                if (target.port == port && target.path == base && user_stats_route_error(target).empty()) {
                    return &target;
                }
            }
        }
        return nullptr;
    }

    template <typename Value> static Value* auth_node_in(Value& graph, std::string_view name)
    {
        const auto nodes = graph.find("nodes");
        if (nodes == graph.end() || !nodes->is_array()) {
            return nullptr;
        }
        Value* found = nullptr;
        for (auto& node : *nodes) {
            if (schematic_field(node, "name") == name) {
                if (found || schematic_field(node, "type") != auth_server_type) {
                    return nullptr;
                }
                found = &node;
            }
        }
        return found;
    }

    std::string user_share_write_error(int id, std::string_view name, const Json& node,
                                       bool active_graph_changed) const
    {
        if (listener_restart_pending_) {
            return "Wait for the panel listener to restart before changing QR code syntax.";
        }
        if (draft_restart_contains(id) || config_files_.has_draft(name)) {
            return "Apply or discard this configuration's draft before changing QR code syntax.";
        }
        if (active_graph_changed) {
            return "The saved graph differs from the running configuration. Review it before changing QR "
                   "code syntax.";
        }
        const auto panel = node.find("panel-settings");
        if (panel != node.end() && !panel->is_object()) {
            return "The node's saved panel settings must be an object.";
        }
        return {};
    }

    Reply manage_user_share_options(std::string_view action, const Json& input)
    {
        const auto& id = schematic_field(input, "config_id");
        const auto name = schematic_text(schematic_field(input, "node"));
        if (!integer_value(id, 1, std::numeric_limits<int>::max()) || !valid_core_node_name(name)) {
            return {false, "Choose an AuthenticationServer node."};
        }
        const auto& configs = data_.at("server").at("core").at("configs");
        const auto config =
            std::ranges::find_if(configs, [&](const Json& row) { return row.at("id") == id; });
        if (config == configs.end()) {
            return {false, "That configuration is unavailable."};
        }
        const auto& config_name = config->at("name").get_ref<const std::string&>();
        auto document = config_files_.read(config_name);
        auto* node = document.error.empty() ? auth_node_in(document.config, name) : nullptr;
        if (!node) {
            return {false, "That AuthenticationServer node is unavailable."};
        }
        const auto revision = [&] {
            return CoreConfigFiles::revision_of(
                Json::array(
                    {id, config_name, name, schematic_field(*node, "settings"), user_share_settings(*node)})
                    .dump());
        };
        const int config_id = id.get<int>();
        const auto live = live_configs_.find(config_id);
        const bool active_graph_changed =
            live != live_configs_.end() && document.revision != live->second.revision;
        auto reason = user_share_write_error(config_id, config_name, *node, active_graph_changed);
        const auto options = [&](const UserShareTemplate& share) {
            return Json{{"template", user_share_template_json(share)},
                        {"options", revision()},
                        {"editable", reason.empty()},
                        {"reason", reason}};
        };
        if (action == "user_share_get_options") {
            const auto* current = active_graph_changed ? auth_node_in(live->second.config, name) : node;
            const auto saved =
                current ? read_user_share_template(user_share_settings(*current)) : std::nullopt;
            const auto usable = saved && validate_user_share_template(*saved).empty();
            return {true, {}, false, options(usable ? *saved : UserShareTemplate{})};
        }
        if (!reason.empty()) {
            return {false, std::move(reason)};
        }
        if (schematic_field(input, "previous_options") != revision()) {
            return {false, "The QR code options changed. Reopen Users Options before saving."};
        }
        const auto share = read_user_share_template(schematic_field(input, "template"));
        if (!share || !validate_user_share_template(*share).empty()) {
            return {false, "Enter valid QR code syntax and variables."};
        }
        if (share->syntax.empty() && share->variables.empty()) {
            if (!remove_user_share_settings(*node)) {
                return {true, {}, false, options(*share)};
            }
        } else {
            const auto serialized = user_share_template_json(*share);
            if (user_share_settings(*node) == serialized) {
                return {true, {}, false, options(*share)};
            }
            (*node)["panel-settings"][user_share_key] = serialized;
        }
        auto contents = serialize_core_config(document.config);
        if (contents.size() > max_core_config_bytes) {
            return {false, "Wave can save configs up to 256 KiB."};
        }
        const auto saved = config_files_.save(config_name, contents);
        if (!saved) {
            return {false, "Could not save QR code syntax."};
        }
        if (!update_panel_settings_launch_revision(config_id, document.revision, *saved)) {
            if (config_files_.save(config_name, document.contents)) {
                return {false, "Could not update the WaterWall startup resume record. The previous QR code "
                               "syntax was kept."};
            }
            return {false,
                    "Could not update the WaterWall startup resume record or recover the previous options. "
                    "Review the saved configuration.",
                    true};
        }
        document.revision = *saved;
        document.contents = std::move(contents);
        auto reply = complete("Saved QR code syntax for " + std::string(registered_config_label(*config)) +
                              " / " + std::string(name) + '.');
        reply.result = options(*share);
        if (live != live_configs_.end()) {
            live->second = std::move(document);
        }
        return reply;
    }

    bool current_user_stats_target(const UserStatsTarget& target) const
    {
        const auto saved = config_files_.read(target.scope.config);
        const auto* node = saved.error.empty() ? auth_node_in(saved.config, target.node) : nullptr;
        return node && user_stats_enabled(*node) &&
               make_user_stats_target(target.config, target.scope.config, *node) == target &&
               unique_user_stats_database(target, saved.config);
    }

    bool live_user_stats_target(const UserStatsTarget& target, const CoreConfigDocument& live) const
    {
        const auto* node = auth_node_in(live.config, target.node);
        return node && make_user_stats_target(target.config, target.scope.config, *node) == target;
    }

    UserStatsRegistry user_stats_registry() const
    {
        UserStatsRegistry registry;
        for (const auto& row : data_.at("server").at("core").at("configs")) {
            registry.emplace_back(row.at("id").get<int>(), row.at("name").get_ref<const std::string&>());
        }
        return registry;
    }

    bool collect_other_user_stats_databases(const Json& graph, bool selected_config, std::string_view selected_node,
                                            std::string_view database_key, UserStatsDatabasePaths& paths) const
    {
        const auto& nodes = schematic_field(graph, "nodes");
        if (!nodes.is_array()) {
            return false;
        }
        for (const auto& node : nodes) {
            if (schematic_field(node, "type") != auth_server_type ||
                (selected_config && schematic_field(node, "name") == selected_node)) {
                continue;
            }
            auto path = user_stats_database_path(node, database_key);
            if (path.empty()) {
                return false;
            }
            paths.insert(std::move(path));
        }
        return true;
    }

    bool inspect_saved_user_stats_sources(const UserStatsRegistry& registry, const UserStatsTarget& target,
                                          std::string_view database_key, SavedUserStatsSources& sources) const
    {
        for (const auto& [id, name] : registry) {
            const auto path = database_->directory() / CoreConfigFiles::relative_path(name);
            const auto revision = user_stats_file_revision(path);
            const auto document = config_files_.read(name);
            if (!revision || !document.error.empty() || revision != user_stats_file_revision(path) ||
                !collect_other_user_stats_databases(document.config, id == target.config, target.node,
                                                    database_key, sources.other_databases)) {
                return false;
            }
            sources.graphs.emplace(name, *revision);
        }
        return true;
    }

    bool current_saved_user_stats_sources(const SavedUserStatsSources& sources) const
    {
        return std::ranges::all_of(sources.graphs, [&](const auto& graph) {
            return config_files_.available(graph.first) &&
                   user_stats_file_revision(database_->directory() / CoreConfigFiles::relative_path(graph.first)) ==
                       graph.second;
        });
    }

    static std::string user_stats_options_revision(const UserStatsTarget& target, const Json& node)
    {
        return CoreConfigFiles::revision_of(Json::array({target.scope.config, target.node, target.scope.database,
                                                         user_stats_settings(node)}).dump());
    }

    Json user_stats_options(const UserStatsTarget& target, const Json& node) const
    {
        const auto active = stats_listeners_.active();
        const bool enabled = user_stats_enabled(node);
        const bool transport = !user_stats_listener_origin(active.settings, active.port).empty();
        auto error = enabled ? user_stats_route_error(target) : stats_key_error_;
        if (!user_stats_settings(node).is_null() && !valid_user_stats_settings(node)) {
            error = "The saved User Stats options are invalid. Review and save the options again.";
        }
        return {{"options", user_stats_options_revision(target, node)}, {"enabled", enabled}, {"base_path", target.path},
                {"port", target.port != 0 ? target.port : active.port}, {"transport_allowed", transport},
                {"route_error", std::move(error)}};
    }

    Reply set_user_stats_options(const Json& input, const UserStatsTarget& target, CoreConfigDocument& document,
                                 Json& node)
    {
        if (schematic_field(input, "previous_options") != user_stats_options_revision(target, node)) {
            return {false, "This node's options changed. Reopen Options before saving."};
        }
        if (const auto panel = node.find("panel-settings"); panel != node.end() && !panel->is_object()) {
            return {false, "The node's saved panel settings must be an object."};
        }
        const auto& enabled_value = schematic_field(input, "enabled");
        const auto& path_value = schematic_field(input, "base_path");
        const auto& port_value = schematic_field(input, "port");
        if (!enabled_value.is_boolean() || !path_value.is_string()) {
            return {false, "Choose whether to enable per-user stats and enter a base path."};
        }
        if (!integer_value(port_value, 1, 65535)) {
            return {false, "Enter a whole number from 1 to 65535 for the User Stats port."};
        }
        const bool enabled = enabled_value == true;
        const int port = port_value.get<int>();
        const auto raw = schematic_text(path_value);
        const auto path = raw.empty() && !enabled ? std::optional(std::string{}) : normalize_user_stats_base_path(raw);
        if (!path) {
            return {false, "Use a leading slash and ASCII letters, numbers, underscores, or hyphens in each segment. "
                           "The base path can be up to 128 bytes."};
        }
        if (enabled && !unique_user_stats_database(target, document.config)) {
            return {false, "Use a separate user database for each AuthenticationServer with User Stats."};
        }
        const auto& name = target.scope.config;
        if (listener_restart_pending_) {
            return {false, "Wait for the panel listener to restart before changing User Stats options."};
        }
        if (draft_restart_contains(target.config) || config_files_.has_draft(name)) {
            return {false, "Apply or discard this configuration's draft before changing User Stats options."};
        }
        const auto live = live_configs_.find(target.config);
        if (live != live_configs_.end() && document.revision != live->second.revision) {
            return {false, "The saved graph differs from the running configuration. Review it before changing User Stats options."};
        }
        const auto active = stats_listeners_.active();
        if (enabled && user_stats_listener_origin(active.settings, port).empty()) {
            return {false, "Enable panel HTTPS to use per-user stats on this address."};
        }

        auto id = target.scope.node_id;
        if (enabled && (!user_stats_enabled(node) || !valid_user_stats_node_id(id))) {
            try {
                id = new_user_stats_id();
            } catch (const std::runtime_error& error) {
                return {false, error.what()};
            }
        }
        set_user_stats_settings(node, enabled, *path, port, id);
        const auto selected = make_user_stats_target(target.config, name, node);
        auto prospective = saved_user_stats_targets(target.config);
        collect_user_stats_targets(prospective, target.config, name, document.config);
        if (enabled) {
            auto error = user_stats_route_conflict(prospective, selected, active.port, database_->panel_base_path());
            if (!error.empty()) {
                return {false, std::move(error)};
            }
        }
        auto contents = serialize_core_config(document.config);
        if (contents.size() > max_core_config_bytes) {
            return {false, "Wave can save configs up to 256 KiB."};
        }

        initialize_user_stats_key(enabled);
        if (enabled && !stats_key_error_.empty()) {
            return {false, stats_key_error_};
        }
        const auto ports = user_stats_links_.available() && stats_key_error_.empty()
                               ? user_stats_ports(prospective, active) : std::set<int>{};
        auto plan = stats_listeners_.prepare(ports, true, nullptr);
        if (enabled) {
            if (const auto failed = plan.unavailable.find(port); failed != plan.unavailable.end()) {
                return {false, failed->second};
            }
        }

        const auto previous = document.revision;
        const auto previous_contents = document.contents;
        const bool changed = contents != previous_contents;
        if (changed) {
            const auto saved = config_files_.save(name, contents);
            if (!saved) {
                return {false, "Could not save the User Stats options."};
            }
            document.revision = *saved;
            document.contents = std::move(contents);
            if (!update_panel_settings_launch_revision(target.config, previous, *saved)) {
                if (config_files_.save(name, previous_contents)) {
                    return {false, "Could not update the WaterWall startup resume record. The previous User "
                                   "Stats options were kept."};
                }
                user_stats_targets_ = std::move(prospective);
                publish_user_stats_listeners(std::move(plan));
                return {false,
                        "Could not update the WaterWall startup resume record or recover the previous "
                        "options. Review the saved configuration.",
                        true};
            }
        }
        user_stats_targets_ = std::move(prospective);
        publish_user_stats_listeners(std::move(plan));
        auto reply = complete("Saved User Stats options for " + user_stats_label(target) + '.');
        reply.result = user_stats_options(selected, node);
        if (changed && live != live_configs_.end()) {
            live->second = std::move(document);
        }
        return reply;
    }

    Reply read_user_stats_account(const UserStatsTarget& target, std::string_view user_id,
                                  std::unique_lock<std::mutex>& lock)
    {
        const auto live = live_configs_.find(target.config);
        if (live != live_configs_.end()) {
            if (!live_user_stats_target(target, live->second)) {
                return {false, "The saved user database differs from the running configuration."};
            }
            auto reply = live_config_users(WaterWallUsersOperation::get,
                {{"config_id", target.config}, {"node", target.node}, {"source", "live"},
                 {"run_id", users_run_id(target.config, target.node)}, {"user_id", user_id}}, lock);
            if (reply.ok) {
                reply.result["source"] = "live";
            }
            return reply;
        }
        if (draft_restart_contains(target.config) || target.saved_database.empty()) {
            return {false, "The saved account is unavailable. Use a managed database or grant live Get User access."};
        }
        const auto unavailable = [] {
            return Reply{false, "The saved account or database attribution could not be verified."};
        };
        if (target.database_path.empty() || !current_user_stats_target(target)) {
            return unavailable();
        }
        const auto registry = user_stats_registry();
        const auto run = live_run_;
        const std::string database_key(schematic_text(schematic_field(waterwall_node(auth_server_type), "database_key")));
        SavedUserStatsSources sources;
        for (const auto& [id, launched] : live_configs_) {
            if (!launched.error.empty() ||
                !collect_other_user_stats_databases(launched.config, false, {}, database_key, sources.other_databases)) {
                return unavailable();
            }
        }

        const auto read_snapshot = [&]() -> CoreConfigUsers::SavedStats {
            if (!inspect_saved_user_stats_sources(registry, target, database_key, sources)) {
                return {};
            }
            const auto expected = config_users_.stats_file_revision(target.scope.config, target.saved_database);
            if (!expected || !user_stats_distinct_files(target.database_path, *expected, sources.other_databases)) {
                return {};
            }
            return config_users_.read_stats_account(target.scope.config, target.saved_database, user_id, *expected);
        };
        CoreConfigUsers::SavedStats read;
        lock.unlock();
        try {
            read = read_snapshot();
        } catch (const std::exception&) {
            // Treat an incomplete read like any other unverifiable source.
        }
        lock.lock();

        // The caller rechecks the route, signing key and any admin session after this read.
        if (!read.revision || run != live_run_ || live_configs_.contains(target.config) ||
            draft_restart_contains(target.config) || registry != user_stats_registry() ||
            !current_saved_user_stats_sources(sources) ||
            config_users_.stats_file_revision(target.scope.config, target.saved_database) != read.revision ||
            !user_stats_distinct_files(target.database_path, *read.revision, sources.other_databases)) {
            return unavailable();
        }
        if (read.account.is_null()) {
            return {false, "That AuthenticationServer user is unavailable.", false, {{"code", "not_found"}}};
        }
        return {true, {}, false, {{"source", "saved"}, {"user", std::move(read.account)}}};
    }

    Reply manage_user_stats(std::string_view action, const Json& input, std::unique_lock<std::mutex>& lock,
                            const std::function<bool()>& session, bool secure_stats_transport)
    {
        const auto& configs = data_.at("server").at("core").at("configs");
        const auto& id = schematic_field(input, "config_id");
        const auto name = schematic_text(schematic_field(input, "node"));
        if (!integer_value(id, 1, std::numeric_limits<int>::max()) || !valid_core_node_name(name)) {
            return {false, "Choose an AuthenticationServer node."};
        }
        const auto config = std::ranges::find_if(configs, [&](const Json& row) { return row.at("id") == id; });
        if (config == configs.end()) {
            return {false, "That configuration is unavailable."};
        }
        const auto& config_name = config->at("name").get_ref<const std::string&>();
        auto document = config_files_.read(config_name);
        auto* node = document.error.empty() ? auth_node_in(document.config, name) : nullptr;
        if (!node) {
            return {false, "That AuthenticationServer node is unavailable."};
        }
        const auto target = make_user_stats_target(id.get<int>(), config_name, *node);
        if (action == "user_stats_get_options") {
            return {true, {}, false, user_stats_options(target, *node)};
        }
        if (action == "user_stats_set_options") {
            auto reply = set_user_stats_options(input, target, document, *node);
            if (!reply.ok) {
                reply.feedback += " (" + user_stats_label(target) + ')';
            }
            return reply;
        }
        if (action != "user_stats_copy_url") {
            return {false, "That User Stats action is unavailable."};
        }
        if (!secure_stats_transport) {
            return {false, "Open Wave over HTTPS or directly on a loopback listener to copy a private User Stats URL."};
        }
        if (!user_stats_enabled(*node)) {
            return {false, "Enable per-user stats in this AuthenticationServer's Options first."};
        }
        if (const auto error = user_stats_route_error(target); !error.empty()) {
            return {false, error};
        }
        const auto* route = user_stats_route(target.port, target.path);
        if (!route || *route != target) {
            return {false, "The User Stats route is unavailable. Reopen Options to check its settings."};
        }
        const auto user_id = schematic_text(schematic_field(input, "user_id"));
        if (!canonical_user_stats_user_id(user_id)) {
            return {false, "Choose a valid account ID."};
        }
        const auto active = stats_listeners_.active();
        const auto key_revision = user_stats_links_.revision();
        const auto reply = read_user_stats_account(target, user_id, lock);
        const auto* current = user_stats_route(target.port, target.path);
        const auto endpoint = stats_listeners_.active();
        const auto origin = user_stats_listener_origin(endpoint.settings, target.port);
        if (!session() || !current || *current != target || !current_user_stats_target(target) ||
            origin.empty() || origin != user_stats_listener_origin(active.settings, target.port) ||
            key_revision != user_stats_links_.revision()) {
            return {false, "The session or node settings changed. Reopen the account and try again."};
        }
        if (!reply.ok) {
            return {false, reply.feedback};
        }
        const auto account = user_stats_account(schematic_field(reply.result, "user"));
        if (!account || account->id != user_id) {
            return {false, "This account needs a nonzero creation timestamp. Save its database in WaterWall before copying a URL."};
        }
        const auto token = user_stats_links_.issue(target.scope, *account);
        return {true, {}, false, {{"url", origin + target.path + '/' + account->id + '#' + token}}};
    }

    Reply live_config_users(WaterWallUsersOperation operation, const Json& input,
                            std::unique_lock<std::mutex>& lock)
    {
        using Op = WaterWallUsersOperation;
        const auto id = input.find("config_id");
        const auto target = input.find("node");
        if (id == input.end() || !integer_value(*id, 1, std::numeric_limits<int>::max()) ||
            target == input.end() || !text_value(*target, 128, true)) {
            return {false, "Choose a config and user database node."};
        }
        WaterWallUsersRequest request{.operation = operation};
        if (operation == Op::list) {
            const auto cursor = input.find("cursor");
            if (cursor != input.end() &&
                (!text_value(*cursor, 64) ||
                 !valid_waterwall_users_cursor(request.cursor = cursor->get_ref<const std::string&>()))) {
                return {false, "Choose a valid WaterWall users page.", false, {{"reset_cursor", true}}};
            }
        }
        const auto config = id->get<int>();
        const auto& node = target->get_ref<const std::string&>();
        const bool legacy_list = operation == Op::list && !input.contains("source") && !input.contains("run_id");
        const auto legacy_unavailable = [] {
            return Reply{true,
                         {},
                         false,
                         {{"available", false}, {"users", Json::array()}, {"total", 0}, {"next_cursor", nullptr}}};
        };
        if (!legacy_list && (schematic_field(input, "source") != "live" ||
                             schematic_field(input, "run_id") != users_run_id(config, node))) {
            return {false, "The user tab's source changed. Review the current account before retrying."};
        }
        const auto launched = live_configs_.find(config);
        const auto state = core_->state();
        if (state != "running" || launched == live_configs_.end() ||
            (legacy_list && !has_waterwall_users_api(launched->second.config))) {
            if (legacy_list) {
                return legacy_unavailable();
            }
            auto reason = users_access(config, node, state).value("reason", std::string{});
            return {false, reason.empty() ? "The live user database is unavailable while WaterWall is stopped."
                                          : std::move(reason)};
        }
        const auto access = live_users_access_.find({config, node});
        if (access == live_users_access_.end()) {
            return {false, "That user database node is unavailable."};
        }
        const auto found = access->second.endpoints.find(operation);
        if (found == access->second.endpoints.end()) {
            const auto& reason = access->second.reason;
            if (legacy_list) {
                const auto& help = schematic_field(waterwall_schematic().at("ui").at("users"), "live_setup_help");
                return {false, reason.empty() ? std::string(schematic_text(help)) : reason};
            }
            return {false, reason.empty() ? "This APIServer does not grant that operation for this node." : reason,
                    false, {{"code", "permission_denied"}, {"outcome", "not_sent"}}};
        }
        const auto read_text = [&](std::string_view key, std::string& out) {
            const auto value = input.find(key);
            if (value == input.end()) {
                return true;
            }
            if (!value->is_string()) {
                return false;
            }
            out = value->get_ref<const std::string&>();
            return true;
        };
        if ((operation == Op::get || live_users_write(operation)) && !read_text("user_id", request.id)) {
            return {false, "Choose a valid account ID."};
        }
        if (operation == Op::create || operation == Op::update) {
            const auto fields = input.find("user");
            if (fields == input.end() || !fields->is_object()) {
                return {false, "Supply account fields for that operation."};
            }
            request.fields = *fields;
        }
        if (operation == Op::create) {
            if (const auto embedded = request.fields.find("id"); embedded != request.fields.end()) {
                if (!embedded->is_string() ||
                    (input.contains("user_id") && request.id != schematic_text(*embedded))) {
                    return {false, "Supply one valid account ID. The two ID fields must agree when both are present."};
                }
                request.id = embedded->get_ref<const std::string&>();
                request.fields.erase(embedded);
            }
            const auto password = request.fields.find("password");
            if (password == request.fields.end() || !password->is_string()) {
                return {false, "Enter a password for the AuthenticationServer user."};
            }
            request.password = std::move(password->get_ref<std::string&>());
            request.fields.erase(password);
        }
        if (operation == Op::update || operation == Op::password) {
            if (!read_text("if_match", request.if_match) || !valid_waterwall_user_edit_token(request.if_match)) {
                return {false, "Read the current account before submitting this change."};
            }
        }
        if (operation == Op::password && !read_text("password", request.password)) {
            return {false, "Enter a new password for the AuthenticationServer user."};
        }
        if ((operation == Op::get || live_users_write(operation)) && !valid_waterwall_user_id(request.id)) {
            return {false, "Choose a nonzero account ID in the unsigned 64-bit range."};
        }

        const auto endpoints = found->second;
        const auto run = live_run_;
        const auto pid = core_->running_pid();
        const auto same_run = [this, run, pid] {
            return live_run_ == run && core_->state() == "running" && core_->running_pid() == pid;
        };
        // Keep lifecycle actions and host sampling independent of the API's network deadline.
        lock.unlock();
        auto reply = request_waterwall_users(pid, endpoints, node, request, legacy_list, [&] {
            std::lock_guard guard(mutex_);
            return same_run();
        });
        lock.lock();
        using Outcome = WaterWallUsersOutcome;
        const bool write = live_users_write(operation);
        if (!same_run()) {
            if (legacy_list) {
                return legacy_unavailable();
            }
            if (!write) {
                return {false, "WaterWall changed run. Reload this user tab."};
            }
            if (reply.outcome != Outcome::not_sent) {
                reply = {{}, "WaterWall changed run before Wave could confirm the change. The outcome is unknown.",
                         Outcome::unknown};
            }
        }
        if (write) {
            std::string_view outcome;
            switch (reply.outcome) {
            case Outcome::applied: outcome = "applied"; break;
            case Outcome::conflict: outcome = "conflict"; break;
            case Outcome::unknown: outcome = "unknown"; break;
            case Outcome::rejected: outcome = "rejected"; break;
            case Outcome::not_sent: outcome = "not_sent"; break;
            }
            reply.result["outcome"] = outcome;
            reply.result["user_id"] = request.id;
            if (reply.outcome == Outcome::applied) {
                mark_live_roster_due(config, node);
                auto applied = complete("Change applied to the running WaterWall core.");
                applied.result = std::move(reply.result);
                return applied;
            }
        }
        return {reply.outcome == Outcome::applied, std::move(reply.error), false, std::move(reply.result)};
    }

    Reply edit_core_config(std::string_view action, const Json& input)
    {
        const auto id = input.find(action.ends_with("_config") ? "id" : "config_id");
        if (id == input.end() || !integer_value(*id, 1, std::numeric_limits<int>::max())) {
            return {false, "Choose a config."};
        }
        auto& configs = data_["server"]["core"]["configs"];
        const auto row = std::ranges::find_if(configs, [&](const Json& entry) { return entry["id"] == *id; });
        if (row == configs.end()) {
            return {false, "That config is unavailable."};
        }
        const auto& name = (*row)["name"].get_ref<const std::string&>();
        const bool active = (*row)["active"] == true;
        const bool graph_action = action == "get_core_config" || action == "save_core_config";
        if (action == "get_core_config") {
            auto document = graph_baseline(*row);
            bool changed = sync_draft_flag(*row);
            if (!active && !draft_restart_contains(id->get<int>())) {
                changed |= update_read_config_tabs(*row, document);
            }
            if (!document.error.empty()) {
                return {false, std::move(document.error), changed};
            }
            const auto draft = config_files_.read_draft(name);
            return {true, {}, changed, graph_reply(document, !active && !draft_restart_contains(id->get<int>()), draft)};
        }
        if (action == "save_core_config" && (active || draft_restart_contains(id->get<int>()))) {
            return {false, "Use Edit draft to change a running config."};
        }
        if (!graph_action && core_in_use(core_->state())) {
            return {false, "Stop WaterWall to use the offline users editor."};
        }
        auto document = config_files_.read(name);
        const bool changed = update_read_config_tabs(*row, document);
        if (!document.error.empty()) {
            return {false, std::move(document.error), changed};
        }
        if (action == "save_core_config") {
            auto reply = save_config(input, *row, name, document);
            reply.changed |= changed;
            return reply;
        }
        if (const auto error = offline_users_config_errors_.find(id->get<int>());
            error != offline_users_config_errors_.end()) {
            return {false, error->second, changed};
        }
        auto reply = edit_config_users(action, input, id->get<int>(), name);
        reply.changed |= changed;
        return reply;
    }

    CoreConfigDocument graph_baseline(const Json& row) const
    {
        const int id = row.at("id").get<int>();
        if (draft_restart_ && draft_restart_->id == id &&
            draft_restart_->phase == DraftRestart::Phase::recovery_available) {
            return draft_restart_->previous;
        }
        if (const auto live = live_configs_.find(id); live != live_configs_.end()) {
            if (live->second.contents.size() > max_core_config_bytes) {
                return {{}, {}, core_config_editor_size_error};
            }
            return live->second;
        }
        return config_files_.read(row.at("name").get_ref<const std::string&>());
    }

    static Json graph_reply(const CoreConfigDocument& document, bool editable, const std::optional<CoreConfigDraft>& draft)
    {
        Json result{{"config", document.config}, {"revision", document.revision}, {"editable", editable},
                    {"draft", nullptr}};
        strip_managed_user_settings(result.at("config"));
        if (draft && draft->document.error.empty()) {
            result["draft"] = {{"config", draft->document.config}, {"revision", draft->document.revision},
                               {"base_revision", draft->base_revision}};
            strip_managed_user_settings(result.at("draft").at("config"));
        } else if (draft) {
            result["draft_error"] = draft->document.error;
        }
        return result;
    }

    bool sync_draft_flag(Json& row)
    {
        const bool exists = config_files_.has_draft(row.at("name").get_ref<const std::string&>());
        if (exists == row.contains("has_draft")) {
            return false;
        }
        if (exists) {
            row["has_draft"] = true;
        } else {
            row.erase("has_draft");
        }
        return true;
    }

    Reply save_config_draft(const Json& input, Json& row, const std::optional<CoreConfigDraft>& old)
    {
        const auto& name = row.at("name").get_ref<const std::string&>();
        const auto base = graph_baseline(row);
        if (!base.error.empty()) {
            return {false, base.error};
        }
        const auto version = input.find("revision");
        if (version == input.end() || (old ? *version != old->document.revision : !version->is_null())) {
            return {false, "The draft changed. Reload it before saving again."};
        }
        if ((!old && row.at("active") != true) || schematic_field(input, "base_revision") != base.revision ||
            (old && old->base_revision != base.revision)) {
            return {false, "The draft belongs to a different configuration version. Reload it before saving again."};
        }
        auto config = input.value("config", Json{});
        strip_managed_user_settings(config);
        if (auto error = validate_config_graph(config, base.config); !error.empty()) {
            return {false, std::move(error)};
        }
        OfflineUsersBindings bindings;
        const auto remember = [&](const Json& graph) {
            for (const auto& node : schematic_field(graph, "nodes")) {
                if (uses_auth_database(node)) {
                    const auto key = schematic_text(schematic_field(node, "name"));
                    auto path = auth_database_name(node, name, database_->directory());
                    if (!path.empty()) {
                        bindings.emplace(key, OfflineUsersBinding{std::move(path)});
                    }
                }
            }
        };
        remember(base.config);
        if (old) {
            remember(old->document.config);
        }
        if (auto error = configure_auth_databases(config, bindings, name, database_->directory()); !error.empty()) {
            return {false, std::move(error)};
        }
        preserve_managed_user_settings(config, base.config, name, database_->directory());
        const auto contents = serialize_core_config(config);
        if (contents.size() > max_core_config_bytes) {
            return {false, "Wave can save drafts up to 256 KiB."};
        }
        const auto saved = config_files_.save_draft(name, base.revision, contents);
        if (!saved) {
            return {false, "Could not save the configuration draft."};
        }
        const bool changed = sync_draft_flag(row);
        const CoreConfigDraft draft{{std::move(config), *saved, {}}, base.revision};
        return {true, "Draft saved.", changed, graph_reply(base, row.at("active") != true, draft)};
    }

    Reply edit_draft(std::string_view action, const Json& input)
    {
        const auto& raw_id = schematic_field(input, "id");
        if (!integer_value(raw_id, 1, std::numeric_limits<int>::max())) {
            return {false, "Choose a config."};
        }
        const int id = raw_id.get<int>();
        auto& configs = data_["server"]["core"]["configs"];
        const auto row = std::ranges::find_if(configs, [id](const Json& row) { return row.at("id") == id; });
        if (row == configs.end()) {
            return {false, "That config is unavailable."};
        }
        if (action == "recover_core_config_draft") {
            if (!draft_restart_ || draft_restart_->id != id ||
                draft_restart_->phase != DraftRestart::Phase::recovery_available || shutting_down_) {
                return {false, "There is no configuration draft restart to recover."};
            }
            return launch_draft_restart(true);
        }
        if (draft_restart_ && draft_restart_->id == id) {
            return {false, "Wait for the configuration draft restart to finish."};
        }
        const auto& name = row->at("name").get_ref<const std::string&>();
        const auto draft = config_files_.read_draft(name);
        if (draft && !draft->document.error.empty()) {
            return {false, draft->document.error};
        }
        if (action == "save_core_config_draft") {
            return save_config_draft(input, *row, draft);
        }
        if (!draft) {
            return {false, "This configuration has no saved draft."};
        }
        if (action == "discard_core_config_draft") {
            if (schematic_field(input, "revision") != draft->document.revision) {
                return {false, "The draft changed. Reload it before discarding again."};
            }
            if (!config_files_.remove_draft(name)) {
                return {false, "Could not discard the configuration draft."};
            }
            sync_draft_flag(*row);
            return complete("Discarded the draft for " + std::string(registered_config_label(*row)) + '.');
        }
        if (action == "preflight_core_config_draft" &&
            schematic_field(input, "revision") != draft->document.revision) {
            return {false, "The draft changed. Reload it before checking again."};
        }
        auto result = Json::object();
        // Derive the mode again on apply. A layout token must never publish runtime changes.
        const auto live = live_configs_.find(id);
        const bool inactive = row->at("active") != true && live == live_configs_.end();
        const bool layout = live != live_configs_.end() &&
                            same_graph_except_positions(live->second.config, draft->document.config);
        if (inactive || layout) {
            auto* live_layout = layout ? &live->second : nullptr;
            const bool ready = check_draft_without_restart(*row, *draft, live_layout, result);
            if (action == "preflight_core_config_draft") {
                return {true, {}, false, std::move(result)};
            }
            if (!ready || schematic_field(input, "token") != result.at("token")) {
                return {false, "The draft, saved configuration or checks changed. Review the apply screen again.",
                        false, std::move(result)};
            }
            return apply_draft_without_restart(*row, *draft, live_layout);
        }
        auto restart = check_draft_restart(*row, *draft, result);
        if (action == "preflight_core_config_draft") {
            return {true, {}, false, std::move(result)};
        }
        if (!restart || schematic_field(input, "token") != result.at("token")) {
            return {false, "The draft, running process or checks changed. Review the apply screen again.",
                    false, std::move(result)};
        }
        if (!config_files_.save_apply_journal(restart->plan)) {
            config_files_.remove_apply_journal();
            return {false, "Could not save the previous configuration for recovery."};
        }
        if (auto error = core_->stop(); !error.empty()) {
            if (!config_files_.remove_apply_journal()) {
                draft_restart_ = std::move(restart);
                draft_restart_failed("Could not cancel the configuration draft restart. " + error);
            }
            return {false, std::move(error)};
        }
        draft_restart_ = std::move(restart);
        return complete("Restarting WaterWall to apply the draft for " + std::string(registered_config_label(*row)) + '.', "info");
    }

    Reply save_config(const Json& input, Json& row, std::string_view name, const CoreConfigDocument& document)
    {
        const auto revision = input.find("revision");
        if (revision == input.end() || *revision != document.revision) {
            return {false, "The config changed on disk. Reload it before saving again."};
        }
        auto config = input.value("config", Json{});
        strip_managed_user_settings(config);
        if (auto error = validate_config_graph(config, document.config); !error.empty()) {
            return {false, std::move(error)};
        }
        static const OfflineUsersBindings empty_bindings;
        // A repair may be based on a readable document with malformed nodes.
        const auto previous = offline_users_bindings_.find(row["id"].get<int>());
        const auto& bindings = previous == offline_users_bindings_.end() ? empty_bindings : previous->second;
        if (auto error = configure_auth_databases(config, bindings, name, database_->directory());
            !error.empty()) {
            return {false, std::move(error)};
        }
        preserve_managed_user_settings(config, document.config, name, database_->directory());
        const auto contents = serialize_core_config(config);
        if (contents.size() > max_core_config_bytes) {
            return {false, "Wave can save configs up to 256 KiB."};
        }

        std::vector<std::string> created;
        if (auto error = prepare_auth_databases(name, config, created); !error.empty()) {
            remove_created_auth_databases(name, created);
            return {false, std::move(error)};
        }
        auto saved = config_files_.save(name, contents);
        if (!saved) {
            remove_created_auth_databases(name, created);
            return {false, "Could not save the config file."};
        }
        update_config_tabs(row, config);
        auto reply = complete("Saved config " + std::string(registered_config_label(row)) + '.');
        strip_managed_user_settings(config);
        reply.result = {{"config", std::move(config)}, {"revision", std::move(*saved)}, {"editable", true}};
        return reply;
    }

    Reply edit_config_users(std::string_view action, const Json& input, int config, std::string_view name)
    {
        const auto target = input.find("node");
        if (target == input.end() || !text_value(*target, 128, true)) {
            return {false, "Choose a user database node."};
        }
        const auto& node = target->get_ref<const std::string&>();
        const auto* binding = offline_users_binding(config, node);
        if ((action == "get_config_user" || action == "reset_config_user_traffic" ||
             schematic_field(input, "roster") == true || input.contains("source") || input.contains("run_id")) &&
            (!binding || schematic_field(input, "source") != "offline" ||
             schematic_field(input, "run_id") != offline_users_run_id(config, node, *binding))) {
            return {false, "The user database scope changed. Reopen the account before trying again."};
        }
        if (!binding) {
            return {false, "That user database node is unavailable."};
        }
        if (binding->database.empty()) {
            return {false, "Save the node with a database in its config folder before managing its users."};
        }
        const bool watch_saved = workspace_mutation(action) && std::ranges::any_of(roster_targets_, [&](const auto& entry) {
            const auto& [scope, target] = entry;
            return !scope.live && target->config_name == name && target->database == binding->database;
        });
        auto result = config_users_.execute(action, name, binding->database, input, watch_saved);
        if (result.database_unavailable) {
            invalidate_saved_rosters(name, binding->database, result.message);
        }
        if (result.success && workspace_mutation(action)) {
            if (result.roster_change) {
                publish_saved_roster_change(name, binding->database, *result.roster_change);
            }
            auto reply = complete(std::move(result.message));
            reply.result = std::move(result.result);
            return reply;
        }
        return {result.success, std::move(result.message), false, std::move(result.result)};
    }

    std::string_view panel_process_unavailable() const
    {
        if (panel_process_action_ != PanelProcessAction::none || shutting_down_) {
            return "Wave is stopping or restarting.";
        }
        const auto state = core_->state();
        if (listener_restart_pending_ || restarting_or_installing() || draft_restart_ || draft_journal_error_ ||
            state == "starting" || state == "stopping" || pending_launch_record_ ||
            schematic_field(schematic_field(core_reboot_resume_, "outcome"), "status") == "starting") {
            return "Wait for the current core or panel operation to finish and resolve any draft recovery first.";
        }
        return {};
    }

    Reply change_panel_process(std::string_view action)
    {
        if (action == "start_panel") {
            return {true, "Wave is already running."};
        }
        if (const auto reason = panel_process_unavailable(); !reason.empty()) {
            return {false, std::string(reason)};
        }
        const bool restart = action == "restart_panel";
        panel_process_action_ = restart ? PanelProcessAction::restart : PanelProcessAction::stop;
        data_["server"]["panel"]["state"] = restart ? "restarting" : "stopping";
        return complete(restart ? "Restarting Wave." : "Stopping Wave.", "info");
    }

    Reply dispatch(std::string_view action, const Json& input, std::optional<PanelListenerRestart>& listener_restart)
    {
        if (action == "refresh") {
            return complete("Workspace refreshed.", "info");
        }
        if (action == "start_panel" || action == "stop_panel" || action == "restart_panel") {
            return change_panel_process(action);
        }
        if (action == "install_core" || action == "start_core" || action == "stop_core" ||
            action == "restart_core") {
            return change_core_state(action);
        }
        if (action == "set_core_reboot_resume") {
            return set_core_reboot_resume(input);
        }
        if (action == "check_core_updates") {
            return check_core_updates();
        }
        if (action == "check_panel_updates") {
            return check_panel_updates();
        }
        if (action == "check_updates") {
            return check_updates();
        }
        if (action == "update_core") {
            return update_core_release(input);
        }
        if (action == "create_core_config") {
            return create_core_config(input);
        }
        if (action == "set_core_config_enabled" || action == "remove_core_config") {
            return change_core_config(action, input);
        }
        if (action == "get_core_config" || action == "save_core_config" || action == "get_config_users" ||
            action == "get_config_user" || action == "get_config_user_password" || action == "create_config_user" ||
            action == "edit_config_user" || action == "delete_config_user" || action == "reset_config_user_traffic") {
            return edit_core_config(action, input);
        }
        if (action == "save_core_config_draft" || action == "discard_core_config_draft" ||
            action == "preflight_core_config_draft" || action == "apply_core_config_draft" ||
            action == "recover_core_config_draft") {
            return edit_draft(action, input);
        }
        if (action == "clear_logs") {
            core_logs_.read();
            data_["logs"].clear();
            return {true, "Logs cleared.", true};
        }
        if (action == "apply_tls_settings") {
            return apply_tls_settings(input, listener_restart);
        }
        if (action == "apply_panel_port") {
            return apply_panel_port(input, listener_restart);
        }
        if (action == "apply_session_settings") {
            return apply_session_settings(input);
        }
        if (action == "apply_theme") {
            return apply_theme(input);
        }
        if (action == "apply_donation") {
            return apply_donation(input);
        }
        if (action == "apply_core_settings") {
            return apply_core_settings(input);
        }
        if (action == "diagnostics") {
            auto feedback = "WaterWall is " + std::string(core_->state()) + '.';
            const auto& error = core_error();
            if (!error.empty()) {
                feedback += ' ' + error;
            }
            return complete(std::move(feedback), "info");
        }
        return {false, "That preview action is unavailable."};
    }

    std::mutex mutex_;
    std::condition_variable_any timer_;
    std::condition_variable_any roster_timer_;
    HostMetricsRecorder host_;
    std::shared_ptr<PanelDatabase> database_;
    PreparePanelRestart prepare_restart_;
    CoreConfigFiles config_files_;
    CoreConfigUsers config_users_;
    UserStatsLinks user_stats_links_;
    UserStatsListeners stats_listeners_;
    std::unique_ptr<WaterWall> core_;
    WaterWallLogs core_logs_;
    std::filesystem::path waterwall_bin_;
    bool log_panel_events_;
    std::optional<CoreUpdate> core_update_;
    std::optional<PendingWorkspaceBackup> pending_backup_;
    bool workspace_recovery_required_ = false;
    bool workspace_restored_ = false;
    std::chrono::steady_clock::time_point next_catalog_check_{};
    std::future<CoreCatalogResult> catalog_result_;
    std::jthread catalog_worker_;
    bool manual_catalog_check_ = false;
    bool queued_catalog_check_ = false;
    bool restart_pending_ = false;
    bool listener_restart_pending_ = false;
    bool shutting_down_ = false;
    PanelProcessAction panel_process_action_ = PanelProcessAction::none;
    bool panel_process_action_ready_ = false;
    std::string startup_error_;
    std::string restart_error_;
    std::optional<DraftRestart> draft_restart_;
    bool draft_journal_error_ = false;
    const HostBoot host_boot_ = read_host_boot();
    bool resume_after_host_reboot_ = false;
    Json core_reboot_resume_ = {{"enabled", true}};
    struct PendingLaunchRecord {
        Json plan;
        std::optional<std::chrono::steady_clock::time_point> observe_until;
        bool warned = false;
    };
    std::optional<PendingLaunchRecord> pending_launch_record_;
    std::optional<std::chrono::steady_clock::time_point> observe_reboot_until_;
    CoreConfigDocuments live_configs_;
    Json live_core_settings_;
    std::map<std::pair<int, std::string>, LiveUsersAccess> live_users_access_;
    std::map<int, OfflineUsersBindings> offline_users_bindings_;
    std::map<int, std::string> offline_users_config_errors_;
    UserStatsTargets user_stats_targets_;
    std::map<int, std::string> stats_ports_unavailable_;
    std::map<std::pair<std::string, std::string>, std::string> stats_logged_errors_;
    std::string stats_key_error_;
    bool stats_listeners_ready_ = false;
    bool stats_routes_restoring_ = false;
    std::uint64_t offline_users_generation_ = 0;
    const std::string users_session_id_ = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    std::uint64_t live_run_ = 0;
    Json data_ = make_data();
    Json saved_core_settings_;
    std::optional<Donation> donation_;
    int next_config_id_ = 1;
    std::uint64_t revision_ = 1;
    std::uint64_t schematic_revision_ = 1;
    std::uint64_t roster_schedule_ = 0;
    std::map<UsersRosterScope, std::shared_ptr<UsersRosterTarget>> roster_targets_;
    std::set<UsersRosterScope> rosters_in_flight_;
    std::future<PanelUpdateCheck> panel_update_result_;
    std::jthread panel_update_worker_;
    std::jthread sampler_;
    std::array<std::jthread, 4> roster_workers_;
};

void backup_json(httplib::Response& response, const Json& result)
{
    response.set_content(result.dump(), "application/json");
}

void backup_error(httplib::Response& response, int status, std::string_view error)
{
    response.status = status;
    backup_json(response, {{"ok", false}, {"error", error}});
}

template <typename Action>
void backup_request(const std::shared_ptr<AuthStore>& store, const httplib::Request& request,
                    httplib::Response& response, Action&& action)
{
    auto session = authenticated_session_id(store, request);
    if (session.empty()) {
        backup_error(response, 401, "Sign in to use workspace backups.");
        return;
    }
    try {
        action(std::move(session));
    } catch (const std::runtime_error& error) {
        backup_error(response, 400, error.what());
    } catch (const std::exception&) {
        backup_error(response, 400, "Could not process the workspace backup.");
    }
}

void configure_backup_routes(httplib::Server& server, const std::shared_ptr<AuthStore>& store,
                             const std::shared_ptr<Preview>& preview, const RestartPanel& restart_panel)
{
    server.Get(panel_route(backup_download_route), [preview, store](const httplib::Request& req, httplib::Response& res) {
        backup_request(store, req, res, [&](const std::string& session) {
            auto archive = preview->download_workspace_backup();
            if (authenticated_session_id(store, req) != session) {
                backup_error(res, 401, "Sign in to use workspace backups.");
                return;
            }
            res.set_header("Content-Disposition", "attachment; filename=\"wave-backup.zip\"");
            res.set_content(std::move(archive), "application/zip");
        });
    });
    auto uploads = std::make_shared<std::mutex>();
    server.Post(panel_route(backup_prepare_route),
                [preview, store, uploads](const httplib::Request& req, httplib::Response& res,
                                          const httplib::ContentReader& read) {
                    std::unique_lock lock(*uploads, std::try_to_lock);
                    if (!lock) {
                        backup_error(res, 409, "Wait for the current workspace backup upload to finish.");
                        return;
                    }
                    std::string archive;
                    bool too_large = false;
                    if (!read([&](const char* data, std::size_t size) {
                            too_large = size > max_backup_archive_bytes - archive.size();
                            if (too_large) {
                                return false;
                            }
                            archive.append(data, size);
                            return true;
                        })) {
                        const auto status = too_large || res.status == 413 ? 413 : 400;
                        backup_error(res, status, status == 413 ? "The workspace backup exceeds 128 MiB."
                                                                 : "Could not read the workspace backup upload.");
                        return;
                    }
                    backup_request(store, req, res, [&](std::string session) {
                        backup_json(res, preview->stage_workspace_backup(archive, std::move(session)));
                    });
                });
    post_panel_json(server, panel_route(backup_apply_route),
                    [preview, store, restart_panel](const httplib::Request& req, httplib::Response& res,
                                                    std::string_view body) {
                        backup_request(store, req, res, [&](const std::string& session) {
                            std::string error;
                            const auto input = parse_plain_core_config_json(body, "Invalid restore request.", error);
                            const auto token = schematic_text(schematic_field(input, "token"));
                            if (!error.empty() || token.size() != 32) {
                                throw std::runtime_error("Choose a validated backup before restoring it.");
                            }
                            try {
                                auto reply = preview->restore_workspace_backup(token, session, *store);
                                backup_json(res, reply.data);
                                if (reply.listener_restart) {
                                    res.set_header("Connection", "close");
                                    restart_panel(std::move(*reply.listener_restart));
                                }
                            } catch (const WorkspaceBackupSessionEnded& error) {
                                backup_error(res, 401, error.what());
                            } catch (const WorkspaceBackupBusy& error) {
                                res.status = 409;
                                backup_json(res, {{"ok", false}, {"error", error.what()}, {"retryable", true}});
                            }
                        });
                    });
}

std::function<bool()> workspace_http_session(const std::shared_ptr<AuthStore>& store,
                                            const std::shared_ptr<PanelDatabase>& database,
                                            const httplib::Request& request)
{
    const auto expected = request.get_header_value("X-Wave-Session");
    if (request.get_header_value_count("X-Wave-Session") != 1 || expected.empty() ||
        expected != authenticated_session_id(store, request)) {
        return [] { return false; };
    }
    return websocket_session(store, database, request);
}

std::optional<std::uint64_t> workspace_schematic_revision(const httplib::Request& request)
{
    const auto count = request.get_param_value_count("schematic_revision");
    std::uint64_t revision = 0;
    if (count == 0) {
        return revision;
    }
    const auto text = request.get_param_value("schematic_revision");
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, revision);
    return count == 1 && parsed.ec == std::errc{} && parsed.ptr == end ? std::optional(revision) : std::nullopt;
}

void send_workspace_http(httplib::Response& response, std::string payload, const std::function<bool()>& session)
{
    if (payload.empty() || !session()) {
        response.status = 401;
        return;
    }
    response.set_content(std::move(payload), "application/json");
}

void configure_workspace_http_routes(httplib::Server& server, const std::shared_ptr<Preview>& preview,
                                     const std::shared_ptr<AuthStore>& store,
                                     const std::shared_ptr<PanelDatabase>& database,
                                     const RestartPanel& restart_panel, const std::string& listen_host)
{
    const auto route = panel_route(workspace_http_route);
    server.Get(route, [preview, store, database](const httplib::Request& req, httplib::Response& res) {
        const auto session = workspace_http_session(store, database, req);
        if (!session()) {
            res.status = 401;
            return;
        }
        const auto revision = workspace_schematic_revision(req);
        if (!revision || req.get_param_value_count("workspace_id") > 1) {
            res.status = 400;
            return;
        }
        send_workspace_http(res, preview->http_snapshot(req.get_param_value("workspace_id"), *revision, session),
                            session);
    });
    post_panel_json(server, route,
                    [preview, store, database, restart_panel, listen_host](const httplib::Request& req,
                                                                        httplib::Response& res, std::string_view body) {
                        const auto session = workspace_http_session(store, database, req);
                        if (!session()) {
                            res.status = 401;
                            return;
                        }
                        if (req.get_header_value_count("X-Wave-Workspace") != 1 ||
                            req.get_header_value("X-Wave-Workspace") != preview->workspace_id()) {
                            res.status = 409;
                            return;
                        }
                        auto reply = preview->http_action(body, session, user_stats_transport_allowed(req, listen_host));
                        if (reply.process_action != PanelProcessAction::none) {
                            // The response releaser runs after the HTTP reply has been written
                            // (or the connection has gone away). Do not stop the listener from
                            // inside this request handler before returning the acknowledgement.
                            if (reply.payload.empty() || !session()) {
                                res.status = 401;
                                preview->confirm_process_action(reply.process_action);
                            } else {
                                auto payload = std::make_shared<const std::string>(std::move(reply.payload));
                                res.set_content_provider(payload->size(), "application/json",
                                    [payload](std::size_t offset, std::size_t length, httplib::DataSink& sink) {
                                        return sink.write(payload->data() + offset, length);
                                    },
                                    [preview, action = reply.process_action](bool) {
                                        preview->confirm_process_action(action);
                                    });
                            }
                            return;
                        }
                        send_workspace_http(res, std::move(reply.payload), session);
                        if (reply.listener_restart) {
                            restart_panel(std::move(*reply.listener_restart));
                        }
                    },
                    max_workspace_action_bytes);
}

std::optional<std::int64_t> metrics_parameter(const httplib::Request& request, const char* name)
{
    if (request.get_param_value_count(name) != 1) {
        return std::nullopt;
    }
    const auto text = request.get_param_value(name);
    std::int64_t value = 0;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end ? std::optional(value) : std::nullopt;
}

void configure_metrics_history_route(httplib::Server& server, const std::shared_ptr<Preview>& preview,
                                     const std::shared_ptr<AuthStore>& store,
                                     const std::shared_ptr<PanelDatabase>& database)
{
    server.Get(panel_route(metrics_history_route), [preview, store, database](const httplib::Request& req,
                                                                             httplib::Response& res) {
        using namespace std::chrono;
        const auto session = websocket_session(store, database, req);
        if (!session()) {
            res.status = 401;
            return;
        }
        const auto from = metrics_parameter(req, "from_ms");
        const auto to = metrics_parameter(req, "to_ms");
        const auto buckets = req.has_param("buckets")
                                 ? metrics_parameter(req, "buckets")
                                 : std::optional<std::int64_t>(HostMetricsRange::default_buckets);
        const bool raw_only = req.has_param("raw");
        const auto max_time = ceil<milliseconds>(system_clock::now() + days{1}).time_since_epoch().count();
        const auto max_range = duration_cast<milliseconds>(HostMetricsRange::retention).count();
        if (!from || !to || *from < 0 || *to <= *from || *to > max_time || *to - *from > max_range ||
            !buckets || *buckets < 1 || *buckets > static_cast<std::int64_t>(HostMetricsRange::max_buckets)) {
            res.status = 400;
            res.set_content(R"({"error":"Choose a valid date range of up to 30 days and 1 to 1200 buckets."})",
                            "application/json");
            return;
        }
        const auto max_raw_range = duration_cast<milliseconds>(HostMetricsRange::max_raw_duration).count();
        if (raw_only && (metrics_parameter(req, "raw") != 1 || *to - *from > max_raw_range)) {
            res.status = 400;
            res.set_content(R"({"error":"Use raw=1 with a date range of up to 10 minutes."})", "application/json");
            return;
        }

        auto history = preview->metrics_history({sys_time<milliseconds>{milliseconds{*from}},
                                                  sys_time<milliseconds>{milliseconds{*to}},
                                                  static_cast<std::size_t>(*buckets), raw_only});
        if (!session()) {
            res.status = 401;
            return;
        }
        if (!history.error.empty()) {
            res.status = 503;
            res.set_content(R"({"error":"Wave could not read the shared metrics history."})", "application/json");
            return;
        }
        if (history.raw_limit_exceeded) {
            res.status = 422;
            res.set_content(R"({"error":"Too many readings. Choose a shorter range to inspect individual samples."})",
                            "application/json");
            return;
        }
        res.set_content(history.data.dump(), "application/json");
    });
}

} // namespace

PreviewRoutes make_preview_routes(std::shared_ptr<AuthStore> store, std::shared_ptr<PanelDatabase> database,
                                  PreparePanelRestart prepare_restart, RestartPanel restart_panel,
                                  bool log_panel_events, HostMetricsPaths metrics_paths,
                                  UserStatsListeners stats_listeners)
{
    const auto preview = std::make_shared<Preview>(database, std::move(prepare_restart), log_panel_events,
                                                   std::move(metrics_paths), std::move(stats_listeners));
    return {
        [preview, store = std::move(store), database = std::move(database), restart_panel = std::move(restart_panel)](
            httplib::Server& server, const std::string& listen_host) {
            configure_backup_routes(server, store, preview, restart_panel);
            configure_workspace_http_routes(server, preview, store, database, restart_panel, listen_host);
            configure_metrics_history_route(server, preview, store, database);
            server.WebSocket(panel_route("/ws/overview"),
                             [preview, store, database](const httplib::Request& req, httplib::ws::WebSocket& socket) {
                                 if (!websocket_session(store, database, req)()) {
                                     socket.close(httplib::ws::CloseStatus::PolicyViolation, "Session ended.");
                                     return;
                                 }
                                 if (socket.send(preview->overview())) {
                                     socket.close();
                                 }
                             });
            server.WebSocket(panel_route("/ws/workspace"),
                             [preview, store, database, restart_panel, listen_host](const httplib::Request& req,
                                                                                  httplib::ws::WebSocket& socket) {
                                 const bool accepts_brotli = req.get_param_value_count("snapshot_encoding") == 1 &&
                                                             req.get_param_value("snapshot_encoding") == "br";
                                 preview->serve(socket, websocket_session(store, database, req), restart_panel,
                                                accepts_brotli, user_stats_transport_allowed(req, listen_host));
                             });
        },
        [preview](std::string error) { preview->finish_listener_restart(std::move(error)); },
        [preview] { preview->request_shutdown(); },
        [preview] { return preview->take_process_action(); },
        {
            [preview](int port, std::string_view path) { return preview->matches_user_stats(port, path); },
            [preview](int port, std::string_view path, std::string_view token) {
                return preview->public_user_stats(port, path, token);
            },
            [preview](std::string_view path, const std::function<void()>& save) {
                return preview->guard_panel_path(path, save);
            },
        },
    };
}

} // namespace wave
