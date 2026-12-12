#include "json_recovery.h"

#include <nlohmann/json.hpp>

#include <cerrno>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace wave::json_storage {
namespace fs = std::filesystem;

bool has_syntax_error(std::string_view contents)
{
    // Called only for a rejected document. Distinguish broken syntax from
    // well-formed JSON outside Wave's supported numeric range or structure.
    // The parser can treat an embedded raw NUL as EOF.
    if (contents.find('\0') != contents.npos) {
        return true;
    }
    try {
        const auto parsed = nlohmann::json::parse(contents);
        return false;
    } catch (const nlohmann::json::parse_error&) {
        return true;
    } catch (const nlohmann::json::exception&) {
        return false;
    }
}

bool write_and_sync(int fd, std::string_view remaining)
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
                      bool require_directory_sync)
{
    auto pending = (directory / ".config-XXXXXX").string();
    const int file = ::mkostemp(pending.data(), O_CLOEXEC);
    if (file < 0) {
        return false;
    }
    const bool written = ::fchmod(file, 0600) == 0 && write_and_sync(file, contents);
    const bool saved = ::close(file) == 0 && written;
    if (!saved || ::rename(pending.c_str(), path.c_str()) != 0) {
        ::unlink(pending.c_str());
        return false;
    }
    // Once renamed, readers can see the new record.
    return sync_directory(directory) || !require_directory_sync;
}

bool archive_corrupt(const fs::path& primary, std::string_view contents)
{
    auto name = primary.string() + ".corrupt-XXXXXX";
    const int file = ::mkostemp(name.data(), O_CLOEXEC);
    if (file < 0) {
        return false;
    }
    const bool saved = ::fchmod(file, 0600) == 0 && write_and_sync(file, contents);
    if (::close(file) != 0 || !saved) {
        ::unlink(name.c_str());
        return false;
    }
    std::cerr << "Wave preserved malformed JSON in " << name << ".\n";
    return sync_directory(primary.parent_path());
}

namespace {

bool private_copy(const struct stat& info)
{
    return S_ISREG(info.st_mode) && info.st_nlink == 1 && info.st_uid == ::geteuid() &&
           (info.st_mode & 07777) == 0600;
}

bool usable(const fs::path& path)
{
    struct stat info{};
    return ::lstat(path.c_str(), &info) == 0 ? private_copy(info) : errno == ENOENT;
}

bool absent(const fs::path& path)
{
    struct stat info{};
    return ::lstat(path.c_str(), &info) != 0 && errno == ENOENT;
}

std::optional<std::string> read_json_bytes(const fs::path& path, std::size_t limit, std::string& error,
                                           std::string_view too_large, bool recovery)
{
    const int file = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (file < 0) {
        if (!recovery || errno != ENOENT) {
            error = recovery ? "Wave requires a private regular JSON recovery file." : "Could not open the config file.";
        }
        return std::nullopt;
    }
    struct stat info{};
    if (::fstat(file, &info) != 0 || !S_ISREG(info.st_mode) || (info.st_mode & (S_IWGRP | S_IWOTH)) ||
        (info.st_uid != ::geteuid() && info.st_uid != 0) || (recovery && !private_copy(info))) {
        ::close(file);
        error = recovery ? "Wave requires a private regular JSON recovery file." : "The config file is unsafe.";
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
            error = "Could not read the JSON file.";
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
    if (::close(file) != 0) {
        error = "Could not close the JSON file.";
    }
    return error.empty() ? std::optional(std::move(contents)) : std::nullopt;
}

} // namespace

std::optional<std::string> read_file(const fs::path& path, std::size_t limit, std::string& error,
                                     std::string_view too_large)
{
    return read_json_bytes(path, limit, error, too_large, false);
}

RecoveryCopy::RecoveryCopy(const fs::path& path)
    : directory_(path.parent_path()), path_(path), pending_(path.string() + ".pending")
{
}

bool RecoveryCopy::stage(std::string_view contents) const
{
    // Make the pending file durable before replacing the primary. Its presence
    // disqualifies both copies from recovery until a valid primary is observed.
    return usable(path_) && usable(pending_) && write_atomically(directory_, pending_, contents, true);
}

void RecoveryCopy::publish() const
{
    // The primary is already committed. Never report a failed transaction now.
    if (::rename(pending_.c_str(), path_.c_str()) != 0 || !sync_directory(directory_)) {
        std::cerr << "Wave could not finish publishing the recovery file " << path_ << ".\n";
    }
}

bool RecoveryCopy::refresh(std::string_view primary) const
{
    struct stat info{};
    if (absent(pending_) && ::lstat(path_.c_str(), &info) == 0 && private_copy(info) &&
        static_cast<std::size_t>(info.st_size) == primary.size() && read(primary.size()) == primary) {
        return true;
    }
    if (!stage(primary)) {
        return false;
    }
    publish();
    return true;
}

std::optional<std::string> RecoveryCopy::read(std::size_t limit) const
{
    if (!absent(pending_)) {
        throw std::runtime_error("Wave cannot recover JSON after an interrupted write without a valid primary.");
    }
    std::string error;
    auto bytes = read_json_bytes(path_, limit, error, "The JSON recovery file is too large.", true);
    if (!error.empty()) {
        throw std::runtime_error(error);
    }
    return bytes;
}

bool RecoveryCopy::remove() const
{
    return usable(path_) && usable(pending_) &&
           (::unlink(path_.c_str()) == 0 || errno == ENOENT) &&
           (::unlink(pending_.c_str()) == 0 || errno == ENOENT) && sync_directory(directory_);
}

} // namespace wave::json_storage
