#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace wave::json_storage {

std::optional<std::string> read_file(const std::filesystem::path& path, std::size_t limit, std::string& error,
                                     std::string_view too_large = "The config file exceeds Wave's size limit.");
bool write_and_sync(int fd, std::string_view contents);
bool sync_directory(const std::filesystem::path& directory);
bool write_atomically(const std::filesystem::path& directory, const std::filesystem::path& path,
                      std::string_view contents, bool require_directory_sync = false);
bool archive_corrupt(const std::filesystem::path& primary, std::string_view contents);
bool has_syntax_error(std::string_view contents);

// A mirror of the most recently committed file. Falling back one revision can
// revive revoked panel access or re-enable a disabled service.
class RecoveryCopy {
  public:
    explicit RecoveryCopy(const std::filesystem::path& path);

    bool stage(std::string_view contents) const;
    void publish() const;
    bool refresh(std::string_view primary) const;
    std::optional<std::string> read(std::size_t limit) const;
    bool remove() const;

  private:
    std::filesystem::path directory_;
    std::filesystem::path path_;
    std::filesystem::path pending_;
};

} // namespace wave::json_storage
