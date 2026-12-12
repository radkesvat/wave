#include "core_config_files.h"

#include "core_config_name.h"
#include "user_panel_config.h"

#include <openssl/sha.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <set>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace wave {
namespace {

namespace fs = std::filesystem;
constexpr char configs_directory[] = "configs";
constexpr char config_file[] = "config.json";
constexpr char draft_file[] = ".wave-draft.json";
constexpr char apply_journal[] = ".wave-draft-apply.json";
constexpr std::size_t max_core_launch_config_bytes = 5 * 1024 * 1024;
constexpr std::size_t max_draft_file_bytes = max_core_config_bytes * 2 + 1024;
constexpr std::size_t max_apply_journal_bytes = max_core_config_bytes * 2 + 128 * 1024;

bool trusted_path(const fs::path& path, mode_t type)
{
    struct stat info{};
    if (::lstat(path.c_str(), &info) != 0) {
        return false;
    }
    if ((info.st_mode & S_IFMT) != type || (info.st_uid != ::geteuid() && info.st_uid != 0) ||
        (info.st_mode & (S_IWGRP | S_IWOTH))) {
        errno = EACCES;
        return false;
    }
    return true;
}

bool prepare_root(const fs::path& path)
{
    return (::mkdir(path.c_str(), 0700) == 0 || errno == EEXIST) && trusted_path(path, S_IFDIR);
}

bool write_config(int fd, std::string_view remaining)
{
    while (!remaining.empty()) {
        const auto written = ::write(fd, remaining.data(), remaining.size());
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            return false;
        }
        remaining.remove_prefix(static_cast<std::size_t>(written));
    }
    return ::fsync(fd) == 0;
}

bool sync_directory(const fs::path& path)
{
    const int directory = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0) {
        return false;
    }
    const bool saved = ::fsync(directory) == 0;
    ::close(directory);
    return saved;
}

bool write_atomically(const fs::path& directory, const fs::path& path, std::string_view contents,
                      bool require_directory_sync = false)
{
    auto pending = (directory / ".config-XXXXXX").string();
    const int file = ::mkostemp(pending.data(), O_CLOEXEC);
    if (file < 0) {
        return false;
    }
    const bool saved = write_config(file, contents);
    ::close(file);
    if (!saved || ::rename(pending.c_str(), path.c_str()) != 0) {
        ::unlink(pending.c_str());
        return false;
    }
    // Once renamed, readers can see the new record.
    return sync_directory(directory) || !require_directory_sync;
}

bool remove_file(const fs::path& directory, const fs::path& path)
{
    if (!trusted_path(path, S_IFREG)) {
        return errno == ENOENT;
    }
    if (::unlink(path.c_str()) != 0 && errno != ENOENT) {
        return false;
    }
    sync_directory(directory);
    return true;
}

std::optional<std::string> read_file(const fs::path& path, std::size_t limit, std::string& error,
                                     std::string_view too_large = "The config file exceeds Wave's size limit.")
{
    const int file = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (file < 0) {
        error = "Could not open the config file.";
        return std::nullopt;
    }
    struct stat info{};
    if (::fstat(file, &info) != 0 || !S_ISREG(info.st_mode) || (info.st_mode & (S_IWGRP | S_IWOTH)) ||
        (info.st_uid != ::geteuid() && info.st_uid != 0)) {
        ::close(file);
        error = "The config file is unsafe.";
        return std::nullopt;
    }
    std::string contents;
    char buffer[4096];
    for (;;) {
        const auto count = ::read(file, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count < 0) {
            error = "Could not read the config file.";
            break;
        }
        if (count == 0) {
            break;
        }
        if (static_cast<std::size_t>(count) > limit - contents.size()) {
            error = too_large;
            break;
        }
        contents.append(buffer, static_cast<std::size_t>(count));
    }
    ::close(file);
    return error.empty() ? std::optional(std::move(contents)) : std::nullopt;
}

CoreConfigDocument parse_config(std::string contents)
{
    constexpr char invalid[] = "The config file must contain a valid JSON object.";
    std::string error;
    auto value = parse_plain_core_config_json(contents, invalid, error);
    if (!error.empty()) {
        return {{}, {}, std::move(error), std::move(contents)};
    }
    if (!value.is_object()) {
        return {{}, {}, invalid, std::move(contents)};
    }
    auto revision = CoreConfigFiles::revision_of(contents);
    return {std::move(value), std::move(revision), {}, std::move(contents)};
}

