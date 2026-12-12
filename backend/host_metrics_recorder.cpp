#include "host_metrics_recorder.h"

#include "host_metrics_sampling.h"
#include "linux_metrics.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace wave {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using Milliseconds = std::chrono::milliseconds;
using Time = std::chrono::sys_time<Milliseconds>;
using Day = std::chrono::sys_days;
using namespace std::chrono;
using namespace std::chrono_literals;

constexpr auto sample_interval = host_metrics_sample_interval;
constexpr auto election_retry = 5min;
constexpr auto fresh_for = 2s;
constexpr auto gap_threshold = 900ms;
constexpr std::size_t legacy_latest_capacity = 19;
constexpr std::size_t max_line = 4096;
constexpr std::size_t max_snapshot = 16 * 1024;

constexpr char lock_name[] = "metrics.lock";
constexpr char latest_name[] = "latest.json";
constexpr char pending_latest_name[] = ".latest.tmp";

constexpr std::array series_names{"cpu_percent", "memory_used_gib", "upload_rate", "download_rate"};
constexpr std::array history_names{"cpu_history", "memory_history", "upload_history", "download_history"};
constexpr std::array current_names{"name", "platform", "cpu_cores", "cpu_percent", "memory_used_gib",
                                   "memory_total_gib", "uptime_minutes", "upload_rate", "download_rate",
                                   "upload_total", "download_total"};

