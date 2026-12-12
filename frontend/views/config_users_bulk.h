#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wave {

class PreviewSession;
struct ConfigUsersState;
struct UsersRoster;

struct UserBulkState {
    static constexpr std::size_t limit = 500;
    enum class Stage {
        closed,
        preview,
        reading,
        writing,
        finished
    };

    struct Entry {
        std::string id;
        std::string name;
        std::string_view outcome;
    };

    Stage stage = Stage::closed;
    bool enabled = false;
    bool stop = false;
    std::vector<Entry> rows;
    std::size_t next = 0;
    std::optional<std::uint64_t> request;
    std::string target;
    std::string notice;

    bool open() const
    {
        return stage != Stage::closed;
    }
};

bool render_bulk_actions(ConfigUsersState& state, PreviewSession& session, const UsersRoster* roster);
std::string describe_bulk_actions(const ConfigUsersState& state);
void cancel_bulk_actions(ConfigUsersState& state, PreviewSession& session);

} // namespace wave
