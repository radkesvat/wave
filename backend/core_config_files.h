#pragma once

#include "core_config_json.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace wave {

inline constexpr std::size_t max_workspace_configs = 64;

std::string_view core_config_registry_error(const nlohmann::json& configs, bool exact_rows = false);

struct CoreConfigDocument {
    nlohmann::json config;
    std::string revision;
    std::string error;
    std::string contents;
};

struct CoreConfigDraft {
    CoreConfigDocument document;
    std::string base_revision;
};

using CoreConfigDocuments = std::map<int, CoreConfigDocument>;

class CoreConfigFiles {
  public:
    explicit CoreConfigFiles(const std::filesystem::path& directory);

    bool create(std::string_view name, bool reuse_existing, bool& created,
                const nlohmann::json& config) const;
    bool remove(std::string_view name) const;
    bool available(std::string_view name) const;
    CoreConfigDocument read(std::string_view name) const;
    std::optional<std::string> save(std::string_view name, std::string_view serialized) const;
    bool has_draft(std::string_view name) const;
    std::optional<CoreConfigDraft> read_draft(std::string_view name) const;
    std::optional<std::string> save_draft(std::string_view name, const std::string& base_revision,
                                          std::string_view contents) const;
    bool remove_draft(std::string_view name) const;
    std::optional<nlohmann::json> read_apply_journal() const;
    bool save_apply_journal(const nlohmann::json& journal) const;
    bool remove_apply_journal() const;
    static std::filesystem::path relative_path(std::string_view name);
    static std::string revision_of(std::string_view contents);

  private:
    std::filesystem::path root_;
};

} // namespace wave