bool contains_waterwall_syntax(std::string_view contents)
{
    for (std::size_t offset = 0; offset < contents.size();) {
        const auto remaining = contents.substr(offset);
        if (remaining.starts_with("//") || remaining.starts_with("/*")) {
            return true;
        }
        if (remaining.front() == '$') {
            const auto end = remaining.find_first_of("$\r\n", 1);
            if (end != remaining.npos && end > 1 && remaining[end] == '$') {
                return true;
            }
        }
        if (contents[offset++] != '"') {
            continue;
        }
        auto end = contents.find_first_of("\\\"", offset);
        while (end != contents.npos && contents[end] == '\\') {
            end = contents.find_first_of("\\\"", end + 2);
        }
        if (end == contents.npos) {
            return false;
        }
        offset = end + 1;
    }
    return false;
}

} // namespace

std::string core_config_syntax_error(std::string_view name, const CoreConfigDocument& document)
{
    const bool uses_waterwall_syntax = document.error.empty()
        ? document.config.contains("variables")
        : contains_waterwall_syntax(document.contents);
    if (!uses_waterwall_syntax) {
        return {};
    }
    return "Config \"" + std::string(name) + "\" contains WaterWall variables or JSON comments. "
           "Resolve the variables and remove the comments, then try again.";
}

std::string core_runtime_config(const CoreConfigDocument& document)
{
    auto runtime = document.config;
    return strip_managed_user_settings(runtime) ? runtime.dump() : document.contents;
}

std::string serialize_core_config(const nlohmann::json& config)
{
    auto contents = format_core_config_json(config);
    if (contents.size() < max_core_config_bytes) {
        contents += '\n';
    }
    return contents;
}

std::string CoreConfigFiles::revision_of(std::string_view contents)
{
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(contents.data()), contents.size(), digest);
    constexpr char hex[] = "0123456789abcdef";
    std::string revision;
    revision.reserve(2 * sizeof(digest));
    for (const auto byte : digest) {
        revision.push_back(hex[byte >> 4]);
        revision.push_back(hex[byte & 0xf]);
    }
    return revision;
}

std::string_view core_config_registry_error(const nlohmann::json& configs, bool exact_rows)
{
    if (!configs.is_array() || configs.size() > max_workspace_configs) {
        return "must be an array of up to 64 configs.";
    }
    std::set<std::string_view> names;
    std::set<int> ids;
    for (const auto& row : configs) {
        const auto name = row.find("name");
        const auto id = row.find("id");
        const auto enabled = row.find("enabled");
        const auto* text = name == row.end() ? nullptr : name->get_ptr<const std::string*>();
        const auto value = id != row.end() && id->is_number_integer() ? id->get<std::uint64_t>() : 0;
        if (!text || text->empty() || core_config_name(*text) != *text || value == 0 ||
            value >= std::numeric_limits<int>::max() || enabled == row.end() || !enabled->is_boolean() ||
            (exact_rows && row.size() != 3) || !names.insert(*text).second || !ids.insert(static_cast<int>(value)).second) {
            return "contains an invalid or duplicate config.";
        }
    }
    return {};
}

CoreConfigFiles::CoreConfigFiles(const fs::path& directory) : root_(directory / configs_directory)
{
    prepare_root(root_);
}

fs::path CoreConfigFiles::relative_path(std::string_view name)
{
    return fs::path(configs_directory) / name / config_file;
}

bool CoreConfigFiles::available(std::string_view name) const
{
    const auto directory = root_ / name;
    return trusted_path(root_, S_IFDIR) && trusted_path(directory, S_IFDIR) &&
           trusted_path(directory / config_file, S_IFREG);
}

CoreConfigDocument CoreConfigFiles::read(std::string_view name) const
{
    return read(name, max_core_config_bytes, core_config_editor_size_error);
}

CoreConfigDocument CoreConfigFiles::read_for_launch(std::string_view name) const
{
    return read(name, max_core_launch_config_bytes, "Wave can launch configs up to 5 MiB.");
}

CoreConfigDocument CoreConfigFiles::read(std::string_view name, std::size_t limit, std::string_view too_large) const
{
    if (!available(name)) {
        return {{}, {}, "The config file is missing or unsafe."};
    }
    std::string error;
    auto contents = read_file(root_ / name / config_file, limit, error, too_large);
    return contents ? parse_config(std::move(*contents)) : CoreConfigDocument{{}, {}, std::move(error)};
}

std::optional<std::string> CoreConfigFiles::save(std::string_view name, std::string_view serialized) const
{
    if (serialized.size() > max_core_config_bytes || !available(name)) {
        return std::nullopt;
    }
    const auto directory = root_ / name;
    return write_atomically(directory, directory / config_file, serialized)
               ? std::optional(revision_of(serialized))
               : std::nullopt;
}

bool CoreConfigFiles::has_draft(std::string_view name) const
{
    if (!trusted_path(root_, S_IFDIR) || !trusted_path(root_ / name, S_IFDIR)) {
        return false;
    }
    struct stat info{};
    return ::lstat((root_ / name / draft_file).c_str(), &info) == 0;
}

