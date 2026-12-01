#include "user_stats_settings_view.h"

#include "preview_session.h"
#include "view_helpers.h"

#include <emscripten.h>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <utility>

namespace wave {
namespace {

EM_JS(void, update_user_stats_form,
      (bool active, bool covered, int connection, float left, float top, float width, float height), {
    Module['updateUserStatsForm'](!!active, !!covered, connection, left, top, width, height);
});

EM_JS(void, deliver_user_stats_reply, (int id, bool ok, const char* message, const char* result), {
    Module['deliverUserStatsReply'](id, !!ok, UTF8ToString(message), JSON.parse(UTF8ToString(result)));
});

} // namespace

void render_user_stats_settings(UserStatsSettings& state)
{
    const auto position = ImGui::GetCursorScreenPos();
    const auto available = ImGui::GetContentRegionAvail();
    state.left = position.x;
    state.top = position.y;
    state.width = available.x;
    state.height = available.y;
    state.drawn = available.x > 0 && available.y > 0;
}

void close_user_stats_settings(UserStatsSettings& state, PreviewSession& session)
{
    if (!std::exchange(state.active, false)) {
        return;
    }
    for (auto& [_, request] : state.requests) {
        session.abandon(request);
    }
    state.requests.clear();
    update_user_stats_form(false, false, 0, 0, 0, 0, 0);
}

void finish_user_stats_settings_frame(UserStatsSettings& state, PreviewSession& session, bool covered)
{
    if (!std::exchange(state.drawn, false)) {
        close_user_stats_settings(state, session);
        return;
    }
    state.active = true;
    const int connection = session.ready() ? 1 : session.status() == PreviewStatus::unavailable ? -1 : 0;
    update_user_stats_form(true, covered, connection, state.left, state.top, state.width, state.height);
    for (auto entry = state.requests.begin(); entry != state.requests.end();) {
        auto reply = session.take_reply(entry->second);
        if (!reply) {
            ++entry;
            continue;
        }
        const int id = entry->first;
        entry = state.requests.erase(entry);
        auto payload = reply->result.dump();
        deliver_user_stats_reply(id, reply->ok(), reply->message.c_str(), payload.c_str());
        if (auto link = reply->result.find("link"); link != reply->result.end() && link->is_string()) {
            std::ranges::fill(link->get_ref<std::string&>(), '\0');
            std::ranges::fill(payload, '\0');
        }
    }
}

bool request_user_stats_settings(UserStatsSettings& state, PreviewSession& session, int id, std::string_view text)
{
    if (!state.active || state.requests.size() >= 4 || state.requests.contains(id) || text.size() > 2048) {
        return false;
    }
    constexpr std::array<std::string_view, 7> actions{
        "user_stats_list", "user_stats_set_path", "user_stats_users", "user_stats_confirm_link",
        "user_stats_issue_link", "user_stats_grants", "user_stats_revoke_link",
    };
    auto request = nlohmann::json::parse(text, nullptr, false);
    const auto action = view::string_field(request, "action");
    if (action == "reconnect" && session.status() == PreviewStatus::unavailable) {
        session.start(true);
        return true;
    }
    if (std::ranges::find(actions, action) == actions.end()) {
        return false;
    }
    const auto sent = session.submit(std::move(request), 10000);
    if (!sent) {
        return false;
    }
    state.requests.emplace(id, sent);
    return true;
}

void abandon_user_stats_request(UserStatsSettings& state, PreviewSession& session, int id)
{
    if (const auto request = state.requests.find(id); request != state.requests.end()) {
        session.abandon(request->second);
        state.requests.erase(request);
    }
}

} // namespace wave
