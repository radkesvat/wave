#include "config_users_bulk.h"

#include "config_users_view.h"
#include "view_helpers.h"

#include <algorithm>
#include <format>

namespace wave {
namespace {

using Stage = UserBulkState::Stage;
using Source = ConfigUsersState::Source;
using theme::Color;
using view::Json;

bool bulk_button(const char* label, bool disabled = false)
{
    ImGui::BeginDisabled(disabled);
    const bool pressed = theme::button(label);
    const bool activated = node_stats_control("button", label);
    ImGui::EndDisabled();
    return !disabled && (pressed || activated);
}

bool can_apply(const ConfigUsersState& state, const PreviewSession& session, const UsersRoster* roster)
{
    if (!session.ready() || !session.document_visible() || !roster || !roster->fresh || !roster->sequence ||
        state.run_id.empty() || !state.binding_error.empty() || state.mutation_request ||
        state.detail_request || state.mutation_uncertain) {
        return false;
    }
    if (state.source == Source::offline) {
        return state.editable;
    }
    return state.source == Source::live &&
           std::ranges::find(state.grants, "get-user") != state.grants.end() &&
           std::ranges::find(state.grants, "update-user") != state.grants.end();
}

void preview(ConfigUsersState& state, const PreviewSession& session, const UsersRoster& roster, bool enabled)
{
    auto& bulk = state.bulk;
    bulk.stage = Stage::preview;
    bulk.enabled = enabled;
    const auto& core = view::field(view::field(session.data(), "server"), "core");
    const auto& configs = view::array_field(core, "configs");
    const auto current = std::ranges::find_if(
        configs, [&](const Json& config) { return view::field(config, "id") == state.config_id; });
    const auto name = current == configs.end() ? std::string_view{} : view::config_display_name(*current);
    bulk.target = std::format("{} (config {}) / {} · {}", name, state.config_id, state.node,
                              state.source == Source::live ? "Running core" : "Saved database");
    for (const auto id : state.selected_ids) {
        const auto row = roster.baseline.find(id);
        if (row == roster.baseline.end()) {
            bulk.rows.push_back({std::to_string(id), {}, "Missing"});
            continue;
        }
        const auto& user = row->second;
        bulk.rows.push_back({std::to_string(id), user.name,
                             user.enabled == enabled ? "Unchanged"
                             : user.limited_detail   ? "Too large"
                                                     : ""});
    }
}

Json request_for(const ConfigUsersState& state, const char* action)
{
    return {{"action", action},
            {"config_id", state.config_id},
            {"node", state.node},
            {"source", state.source == Source::live ? "live" : "offline"},
            {"run_id", state.run_id}};
}

void finish(UserBulkState& bulk, std::string_view pending, std::string notice = {})
{
    bulk.stage = Stage::finished;
    bulk.notice = std::move(notice);
    for (auto& row : bulk.rows) {
        if (row.outcome.empty()) {
            row.outcome = pending;
        }
    }
}

void save_batch(ConfigUsersState& state, PreviewSession& session)
{
    auto& bulk = state.bulk;
    auto request = request_for(state, "set_config_users_enabled");
    request["enabled"] = bulk.enabled;
    request["roster"] = true;
    for (const auto& row : bulk.rows) {
        if (row.outcome.empty()) {
            request["user_ids"].push_back(row.id);
        }
    }
    bulk.stage = Stage::writing;
    bulk.request = session.submit(std::move(request), 30000);
    if (!bulk.request) {
        finish(bulk, "Not sent", "The connection is unavailable.");
    }
}

void saved_result(UserBulkState& bulk, const PreviewReply& reply)
{
    if (!reply.ok()) {
        finish(bulk, reply.status == PreviewReply::Status::rejected ? "Rejected" : "Unknown", reply.message);
        return;
    }
    const auto& outcomes = view::array_field(reply.result, "outcomes");
    auto result = outcomes.begin();
    for (auto& row : bulk.rows) {
        if (!row.outcome.empty()) {
            continue;
        }
        if (result == outcomes.end() || view::string_field(*result, "user_id") != row.id) {
            break;
        }
        const auto outcome = view::string_field(*result++, "outcome");
        row.outcome = outcome == "applied"     ? "Applied"
                      : outcome == "unchanged" ? "Unchanged"
                      : outcome == "missing"   ? "Missing"
                      : outcome == "too_large" ? "Too large"
                                               : "Unknown";
    }
    finish(bulk, "Unknown");
}

// WaterWall tokens include the database revision. Read each ID only after the previous write has settled.
void advance_live(ConfigUsersState& state, PreviewSession& session, bool ready)
{
    auto& bulk = state.bulk;
    if (bulk.request) {
        const auto reply = session.take_reply(bulk.request);
        if (!reply) {
            return;
        }
        auto& row = bulk.rows[bulk.next];
        const auto& data = reply->result;
        if (bulk.stage == Stage::reading) {
            const auto& user = view::field(data, "user");
            const auto token = view::string_field(data, "if_match", view::string_field(data, "edit_token"));
            const auto code = view::string_field(data, "code");
            if (!reply->ok() && (code == "not_found" || code == "not-found")) {
                row.outcome = "Missing";
            } else if (!reply->ok() || view::string_field(user, "id") != row.id || token.size() != 48 ||
                       !view::field(user, "enabled").is_boolean()) {
                row.outcome = "Read failed";
                finish(bulk, "Not sent",
                       "The batch stopped because the current account could not be verified.");
                return;
            } else if (view::bool_field(user, "enabled") == bulk.enabled) {
                row.outcome = "Unchanged";
            } else if (!bulk.stop && ready) {
                auto request = request_for(state, "edit_live_config_user");
                request["user_id"] = row.id;
                request["if_match"] = token;
                request["user"] = {{"enabled", bulk.enabled}};
                bulk.stage = Stage::writing;
                bulk.request = session.submit(std::move(request), 5000);
                if (!bulk.request) {
                    finish(bulk, "Not sent", "The connection is unavailable.");
                }
                return;
            }
        } else {
            const auto outcome = view::string_field(data, "outcome");
            const bool confirmed = view::string_field(data, "user_id") == row.id;
            row.outcome = confirmed && reply->ok() && outcome == "applied" ? "Applied"
                          : confirmed && outcome == "conflict"             ? "Conflict"
                          : outcome == "not_sent"                          ? "Not sent"
                          : outcome == "rejected"                          ? "Rejected"
                                                                           : "Unknown";
            if (row.outcome == "Unknown") {
                finish(bulk, "Not sent", "The batch stopped because a write could not be confirmed.");
                return;
            }
        }
    }
    if (bulk.stop || !ready) {
        finish(bulk, "Not sent",
               bulk.stop ? "Stopped at your request." : "Refresh the account list and check access.");
        return;
    }
    while (bulk.next < bulk.rows.size() && !bulk.rows[bulk.next].outcome.empty()) {
        ++bulk.next;
    }
    if (bulk.next == bulk.rows.size()) {
        finish(bulk, "Not sent");
        return;
    }
    auto request = request_for(state, "get_live_config_user");
    request["user_id"] = bulk.rows[bulk.next].id;
    bulk.stage = Stage::reading;
    bulk.request = session.submit(std::move(request), 5000);
    if (!bulk.request) {
        finish(bulk, "Not sent", "The connection is unavailable.");
    }
}

} // namespace

std::string describe_bulk_actions(const ConfigUsersState& state)
{
    const auto& bulk = state.bulk;
    if (!bulk.open()) {
        return std::format("{} selected. Select up to {} accounts.", state.selected_ids.size(),
                           UserBulkState::limit);
    }
    const auto count = [&](std::string_view outcome) {
        return std::ranges::count(bulk.rows, outcome, &UserBulkState::Entry::outcome);
    };
    if (bulk.stage == Stage::finished) {
        const auto applied = count("Applied");
        const auto unchanged = count("Unchanged");
        return std::format("{} applied · {} unchanged · {} to review", applied, unchanged,
                           bulk.rows.size() - applied - unchanged);
    }
    const auto pending = count("");
    if (bulk.stage == Stage::preview) {
        return std::format("{} {} of {} selected accounts?", bulk.enabled ? "Enable" : "Disable", pending,
                           bulk.rows.size());
    }
    return std::format("Updating accounts · {} of {} processed", bulk.rows.size() - pending,
                       bulk.rows.size());
}

void cancel_bulk_actions(ConfigUsersState& state, PreviewSession& session)
{
    auto& bulk = state.bulk;
    if (bulk.request) {
        session.abandon(bulk.request);
        session.add_local_log("warning",
                              bulk.stage == Stage::writing
                                  ? "Batch interrupted. Check the original database for unconfirmed changes."
                                  : "Batch interrupted. Earlier changes may already be applied.");
    }
    bulk = {};
    state.selected_ids.clear();
    state.selecting = false;
}

namespace {

void render_selection(ConfigUsersState& state, const PreviewSession& session, const UsersRoster* roster,
                      bool ready)
{
    const auto& ids = state.query.ordered_ids;
    const auto count = state.selected_ids.size();
    constexpr auto limit = UserBulkState::limit;
    const auto narrow = ImGui::GetContentRegionAvail().x < 515;
    if (bulk_button("Select filtered", !ready || ids.empty() || ids.size() > limit)) {
        state.selected_ids = std::set<std::uint64_t>(ids.begin(), ids.end());
    }
    ImGui::SameLine();
    if (bulk_button("Clear", !count)) {
        state.selected_ids.clear();
    }
    if (!narrow) {
        ImGui::SameLine();
    }
    const bool disabled = !ready || state.selected_ids.empty() || state.selected_ids.size() > limit;
    if (bulk_button("Enable selected", disabled)) {
        preview(state, session, *roster, true);
    }
    ImGui::SameLine();
    if (bulk_button("Disable selected", disabled)) {
        preview(state, session, *roster, false);
    }
    if (!narrow) {
        ImGui::SameLine();
    }
    ImGui::AlignTextToFramePadding();
    view::text(std::format("{} selected", state.selected_ids.size()));
    if (ids.size() > limit || count >= limit) {
        view::wrapped("Select up to 500 accounts at once. Narrow your filters or choose individual accounts.",
                      Color::secondary_text);
    }
}

void render_results(ConfigUsersState& state)
{
    const auto& bulk = state.bulk;
    const auto flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX |
                       ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_Resizable;
    if (!ImGui::BeginTable("Account changes", 3, flags,
                           {0, std::max(100.0f, ImGui::GetContentRegionAvail().y)})) {
        return;
    }
    ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed,
                            ImGui::CalcTextSize("18446744073709551615").x);
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 1);
    ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("Unchanged  ").x);
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();
    const auto height = ImGui::GetTextLineHeight() + 2 * ImGui::GetStyle().CellPadding.y;
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(bulk.rows.size()), height);
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const auto& row = bulk.rows[i];
            ImGui::TableNextRow(ImGuiTableRowFlags_None, height);
            ImGui::TableNextColumn();
            view::text(row.id);
            ImGui::TableNextColumn();
            view::text(row.name);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
                ImGui::SetTooltip("%s", row.name.c_str());
            }
            ImGui::TableNextColumn();
            const auto pending =
                bulk.stage == Stage::preview ? (bulk.enabled ? "Enable" : "Disable") : "Pending";
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  theme::rgba(row.outcome.empty()          ? Color::primary_text
                                              : row.outcome == "Applied"   ? Color::success
                                              : row.outcome == "Unchanged" ? Color::secondary_text
                                                                           : Color::warning));
            view::text(row.outcome.empty() ? pending : row.outcome);
            ImGui::PopStyleColor();
        }
    }
    if (ImGui::GetScrollMaxY() > 0) {
        const auto pos = ImGui::GetWindowPos();
        const auto size = ImGui::GetWindowSize();
        state.scroll_bounds = {pos.x, pos.y, size.x, size.y};
    }
    ImGui::EndTable();
}

} // namespace