std::optional<CoreConfigDraft> CoreConfigFiles::read_draft(std::string_view name) const
{
    if (!has_draft(name)) {
        return std::nullopt;
    }
    std::string error;
    const auto contents = read_file(root_ / name / draft_file, max_draft_file_bytes, error);
    if (contents) {
        const auto stored = parse_plain_core_config_json(*contents, "Invalid draft record.", error);
        const auto base = stored.find("base_revision");
        const auto graph = stored.find("config");
        if (error.empty() && stored.size() == 2 && base != stored.end() && base->is_string() &&
            base->get_ref<const std::string&>().size() == 64 && graph != stored.end() && graph->is_string() &&
            graph->get_ref<const std::string&>().size() <= max_core_config_bytes) {
            auto document = parse_config(graph->get<std::string>());
            if (document.error.empty()) {
                document.revision = revision_of(*contents);
                return CoreConfigDraft{std::move(document), base->get<std::string>()};
            }
        }
    }
    return CoreConfigDraft{{{}, {}, "The saved draft is unreadable or invalid."}, {}};
}

std::optional<std::string> CoreConfigFiles::save_draft(std::string_view name, const std::string& base_revision,
                                                       std::string_view contents) const
{
    const auto directory = root_ / name;
    const auto path = directory / draft_file;
    if (contents.size() > max_core_config_bytes || !available(name) ||
        (!trusted_path(path, S_IFREG) && errno != ENOENT)) {
        return std::nullopt;
    }
    const auto stored = nlohmann::json{{"base_revision", base_revision}, {"config", contents}}.dump();
    return write_atomically(directory, path, stored) ? std::optional(revision_of(stored)) : std::nullopt;
}

bool CoreConfigFiles::remove_draft(std::string_view name) const
{
    const auto directory = root_ / name;
    return trusted_path(root_, S_IFDIR) && trusted_path(directory, S_IFDIR)
               ? remove_file(directory, directory / draft_file)
               : errno == ENOENT;
}

std::optional<nlohmann::json> CoreConfigFiles::read_apply_journal() const
{
    const auto path = root_ / apply_journal;
    if (!trusted_path(root_, S_IFDIR) || !trusted_path(path, S_IFREG)) {
        return errno == ENOENT ? std::nullopt : std::optional(nlohmann::json{});
    }
    std::string error;
    const auto contents = read_file(path, max_apply_journal_bytes, error);
    if (!contents) {
        return nlohmann::json{};
    }
    auto journal = parse_plain_core_config_json(*contents, "Invalid draft recovery record.", error);
    return error.empty() ? std::move(journal) : nlohmann::json{};
}

bool CoreConfigFiles::save_apply_journal(const nlohmann::json& journal) const
{
    const auto path = root_ / apply_journal;
    const auto contents = journal.dump();
    return contents.size() <= max_apply_journal_bytes && trusted_path(root_, S_IFDIR) &&
           (trusted_path(path, S_IFREG) || errno == ENOENT) && write_atomically(root_, path, contents, true);
}

bool CoreConfigFiles::remove_apply_journal() const
{
    return trusted_path(root_, S_IFDIR) && remove_file(root_, root_ / apply_journal);
}

bool CoreConfigFiles::create(std::string_view name, const nlohmann::json& config) const
{
    const auto directory = root_ / name;
    const auto path = directory / config_file;
    const auto contents = serialize_core_config(config);
    if (contents.size() > max_core_config_bytes || !prepare_root(root_)) {
        return false;
    }
    const bool new_directory = ::mkdir(directory.c_str(), 0700) == 0;
    if (!new_directory && (errno != EEXIST || !trusted_path(directory, S_IFDIR))) {
        return false;
    }
    const int file = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (file < 0) {
        if (new_directory) {
            ::rmdir(directory.c_str());
        }
        return false;
    }
    const bool saved = write_config(file, contents);
    ::close(file);
    if (!saved || !sync_directory(directory) || !sync_directory(root_)) {
        ::unlink(path.c_str());
        if (new_directory) {
            ::rmdir(directory.c_str());
        }
        return false;
    }
    return true;
}

bool CoreConfigFiles::remove(std::string_view name) const
{
    if (!trusted_path(root_, S_IFDIR)) {
        return errno == ENOENT;
    }
    const auto directory = root_ / name;
    if (!trusted_path(directory, S_IFDIR)) {
        return errno == ENOENT;
    }
    if (!remove_file(directory, directory / draft_file) || !remove_file(directory, directory / config_file)) {
        return false;
    }
    // Preserve auxiliary files an operator put next to the config.
    ::rmdir(directory.c_str());
    return true;
}

} // namespace wave