class File {
  public:
    explicit File(int fd = -1) : fd_(fd) {}
    ~File() { reset(); }
    File(File&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    File& operator=(File&& other) noexcept
    {
        if (this != &other) {
            reset();
            fd_ = std::exchange(other.fd_, -1);
        }
        return *this;
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    int get() const { return fd_; }
    explicit operator bool() const { return fd_ >= 0; }

    void reset()
    {
        if (fd_ >= 0) {
            ::close(std::exchange(fd_, -1));
        }
    }

  private:
    int fd_;
};

bool trusted_owner(const struct stat& info)
{
    return info.st_uid == ::geteuid() || info.st_uid == 0;
}

bool managed_install_directory(int directory)
{
    const File runtime(::openat(directory, ".wave-run", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    struct stat unit{};
    return runtime && ::fstatat(runtime.get(), "systemd-unit", &unit, AT_SYMLINK_NOFOLLOW) == 0 &&
           S_ISREG(unit.st_mode);
}

File open_directory(const fs::path& path, bool create, bool protect_managed_installs = false)
{
    if (!path.is_absolute() || path == path.root_path()) {
        errno = EINVAL;
        return File();
    }
    File directory(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!directory) {
        return File();
    }
    for (const auto& component : path.relative_path()) {
        if (component.empty() || component == "." || component == "..") {
            errno = EINVAL;
            return File();
        }
        File next(::openat(directory.get(), component.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (!next && create && errno == ENOENT) {
            if (::mkdirat(directory.get(), component.c_str(), 0700) != 0 && errno != EEXIST) {
                return File();
            }
            next = File(::openat(directory.get(), component.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        }
        struct stat info{};
        if (!next || ::fstat(next.get(), &info) != 0) {
            return File();
        }
        const bool sticky_parent = info.st_uid == 0 && (info.st_mode & S_ISVTX) && component != path.filename();
        if (!trusted_owner(info) || (!sticky_parent && (info.st_mode & (S_IWGRP | S_IWOTH)))) {
            errno = EACCES;
            return File();
        }
        // Legacy installations can occupy a shared storage path or one of its parents.
        if (protect_managed_installs && managed_install_directory(next.get())) {
            errno = EACCES;
            return File();
        }
        directory = std::move(next);
    }
    return directory;
}

File open_regular(int directory, const char* name, int flags)
{
    File file(::openat(directory, name, flags | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600));
    if (!file) {
        return File();
    }
    struct stat info{};
    if (::fstat(file.get(), &info) != 0) {
        return File();
    }
    if (!S_ISREG(info.st_mode) || !trusted_owner(info) || (info.st_mode & (S_IWGRP | S_IWOTH))) {
        errno = EACCES;
        return File();
    }
    return file;
}

std::optional<off_t> file_size(int fd)
{
    struct stat info{};
    if (::fstat(fd, &info) != 0 || info.st_size < 0) {
        return std::nullopt;
    }
    return info.st_size;
}

ssize_t read_at(int fd, char* buffer, std::size_t size, off_t offset)
{
    ssize_t count;
    do {
        count = ::pread(fd, buffer, size, offset);
    } while (count < 0 && errno == EINTR);
    return count;
}

bool write_all(int fd, std::string_view bytes)
{
    while (!bytes.empty()) {
        const auto written = ::write(fd, bytes.data(), bytes.size());
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            return false;
        }
        bytes.remove_prefix(static_cast<std::size_t>(written));
    }
    return true;
}

template <typename Visitor> bool visit_lines(int fd, off_t start, off_t end, Visitor&& visit)
{
    std::array<char, 32 * 1024> buffer;
    std::string line;
    bool too_long = false;
    auto line_start = start;
    for (auto offset = start; offset < end;) {
        const auto size = static_cast<std::size_t>(std::min<off_t>(end - offset, buffer.size()));
        const auto read = read_at(fd, buffer.data(), size, offset);
        if (read <= 0) {
            return read == 0;
        }
        std::string_view remaining(buffer.data(), static_cast<std::size_t>(read));
        while (!remaining.empty()) {
            const auto next = remaining.find('\n');
            const auto part = remaining.substr(0, next);
            too_long |= part.size() > max_line - line.size();
            if (!too_long) {
                line.append(part);
            }
            offset += static_cast<off_t>(part.size());
            if (next == remaining.npos) {
                break;
            }
            ++offset;
            if (!visit(too_long ? Json() : Json::parse(line, nullptr, false), line_start, offset)) {
                return true;
            }
            line.clear();
            too_long = false;
            line_start = offset;
            remaining.remove_prefix(next + 1);
        }
    }
    // A concurrent append or interrupted recorder can leave an incomplete final line.
    return true;
}

std::optional<off_t> repair_tail(int fd)
{
    auto end = file_size(fd);
    if (!end) {
        return std::nullopt;
    }
    std::array<char, 4096> buffer;
    for (auto cursor = *end; cursor > 0;) {
        const auto size = static_cast<std::size_t>(std::min<off_t>(cursor, buffer.size()));
        cursor -= static_cast<off_t>(size);
        if (read_at(fd, buffer.data(), size, cursor) != static_cast<ssize_t>(size)) {
            return std::nullopt;
        }
        const auto last = std::string_view(buffer.data(), size).rfind('\n');
        if (last != std::string_view::npos) {
            const auto complete = cursor + static_cast<off_t>(last) + 1;
            return complete == *end || ::ftruncate(fd, complete) == 0 ? std::optional(complete) : std::nullopt;
        }
    }
    return *end == 0 || ::ftruncate(fd, 0) == 0 ? std::optional<off_t>(0) : std::nullopt;
}

const Json& field(const Json& value, std::string_view key)
{
    static const Json missing;
    const auto item = value.find(key);
    return item == value.end() ? missing : *item;
}

std::optional<std::int64_t> integer(const Json& value)
{
    if (!value.is_number_integer() ||
        (value.is_number_unsigned() && value.get<std::uint64_t>() > std::numeric_limits<std::int64_t>::max())) {
        return std::nullopt;
    }
    return value.get<std::int64_t>();
}

std::optional<double> reading(const Json& value)
{
    if (value.is_number()) {
        const auto number = value.get<double>();
        if (std::isfinite(number) && number >= 0) {
            return number;
        }
    }
    return std::nullopt;
}

Time timestamp(std::int64_t millis) { return Time(Milliseconds(millis)); }
std::int64_t milliseconds_since_epoch(Time time) { return time.time_since_epoch().count(); }
std::int64_t steady_milliseconds() { return duration_cast<Milliseconds>(Clock::now().time_since_epoch()).count(); }

bool follows(std::int64_t first, std::int64_t second)
{
    return second > first && second - first <= gap_threshold.count();
}

std::string date_name(Day day)
{
    const year_month_day date(day);
    char formatted[11];
    if (std::snprintf(formatted, sizeof(formatted), "%04d-%02u-%02u", int(date.year()),
                      unsigned(date.month()), unsigned(date.day())) != 10) {
        return {};
    }
    return formatted;
}

std::string archive_name(Day day, bool minutes_file)
{
    return date_name(day) + (minutes_file ? ".minutes.ndjson" : ".ndjson");
}

struct Series {
    double minimum = 0;
    double maximum = 0;
    double sum = 0;
    std::uint64_t count = 0;

    void add(const Series& next)
    {
        if (next.count == 0) {
            return;
        }
        if (count == 0) {
            *this = next;
            return;
        }
        minimum = std::min(minimum, next.minimum);
        maximum = std::max(maximum, next.maximum);
        sum += next.sum;
        count += next.count;
    }

    Json json() const
    {
        if (count == 0) {
            return nullptr;
        }
        return {{"min", minimum}, {"max", maximum}, {"avg", sum / static_cast<double>(count)}, {"count", count}};
    }
};

struct Point {
    std::int64_t start = 0;
    std::int64_t end = 0;
    std::uint64_t count = 0;
    bool break_before = false;
    bool continuous = true;
    std::array<Series, series_names.size()> series;

    void add(const Point& next)
    {
        if (count == 0) {
            *this = next;
            return;
        }
        const bool first = next.start < start;
        continuous = continuous && next.continuous &&
                     (first ? !break_before && follows(next.end, start) : !next.break_before && follows(end, next.start));
        break_before = first ? next.break_before : break_before;
        start = std::min(start, next.start);
        end = std::max(end, next.end);
        count += next.count;
        for (std::size_t i = 0; i < series.size(); ++i) {
            series[i].add(next.series[i]);
        }
    }

    Json json() const
    {
        Json value{{"start_ms", start}, {"end_ms", end}, {"count", count},
                   {"break_before", break_before}, {"continuous", continuous}};
        for (std::size_t i = 0; i < series.size(); ++i) {
            value[series_names[i]] = series[i].json();
        }
        return value;
    }
};

std::optional<Point> raw_point(const Json& json, Day day)
{
    const auto time = integer(field(json, "time_ms"));
    if (!time || *time < 0 || floor<days>(timestamp(*time)) != day) {
        return std::nullopt;
    }
    Point point{.start = *time, .end = *time, .count = 1, .break_before = field(json, "break_before") == true};
    for (std::size_t i = 0; i < point.series.size(); ++i) {
        if (const auto value = reading(field(json, series_names[i]))) {
            point.series[i] = {*value, *value, *value, 1};
        }
    }
    return point;
}

struct Rollup {
    off_t begin;
    off_t end;
    Point point;
};

std::optional<Rollup> rollup_point(const Json& json, Day day, off_t raw_size)
{
    const auto begin = integer(field(json, "raw_begin"));
    const auto end = integer(field(json, "raw_end"));
    const auto start = integer(field(json, "start_ms"));
    const auto last = integer(field(json, "end_ms"));
    const auto count = integer(field(json, "count"));
    if (!begin || !end || *begin < 0 || *begin >= *end || *end > raw_size ||
        !start || !last || *start < 0 || *start > *last ||
        floor<days>(timestamp(*start)) != day || floor<minutes>(timestamp(*start)) != floor<minutes>(timestamp(*last)) ||
        !count || *count <= 0 || *count > *end - *begin ||
        !field(json, "break_before").is_boolean() || !field(json, "continuous").is_boolean()) {
        return std::nullopt;
    }
    Point point{.start = *start, .end = *last, .count = static_cast<std::uint64_t>(*count),
                .break_before = json.at("break_before").get<bool>(), .continuous = json.at("continuous").get<bool>()};
    for (std::size_t i = 0; i < point.series.size(); ++i) {
        const auto entry = json.find(series_names[i]);
        if (entry == json.end()) {
            return std::nullopt;
        }
        const auto& metric = *entry;
        if (metric.is_null()) {
            continue;
        }
        const auto minimum = reading(field(metric, "min"));
        const auto maximum = reading(field(metric, "max"));
        const auto sum = reading(field(metric, "sum"));
        const auto samples = integer(field(metric, "count"));
        if (!minimum || !maximum || !sum || *minimum > *maximum || !samples || *samples <= 0 ||
            *samples > *count) {
            return std::nullopt;
        }
        point.series[i] = {*minimum, *maximum, *sum, static_cast<std::uint64_t>(*samples)};
    }
    return Rollup{static_cast<off_t>(*begin), static_cast<off_t>(*end), std::move(point)};
}

bool prune_archive(int directory, Day oldest)
{
    const auto first = date_name(oldest);
    const int duplicate = ::openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (first.empty() || duplicate < 0) {
        return false;
    }
    auto* entries = ::fdopendir(duplicate);
    if (!entries) {
        ::close(duplicate);
        return false;
    }
    while (const auto* entry = ::readdir(entries)) {
        const std::string_view name(entry->d_name);
        const auto suffix = name.size() > 10 ? name.substr(10) : std::string_view{};
        if (suffix != ".ndjson" && suffix != ".minutes.ndjson") {
            continue;
        }
        const auto date = name.substr(0, 10);
        const auto numeric_parts = std::array{date.substr(0, 4), date.substr(5, 2), date.substr(8, 2)};
        if (date >= first || date[4] != '-' || date[7] != '-' ||
            !std::ranges::all_of(numeric_parts, [](std::string_view part) {
                return std::ranges::all_of(part, [](char c) { return c >= '0' && c <= '9'; });
            })) {
            continue;
        }
        const auto file = open_regular(directory, entry->d_name, O_RDONLY);
        if (file) {
            ::unlinkat(directory, entry->d_name, 0);
        }
    }
    ::closedir(entries);
    return true;
}

class ArchiveWriter {
  public:
    ArchiveWriter(const fs::path& path, bool protect_managed_installs)
        : path_(path), protect_managed_installs_(protect_managed_installs) {}
    ~ArchiveWriter() { close_day(); }

    bool append(const Json& row, Time time)
    {
        const auto day = floor<days>(time);
        if (!raw_ || day != day_) {
            if (!open_day(day)) {
                return false;
            }
        }
        const auto begin = raw_size_;
        if (!append_line(raw_.get(), raw_size_, row)) {
            close_day();
            return false;
        }
        add_raw(row, begin, raw_size_);
        return true;
    }

    void finish()
    {
        close_day();
        directory_.reset();
    }

  private:
    static bool append_line(int fd, off_t& offset, const Json& row)
    {
        const auto bytes = row.dump() + '\n';
        if (!write_all(fd, bytes)) {
            // The caller closes a failed stream. Its next writer repairs any incomplete line before appending.
            return false;
        }
        offset += static_cast<off_t>(bytes.size());
        return true;
    }

    bool open_day(Day day)
    {
        close_day();
        if (!directory_) {
            directory_ = open_directory(path_, true, protect_managed_installs_);
        }
        if (!directory_) {
            return false;
        }
        prune_archive(directory_.get(), floor<days>(floor<Milliseconds>(system_clock::now()) -
                                                     HostMetricsRange::retention));
        raw_ = open_regular(directory_.get(), archive_name(day, false).c_str(), O_RDWR | O_APPEND | O_CREAT);
        const auto raw_size = raw_ ? repair_tail(raw_.get()) : std::nullopt;
        if (!raw_size) {
            raw_.reset();
            return false;
        }
        day_ = day;
        raw_size_ = *raw_size;
        index_ = open_regular(directory_.get(), archive_name(day, true).c_str(), O_RDWR | O_APPEND | O_CREAT);
        if (index_) {
            recover_index();
        }
        // Persist creation of this day's archive names separately from later sample data.
        ::fsync(directory_.get());
        return true;
    }

    void recover_index()
    {
        auto size = repair_tail(index_.get());
        if (!size) {
            index_.reset();
            return;
        }
        off_t covered = 0;
        index_size_ = 0;
        const auto valid = visit_lines(index_.get(), 0, *size, [&](const Json& row, off_t, off_t end) {
            const auto entry = rollup_point(row, day_, raw_size_);
            if (!entry || entry->begin < covered) {
                return false;
            }
            covered = entry->end;
            index_size_ = end;
            return true;
        });
        if (!valid || (index_size_ != *size && ::ftruncate(index_.get(), index_size_) != 0) ||
            !visit_lines(raw_.get(), covered, raw_size_, [&](const Json& row, off_t begin, off_t end) {
                add_raw(row, begin, end);
                return static_cast<bool>(index_);
            })) {
            index_.reset();
        }
    }

    void add_raw(const Json& row, off_t begin, off_t end)
    {
        if (!index_) {
            return;
        }
        const auto point = raw_point(row, day_);
        if (!point) {
            return;
        }
        const auto minute = floor<minutes>(timestamp(point->start));
        if (pending_.count && minute != pending_minute_) {
            flush_rollup();
        }
        if (!pending_.count) {
            pending_begin_ = begin;
            pending_minute_ = minute;
        }
        pending_.add(*point);
        pending_end_ = end;
    }

    void flush_rollup()
    {
        if (index_ && pending_.count) {
            auto row = pending_.json();
            row["raw_begin"] = pending_begin_;
            row["raw_end"] = pending_end_;
            for (std::size_t i = 0; i < pending_.series.size(); ++i) {
                if (pending_.series[i].count) {
                    row[series_names[i]]["sum"] = pending_.series[i].sum;
                }
            }
            // Persist raw rows before publishing a rollup that references their offsets.
            if (::fdatasync(raw_.get()) != 0 || !append_line(index_.get(), index_size_, row) ||
                ::fdatasync(index_.get()) != 0) {
                index_.reset();
            }
        }
        pending_ = {};
    }

    void close_day()
    {
        flush_rollup();
        if (raw_) {
            ::fdatasync(raw_.get());
        }
        raw_.reset();
        index_.reset();
    }

    fs::path path_;
    bool protect_managed_installs_;
    File directory_;
    File raw_;
    File index_;
    Day day_;
    off_t raw_size_ = 0;
    off_t index_size_ = 0;
    Point pending_;
    sys_time<minutes> pending_minute_;
    off_t pending_begin_ = 0;
    off_t pending_end_ = 0;
};

struct Buckets {
    static constexpr auto minute_ms = duration_cast<Milliseconds>(minutes{1}).count();

    explicit Buckets(HostMetricsRange request)
        : first(milliseconds_since_epoch(request.from)), last(milliseconds_since_epoch(request.to)),
          raw_only(request.raw_only),
          raw(raw_only || last - first <= static_cast<std::int64_t>(request.buckets) * sample_interval.count()),
          resolution(std::max(sample_interval.count(),
                              (last - first + static_cast<std::int64_t>(request.buckets) - 1) /
                                  static_cast<std::int64_t>(request.buckets))),
          first_minute(first / minute_ms),
          minute_count(resolution >= minute_ms ? (last - 1) / minute_ms - first_minute + 1 : 0),
          groups(request.buckets) {}

    std::size_t index(std::int64_t time) const
    {
        if (minute_count) {
            // Distribute whole UTC minutes so only the request edges can split an indexed minute.
            const auto minute = static_cast<std::size_t>(time / minute_ms - first_minute);
            return minute * groups.size() / static_cast<std::size_t>(minute_count);
        }
        return static_cast<std::size_t>((time - first) / resolution);
    }

    void add(const Point& point)
    {
        if (!raw_only) {
            groups[index(point.start)].add(point);
        }
        if (!raw) {
            return;
        }
        if (samples.size() < groups.size()) {
            samples.push_back(point);
        } else if (raw_only) {
            raw_limit_exceeded = true;
        } else {
            raw = false;
            samples.clear();
        }
    }

    Json json()
    {
        auto points = Json::array();
        auto& source = raw ? samples : groups;
        if (raw) {
            std::stable_sort(source.begin(), source.end(), [](const Point& a, const Point& b) {
                return a.start < b.start;
            });
        }
        std::optional<std::int64_t> previous;
        for (auto& point : source) {
            if (point.count) {
                point.break_before |= previous && !follows(*previous, point.start);
                points.push_back(point.json());
                previous = point.end;
            }
        }
        const auto count = static_cast<std::int64_t>(groups.size());
        const auto width = minute_count ? (minute_count + count - 1) / count * minute_ms : resolution;
        return {{"from_ms", first}, {"to_ms", last}, {"resolution_ms", raw ? sample_interval.count() : width},
                {"points", std::move(points)}};
    }

    std::int64_t first;
    std::int64_t last;
    bool raw_only;
    bool raw;
    bool raw_limit_exceeded = false;
    std::int64_t resolution;
    std::int64_t first_minute;
    std::int64_t minute_count;
    std::vector<Point> groups;
    std::vector<Point> samples;
};

bool read_day(int directory, Day day, std::int64_t from, std::int64_t to, Buckets& buckets)
{
    const auto raw = open_regular(directory, archive_name(day, false).c_str(), O_RDONLY);
    if (!raw) {
        return errno == ENOENT;
    }
    const auto raw_size = file_size(raw.get());
    if (!raw_size) {
        return false;
    }
    const auto read_raw = [&](off_t begin, off_t end) {
        return visit_lines(raw.get(), begin, end, [&](const Json& row, off_t, off_t) {
            if (const auto point = raw_point(row, day); point && point->start >= from && point->start < to) {
                buckets.add(*point);
            }
            return !buckets.raw_limit_exceeded;
        });
    };
    off_t covered = 0;
    {
        const auto index = open_regular(directory, archive_name(day, true).c_str(), O_RDONLY);
        const auto size = index ? file_size(index.get()) : std::nullopt;
        bool raw_ok = true;
        if (size && !visit_lines(index.get(), 0, *size, [&](const Json& row, off_t, off_t) {
                const auto indexed = rollup_point(row, day, *raw_size);
                if (!indexed || indexed->begin < covered) {
                    return true;
                }
                const auto& point = indexed->point;
                if (covered < indexed->begin && !read_raw(covered, indexed->begin)) {
                    raw_ok = false;
                    return false;
                }
                if (buckets.raw_limit_exceeded) {
                    return false;
                }
                covered = indexed->end;
                if (point.end < from || point.start >= to) {
                    return true;
                }
                if (!buckets.raw && point.start >= from && point.end < to &&
                    buckets.index(point.start) == buckets.index(point.end)) {
                    buckets.add(point);
                    return true;
                }
                raw_ok = read_raw(indexed->begin, indexed->end);
                return raw_ok && !buckets.raw_limit_exceeded;
            })) {
            return false;
        }
        if (!raw_ok) {
            return false;
        }
    }
    return buckets.raw_limit_exceeded || read_raw(covered, *raw_size);
}

HostMetricsHistoryResult read_range(const fs::path& archive, HostMetricsRange request)
{
    if (request.from < Time() || request.to <= request.from ||
        request.to - request.from > HostMetricsRange::retention ||
        (request.raw_only && request.to - request.from > HostMetricsRange::max_raw_duration) ||
        request.buckets == 0 || request.buckets > HostMetricsRange::max_buckets) {
        return {nullptr, "Choose a range up to 30 days and between 1 and 1200 buckets."};
    }
    Buckets buckets(request);
    const auto now = floor<Milliseconds>(system_clock::now());
    const auto first = std::max(request.from, now - HostMetricsRange::retention);
    const auto last = std::min(request.to, now + 1ms);
    if (first >= last) {
        return {buckets.json(), {}};
    }
    const auto directory = open_directory(archive, false);
    if (!directory) {
        return errno == ENOENT ? HostMetricsHistoryResult{buckets.json(), {}} :
                                 HostMetricsHistoryResult{nullptr, "The host metrics archive could not be opened safely."};
    }
    for (auto day = floor<days>(first); day <= floor<days>(last - 1ms); day += days(1)) {
        if (!read_day(directory.get(), day, milliseconds_since_epoch(first), milliseconds_since_epoch(last), buckets)) {
            return {nullptr, "Could not read the recorded host metrics."};
        }
        if (buckets.raw_limit_exceeded) {
            return {nullptr, {}, true};
        }
    }
    return {buckets.json(), {}};
}

Json empty_metrics()
{
    auto metrics = Json::object();
    for (const auto name : current_names) {
        metrics[name] = nullptr;
    }
    for (const auto name : history_names) {
        metrics[name] = Json::array();
    }
    metrics["history_times_ms"] = Json::array();
    metrics["history_breaks"] = Json::array();
    metrics["metrics_recording"] = false;
    metrics["metrics_last_recorded_ms"] = nullptr;
    return metrics;
}

void push_history(Json& values, Json value)
{
    if (values.size() == host_metrics_live_capacity) {
        values.erase(values.begin());
    }
    values.push_back(std::move(value));
}

Json collect(LinuxMetrics& source, Json& view, Time time, bool first)
{
    Json sample = Json::object();
    source.sample(sample);
    const auto millis = milliseconds_since_epoch(time);
    const auto& times = view.at("history_times_ms");
    const auto before = times.empty() ? std::nullopt : integer(times.back());
    const bool separated = first || !before || !follows(*before, millis);
    Json row{{"time_ms", millis}, {"break_before", separated}};
    for (const auto name : current_names) {
        view[name] = sample.at(name);
    }
    for (std::size_t i = 0; i < series_names.size(); ++i) {
        const auto name = series_names[i];
        row[name] = view.at(name);
        push_history(view[history_names[i]], view.at(name));
    }
    push_history(view["history_times_ms"], millis);
    push_history(view["history_breaks"], separated);
    view["metrics_last_sample_ms"] = millis;
    return row;
}

std::optional<Json> safe_latest_metrics(const Json& metrics, std::size_t capacity)
{
    const auto& times = field(metrics, "history_times_ms");
    const auto& breaks = field(metrics, "history_breaks");
    const auto epoch_time = [](const Json& value) {
        const auto time = integer(value);
        return time && *time >= 0;
    };
    if (!metrics.is_object() || !times.is_array() || !breaks.is_array() || times.size() != breaks.size() ||
        times.size() > capacity ||
        !std::ranges::all_of(times, epoch_time) ||
        !std::ranges::all_of(breaks, [](const Json& item) { return item.is_boolean(); }) ||
        !std::ranges::all_of(history_names, [&](const char* key) {
            const auto& values = field(metrics, key);
            return values.is_array() && values.size() == times.size();
        }) ||
        !std::ranges::all_of(current_names, [&](const char* key) { return metrics.contains(key); })) {
        return std::nullopt;
    }
    auto safe = empty_metrics();
    for (const auto name : current_names) {
        safe[name] = metrics.at(name);
    }
    for (const auto name : history_names) {
        safe[name] = metrics.at(name);
    }
    safe["history_times_ms"] = times;
    safe["history_breaks"] = breaks;
    safe["metrics_recording"] = field(metrics, "metrics_recording") == true;
    if (epoch_time(field(metrics, "metrics_last_sample_ms"))) {
        safe["metrics_last_sample_ms"] = metrics.at("metrics_last_sample_ms");
    }
    if (epoch_time(field(metrics, "metrics_last_recorded_ms"))) {
        safe["metrics_last_recorded_ms"] = metrics.at("metrics_last_recorded_ms");
    }
    return safe;
}

std::optional<Json> read_latest(int directory)
{
    const auto file = open_regular(directory, latest_name, O_RDONLY);
    if (!file) {
        return std::nullopt;
    }
    const auto size = file_size(file.get());
    if (!size || *size <= 0 || *size > static_cast<off_t>(max_snapshot)) {
        return std::nullopt;
    }
    std::string bytes(static_cast<std::size_t>(*size), '\0');
    if (read_at(file.get(), bytes.data(), bytes.size(), 0) != *size) {
        return std::nullopt;
    }
    auto package = Json::parse(bytes, nullptr, false);
    if (field(package, "version") != 1 || !integer(field(package, "steady_ms"))) {
        return std::nullopt;
    }
    const auto& live = field(package, "live_metrics");
    auto metrics = field(live, "history_times_ms").size() > legacy_latest_capacity
                       ? safe_latest_metrics(live, host_metrics_live_capacity)
                       : std::nullopt;
    if (!metrics) {
        metrics = safe_latest_metrics(field(package, "metrics"), legacy_latest_capacity);
    }
    if (!metrics) {
        return std::nullopt;
    }
    return Json{{"steady_ms", package.at("steady_ms")}, {"metrics", std::move(*metrics)}};
}

bool publish_latest(int directory, const Json& metrics)
{
    // One lock owner writes the temporary name. It can replace an interrupted writer's temp file.
    ::unlinkat(directory, pending_latest_name, 0);
    const auto pending = open_regular(directory, pending_latest_name, O_WRONLY | O_CREAT | O_EXCL);
    if (!pending) {
        return false;
    }
    Json package{{"version", 1}, {"steady_ms", steady_milliseconds()}, {"metrics", metrics}};
    const auto count = metrics.at("history_times_ms").size();
    if (count > legacy_latest_capacity) {
        // Older readers reject histories longer than 19 samples in the version 1 metrics field.
        package["live_metrics"] = metrics;
        auto& legacy = package.at("metrics");
        const auto trim = [&](const char* name) {
            auto& history = legacy.at(name);
            history.erase(history.begin(), history.begin() + (count - legacy_latest_capacity));
        };
        trim("history_times_ms");
        trim("history_breaks");
        for (const auto name : history_names) {
            trim(name);
        }
    }
    const auto bytes = package.dump();
    if (!write_all(pending.get(), bytes) || ::renameat(directory, pending_latest_name, directory, latest_name) != 0) {
        ::unlinkat(directory, pending_latest_name, 0);
        return false;
    }
    return true;
}

bool fresh_latest(const Json& latest)
{
    const auto sampled = latest.at("steady_ms").get<std::int64_t>();
    const auto now = steady_milliseconds();
    return sampled >= 0 && sampled <= now && now - sampled <= duration_cast<Milliseconds>(fresh_for).count();
}

} // namespace

HostMetricsPaths default_host_metrics_paths()
{
    if (::geteuid() == 0) {
        return {"/run/wave", "/var/lib/wave/metrics", true};
    }

    const auto environment_path = [](const char* name) {
        const auto* value = std::getenv(name);
        fs::path path = value ? value : "";
        return path.is_absolute() ? path.lexically_normal() : fs::path{};
    };
    auto state = environment_path("XDG_STATE_HOME");
    if (state.empty()) {
        const auto home = environment_path("HOME");
        if (home.empty()) {
            return {};
        }
        state = home / ".local" / "state";
    }
    state /= "wave";
    // Processes sharing an archive must coordinate even when their login environments differ.
    return {state / "run", state / "metrics"};
}

struct HostMetricsRecorder::Impl {
    explicit Impl(HostMetricsPaths settings)
        : paths(std::move(settings)), worker([this](std::stop_token stop) { run(stop); }) {}

    void set(Json data)
    {
        std::lock_guard lock(snapshot_mutex);
        snapshot = std::move(data);
    }

    void run(std::stop_token stop)
    {
        File runtime;
        File leadership;
        LinuxMetrics source;
        LinuxMetrics local_source;
        ArchiveWriter archive(paths.archive_dir, paths.protect_managed_installs);
        auto own_view = empty_metrics();
        auto reader_view = empty_metrics();
        auto next_attempt = Clock::time_point::min();
        auto next_sample = Clock::now();
        bool first = true;
        bool local_first = true;
        bool archive_gap = false;
        bool following = false;
        std::mutex wait_mutex;
        std::condition_variable_any timer;
        std::unique_lock lock(wait_mutex);

        while (!stop.stop_requested()) {
            const auto now = Clock::now();
            if (!leadership && now >= next_attempt) {
                following = false;
                if (!runtime) {
                    runtime = open_directory(paths.runtime_dir, true, paths.protect_managed_installs);
                }
                if (runtime) {
                    if (auto contender = open_regular(runtime.get(), lock_name, O_RDWR | O_CREAT)) {
                        if (::flock(contender.get(), LOCK_EX | LOCK_NB) == 0) {
                            leadership = std::move(contender);
                            if (auto latest = read_latest(runtime.get())) {
                                own_view = std::move(latest->at("metrics"));
                            }
                        } else {
                            following = errno == EWOULDBLOCK;
                        }
                    }
                }
                next_attempt = now + election_retry;
            }
            const auto time = floor<Milliseconds>(system_clock::now());
            if (leadership) {
                auto row = collect(source, own_view, time, std::exchange(first, false));
                if (archive_gap) {
                    row["break_before"] = true;
                }
                const bool saved = archive.append(row, time);
                archive_gap = !saved;
                own_view["metrics_recording"] = saved;
                if (saved) {
                    own_view["metrics_last_recorded_ms"] = milliseconds_since_epoch(time);
                }
                publish_latest(runtime.get(), own_view);
                set(own_view);
            } else {
                auto latest = following ? read_latest(runtime.get()) : std::nullopt;
                if (latest && fresh_latest(*latest)) {
                    reader_view = std::move(latest->at("metrics"));
                    local_first = true;
                } else {
                    if (local_first) {
                        local_source = LinuxMetrics{};
                        if (latest) {
                            reader_view = std::move(latest->at("metrics"));
                        }
                    }
                    reader_view["metrics_recording"] = false;
                    collect(local_source, reader_view, time, std::exchange(local_first, false));
                }
                set(reader_view);
            }

            next_sample += sample_interval;
            if (next_sample <= Clock::now()) {
                next_sample = Clock::now() + sample_interval;
            }
            timer.wait_until(lock, stop, next_sample, [] { return false; });
        }
        archive.finish();
    }

    const HostMetricsPaths paths;
    mutable std::mutex snapshot_mutex;
    Json snapshot = empty_metrics();
    std::jthread worker;
};

HostMetricsRecorder::HostMetricsRecorder(HostMetricsPaths paths) : impl_(std::make_unique<Impl>(std::move(paths))) {}
HostMetricsRecorder::~HostMetricsRecorder() = default;

void HostMetricsRecorder::update(Json& server) const
{
    std::lock_guard lock(impl_->snapshot_mutex);
    server.update(impl_->snapshot);
}

void HostMetricsRecorder::release()
{
    impl_->worker.request_stop();
    if (impl_->worker.joinable()) {
        impl_->worker.join();
    }
}

HostMetricsHistoryResult HostMetricsRecorder::range(HostMetricsRange request) const
{
    return read_range(impl_->paths.archive_dir, request);
}

} // namespace wave