bool render_bulk_actions(ConfigUsersState& state, PreviewSession& session, const UsersRoster* roster)
{
    auto& bulk = state.bulk;
    const bool ready = can_apply(state, session, roster);
    if (!bulk.open()) {
        render_selection(state, session, roster, ready);
        return bulk.open();
    }
    const bool live = state.source == Source::live;
    if (!live && bulk.request) {
        if (const auto reply = session.take_reply(bulk.request)) {
            saved_result(bulk, *reply);
        }
    }
    view::wrapped(describe_bulk_actions(state));
    view::wrapped(bulk.target, Color::secondary_text);
    if (bulk.stage == Stage::preview) {
        view::wrapped(live ? "WaterWall applies each change separately. Review conflicts after the update."
                           : "Wave updates only the enabled setting for the IDs marked below.",
                      Color::secondary_text);
        if (bulk_button("Back to selection")) {
            bulk = {};
            return true;
        }
        ImGui::SameLine();
        const bool changed =
            std::ranges::any_of(bulk.rows, [](const auto& row) { return row.outcome.empty(); });
        if (bulk_button(bulk.enabled ? "Confirm enable" : "Confirm disable", !ready || !changed)) {
            if (live) {
                advance_live(state, session, ready);
            } else {
                save_batch(state, session);
            }
        }
    } else if (bulk.stage == Stage::finished) {
        if (!bulk.notice.empty()) {
            view::wrapped(bulk.notice, Color::warning);
        }
        if (std::ranges::any_of(bulk.rows, [](const auto& row) { return row.outcome == "Unknown"; })) {
            view::wrapped("Check unconfirmed changes in the original database before retrying.",
                          Color::warning);
        }
        if (bulk_button("Done")) {
            cancel_bulk_actions(state, session);
            return true;
        }
    } else if (live) {
        // Check for a queued stop before a read reply can start its corresponding write.
        if (bulk_button("Stop after current request", bulk.stop)) {
            bulk.stop = true;
        }
        advance_live(state, session, ready);
    }
    render_results(state);
    return true;
}

} // namespace wave
