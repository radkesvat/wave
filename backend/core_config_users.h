#pragma once

#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

struct stat;

namespace wave {

struct UsersRosterVersion;

class CoreConfigUsers {
  public:
    struct StatsFileRevision {
        explicit StatsFileRevision(const struct stat& info);

        std::uintmax_t device;
        std::uintmax_t inode;
        std::intmax_t size;
        std::intmax_t modified_seconds;
        long modified_nanoseconds;
        std::intmax_t changed_seconds;
        long changed_nanoseconds;

        bool operator==(const StatsFileRevision&) const = default;
        bool same_file(const StatsFileRevision& other) const;
    };

    struct Result {
        bool success;
        std::string message;
        nlohmann::json result = nullptr;
        nlohmann::json roster_change = nlohmann::json::array();
        bool database_unavailable = false;
    };

    struct SavedStats {
        std::optional<StatsFileRevision> revision;
        nlohmann::json account = nullptr;
    };

    explicit CoreConfigUsers(const std::filesystem::path& executable_directory);

    static bool valid_filename(std::string_view db_name);
    static std::filesystem::path relative_path(std::string_view config_name, std::string_view db_name);
    static std::string validate_schematic_editor(const nlohmann::json& users);
    static bool valid_backup_database(std::string_view bytes);

    std::string prepare(std::string_view config_name, std::string_view db_name, bool& created) const;
    std::string check_prepare(std::string_view config_name, std::string_view db_name) const;
    bool remove(std::string_view config_name, std::string_view db_name) const;
    // At startup only. Cancel any pending automatic launch before restoring older account data.
    std::string recover(std::string_view config_name, std::string_view db_name,
                        const std::function<bool()>& before_restore) const;
    Result load_roster(std::string_view config_name, std::string_view db_name, UsersRosterVersion& version) const;
    std::optional<StatsFileRevision> stats_file_revision(std::string_view config_name, std::string_view db_name) const;
    SavedStats read_stats_account(std::string_view config_name, std::string_view db_name, std::string_view user_id,
                                  const StatsFileRevision& expected) const;
    // The caller serializes writers and rechecks the stopped core and binding
    // in before_commit, after staging both files and before either rename.
    Result execute(std::string_view action, std::string_view config_name, std::string_view db_name,
                   const nlohmann::json& input, const std::function<bool()>& before_commit,
                   const nlohmann::json& id_field) const;

  private:
    struct StatsSnapshot {
        StatsFileRevision revision;
        std::map<std::uint64_t, std::string> accounts;
    };

    mutable std::mutex stats_mutex_;
    mutable std::list<StatsSnapshot> stats_snapshots_;

    std::string prepare(std::string_view config_name, std::string_view db_name, bool& created,
                        bool create_if_missing) const;
    std::filesystem::path root_;
    std::array<unsigned char, 32> edit_key_;
};

} // namespace wave
