#pragma once

#include "backup_archive.h"
#include "user_stats_config.h"

#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace wave {

class PanelDatabase;
struct WaterWallSchematic;

struct WorkspaceBackup {
    nlohmann::json manifest;
    BackupEntries files;
    std::vector<std::string> absent_files;
    std::vector<std::string> missing_dependencies;
    std::vector<std::string> compatibility_warnings;
    std::shared_ptr<const WaterWallSchematic> schematic;
    UserStatsRouteMap stats_routes;
};

using WorkspaceRestoreFiles = std::map<std::string, std::array<std::uintmax_t, 5>, std::less<>>;

void check_core_settings_dependencies(std::vector<std::string>& missing, const std::filesystem::path& directory,
                                      const nlohmann::json& settings, const BackupEntries& entries = {});
void check_config_dependencies(std::vector<std::string>& missing, const std::filesystem::path& directory,
                               const nlohmann::json& config, std::string_view storage_id,
                               const BackupEntries& entries = {});

BackupEntries capture_workspace_backup(const PanelDatabase& database, nlohmann::json panel,
                                      const nlohmann::json& settings, const nlohmann::json& configs);
WorkspaceBackup prepare_workspace_backup(const PanelDatabase& database, BackupEntries entries, int active_panel_port);
WorkspaceRestoreFiles existing_workspace_restore_files(const std::filesystem::path& directory,
                                                      const WorkspaceBackup& backup);

// Recover before loading the selected schematic or opening the workspace.
void recover_workspace_restore(const PanelDatabase& database);
void apply_workspace_backup(PanelDatabase& database, const WorkspaceBackup& backup, const std::string& restore_id,
                            std::string_view user_stats_key, const nlohmann::json& auth_state = nullptr);

} // namespace wave
