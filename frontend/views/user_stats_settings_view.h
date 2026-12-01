#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string_view>

namespace wave {

class PreviewSession;

struct UserStatsSettings {
    std::map<int, std::optional<std::uint64_t>> requests;
    float left = 0;
    float top = 0;
    float width = 0;
    float height = 0;
    bool active = false;
    bool drawn = false;
};

void render_user_stats_settings(UserStatsSettings& state);
void finish_user_stats_settings_frame(UserStatsSettings& state, PreviewSession& session, bool covered = false);
void close_user_stats_settings(UserStatsSettings& state, PreviewSession& session);
bool request_user_stats_settings(UserStatsSettings& state, PreviewSession& session, int id, std::string_view json);
void abandon_user_stats_request(UserStatsSettings& state, PreviewSession& session, int id);

} // namespace wave
