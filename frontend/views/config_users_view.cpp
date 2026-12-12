#include "config_users_view.h"

#include "dialog.h"
#include "schematic_users_ui.h"
#include "user_share_template_view.h"
#include "user_stats_config.h"
#include "view_helpers.h"
#include "waterwall_schematic.h"

#include <emscripten.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <format>
#include <limits>
#include <random>
#include <system_error>
#include <utility>
#include <vector>

namespace wave {
namespace {

using Editor = ConfigUsersState::Editor;
using Detail = ConfigUsersState::Detail;
using users::Column;
using users::effective_expiry;
using users::elapsed_since;
using users::Expiry;
using users::ExpiryState;
using users::Filters;
using users::parse_unsigned;
using users::saturating_add;
using users::saturating_subtract;
using users::trim_query;
using Mutation = ConfigUsersState::Mutation;
using Source = ConfigUsersState::Source;
using StatsUrlAction = ConfigUsersState::StatsUrlAction;
using Section = ConfigUsersState::Section;
using theme::Color;
using view::Json;


constexpr std::uint64_t megabytes_per_gigabyte = 1'000;
// Large offline files are fully validated before Wave confirms a read or a write.
constexpr double saved_account_timeout_ms = 30'000;
constexpr std::uint64_t milliseconds_per_day = 86'400'000;
constexpr std::uint64_t milliseconds_per_thousandth_day = milliseconds_per_day / 1'000;
constexpr auto absolute_expiry_path = "/time/expire-at-ms";
constexpr auto first_use_expiry_path = "/time/expire-after-first-usage-ms";
constexpr auto total_traffic_path = "/limit/traffic/total";
constexpr auto upload_traffic_path = "/limit/traffic/up";
constexpr auto download_traffic_path = "/limit/traffic/down";
constexpr std::array traffic_paths{total_traffic_path, upload_traffic_path, download_traffic_path};
constexpr auto upload_bandwidth_path = "/limit/bandwidth/up";
constexpr auto download_bandwidth_path = "/limit/bandwidth/down";
constexpr auto ip_limit_path = "/limit/ips";

struct NumberField {
    const char* path;
    const char* label;
    const char* hint;
    std::string_view help;
    SchematicUserNumberBounds bounds;
    bool gigabytes = false;
};

const Json& user_ui()
{
    return view::field(view::field(waterwall_schematic(), "ui"), "users");
}

const Json& user_field(std::string_view role)
{
    return view::field(view::field(user_ui(), "fields"), role);
}

std::string_view user_key(std::string_view role)
{
    return view::string_field(user_field(role), "key");
}

NumberField number_field(const Json& descriptor)
{
    const auto path = view::string_field(descriptor, "path");
    const auto defaults = path == "/id"                        ? explicit_user_id_bounds
                          : path == "/record-stat-interval-ms" ? user_stat_interval_bounds
                                                               : SchematicUserNumberBounds{};
    const auto bounds = schematic_user_number_bounds(descriptor, defaults);
    const bool gigabytes = view::bool_field(descriptor, "gigabytes");
    return {
        .path = path.data(),
        .label = view::string_field(descriptor, "label").data(),
        .hint = view::string_field(descriptor, "hint").data(),
        .help = view::string_field(descriptor, "help"),
        .bounds = gigabytes ? whole_megabyte_bounds(bounds) : bounds,
        .gigabytes = gigabytes,
    };
}

bool is_expiry_field(std::string_view path)
{
    return path == absolute_expiry_path || path == first_use_expiry_path;
}

bool is_traffic_field(std::string_view path)
{
    return path == total_traffic_path || path == upload_traffic_path || path == download_traffic_path;
}

bool is_account_limit(std::string_view path)
{
    return is_traffic_field(path) || path == upload_bandwidth_path || path == download_bandwidth_path ||
           path == ip_limit_path;
}

const Json* find_number_descriptor(const Json& fields, std::string_view path)
{
    const auto found = std::ranges::find_if(
        fields, [path](const auto& field) { return view::string_field(field, "path") == path; });
    return found == fields.end() ? nullptr : &*found;
}

const Json* expiry_descriptor(std::string_view path)
{
    return find_number_descriptor(view::array_field(user_ui(), "access_fields"), path);
}

const Json* limit_descriptor(const char* path)
{
    for (const auto& group : view::array_field(user_ui(), "limit_groups")) {
        if (const auto* field = find_number_descriptor(view::array_field(group, "fields"), path)) {
            return field;
        }
    }
    return nullptr;
}

std::vector<NumberField> editable_numbers(bool creating)
{
    std::vector<NumberField> result;
    const auto add = [&](const Json& descriptor) {
        if (descriptor.is_object() && !view::string_field(descriptor, "path").empty()) {
            result.push_back(number_field(descriptor));
        }
    };
    if (creating) {
        add(user_field("id"));
    }
    add(user_field("group"));
    for (const auto& field : view::array_field(user_ui(), "access_fields")) {
        if (!is_expiry_field(view::string_field(field, "path"))) {
            add(field);
        }
    }
    for (const auto& group : view::array_field(user_ui(), "limit_groups")) {
        for (const auto& field : view::array_field(group, "fields")) {
            add(field);
        }
    }
    return result;
}

std::string number_text(const Json& user, const char* path)
{
    const Json::json_pointer key(path);
    if (!user.contains(key)) {
        return {};
    }
    const auto& value = user.at(key);
    return value.is_number_integer() ? value.dump() : std::string(view::string_value(value));
}

std::string gigabytes_from_megabytes(std::uint64_t megabytes)
{
    return std::format("{}.{:03}", megabytes / megabytes_per_gigabyte, megabytes % megabytes_per_gigabyte);
}

std::string display_number(const Json& user, const NumberField& field)
{
    auto text = number_text(user, field.path);
    if (field.gigabytes) {
        if (const auto bytes = parse_unsigned(text)) {
            return gigabytes_from_megabytes(*bytes / bytes_per_megabyte);
        }
    }
    return text;
}

std::optional<std::uint64_t> parse_thousandths(std::string_view text)
{
    // Shift the decimal point without going through floating point.
    std::string scaled(text);
    std::size_t fractional_digits = 0;
    if (const auto point = scaled.find('.'); point != std::string::npos) {
        fractional_digits = scaled.size() - point - 1;
        if (fractional_digits > 3 || scaled.size() == 1) {
            return std::nullopt;
        }
        scaled.erase(point, 1);
    }
    scaled.append(3 - fractional_digits, '0');
    return parse_unsigned(scaled);
}

std::uint64_t expiry_host_now(const ConfigUsersState& state, const UsersRoster* roster)
{
    if (roster && roster->clock.host &&
        (!state.detail_clock.host || roster->clock.received_at > state.detail_clock.received_at)) {
        const auto& clock = roster->clock;
        return saturating_add(*clock.host, elapsed_since(clock.received_at, emscripten_get_now()));
    }
    if (state.detail_clock.host) {
        return saturating_add(*state.detail_clock.host,
                              elapsed_since(state.detail_clock.received_at, emscripten_get_now()));
    }
    const auto elapsed = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::max<std::int64_t>(0, std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
}

std::uint64_t configured_number(const Json& user, const char* path)
{
    return parse_unsigned(number_text(user, path)).value_or(0);
}

bool preferred_traffic_mode(const Json& user)
{
    return (limit_descriptor(upload_traffic_path) || limit_descriptor(download_traffic_path)) &&
           (!limit_descriptor(total_traffic_path) || (!configured_number(user, total_traffic_path) &&
                                                      (configured_number(user, upload_traffic_path) ||
                                                       configured_number(user, download_traffic_path))));
}

bool expiry_changed(const ConfigUsersState::ExpiryDraft& expiry)
{
    return expiry.kept || expiry.days != expiry.saved_days ||
           expiry.after_first_use != expiry.saved_after_first_use;
}

void load_expiry(ConfigUsersState::ExpiryDraft& expiry, const Json& user, std::uint64_t host_now,
                 bool keep_draft)
{
    const auto deadline = configured_number(user, absolute_expiry_path);
    const auto first_use = configured_number(user, first_use_expiry_path);
    expiry.saved_after_first_use = expiry_descriptor(first_use_expiry_path) &&
                                   (!expiry_descriptor(absolute_expiry_path) || (!deadline && first_use));
    const auto duration = expiry.saved_after_first_use ? first_use : saturating_subtract(deadline, host_now);
    expiry.saved_days.clear();
    if (expiry.saved_after_first_use ? first_use : deadline) {
        expiry.saved_days = std::format("{}.{:03}", duration / milliseconds_per_day,
                                        duration % milliseconds_per_day / milliseconds_per_thousandth_day);
        while (expiry.saved_days.back() == '0') {
            expiry.saved_days.pop_back();
        }
        if (expiry.saved_days.back() == '.') {
            expiry.saved_days.pop_back();
        }
    }
    expiry.kept = keep_draft;
    if (!keep_draft) {
        expiry.days = expiry.saved_days;
        expiry.after_first_use = expiry.saved_after_first_use;
    }
}

void clear_secret(std::string& value)
{
    std::ranges::fill(value, '\0');
    value.clear();
}

void clear_secret_input(unsigned id)
{
    if (!id) {
        return;
    }
    auto& context = *ImGui::GetCurrentContext();
    if (context.ActiveId == id) {
        ImGui::ClearActiveID();
    }
    if (auto* input = ImGui::GetInputTextState(id)) {
        std::fill(input->TextA.begin(), input->TextA.end(), '\0');
        std::fill(input->TextToRevertTo.begin(), input->TextToRevertTo.end(), '\0');
        std::fill(input->CallbackTextBackup.begin(), input->CallbackTextBackup.end(), '\0');
        input->ID = 0;
    }
    auto& deactivated = context.InputTextDeactivatedState;
    if (deactivated.ID == id) {
        std::fill(deactivated.TextA.begin(), deactivated.TextA.end(), '\0');
        deactivated.ID = 0;
    }
}

void clear_secrets(ConfigUsersState& state)
{
    clear_secret(state.password);
    clear_secret(state.saved_password);
    clear_secret_input(std::exchange(state.password_input_id, 0));
}

enum class PasswordFormat {
    alphanumeric,
    uuid
};

void regenerate_password(ConfigUsersState& state, PasswordFormat format = PasswordFormat::alphanumeric)
{
    constexpr char error[] = "Could not generate a password. Enter one or try again.";
    const bool uuid = format == PasswordFormat::uuid;
    const std::string_view alphabet =
        uuid ? "0123456789abcdef" : "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    std::string password = uuid ? "00000000-0000-4000-8000-000000000000" : std::string(10, '0');
    try {
        std::random_device random;
        std::uniform_int_distribution<std::size_t> index(0, alphabet.size() - 1);
        for (auto& character : password) {
            if (character == '0') {
                character = alphabet[index(random)];
            }
        }
        if (uuid) {
            // Version 4 is fixed in the template. The variant has two random low bits.
            password[19] = "89ab"[index(random) % 4];
        }
    } catch (const std::system_error&) {
        clear_secret(password);
        state.detail_error = error;
        return;
    }

    clear_secret_input(state.password_input_id);
    clear_secret(state.password);
    state.password.assign(password);
    clear_secret(password);
    if (state.detail_error == error) {
        state.detail_error.clear();
    }
}

} // namespace

void clear_config_user_stats_link(ConfigUsersState& state, PreviewSession& session)
{
    auto& link = state.stats_link;
    session.abandon(link.request);
    if (link.clipboard) {
        clipboard_copy_result(link.clipboard, true);
    }
    clear_secret(link.url);
    link = {};
}

namespace {

constexpr double drawer_duration = 0.22;
constexpr char user_confirmation_id[] = "###UserRosterConfirmation";

bool editor_uses_drawer(Editor editor)
{
    return editor == Editor::add || editor == Editor::edit || editor == Editor::options ||
           editor == Editor::share;
}

bool confirming_roster_action(Editor editor)
{
    return editor == Editor::remove || editor == Editor::reset_traffic;
}

void clear_user_share(ConfigUsersState::ShareAccount& share, PreviewSession& session)
{
    session.abandon(share.request);
    if (share.clipboard) {
        clipboard_copy_result(share.clipboard, true);
    }
    clear_secret(share.text);
    if (share.qr) {
        std::ranges::fill(share.qr->modules, 0);
    }
    share = {};
}

void clear_node_options(ConfigUsersState& state, PreviewSession& session)
{
    session.abandon(state.stats_options.request);
    session.abandon(state.share_options.request);
    state.stats_options = {};
    state.share_options = {};
}

bool drawer_saving(const ConfigUsersState& state)
{
    return state.mutation_request || state.stats_options.saving || state.share_options.saving;
}

void select_user(ConfigUsersState& state, Editor editor, const Json& user = {})
{
    state.editor = editor;
    state.drawer_started.reset();
    state.drawer_closing = false;
    state.section = Section::account;
    state.open_account = editor == Editor::add || editor == Editor::edit;
    state.edit_token.clear();
    state.review_token.clear();
    state.review_user = nullptr;
    state.review_required = false;
    state.draft_from_roster = false;
    state.draft_removed = false;
    state.draft_scope_lost = false;
    state.changed_fields.clear();
    state.selected_user = user;
    state.user_id = view::string_field(user, "id");
    state.detail_clock = {};
    state.name = view::string_field(user, user_key("name"));
    state.email = view::string_field(user, user_key("email"));
    state.notes = view::string_field(user, user_key("notes"));
    state.network = view::string_field(user, user_key("network"));
    clear_secrets(state);
    state.hide_password = false;
    if (editor != Editor::none) {
        state.mutation_message.clear();
    }
    state.enabled = view::bool_field(user, user_key("enabled"), true);
    state.expiry = {};
    state.traffic_by_direction = preferred_traffic_mode(user);
    state.kept_traffic_mode = false;
    state.numbers.clear();
    state.kept_numbers.clear();
    if (editor == Editor::add || editor == Editor::edit) {
        load_expiry(state.expiry, user, expiry_host_now(state, nullptr), false);
        for (const auto& field : editable_numbers(editor == Editor::add)) {
            state.numbers.emplace(field.path, display_number(user, field));
        }
    }
    state.validation.clear();
    state.detail_error.clear();
    if (editor == Editor::add && !user_key("password").empty()) {
        regenerate_password(state);
    }
}

void dismiss_editor(ConfigUsersState& state, PreviewSession& session)
{
    session.abandon(state.detail_request);
    clear_config_user_stats_link(state, session);
    if (state.editor == Editor::options) {
        session.abandon(state.stats_options.request);
        session.abandon(state.share_options.request);
        state.focus_options_after_close = true;
    } else if (state.editor == Editor::share) {
        clear_user_share(state.share_account, session);
    }
    state.mutation_message.clear();
    state.mutation_uncertain = false;
    if (!editor_uses_drawer(state.editor) || !state.drawer_started || prefers_reduced_motion()) {
        if (state.editor == Editor::options) {
            clear_node_options(state, session);
        }
        select_user(state, Editor::none);
        return;
    }

    clear_secrets(state);
    const auto now = ImGui::GetTime();
    const auto elapsed = std::clamp(now - *state.drawer_started, 0.0, drawer_duration);
    // Reverse the slide from its current position if dismissal interrupts the entrance.
    state.drawer_started = now - (drawer_duration - elapsed);
    state.drawer_closing = true;
}

const char* section_name(Section section)
{
    switch (section) {
    case Section::account:
        return "Account";
    case Section::access:
        return "Access";
    case Section::stats:
        return "Stats";
    }
    return "";
}

struct UserPatch {
    Json fields = Json::object();
    std::string issue;
};

bool traffic_field_visible(const ConfigUsersState& state, std::string_view path)
{
    return state.traffic_by_direction ? path != total_traffic_path : path == total_traffic_path;
}

bool traffic_mode_changed(const ConfigUsersState& state)
{
    return state.kept_traffic_mode ||
           state.traffic_by_direction != preferred_traffic_mode(state.selected_user);
}

bool traffic_draft_changed(const ConfigUsersState& state)
{
    if (traffic_mode_changed(state)) {
        return true;
    }
    return std::ranges::any_of(traffic_paths, [&](const auto* path) {
        const auto input = state.numbers.find(path);
        const auto* field = limit_descriptor(path);
        return traffic_field_visible(state, path) && input != state.numbers.end() && field &&
               (state.kept_numbers.contains(path) ||
                input->second != display_number(state.selected_user, number_field(*field)));
    });
}

void patch_expiry(UserPatch& patch, const ConfigUsersState& state, bool creating, const UsersRoster* roster)
{
    if (!expiry_changed(state.expiry)) {
        return;
    }
    const bool relative = state.expiry.after_first_use;
    const auto* path = relative ? first_use_expiry_path : absolute_expiry_path;
    const auto* descriptor = expiry_descriptor(path);
    if (!descriptor) {
        return;
    }
    const auto days =
        state.expiry.days.empty() ? std::optional<std::uint64_t>{0} : parse_thousandths(state.expiry.days);
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    const auto now = !relative && days.value_or(0) ? expiry_host_now(state, roster) : 0;
    if (!days || *days > (maximum - now) / milliseconds_per_thousandth_day) {
        patch.issue = "Expire after requires a supported number of days with up to three decimal places.";
        return;
    }
    if (*days) {
        const auto value = now + *days * milliseconds_per_thousandth_day;
        const auto bounds = schematic_user_number_bounds(*descriptor, SchematicUserNumberBounds{});
        if (value < bounds.minimum || value > bounds.maximum) {
            patch.issue = "Expire after is outside the supported range.";
            return;
        }
        if (value != configured_number(state.selected_user, path)) {
            patch.fields[Json::json_pointer(path)] = std::to_string(value);
        }
    } else if (!creating && configured_number(state.selected_user, path)) {
        patch.fields[Json::json_pointer(path)] = nullptr;
    }
    const auto* other = relative ? absolute_expiry_path : first_use_expiry_path;
    if (!creating && expiry_descriptor(other) && configured_number(state.selected_user, other)) {
        patch.fields[Json::json_pointer(other)] = nullptr;
    }
}

UserPatch pending_patch(const ConfigUsersState& state, bool creating, const UsersRoster* roster)
{
    UserPatch patch;
    const auto set_text = [&](std::string_view role, const std::string& value) {
        const auto key = user_key(role);
        if (!key.empty() && value != view::string_field(state.selected_user, key)) {
            patch.fields[std::string(key)] = value;
        }
    };
    set_text("name", state.name);
    set_text("email", state.email);
    set_text("notes", state.notes);
    set_text("network", state.network);
    const auto enabled_key = user_key("enabled");
    if (!enabled_key.empty() &&
        (creating || state.enabled != view::bool_field(state.selected_user, enabled_key, true))) {
        patch.fields[std::string(enabled_key)] = state.enabled;
    }
    const bool replace_traffic = !creating && traffic_mode_changed(state);
    for (const auto& field : editable_numbers(creating)) {
        const Json::json_pointer key(field.path);
        if (is_traffic_field(field.path) && !traffic_field_visible(state, field.path)) {
            if (replace_traffic && configured_number(state.selected_user, field.path)) {
                patch.fields[key] = nullptr;
            }
            continue;
        }
        const auto input = state.numbers.find(field.path);
        if (input == state.numbers.end() ||
            (input->second == display_number(state.selected_user, field) && !state.kept_numbers.contains(field.path))) {
            continue;
        }
        const auto& text = input->second;
        const auto original = number_text(state.selected_user, field.path);
        if (text.empty()) {
            if (!creating && !original.empty()) {
                patch.fields[key] = nullptr;
            }
            continue;
        }
        const auto value = field.gigabytes ? parse_thousandths(text) : parse_unsigned(text);
        if (!value || *value < field.bounds.minimum || *value > field.bounds.maximum) {
            patch.issue = field.gigabytes
                              ? std::format("{} must be between {} and {}, with up to three decimal places.",
                                            field.label, gigabytes_from_megabytes(field.bounds.minimum),
                                            gigabytes_from_megabytes(field.bounds.maximum))
                              : std::format("{} requires a whole number from {} to {}.", field.label,
                                            field.bounds.minimum, field.bounds.maximum);
            return patch;
        }
        const auto canonical = std::to_string(field.gigabytes ? *value * bytes_per_megabyte : *value);
        if (canonical != original) {
            patch.fields[key] = canonical;
        }
    }
    patch_expiry(patch, state, creating, roster);
    return patch;
}

ImGuiID edit_text(const char* id, const char* label, std::string& text, const char* hint,
                  std::string_view help, ImGuiInputTextFlags flags = 0, float width = -1)
{
    ImGui::PushID(id);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    if (!help.empty()) {
        view::help_marker(help);
    }
    ImGui::SetNextItemWidth(width);
    ImGui::InputTextWithHint("##value", hint, &text, flags);
    const auto item_id = ImGui::GetItemID();
    ImGui::PopID();
    return item_id;
}

bool regenerate_password_button(float side, PasswordFormat format)
{
    const bool uuid = format == PasswordFormat::uuid;
    const auto tint = uuid ? Color::info : Color::primary_text;
    if (uuid) {
        ImGui::PushStyleColor(ImGuiCol_Border, theme::rgba(tint));
    }
    const bool pressed = theme::button(uuid ? "##regenerate-uuid" : "##regenerate-password", {side, side});
    if (uuid) {
        ImGui::PopStyleColor();
    }
    if (ImGui::IsItemVisible()) {
        const auto min = ImGui::GetItemRectMin();
        const ImVec2 center{min.x + side / 2, min.y + side / 2};
        const float radius = side * 0.22f;
        const float top = center.y - radius;
        const bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
        const auto color = ImGui::GetColorU32(theme::rgba(disabled ? Color::disabled_text : tint));
        auto* draw = ImGui::GetWindowDrawList();
        draw->PathArcTo(center, radius, IM_PI * 0.12f, IM_PI * 1.5f, 16);
        draw->PathStroke(color, 0, 1.7f);
        draw->AddTriangleFilled({center.x + radius * 0.6f, top},
                                {center.x - radius * 0.15f, top - radius * 0.45f},
                                {center.x - radius * 0.15f, top + radius * 0.45f}, color);
    }
    const bool focused = ImGui::GetIO().NavVisible && ImGui::IsItemFocused();
    if ((focused || ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) && ImGui::BeginTooltip()) {
        view::help_text(uuid ? "Generate a random UUID" : "Generate a new password");
        ImGui::EndTooltip();
    }
    return pressed;
}

void edit_password(ConfigUsersState& state, const char* label, const char* hint, std::string_view help,
                   bool writable)
{
    ImGui::PushID("password");
    const float side = ImGui::GetFrameHeight();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float visibility_width = std::max(view::button_width("Show"), view::button_width("Hide"));
    const float buttons_width = 2 * side + visibility_width + 3 * spacing;
    ImGuiInputTextFlags flags = ImGuiInputTextFlags_NoUndoRedo;
    if (state.hide_password) {
        flags |= ImGuiInputTextFlags_Password;
    }
    ImGui::BeginDisabled(!writable);
    state.password_input_id = edit_text("input", label, state.password, hint, help, flags, -buttons_width);
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::BeginDisabled(state.password.empty() && !writable);
    if (theme::button(state.hide_password ? "Show###password-visibility" : "Hide###password-visibility",
                      {visibility_width, side})) {
        clear_secret_input(state.password_input_id);
        state.hide_password = !state.hide_password;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!writable);
    if (regenerate_password_button(side, PasswordFormat::alphanumeric)) {
        regenerate_password(state);
    }
    ImGui::SameLine();
    if (regenerate_password_button(side, PasswordFormat::uuid)) {
        regenerate_password(state, PasswordFormat::uuid);
    }
    ImGui::EndDisabled();
    ImGui::PopID();
}

void edit_number(ConfigUsersState& state, const NumberField& field, float width = -1)
{
    std::string saved_quota_help;
    auto help = field.help;
    // Existing installations can still use a cached schematic with the old example.
    if (help == "Bandwidth limits are rates for each direction. Enter 1048576 for 1 MiB/s.") {
        help = "Bandwidth limits are rates for each direction. Enter 1000000 for 1 MB/s.";
    }
    if (field.gigabytes) {
        const auto bytes = parse_unsigned(number_text(state.selected_user, field.path));
        if (bytes && *bytes % bytes_per_megabyte != 0) {
            saved_quota_help = std::format("{} The saved quota is {} bytes. It keeps its exact value until "
                                           "you change this field.",
                                           help, *bytes);
            help = saved_quota_help;
        }
    }
    auto [input, inserted] = state.numbers.try_emplace(field.path);
    if (inserted) {
        input->second = display_number(state.selected_user, field);
    }
    edit_text(field.path, field.label, input->second, field.hint, help, ImGuiInputTextFlags_CharsDecimal,
              width);
}

float help_marker_width(bool has_help)
{
    return has_help ? ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(view::help_marker_label).x
                    : 0;
}

float checkbox_width(const char* label)
{
    const float text_width = ImGui::CalcTextSize(label, nullptr, true).x;
    return ImGui::GetFrameHeight() + (text_width > 0 ? ImGui::GetStyle().ItemInnerSpacing.x + text_width : 0);
}

float minimum_number_input_width(const char* hint)
{
    const float hint_width = hint ? ImGui::CalcTextSize(hint).x : 0;
    return std::max(7 * ImGui::GetFontSize(), hint_width + 2 * ImGui::GetStyle().FramePadding.x);
}

float input_width_with_control(float control_width, const char* hint)
{
    const float reserved = control_width + ImGui::GetStyle().ItemSpacing.x;
    return ImGui::GetContentRegionAvail().x >= reserved + minimum_number_input_width(hint) ? -reserved : -1;
}

void edit_number_pair(ConfigUsersState& state, const NumberField& first, const NumberField& second)
{
    const auto minimum_width = [](const NumberField& field) {
        return std::max(minimum_number_input_width(field.hint),
                        ImGui::CalcTextSize(field.label).x +
                            help_marker_width(!field.help.empty() || field.gigabytes));
    };
    const float first_minimum = minimum_width(first);
    const float second_minimum = minimum_width(second);
    const float width = ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x;
    if (width < first_minimum + second_minimum) {
        edit_number(state, first);
        edit_number(state, second);
        return;
    }

    const float first_width = std::clamp(std::floor(width / 2), first_minimum, width - second_minimum);
    ImGui::BeginGroup();
    edit_number(state, first, first_width);
    ImGui::EndGroup();
    ImGui::SameLine();
    ImGui::BeginGroup();
    edit_number(state, second);
    ImGui::EndGroup();
}

bool begin_fields(const char* id, bool narrow)
{
    const int columns = narrow || ImGui::GetContentRegionAvail().x < 30 * ImGui::GetFontSize() ? 1 : 2;
    return ImGui::BeginTable(id, columns,
                             ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings);
}

void render_account_text(const char* role, std::string& input)
{
    const auto& field = user_field(role);
    if (!field.is_object()) {
        return;
    }
    edit_text(role, view::string_field(field, "label").data(), input,
              view::string_field(field, "hint").data(), view::string_field(field, "help"));
}

void render_user_notes(ConfigUsersState& state)
{
    if (const auto& notes = user_field("notes"); notes.is_object()) {
        view::text(view::string_field(notes, "label"));
        ImGui::InputTextMultiline("##user-notes", &state.notes, {-1, 84});
    }
}

void render_user_id(ConfigUsersState& state, bool creating, std::optional<std::uint64_t> suggested_id)
{
    const auto& id = user_field("id");
    if (!id.is_object()) {
        return;
    }
    if (!creating) {
        const auto label = view::string_field(id, "label");
        const auto help = view::string_field(id, "edit_help");
        const float row_width = ImGui::CalcTextSize(label.data()).x + help_marker_width(!help.empty()) +
                                ImGui::GetStyle().ItemSpacing.x +
                                ImGui::CalcTextSize(state.user_id.c_str()).x;
        const bool inline_id = row_width <= ImGui::GetContentRegionAvail().x;
        ImGui::AlignTextToFramePadding();
        view::text(label);
        view::help_marker(help);
        if (inline_id) {
            ImGui::SameLine();
        }
        view::wrapped(state.user_id, Color::secondary_text);
        return;
    }

    auto field = number_field(id);
    std::string hint;
    if (suggested_id) {
        const auto value = field.gigabytes ? gigabytes_from_megabytes(*suggested_id / bytes_per_megabyte)
                                           : std::to_string(*suggested_id);
        hint = "Next ID · " + value;
        field.hint = hint.c_str();
    }
    edit_number(state, field);
}

void render_group_and_enabled(ConfigUsersState& state)
{
    const auto& enabled = user_field("enabled");
    const bool has_enabled = enabled.is_object();
    const auto label = view::string_field(enabled, "label");
    const auto help = view::string_field(enabled, "help");
    if (const auto& group = user_field("group"); group.is_object()) {
        const auto field = number_field(group);
        const float enabled_width =
            has_enabled ? checkbox_width(label.data()) + help_marker_width(!help.empty()) : 0;
        const float width = has_enabled ? input_width_with_control(enabled_width, field.hint) : -1;
        edit_number(state, field, width);
        if (width < -1) {
            ImGui::SameLine();
        }
    }
    if (has_enabled) {
        ImGui::Checkbox(label.data(), &state.enabled);
        view::help_marker(help);
    }
}

void render_network(ConfigUsersState& state, const Json& network)
{
    edit_text("network", view::string_field(network, "label").data(), state.network,
              view::string_field(network, "hint").data(), view::string_field(network, "help"));
}

void render_ip_limit(ConfigUsersState& state)
{
    if (const auto* field = limit_descriptor(ip_limit_path)) {
        auto number = number_field(*field);
        number.label = "IP limit";
        edit_number(state, number);
    }
}

void render_expiry(ConfigUsersState& state)
{
    const bool absolute = expiry_descriptor(absolute_expiry_path);
    const bool relative = expiry_descriptor(first_use_expiry_path);
    if (!absolute && !relative) {
        return;
    }
    constexpr char first_use_label[] = "Start after first use";
    constexpr char hint[] = "No expiry";
    const float width = input_width_with_control(checkbox_width(first_use_label), hint);
    edit_text(
        "expiry-days", "Expire after (days)", state.expiry.days, hint,
        "Use up to three decimal places. Blank or zero removes the expiry. The countdown starts when you "
        "save, or from the account's first use when selected.",
        ImGuiInputTextFlags_CharsDecimal, width);
    if (width < -1) {
        ImGui::SameLine();
    }
    ImGui::BeginDisabled(!absolute || !relative);
    ImGui::Checkbox(first_use_label, &state.expiry.after_first_use);
    ImGui::EndDisabled();
}

void render_traffic_limit(ConfigUsersState& state)
{
    const auto* total = limit_descriptor(total_traffic_path);
    const auto* upload = limit_descriptor(upload_traffic_path);
    const auto* download = limit_descriptor(download_traffic_path);
    const bool by_direction = state.traffic_by_direction;
    const auto* first = by_direction ? (upload ? upload : download) : total;
    if (!first) {
        return;
    }
    const auto field = number_field(*first);
    const char* mode_label = by_direction ? "Use total limit" : "Set upload/download";
    const bool show_mode = total && (upload || download);
    const float width = show_mode ? input_width_with_control(view::button_width(mode_label), field.hint) : -1;
    edit_number(state, field, width);
    bool switch_mode = false;
    if (show_mode) {
        if (width < -1) {
            ImGui::SameLine();
        }
        switch_mode = theme::button(mode_label);
        ImGui::SetItemTooltip("Saving a change to the traffic limit mode replaces the previous caps.");
    }
    if (by_direction && upload && download) {
        edit_number(state, number_field(*download));
    }
    if (switch_mode) {
        state.traffic_by_direction = !by_direction;
        state.kept_traffic_mode = false;
    }
}

void render_bandwidth_limits(ConfigUsersState& state)
{
    const auto* upload = limit_descriptor(upload_bandwidth_path);
    const auto* download = limit_descriptor(download_bandwidth_path);
    if (upload && download) {
        edit_number_pair(state, number_field(*upload), number_field(*download));
    } else if (const auto* field = upload ? upload : download) {
        edit_number(state, number_field(*field));
    }
}

void render_account(ConfigUsersState& state, bool creating, bool writable)
{
    ImGui::BeginDisabled(!writable);
    render_account_text("name", state.name);
    ImGui::EndDisabled();
    if (const auto& password = user_field("password");
        password.is_object() && (creating || state.source != Source::live)) {
        edit_password(state, view::string_field(password, "label").data(),
                      view::string_field(password, creating ? "hint" : "edit_hint").data(),
                      view::string_field(password, "help"), writable);
    }
    ImGui::BeginDisabled(!writable);
    render_expiry(state);
    render_traffic_limit(state);
    render_bandwidth_limits(state);
    render_ip_limit(state);
    render_user_notes(state);
    ImGui::EndDisabled();
}

void render_other_fields(ConfigUsersState& state, bool creating, std::optional<std::uint64_t> suggested_id)
{
    render_user_id(state, creating, suggested_id);
    render_account_text("email", state.email);
    render_group_and_enabled(state);
    if (const auto& network = user_field("network"); network.is_object()) {
        render_network(state, network);
    }
    for (const auto& field : view::array_field(user_ui(), "access_fields")) {
        if (!is_expiry_field(view::string_field(field, "path"))) {
            edit_number(state, number_field(field));
        }
    }
    constexpr std::string_view incoming = "/limit/connections-in";
    constexpr std::string_view outgoing = "/limit/connections-out";
    for (const auto& group : view::array_field(user_ui(), "limit_groups")) {
        const auto& fields = view::array_field(group, "fields");
        for (std::size_t i = 0; i < fields.size(); ++i) {
            const auto path = view::string_field(fields[i], "path");
            if (is_account_limit(path)) {
                continue;
            }
            const auto next_path =
                i + 1 < fields.size() ? view::string_field(fields[i + 1], "path") : std::string_view{};
            if ((path == incoming && next_path == outgoing) || (path == outgoing && next_path == incoming)) {
                edit_number_pair(state, number_field(fields[i]), number_field(fields[i + 1]));
                ++i;
            } else {
                edit_number(state, number_field(fields[i]));
            }
        }
    }
}

void render_saved_policies(const Json& user)
{
    const auto total = configured_number(user, total_traffic_path);
    const auto up = configured_number(user, upload_traffic_path);
    const auto down = configured_number(user, download_traffic_path);
    const auto deadline = configured_number(user, absolute_expiry_path);
    const auto relative = configured_number(user, first_use_expiry_path);
    if ((total && (up || down)) || (deadline && relative)) {
        ImGui::SeparatorText("Combined saved policies");
    }
    if (total && (up || down)) {
        view::wrapped(
            std::format("Traffic caps in bytes · Total {} · Upload {} · Download {}", total, up, down),
            Color::secondary_text);
    }
    if (deadline && relative) {
        view::wrapped(std::format("Absolute expiry (Unix ms) · {}", deadline), Color::secondary_text);
        view::wrapped(std::format("First-use duration (ms) · {}", relative), Color::secondary_text);
    }
}

std::string usage_label(const std::optional<UserTraffic>& traffic);
std::string rate_label(const UsersRosterRow* row, bool upload);
const UsersRosterRow* live_rate_row(const ConfigUsersState& state, const PreviewSession& session, std::string_view id);

void render_activity(const Json& user, const UsersRosterRow* live_row)
{
    bool showed_usage = false;
    for (const auto& group : view::array_field(user_ui(), "activity_groups")) {
        const auto label = view::string_field(group, "label");
        ImGui::SeparatorText(label.data());
        if (!ImGui::BeginTable(label.data(), 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchSame)) {
            continue;
        }
        for (const auto& descriptor : view::array_field(group, "fields")) {
            const auto reading = number_field(descriptor);
            const std::string_view path = reading.path;
            std::string_view field_label = reading.label;
            std::string value;
            if (path == "/stats/traffic/up" || path == "/stats/traffic/down") {
                if (showed_usage) {
                    continue;
                }
                showed_usage = true;
                field_label = "Traffic usage";
                const auto& traffic = view::field(view::field(user, "stats"), "traffic");
                value = usage_label(live_row ? live_row->traffic : user_traffic(traffic, true));
            } else if (path == "/stats/speed/up" || path == "/stats/speed/down") {
                // The saved speed fields have no measurement time. Use fresh roster observations.
                const bool upload = path == "/stats/speed/up";
                field_label = upload ? "Avg upload speed" : "Avg download speed";
                value = rate_label(live_row, upload);
            } else {
                value = number_text(user, reading.path);
                if (reading.gigabytes) {
                    if (const auto bytes = parse_unsigned(value)) {
                        const auto megabytes = *bytes / bytes_per_megabyte;
                        value = *bytes > 0 && megabytes == 0 ? "<0.001" : gigabytes_from_megabytes(megabytes);
                    }
                }
            }
            ImGui::TableNextColumn();
            view::wrapped(field_label);
            ImGui::TableNextColumn();
            view::wrapped(value.empty() ? "Not recorded" : std::string_view(value), Color::secondary_text);
        }
        ImGui::EndTable();
    }
}

void capture_scroll_bounds(ConfigUsersState& state)
{
    if (ImGui::GetScrollMaxY() > 0) {
        const auto position = ImGui::GetWindowPos();
        const auto size = ImGui::GetWindowSize();
        state.scroll_bounds = {position.x, position.y, size.x, size.y};
    }
}

bool allowed(const ConfigUsersState& state, std::string_view operation)
{
    return state.source == Source::live && state.grants.is_array() &&
           std::ranges::any_of(state.grants, [operation](const Json& grant) {
               return view::string_value(grant) == operation;
           });
}

const char* source_name(Source source)
{
    switch (source) {
    case Source::offline: return "offline";
    case Source::live: return "live";
    case Source::blocked: return "blocked";
    case Source::transition: return "transition";
    }
    return "";
}

Json request_for(const ConfigUsersState& state, const char* action, int config_id, std::string_view node)
{
    Json request{{"action", action}, {"config_id", config_id}, {"node", node}};
    if (state.source == Source::offline || !state.run_id.empty()) {
        request["source"] = source_name(state.source);
        request["run_id"] = state.run_id;
    }
    return request;
}

std::string decimal(const Json& value)
{
    return value.is_number_integer() ? value.dump() : std::string(view::string_value(value));
}

std::string exact_id(std::string_view text)
{
    const auto value = parse_unsigned(trim_query(text));
    return value && *value != 0 ? std::to_string(*value) : std::string{};
}

bool not_found(const Json& data)
{
    const auto code = view::string_field(data, "code");
    return code == "not_found" || code == "not-found";
}

bool can_list(const ConfigUsersState& state)
{
    return state.source == Source::offline || allowed(state, "list-users");
}

struct CreateIdSuggestion {
    std::optional<std::uint64_t> id;
    std::string_view issue;
};

CreateIdSuggestion suggest_create_id(const ConfigUsersState& state, const PreviewSession& session)
{
    if (state.mutation_request && state.mutation == Mutation::create && state.mutation_source == Source::live) {
        return {parse_unsigned(state.mutation_id), {}};
    }
    const auto* roster = session.users_roster(state.subscription);
    const bool list_denied = roster && roster->state == UsersRoster::State::lost &&
                             roster->loss_cause == UsersRoster::LossCause::permission;
    if (!can_list(state) || !session.supports_users_roster() || list_denied) {
        return {};
    }
    if (!roster || !roster->sequence || roster->state != UsersRoster::State::ready) {
        return {{}, state.source == Source::live ? "Wait for the account list to refresh, or enter an unused ID." : ""};
    }
    const auto& field = user_field("id");
    const auto bounds = schematic_user_number_bounds(field, explicit_user_id_bounds);
    const auto id = next_sequential_user_id(roster->baseline, bounds,
                                            view::bool_field(field, "gigabytes"), state.recent_live_id);
    return {id, id ? "" : exhausted_user_ids};
}

bool list_stale(const UsersRoster* roster)
{
    return roster &&
           (roster->state == UsersRoster::State::stale || roster->state == UsersRoster::State::error ||
            roster->state == UsersRoster::State::paused || roster->state == UsersRoster::State::lost);
}

void ensure_roster(ConfigUsersState& state, PreviewSession& session, int config_id, std::string_view node,
                   bool replace = false)
{
    const auto* roster = session.users_roster(state.subscription);
    const bool subscribed = roster && roster->state != UsersRoster::State::paused;
    if ((!replace && (subscribed || !state.binding_error.empty())) || !state.list_error.empty() ||
        !can_list(state) || !session.ready() || !session.document_visible() ||
        !session.supports_users_roster()) {
        return;
    }
    auto target = request_for(state, "users_roster_subscribe", config_id, node);
    if (!state.database_generation.empty()) {
        target["database_generation"] = state.database_generation;
    }
    const auto subscription = session.subscribe_users_roster(std::move(target), state.subscription, replace);
    if (!subscription) {
        state.list_error = "The account list connection is unavailable.";
        return;
    }
    state.subscription = subscription;
    state.roster_commits = 0;
    state.query.dirty = true;
    state.list_error.clear();
}

void retry_roster(ConfigUsersState& state, PreviewSession& session)
{
    state.list_error.clear();
    if (!session.ready()) {
        session.start(true);
        return;
    }
    const auto* roster = session.users_roster(state.subscription);
    if (!roster || roster->state == UsersRoster::State::lost || roster->state == UsersRoster::State::paused ||
        !state.binding_error.empty()) {
        ensure_roster(state, session, state.config_id, state.node, true);
    } else {
        session.refresh_users_roster(state.subscription);
    }
}

bool begin_detail(ConfigUsersState& state, PreviewSession& session, int config_id, std::string_view node,
                  std::string_view id, Detail purpose)
{
    if (id.empty() || state.detail_request || !session.ready() || !state.binding_error.empty()) {
        return false;
    }
    const auto target = std::string(id);
    const char* action = state.source == Source::live ? "get_live_config_user" : "get_config_user";
    auto request = request_for(state, action, config_id, node);
    request["user_id"] = target;
    const bool opening = purpose == Detail::open || purpose == Detail::lookup;
    const bool restoring = (purpose == Detail::review || purpose == Detail::reconcile) &&
                           state.editor == Editor::edit && state.user_id == id && state.password.empty() &&
                           state.saved_password.empty() && !state.draft_removed && !state.draft_scope_lost;
    if (state.source == Source::offline) {
        request["include_revision"] = true;
        if (user_field("password").is_object() && (opening || restoring)) {
            request["include_password"] = true;
        }
    }
    state.detail = purpose;
    state.detail_id = target;
    state.detail_error.clear();
    state.detail_request =
        session.submit(std::move(request), state.source == Source::offline ? saved_account_timeout_ms : 5000);
    if (!state.detail_request) {
        state.detail_error = "The account connection is unavailable.";
    }
    return state.detail_request.has_value();
}

void start_mutation(ConfigUsersState& state, PreviewSession& session, Json request, Mutation operation,
                    std::string_view id)
{
    state.mutation = operation;
    state.mutation_id = id;
    state.mutation_source = state.source;
    state.mutation_run = state.run_id;
    state.mutation_database = state.database_generation;
    if (operation == Mutation::create && state.source == Source::live) {
        state.create_target = std::format("account {} in config {} (node {})", id, request.at("config_id").get<int>(),
                                          view::string_field(request, "node"));
    }
    state.mutation_context_changed = false;
    state.create_target_lost = false;
    if (state.source == Source::offline) {
        request["roster"] = true;
    }
    state.mutation_message.clear();
    state.mutation_uncertain = false;
    state.missing_reconciled_create = false;
    state.reconcile_needed = false;
    state.mutation_request =
        session.submit(std::move(request), state.source == Source::offline ? saved_account_timeout_ms : 5000);
    if (!state.mutation_request) {
        state.mutation_message = "The request was unavailable before it was sent.";
    }
    if (state.source == Source::live) {
        clear_secrets(state);
    }
}

void changed_fields(const Json& patch, const Json& original, const Json& current,
                    std::vector<std::string>& changes, const std::string& prefix = {})
{
    for (const auto& [key, value] : patch.items()) {
        const auto path = prefix + '/' + key;
        if (value.is_object()) {
            changed_fields(value, view::field(original, key), view::field(current, key), changes, path);
        } else if (view::field(original, key) != view::field(current, key)) {
            changes.push_back(path);
        }
    }
}

std::string field_label(std::string_view path)
{
    if (is_expiry_field(path)) {
        if (const auto* field = expiry_descriptor(path)) {
            return number_field(*field).label;
        }
    }
    for (const auto& field : editable_numbers(false)) {
        if (path == field.path) {
            return field.label;
        }
    }
    for (const auto* role : {"name", "email", "notes", "network", "enabled"}) {
        if (path.starts_with('/') && path.substr(1) == user_key(role)) {
            return std::string(view::string_field(user_field(role), "label", role));
        }
    }
    return std::string(path);
}

void review_latest(ConfigUsersState& state, const UsersRoster* roster)
{
    const bool keep_traffic = traffic_draft_changed(state);
    const bool keep_traffic_mode = traffic_mode_changed(state);
    const bool keep_expiry = expiry_changed(state.expiry);
    auto original = std::move(state.selected_user);
    const auto& fresh = state.review_user;
    for (auto [role, value] : {std::pair{"name", &state.name}, {"email", &state.email},
                               {"notes", &state.notes}, {"network", &state.network}}) {
        const auto key = user_key(role);
        if (*value == view::string_field(original, key)) {
            *value = view::string_field(fresh, key);
        }
    }
    const auto key = user_key("enabled");
    if (state.enabled == view::bool_field(original, key, true)) {
        state.enabled = view::bool_field(fresh, key, true);
    }
    for (const auto& field : editable_numbers(false)) {
        auto& value = state.numbers[field.path];
        if (value == display_number(original, field) && !state.kept_numbers.contains(field.path)) {
            value = display_number(fresh, field);
        } else {
            state.kept_numbers.emplace(field.path);
        }
    }
    if (!keep_traffic) {
        state.traffic_by_direction = preferred_traffic_mode(fresh);
    }
    state.kept_traffic_mode = keep_traffic_mode;
    load_expiry(state.expiry, fresh, expiry_host_now(state, roster), keep_expiry);
    state.selected_user = std::move(state.review_user);
    state.edit_token = std::move(state.review_token);
    state.review_required = false;
    state.changed_fields.clear();
    state.detail_error.clear();
    state.mutation_uncertain = false;
    state.mutation_message.clear();
}

void load_saved_password(ConfigUsersState& state, const Json& data)
{
    if (state.source != Source::offline || !state.binding_error.empty() || state.draft_removed ||
        state.draft_scope_lost || !state.password.empty() || !state.saved_password.empty()) {
        return;
    }
    const auto password = view::string_field(data, "password");
    if (!password.empty()) {
        clear_secret_input(state.password_input_id);
        state.password = password;
        state.saved_password = password;
    }
}

void apply_detail(ConfigUsersState& state, PreviewSession& session, int config_id, std::string_view node,
                  const PreviewReply& reply)
{
    const auto& data = reply.result;
    const auto* user = &view::field(data, "user");
    const auto token = view::string_field(data, "if_match", view::string_field(data, "edit_token"));
    const auto id = view::string_field(*user, "id");
    if (!reply.ok() || state.detail_id != id || (state.source == Source::live && token.size() != 48)) {
        if (not_found(data) || (state.source == Source::offline && reply.ok() && id.empty())) {
            state.detail_error = std::format("Account {} could not be found.", state.detail_id);
            if (state.detail == Detail::review && state.detail_id == state.user_id) {
                state.draft_removed = true;
            }
            state.missing_reconciled_create = state.detail == Detail::reconcile &&
                                              state.mutation == Mutation::create &&
                                              state.mutation_source == state.source &&
                                              state.mutation_run == state.run_id;
        } else {
            state.detail_error = reply.message.empty() ? "Could not load account details." : reply.message;
        }
        return;
    }

    switch (state.detail) {
    case Detail::open:
    case Detail::lookup:
    case Detail::password: {
        const auto purpose = state.detail;
        if (purpose != Detail::lookup && state.selection != id) {
            break;
        }
        const auto* roster = session.users_roster(state.subscription);
        const auto numeric_id = parse_unsigned(id);
        const bool from_roster = purpose != Detail::lookup && roster && roster->has_visible_baseline();
        if (from_roster && numeric_id && !roster->visible_rows().contains(*numeric_id)) {
            state.detail_error = std::format("Account {} is no longer in the roster.", id);
            break;
        }
        select_user(state, purpose == Detail::password ? Editor::password : Editor::edit, *user);
        state.draft_from_roster = from_roster;
        state.edit_token = token;
        state.detail_clock = users_clock_samples(view::field(data, "host_time_ms"),
                                                 view::field(data, "accounting_time_ms"), reply.received_at);
        if (state.editor == Editor::edit) {
            load_saved_password(state, data);
            load_expiry(state.expiry, *user, expiry_host_now(state, roster), false);
        }
        break;
    }
    case Detail::toggle: {
        const auto* roster = session.users_roster(state.subscription);
        const auto number = parse_unsigned(id);
        const bool present = roster && roster->fresh && number && roster->baseline.contains(*number);
        if (view::bool_field(*user, "enabled") != state.expected_enabled ||
            !allowed(state, "get-user") || !allowed(state, "update-user") || !present) {
            state.mutation_message = "The enabled state or access changed. Review the current account.";
            return;
        }
        Json patch{{"enabled", !state.expected_enabled}};
        auto request = request_for(state, "edit_live_config_user", config_id, node);
        request["user_id"] = id;
        request["if_match"] = token;
        request["user"] = patch;
        start_mutation(state, session, std::move(request), Mutation::toggle, id);
        break;
    }
    case Detail::review:
    case Detail::reconcile:
        if (state.editor == Editor::edit && state.user_id == id) {
            load_saved_password(state, data);
            state.review_user = *user;
            state.review_token = token;
            state.detail_clock =
                users_clock_samples(view::field(data, "host_time_ms"),
                                    view::field(data, "accounting_time_ms"), reply.received_at);
            state.review_required = true;
            state.changed_fields.clear();
            auto review_fields = pending_patch(state, false, session.users_roster(state.subscription)).fields;
            // Policy edits can replace caps or deadlines introduced since the draft opened.
            if (traffic_draft_changed(state)) {
                for (const auto* path : traffic_paths) {
                    if (limit_descriptor(path)) {
                        review_fields[Json::json_pointer(path)] = nullptr;
                    }
                }
            }
            if (expiry_changed(state.expiry)) {
                for (const auto* path : {absolute_expiry_path, first_use_expiry_path}) {
                    if (expiry_descriptor(path)) {
                        review_fields[Json::json_pointer(path)] = nullptr;
                    }
                }
            }
            changed_fields(review_fields, state.selected_user, *user, state.changed_fields);
        } else if (state.detail == Detail::review && state.editor == Editor::password &&
                   state.user_id == id && !state.mutation_uncertain) {
            state.edit_token = token;
            state.review_required = false;
        } else if (state.detail == Detail::reconcile) {
            state.detail_error = std::format("Account {} exists. Review its current details.", id);
        }
        if (state.detail == Detail::reconcile && state.mutation == Mutation::password) {
            state.detail_error = "Live details cannot verify the password. Verify the credential separately.";
        }
        break;
    }
}

bool can_lookup(const ConfigUsersState& state)
{
    return state.source == Source::offline ? state.binding_error.empty() : allowed(state, "get-user");
}

void load_stats_options(ConfigUsersState::StatsOptions& options, PreviewSession& session, int config_id,
                        std::string_view node)
{
    options.request = session.submit({{"action", "user_stats_get_options"}, {"config_id", config_id},
                                      {"node", node}}, 5000);
}

// clang-format off
EM_JS_DEPS(update_node_stats_form, "$stringToNewUTF8");
EM_JS(char*, update_node_stats_form, (unsigned scope, const char* node, bool loaded, bool pending, bool saving,
                                     bool ready, bool transport, bool enabled, const char* path, const char* port,
                                     float x, float y, float width, float x0, float y0, float x1, float y1,
                                     float* height), {
    const event = Module['nodeStats'].options(scope, UTF8ToString(node), !!loaded, !!pending, !!saving, !!ready,
        !!transport, !!enabled, UTF8ToString(path), UTF8ToString(port), x, y, width, x0, y0, x1, y1);
    HEAPF32[height >> 2] = event.height;
    return event.input === null ? 0 : stringToNewUTF8(event.input);
});
// clang-format on

void render_stats_options(ConfigUsersState& state, PreviewSession& session)
{
    auto& options = state.stats_options;
    if (auto reply = session.take_reply(options.request)) {
        if (reply->ok()) {
            options.loaded = true;
            options.enabled = view::bool_field(reply->result, "enabled");
            options.path = view::string_field(reply->result, "base_path");
            const auto& port = view::field(reply->result, "port");
            options.port = port.is_number_integer() && port >= 1 && port <= 65535 ? port.dump() : "";
            options.transport_allowed = view::bool_field(reply->result, "transport_allowed");
            options.previous = view::field(reply->result, "options");
            if (!options.saving) {
                const auto error = view::string_field(reply->result, "route_error");
                if (!error.empty()) {
                    session.add_local_log("warning", error);
                } else if (!options.transport_allowed) {
                    session.add_local_log("warning", "Per-user stats require HTTPS or a panel bound to a numeric loopback address.");
                }
            }
        }
        options.saving = false;
    }
    const auto position = ImGui::GetCursorScreenPos();
    const auto clip = ImGui::GetCurrentWindow()->ClipRect;
    const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    float height = 0;
    auto* text = update_node_stats_form(ImGui::GetID("Node stats form"), state.node.c_str(), options.loaded,
                                        options.request.has_value() || state.drawer_closing,
                                        drawer_saving(state) || state.drawer_closing, session.ready(),
                                        options.transport_allowed, options.enabled, options.path.c_str(),
                                        options.port.c_str(), position.x, position.y, width, clip.Min.x,
                                        clip.Min.y, clip.Max.x, clip.Max.y, &height);
    ImGui::Dummy({width, height});
    if (!text) {
        return;
    }
    const auto event = Json::parse(text, nullptr, false);
    std::free(text);
    if (state.drawer_closing) {
        return;
    }
    const auto action = view::string_field(event, "action");
    options.enabled = view::bool_field(event, "enabled");
    options.path = view::string_field(event, "path");
    options.port = view::string_field(event, "port");
    if (action == "cancel" && !drawer_saving(state)) {
        dismiss_editor(state, session);
    } else if (action == "retry" && !options.request) {
        if (!session.ready()) {
            session.start(true);
        } else {
            load_stats_options(options, session, state.config_id, state.node);
        }
    } else if (action == "save" && options.loaded && !options.request && session.ready()) {
        const auto port = parse_unsigned(options.port);
        if ((options.enabled || !options.path.empty()) && !normalize_user_stats_base_path(options.path)) {
            session.add_local_log("error", "Enter a path up to 128 bytes with a leading slash and ASCII letters, "
                                           "digits, hyphens or underscores in each segment.");
        } else if (!port || *port < 1 || *port > 65535) {
            session.add_local_log("error", "Enter a port from 1 to 65535.");
        } else {
            options.request = session.submit({{"action", "user_stats_set_options"},
                                              {"config_id", state.config_id},
                                              {"node", state.node},
                                              {"previous_options", options.previous},
                                              {"enabled", options.enabled},
                                              {"base_path", options.path},
                                              {"port", *port}},
                                             10000);
            options.saving = options.request.has_value();
        }
    }
}

std::optional<std::uint64_t> request_share_options(PreviewSession& session, int config_id,
                                                   std::string_view node)
{
    return session.submit({{"action", "user_share_get_options"}, {"config_id", config_id}, {"node", node}},
                          5000);
}

void render_share_options(ConfigUsersState& state, PreviewSession& session)
{
    auto& options = state.share_options;
    if (auto reply = session.take_reply(options.request)) {
        const auto revision = view::string_field(reply->result, "options");
        auto saved = read_user_share_template(view::field(reply->result, "template"));
        if (reply->ok() && saved && !revision.empty()) {
            options.draft = *saved;
            options.saved = std::move(*saved);
            options.revision = revision;
            options.editable = view::bool_field(reply->result, "editable");
            options.read_only_reason = view::string_field(reply->result, "reason");
            options.error.clear();
        } else {
            options.error = reply->message.empty() ? "Could not load QR code syntax." : reply->message;
        }
        options.saving = false;
    }

    if (options.revision.empty()) {
        if (view::begin_settings_card("QR code syntax", ImGui::GetContentRegionAvail().x)) {
            if (options.request) {
                view::wrapped("Loading QR code syntax…", Color::secondary_text);
            } else {
                view::wrapped(options.error.empty() ? "QR code syntax is unavailable." : options.error,
                              Color::warning);
                if (theme::button("Retry##share-settings")) {
                    if (session.ready()) {
                        options.request = request_share_options(session, state.config_id, state.node);
                    } else {
                        session.start(true);
                    }
                }
            }
        }
        ImGui::EndChild();
        return;
    }

    const bool editable = session.ready() && options.editable && state.source != Source::transition;
    ImGui::BeginDisabled(!editable || options.request.has_value());
    render_user_share_template(options.draft);
    ImGui::EndDisabled();
    if (!editable) {
        view::wrapped(session.ready() && !options.read_only_reason.empty() ? options.read_only_reason
                                                                           : "QR code syntax is read only.",
                      Color::secondary_text);
    }
    if (!options.error.empty()) {
        view::wrapped(options.error, Color::warning);
    }
    ImGui::BeginDisabled(!editable || options.request || options.draft == options.saved);
    if (theme::button("Save QR syntax")) {
        options.error = validate_user_share_template(options.draft);
        if (options.error.empty()) {
            options.request = session.submit({{"action", "user_share_set_options"},
                                              {"config_id", state.config_id},
                                              {"node", state.node},
                                              {"previous_options", options.revision},
                                              {"template", user_share_template_json(options.draft)}},
                                             10000);
            options.saving = options.request.has_value();
            if (!options.saving) {
                options.error = "The QR code syntax request was unavailable.";
            }
        }
    }
    ImGui::EndDisabled();
}

void update_user_share(ConfigUsersState& state, PreviewSession& session)
{
    auto& share = state.share_account;
    auto reply = session.take_reply(share.request);
    if (!reply) {
        return;
    }
    if (!reply->ok()) {
        share.error = reply->message.empty() ? "Could not load the account share." : reply->message;
        return;
    }
    if (!share.loading_account) {
        auto settings = read_user_share_template(view::field(reply->result, "template"));
        if (!settings || settings->syntax.empty()) {
            share.error = "Set the QR code syntax in Node options first.";
            return;
        }
        share.error = validate_user_share_template(*settings);
        if (!share.error.empty()) {
            return;
        }
        const bool uses_password = user_share_template_uses_password(*settings);
        if (uses_password && state.source != Source::offline) {
            share.error =
                "WaterWall does not expose saved passwords while running. Stop it to share with this syntax.";
            return;
        }
        auto request =
            request_for(state, state.source == Source::offline ? "get_config_user" : "get_live_config_user",
                        state.config_id, state.node);
        request["user_id"] = share.id;
        if (uses_password) {
            request["include_password"] = true;
        }
        share.settings = std::move(*settings);
        share.loading_account = true;
        share.request = session.submit(std::move(request),
                                       state.source == Source::offline ? saved_account_timeout_ms : 5000);
        if (!share.request) {
            share.error = "The account connection is unavailable.";
        }
        return;
    }

    const auto& user = view::field(reply->result, "user");
    if (view::string_field(user, "id") != share.id) {
        share.error = "Could not verify the selected account.";
        return;
    }
    share.name = view::string_field(user, user_key("name"));
    const auto password_entry = reply->result.find("password");
    auto* password =
        password_entry == reply->result.end() ? nullptr : password_entry->get_ptr<std::string*>();
    auto expanded = expand_user_share_template(
        share.settings,
        password && !password->empty() ? std::optional<std::string_view>(*password) : std::nullopt,
        share.name, share.id);
    if (password) {
        clear_secret(*password);
    }
    share.settings = {};
    share.error = std::move(expanded.error);
    if (share.error.empty()) {
        share.qr = encode_user_share_qr(expanded.text);
        if (share.qr) {
            share.text.swap(expanded.text);
        } else {
            share.error = "This link is too large to encode as a QR code.";
        }
    }
    clear_secret(expanded.text);
}

void request_stats_url(ConfigUsersState& state, PreviewSession& session, int config_id, std::string_view node,
                       std::string_view account, StatsUrlAction action)
{
    clear_config_user_stats_link(state, session);
    auto& link = state.stats_link;
    link.account = account;
    link.action = action;
    link.request = session.submit(
        {{"action", "user_stats_copy_url"}, {"config_id", config_id}, {"node", node}, {"user_id", account}},
        state.source == Source::offline ? saved_account_timeout_ms : 10000);
}

void update_stats_link(ConfigUsersState::StatsLink& link, PreviewSession& session)
{
    if (auto reply = session.take_reply(link.request)) {
        const auto* url =
            reply->ok() ? view::field(reply->result, "url").get_ptr<const std::string*>() : nullptr;
        if (url && (url->starts_with("https://") || url->starts_with("http://"))) {
            if (link.action == StatsUrlAction::copy) {
                link.clipboard = request_clipboard_copy(url->c_str());
            } else {
                link.url = *url;
            }
        } else if (link.action == StatsUrlAction::display) {
            link.error = reply->message;
        } else if (reply->ok()) {
            session.add_local_log("error", "Wave returned an invalid stats URL.");
        }
    }
    if (link.clipboard) {
        const auto result = clipboard_copy_result(link.clipboard);
        if (result != 0) {
            link.clipboard = 0;
            const char* paste_hint = link.action == StatsUrlAction::display
                                         ? "Clipboard unavailable. Select the stats URL to copy it manually."
                                         : "Clipboard unavailable. Copy the stats URL from the Access tab.";
            session.add_local_log(result > 0 ? "success" : "warning",
                                  result > 0 ? "Stats URL copied." : paste_hint);
        }
    }
}

void render_readonly_link(const char* label, const std::string& url, float width)
{
    ImGui::SetNextItemWidth(width);
    // The native read-only field handles selection and the browser's Copy command.
    ImGui::InvisibleButton(label, {ImGui::CalcItemWidth(), ImGui::GetFrameHeight()});
    node_stats_control("url", label, url.c_str());
}

void update_roster_stats_copy(ConfigUsersState& state, PreviewSession& session)
{
    auto& link = state.stats_link;
    if (link.account.empty()) {
        return;
    }
    if (link.action != StatsUrlAction::copy || state.selection != link.account ||
        !session.document_visible() || !session.ready() || !can_lookup(state)) {
        clear_config_user_stats_link(state, session);
        return;
    }
    update_stats_link(link, session);
}

void render_drawer_stats_link(ConfigUsersState& state, PreviewSession& session, int config_id,
                              std::string_view node)
{
    // Reopening can draw the previously selected tab before ImGui selects Account.
    if (state.open_account || state.drawer_closing || !session.document_visible()) {
        return;
    }
    ImGui::SeparatorText("Stats URL");
    if (!session.ready() || !can_lookup(state) || state.draft_removed || state.draft_scope_lost ||
        state.review_required || state.mutation_uncertain) {
        clear_config_user_stats_link(state, session);
        view::wrapped("Stats URL unavailable.", Color::secondary_text);
        return;
    }
    auto& link = state.stats_link;
    if (link.action != StatsUrlAction::display || link.account != state.user_id) {
        request_stats_url(state, session, config_id, node, state.user_id, StatsUrlAction::display);
    }
    update_stats_link(link, session);
    if (link.request) {
        view::wrapped("Loading stats URL…", Color::secondary_text);
    } else if (link.url.empty()) {
        view::wrapped(link.error.empty() ? "Could not load the stats URL." : link.error,
                      Color::secondary_text);
        if (theme::button("Retry stats URL")) {
            request_stats_url(state, session, config_id, node, state.user_id, StatsUrlAction::display);
        }
    } else {
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        render_readonly_link("Private stats URL", link.url, -(view::button_width("Copy") + gap));
        ImGui::SameLine();
        ImGui::BeginDisabled(link.clipboard != 0);
        const bool copy = theme::button("Copy");
        if (node_stats_control("copy", "Copy stats URL") || copy) {
            link.clipboard = request_clipboard_copy(link.url.c_str());
        }
        ImGui::EndDisabled();
    }
}

bool can_edit(const ConfigUsersState& state)
{
    return state.source == Source::offline ? state.editable && state.binding_error.empty()
                                           : allowed(state, "get-user") && allowed(state, "update-user");
}

bool can_create(const ConfigUsersState& state)
{
    return state.source == Source::offline ? state.editable && state.binding_error.empty()
                                           : allowed(state, "create-user");
}

bool can_change_password(const ConfigUsersState& state)
{
    return allowed(state, "get-user") && allowed(state, "change-user-password");
}

bool can_review_draft(const ConfigUsersState& state)
{
    return !state.draft_scope_lost && !state.draft_removed &&
           (state.editor == Editor::edit ? can_edit(state)
                                          : state.editor == Editor::password && !state.mutation_uncertain &&
                                                can_change_password(state));
}

void apply_mutation(ConfigUsersState& state, PreviewSession& session, const PreviewReply& reply)
{
    const auto& data = reply.result;
    const auto outcome = view::string_field(data, "outcome");
    const auto id = view::string_field(data, "user_id", view::string_field(data, "id"));
    const bool was_live = state.mutation_source == Source::live;
    const bool assigned = !was_live && state.mutation == Mutation::create && state.mutation_id.empty();
    const bool applied = (!state.mutation_context_changed || state.create_target_lost) && reply.ok() &&
                         !id.empty() && (assigned || id == state.mutation_id) && (!was_live || outcome == "applied");
    const bool live_create = was_live && state.mutation == Mutation::create;
    const bool duplicate = live_create && reply.status == PreviewReply::Status::rejected &&
                           outcome == "rejected" && view::string_field(data, "code") == "id_exists";
    if (live_create && (applied || duplicate) && !state.create_target_lost && !state.mutation_context_changed) {
        state.recent_live_id = std::max(state.recent_live_id, parse_unsigned(state.mutation_id).value_or(0));
    }
    if (applied) {
        state.mutation_message.clear();
        if (state.mutation != Mutation::toggle && !state.create_target_lost) {
            dismiss_editor(state, session);
        }
        if (was_live) {
            if (state.mutation == Mutation::create) {
                session.add_local_log("success", "WaterWall confirmed creation of " + state.create_target + '.');
                if (state.create_target_lost) {
                    state.mutation_message =
                        "WaterWall confirmed creation of " + state.create_target + " in the original database.";
                    return;
                }
                state.selection = state.mutation_id;
                state.selection_from_roster = false;
            }
        } else if (state.mutation == Mutation::remove && state.selection == state.mutation_id) {
            state.selection.clear();
            state.selection_from_roster = false;
        }
        if (!reply.feedback_in_logs_only && !live_create) {
            if (!reply.message.empty()) {
                session.add_local_log("success", reply.message);
            } else if (was_live) {
                session.add_local_log("success", "Applied to the running core. WaterWall saves it on its normal schedule.");
            }
        }
        return;
    }

    if ((state.mutation_context_changed && outcome != "not_sent" && outcome != "rejected") || outcome == "unknown" ||
        reply.status == PreviewReply::Status::timed_out ||
        reply.status == PreviewReply::Status::disconnected || reply.ok()) {
        if (live_create) {
            auto receipt = "Outcome unknown for " + state.create_target +
                           ". Check the original database before submitting another create.";
            session.add_local_log("warning", receipt);
            if (state.create_target_lost) {
                state.mutation_message = std::move(receipt);
                return;
            }
            if (state.editor == Editor::add) {
                const auto field = number_field(user_field("id"));
                state.numbers[field.path] = display_number(Json{{"id", state.mutation_id}}, field);
            }
        }
        state.mutation_uncertain = true;
        state.mutation_message = state.mutation_id.empty()
                                     ? "Outcome unknown. Refresh the database before taking another action."
                                     : std::format("Outcome unknown for account {}. Check its current state before "
                                                   "taking another action.", state.mutation_id);
        state.reconcile_needed = !state.mutation_id.empty();
    } else if (duplicate && !state.create_target_lost && !state.mutation_context_changed) {
        session.refresh_users_roster(state.subscription);
        state.mutation_message = std::format("Account {} already exists. Review the ID and re-enter the password.",
                                             state.mutation_id);
    } else if (outcome == "conflict") {
        state.mutation_message = "Account configuration changed. Review the current values before saving.";
        state.review_required = state.editor == Editor::edit;
        if (!was_live && state.review_required) {
            if (state.password.empty() || state.password == state.saved_password) {
                clear_secrets(state);
            } else {
                state.mutation_message += " Saving will replace the current password.";
            }
        }
        state.reconcile_needed = state.review_required;
        if (state.mutation == Mutation::password) {
            // Reopening the password action obtains a new token and requires a fresh credential.
            select_user(state, Editor::none);
        }
    } else if (was_live || !reply.feedback_in_logs_only || reply.status != PreviewReply::Status::rejected) {
        state.mutation_message = reply.message.empty()
                                     ? "Wave could not confirm the change. Refresh users before retrying."
                                     : reply.message;
        if (was_live && outcome == "not_sent" && state.editor == Editor::edit && state.edit_token.empty()) {
            state.review_required = true;
        }
    }
}

void updates(ConfigUsersState& state, PreviewSession& session, int config_id, std::string_view node)
{
    if (auto reply = session.take_reply(state.detail_request)) {
        apply_detail(state, session, config_id, node, *reply);
    }
    if (auto reply = session.take_reply(state.mutation_request)) {
        apply_mutation(state, session, *reply);
    }
    if (auto reply = session.take_reply(state.status_request)) {
        const auto& status = view::field(reply->result, "status");
        if (reply->ok() && status.is_object()) {
            state.database_status = status;
            state.status_error.clear();
        } else {
            state.status_error = reply->message.empty() ? "Could not load database status." : reply->message;
        }
    }
    if (state.drawer_closing || !session.ready() || !state.binding_error.empty() ||
        (state.source != Source::live && state.source != Source::offline)) {
        return;
    }

    if (state.reconcile_needed && !state.detail_request && !state.draft_scope_lost) {
        const bool original_database = state.mutation_database.empty() ? state.mutation_run == state.run_id
                                                                      : state.mutation_database == state.database_generation;
        if (state.mutation == Mutation::create && state.mutation_source == Source::live &&
            !original_database) {
            state.reconcile_needed = false;
            state.detail_error = "Check the original database for this account ID. Its source has changed.";
        } else if (can_lookup(state)) {
            if (begin_detail(state, session, config_id, node, state.mutation_id, Detail::reconcile)) {
                state.reconcile_needed = false;
            }
        } else {
            state.detail_error = "Access does not include account lookup. Verify the account using "
                                 "an authorized client or inspect the database after WaterWall stops.";
        }
    }
    if (state.review_required && state.detail_error.empty() && state.review_user.is_null() &&
        !state.detail_request && !state.mutation_request && can_review_draft(state)) {
        begin_detail(state, session, config_id, node, state.user_id, Detail::review);
    }
}

const char* editor_title(const ConfigUsersState& state)
{
    switch (state.editor) {
    case Editor::add: return "Add user";
    case Editor::edit:
        return state.source == Source::live && !can_edit(state) ? "Account details" : "Edit user";
    case Editor::remove: return "Delete user";
    case Editor::password: return "Change password";
    case Editor::reset_traffic: return "Reset traffic";
    case Editor::options:
        return "User options";
    case Editor::share:
        return "Share user";
    case Editor::none: return "";
    }
    return "";
}

std::string roster_action_prompt(const ConfigUsersState& state)
{
    if (state.editor == Editor::reset_traffic) {
        return std::format("Reset charged upload and download to zero for account {}?", state.user_id);
    }
    if (state.name.empty()) {
        return std::format("Delete account {} from {}?", state.user_id, state.node);
    }
    return std::format("Delete {} (ID {}) from {}?", state.name, state.user_id, state.node);
}

void save_editor(ConfigUsersState& state, PreviewSession& session, int config_id, std::string_view node,
                 UserPatch patch, bool password_changed, std::optional<std::uint64_t> suggested_id)
{
    const bool creating = state.editor == Editor::add;
    const bool password_only = state.editor == Editor::password;
    const bool live = state.source == Source::live;
    const char* action = live ? creating        ? "create_live_config_user"
                              : password_only ? "change_live_config_user_password"
                                              : "edit_live_config_user"
                              : creating      ? "create_config_user"
                                              : "edit_config_user";
    auto request = request_for(state, action, config_id, node);
    const auto mutation = creating ? Mutation::create : password_only ? Mutation::password : Mutation::edit;
    std::string id = creating ? decimal(view::field(patch.fields, "id")) : state.user_id;
    if (live && creating && id.empty()) {
        if (!suggested_id) {
            const auto field = number_field(user_field("id"));
            try {
                std::random_device random;
                std::uniform_int_distribution<std::uint64_t> distribution(field.bounds.minimum, field.bounds.maximum);
                const auto assigned = distribution(random);
                suggested_id = field.gigabytes ? assigned * bytes_per_megabyte : assigned;
            } catch (const std::system_error&) {
                state.mutation_message = "Could not assign an ID. Enter an explicit account ID.";
                return;
            }
        }
        id = std::to_string(*suggested_id);
        patch.fields["id"] = id;
    }
    if (!creating && !state.edit_token.empty()) {
        request["if_match"] = state.edit_token;
    }
    if (!creating || live) {
        request["user_id"] = id;
    }
    if (password_only) {
        request["password"] = state.password;
    } else {
        if (password_changed) {
            patch.fields[std::string(user_key("password"))] = state.password;
        }
        request["user"] = std::move(patch.fields);
    }
    start_mutation(state, session, std::move(request), mutation, id);
}

void render_feedback(const ConfigUsersState& state)
{
    if (!state.detail_error.empty()) {
        view::wrapped(state.detail_error, Color::warning);
    }
    if (!state.mutation_message.empty()) {
        view::wrapped(state.mutation_message, state.mutation_uncertain ? Color::warning : Color::secondary_text);
    }
}

void render_review(ConfigUsersState& state, PreviewSession& session, int config_id, std::string_view node)
{
    if (state.missing_reconciled_create && state.mutation_uncertain && state.editor == Editor::add) {
        if (theme::button("Review draft and keep account ID")) {
            state.mutation_uncertain = false;
            state.missing_reconciled_create = false;
            state.review_required = false;
            state.mutation_message.clear();
            state.detail_error.clear();
        }
        return;
    }
    if (!state.review_required) {
        return;
    }
    if (state.editor == Editor::add) {
        view::wrapped("The account source changed. Review the draft for this database.", Color::warning);
        ImGui::BeginDisabled(!can_create(state) || state.mutation_uncertain || state.mutation_request);
        if (theme::button("Review draft for this source")) {
            state.review_required = false;
            state.detail_error.clear();
        }
        ImGui::EndDisabled();
        return;
    }
    if (state.review_user.is_object()) {
        if (state.changed_fields.empty()) {
            view::wrapped("Review the current account before resubmitting your draft.", Color::warning);
        } else {
            std::string changes = "Changed since you opened the draft";
            for (const auto& field : state.changed_fields) {
                changes += changes.ends_with("draft") ? " · " : ", ";
                changes += field_label(field);
            }
            view::wrapped(changes, Color::warning);
        }
        for (const auto& field : state.changed_fields) {
            const Json::json_pointer path(field);
            const auto& user = state.review_user;
            const auto current = user.contains(path) ? &user.at(path) : nullptr;
            auto value = !current || current->is_null() ? "Unset"
                       : current->is_string() && current->get_ref<const std::string&>().empty() ? "Empty"
                       : current->is_string() ? current->get<std::string>()
                                              : current->dump();
            for (const auto& number : editable_numbers(false)) {
                if (field == number.path && number.gigabytes && current && !current->is_null()) {
                    value = std::format("{} ({} bytes)", display_number(user, number), value);
                    break;
                }
            }
            view::wrapped(std::format("Current {} · {}", field_label(field), value), Color::secondary_text);
        }
        if (theme::button("Review latest values and keep draft")) {
            review_latest(state, session.users_roster(state.subscription));
        }
    } else if (!state.detail_request && !state.mutation_request && !state.mutation_uncertain) {
        view::wrapped(can_review_draft(state) ? "Fresh account details are required before saving this draft."
                                             : "Access to save this account is unavailable.", Color::warning);
        if (can_review_draft(state) && !state.detail_error.empty() && theme::button("Retry account lookup")) {
            begin_detail(state, session, config_id, node, state.user_id, Detail::review);
        }
    }
}

std::string live_account_summary(const ConfigUsersState& state, const PreviewSession& session);

void render_editor(ConfigUsersState& state, PreviewSession& session, int config_id, std::string_view node)
{
    const bool creating = state.editor == Editor::add;
    const bool password_only = state.editor == Editor::password;
    const bool online = state.source == Source::live;
    const auto* roster = session.users_roster(state.subscription);
    const bool available = session.ready() && (state.source == Source::offline || state.source == Source::live);
    const bool granted = creating        ? can_create(state)
                         : password_only ? can_change_password(state)
                                         : can_edit(state);
    const bool editable = available && granted && !view::bool_field(state.selected_user, "oversized");
    const bool pending = state.mutation_request.has_value() || state.detail_request.has_value();
    const bool writable = editable && !pending && !state.review_required && !state.mutation_uncertain &&
                          !state.draft_scope_lost &&
                          !state.draft_removed && (!online || creating || state.edit_token.size() == 48);
    const auto suggestion = creating ? suggest_create_id(state, session) : CreateIdSuggestion{};
    const bool show_save = granted || creating || password_only;
    const char* save_label = creating        ? "Create user"
                             : password_only ? "Change password###save-password"
                                             : "Save user";
    const char* close_label = granted && !state.mutation_uncertain ? "Cancel" : "Close";
    constexpr char password_label[] = "Change password";
    const bool show_password = state.editor == Editor::edit && can_change_password(state);
    bool password_inline = true;
    bool spinner_inline = true;
    ImGui::SeparatorText(editor_title(state));
    render_feedback(state);
    if (state.draft_removed) {
        view::wrapped("This account was removed. Its draft can no longer be saved.", Color::warning);
    } else if (state.draft_scope_lost) {
        view::wrapped("The account source could not be verified. Reopen the account before saving.", Color::warning);
    } else {
        render_review(state, session, config_id, node);
    }
    if (password_only) {
        view::wrapped(std::format("Account {}", state.user_id));
        edit_password(state, "New password", "Required", {}, writable);
    } else if (theme::begin_tab_bar("User editor sections")) {
        for (const auto section : {Section::account, Section::access, Section::stats}) {
            if (creating && section == Section::stats) {
                continue;
            }
            const bool reset_account = state.open_account && section == Section::account;
            const auto flags = reset_account ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
            if (!theme::begin_tab_item(section_name(section), flags)) {
                continue;
            }
            state.section = section;
            if (section != Section::access && state.stats_link.action == StatsUrlAction::display) {
                clear_config_user_stats_link(state, session);
            }
            if (reset_account) {
                ImGui::SetNextWindowScroll({0, 0});
                state.open_account = false;
            }
            const auto available = ImGui::GetContentRegionAvail();
            const auto spacing = ImGui::GetStyle().ItemSpacing;
            const float row_height = ImGui::GetFrameHeightWithSpacing();
            float footer_height = row_height;
            float row_width = view::button_width(close_label);
            if (show_save) {
                row_width += view::button_width(save_label) + spacing.x;
            }
            const auto fit_action = [&](float width) {
                if (row_width + spacing.x + width <= available.x) {
                    row_width += spacing.x + width;
                    return true;
                }
                row_width = width;
                footer_height += row_height;
                return false;
            };
            if (section == Section::account && show_password) {
                password_inline = fit_action(view::button_width(password_label));
            }
            if (pending) {
                spinner_inline = fit_action(busy_spinner_width);
            }
            if (!state.validation.empty()) {
                const auto* start = state.validation.data();
                footer_height +=
                    ImGui::CalcTextSize(start, start + state.validation.size(), false, available.x).y +
                    spacing.y;
            }
            const float height = std::max(3 * row_height, available.y - footer_height);
            if (ImGui::BeginChild("User fields", {0, height}, ImGuiChildFlags_Borders)) {
                capture_scroll_bounds(state);
                ImGui::PushTextWrapPos();
                if (section == Section::stats) {
                    render_activity(state.selected_user, live_rate_row(state, session, state.user_id));
                    if (online) {
                        view::wrapped(live_account_summary(state, session), Color::secondary_text);
                    }
                } else {
                    if (section == Section::account) {
                        render_account(state, creating, writable);
                    } else {
                        ImGui::BeginDisabled(!writable);
                        render_other_fields(state, creating, suggestion.id);
                        ImGui::EndDisabled();
                    }
                    if (!creating && section == Section::access) {
                        render_drawer_stats_link(state, session, config_id, node);
                        render_saved_policies(state.selected_user);
                    }
                }
                ImGui::PopTextWrapPos();
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    auto patch = password_only ? UserPatch{} : pending_patch(state, creating, roster);
    auto previous_validation = std::exchange(state.validation, std::move(patch.issue));
    if (creating && state.numbers.at("/id").empty() && state.validation.empty()) {
        state.validation = suggestion.issue;
    }
    const auto password_key = user_key("password");
    const bool password_changed =
        !state.password.empty() && (creating || password_only || state.password != state.saved_password);
    if (show_save) {
        const bool password_required = password_only || (creating && !password_key.empty());
        ImGui::BeginDisabled(
            !writable || !state.validation.empty() || (password_required && !password_changed) ||
            (!creating && !password_only && patch.fields.empty() && !password_changed));
        if (theme::button(save_label)) {
            save_editor(state, session, config_id, node, std::move(patch), password_changed, suggestion.id);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
    }
    ImGui::BeginDisabled(state.mutation_request.has_value());
    if (theme::button(close_label)) {
        dismiss_editor(state, session);
    }
    ImGui::EndDisabled();
    if (state.editor == Editor::edit && state.section == Section::account && show_password) {
        if (password_inline) {
            ImGui::SameLine();
        }
        const bool ready = available && !pending && !state.review_required && !state.mutation_uncertain &&
                           !state.draft_removed && !state.draft_scope_lost && state.edit_token.size() == 48 &&
                           patch.fields.empty() && state.validation.empty();
        ImGui::BeginDisabled(!ready);
        if (theme::button(password_label)) {
            clear_secrets(state);
            state.editor = Editor::password;
            state.hide_password = false;
        }
        ImGui::EndDisabled();
        if (!patch.fields.empty()) {
            ImGui::SetItemTooltip("Save or cancel your account edits before changing the password.");
        }
    }
    if (pending) {
        if (spinner_inline) {
            ImGui::SameLine();
            if (password_only && ImGui::GetContentRegionAvail().x < busy_spinner_width) {
                ImGui::NewLine();
            }
        }
        draw_busy_spinner(ImGui::GetFrameHeight());
    }
    // Use the message measured before drawing the fields. Submission uses the current validation result.
    const auto& footer_validation = password_only ? state.validation : previous_validation;
    if (!footer_validation.empty()) {
        view::wrapped(footer_validation, Color::error);
    }
}

std::string format_bytes(double bytes)
{
    constexpr std::array units{"B", "kB", "MB", "GB", "TB", "PB", "EB"};
    std::size_t unit = 0;
    while (unit + 1 < units.size() && bytes >= 1'000) {
        bytes /= 1'000;
        ++unit;
    }
    return unit == 0 ? std::format("{} B", std::round(bytes * 10) / 10) : std::format("{:.1f} {}", bytes, units[unit]);
}

std::string usage_label(const std::optional<UserTraffic>& traffic)
{
    return traffic ? format_bytes(static_cast<double>(traffic->total())) : "Unavailable";
}

std::string rate_label(const UsersRosterRow* row, bool upload)
{
    if (!row || !row->rates) {
        return "Unavailable";
    }
    const double rate = upload ? row->rates->upload : row->rates->download;
    return rate > 0 && rate < 0.1 ? "<0.1 B/s" : format_bytes(rate) + "/s";
}

std::string expiry_label(Expiry expiry)
{
    switch (expiry.state) {
    case ExpiryState::pending: return "Awaiting first use";
    case ExpiryState::unlimited: return "Unlimited";
    case ExpiryState::unavailable: return "Unavailable";
    case ExpiryState::timed: {
        if (expiry.remaining == 0) {
            return "Expired";
        }
        const auto days =
            expiry.remaining / milliseconds_per_day + (expiry.remaining % milliseconds_per_day != 0);
        return std::format("{} {}", days, days == 1 ? "day" : "days");
    }
    }
    return {};
}

std::string account_summary(const UsersRosterRow& row, const UsersClockSamples& clock, Source source,
                            const UsersRosterRow* live_row)
{
    return std::format(
        "{} is {}. Group {}. Traffic usage {}. Avg upload speed {}. Avg download speed {}. Days Left {}.",
        row.id, row.enabled ? "enabled" : "disabled",
        row.group.value_or(0) == 0 ? "Default" : std::to_string(*row.group),
        usage_label(live_row ? live_row->traffic : row.traffic), rate_label(live_row, true),
        rate_label(live_row, false),
        expiry_label(effective_expiry(row, clock, source == Source::live, emscripten_get_now())));
}

std::string live_account_summary(const ConfigUsersState& state, const PreviewSession& session)
{
    const auto row = users_roster_row(state.selected_user, true);
    return row ? "Account " + account_summary(*row, state.detail_clock, state.source,
                                               live_rate_row(state, session, state.user_id)) : std::string{};
}

const UsersRosterRow* find_row(const UsersRoster* roster, std::uint64_t id)
{
    if (!roster) {
        return nullptr;
    }
    const auto& rows = roster->visible_rows();
    const auto it = rows.find(id);
    return it == rows.end() ? nullptr : &it->second;
}

const UsersRosterRow* find_row(const UsersRoster* roster, std::string_view id)
{
    const auto number = parse_unsigned(id);
    return number ? find_row(roster, *number) : nullptr;
}

const UsersRosterRow* live_rate_row(const ConfigUsersState& state, const PreviewSession& session, std::string_view id)
{
    const auto* roster = session.users_roster(state.subscription);
    return state.source == Source::live && session.ready() && roster && roster->fresh && roster->sequence
               ? find_row(roster, id) : nullptr;
}

void invalidate_roster_access(ConfigUsersState& state, PreviewSession& session, UsersRoster::LossCause cause)
{
    cancel_bulk_actions(state, session);
    using Cause = UsersRoster::LossCause;
    const bool list_denial = cause == Cause::permission && state.source == Source::live;
    const bool saved_config_error = cause == Cause::config_unverified && state.source == Source::offline;
    const bool identity_lost = !list_denial && !saved_config_error;
    state.editable = false;
    state.query.dirty = true;
    state.options_id.clear();
    clear_config_user_stats_link(state, session);
    clear_config_user_share(state, session);
    if (state.selection_from_roster || !list_denial) {
        state.selection.clear();
        state.selection_from_roster = false;
    }
    if (!list_denial) {
        clear_secrets(state);
    }
    if (state.detail_request && state.detail == Detail::reconcile && !identity_lost) {
        state.reconcile_needed = true;
    }
    if (!list_denial || state.detail != Detail::lookup) {
        session.abandon(state.detail_request);
    }
    state.edit_token.clear();
    state.review_token.clear();
    state.review_user = nullptr;
    state.changed_fields.clear();
    if (!state.mutation_uncertain) {
        state.detail_error.clear();
    }
    if (identity_lost) {
        state.recent_live_id = 0;
        if (state.editor == Editor::add) {
            select_user(state, Editor::none);
        } else if (state.editor != Editor::none) {
            state.draft_scope_lost = true;
        }
        if (state.mutation == Mutation::create && state.mutation_source == Source::live &&
            (state.mutation_request || state.mutation_uncertain || state.missing_reconciled_create)) {
            // A pending acknowledgement still belongs to the original target. A new lookup cannot verify it.
            state.create_target_lost = true;
            state.reconcile_needed = false;
            state.mutation_uncertain = false;
            state.missing_reconciled_create = false;
            state.mutation_message = std::format("Check account {} in the original database.", state.mutation_id);
        }
    } else if (state.editor == Editor::edit || state.editor == Editor::password) {
        state.review_required = true;
    }
}

void consume_identity_loss(ConfigUsersState& state, PreviewSession& session)
{
    if (state.processed_roster_loss != state.subscription && session.lost_users_roster_identity(state.subscription)) {
        state.processed_roster_loss = state.subscription;
        invalidate_roster_access(state, session, UsersRoster::LossCause::identity);
    }
}

void sync_roster(ConfigUsersState& state, PreviewSession& session)
{
    const auto* roster = session.users_roster(state.subscription);
    if (!roster) {
        if (state.subscription) {
            state.subscription.reset();
            state.query.dirty = true;
        }
        return;
    }
    if (roster->state == UsersRoster::State::lost) {
        if (state.processed_roster_loss != roster->subscription) {
            state.processed_roster_loss = roster->subscription;
            if (roster->loss_cause != UsersRoster::LossCause::config_unverified || state.binding_error.empty()) {
                invalidate_roster_access(state, session, roster->loss_cause);
            }
        }
        return;
    }
    if (state.source == Source::offline && state.binding_error.empty() && roster->has_visible_baseline()) {
        state.editable = roster->sequence.has_value();
    }
    if (!roster->sequence || roster->commits == state.roster_commits) {
        return;
    }
    state.roster_commits = roster->commits;
    if (state.selecting && !state.bulk.open()) {
        std::erase_if(state.selected_ids, [&](auto id) { return !roster->baseline.contains(id); });
    }
    if (state.recent_live_id && roster->baseline.contains(state.recent_live_id)) {
        state.recent_live_id = 0;
    }
    const auto contains = [&](std::string_view id) {
        const auto number = parse_unsigned(id);
        return number && roster->baseline.contains(*number);
    };
    if (!state.selection.empty()) {
        if (contains(state.selection)) {
            state.selection_from_roster = true;
        } else if (state.selection_from_roster) {
            state.selection.clear();
            state.selection_from_roster = false;
        }
    }
    if (!state.options_id.empty() && !contains(state.options_id)) {
        state.options_id.clear();
    }
    if (state.detail_request && state.detail == Detail::toggle && !contains(state.detail_id)) {
        session.abandon(state.detail_request);
    }
    if (state.draft_from_roster && !state.user_id.empty() && !contains(state.user_id)) {
        state.draft_removed = true;
        state.edit_token.clear();
        session.abandon(state.detail_request);
        clear_secrets(state);
    }
}

void select_account(ConfigUsersState& state, PreviewSession& session, std::string_view id)
{
    if (state.selection != id) {
        clear_config_user_stats_link(state, session);
    }
    if (state.detail == Detail::lookup ||
        (state.detail_id != id && (state.detail == Detail::open || state.detail == Detail::password))) {
        session.abandon(state.detail_request);
    }
    state.selection = id;
    state.selection_from_roster = true;
}

void toggle_account(ConfigUsersState& state, PreviewSession& session, int config_id, std::string_view node,
                    std::string_view id, bool enabled)
{
    select_account(state, session, id);
    if (state.source == Source::live) {
        state.expected_enabled = enabled;
        begin_detail(state, session, config_id, node, id, Detail::toggle);
        return;
    }
    auto request = request_for(state, "edit_config_user", config_id, node);
    request["user_id"] = id;
    request["user"] = Json{{"enabled", !enabled}};
    start_mutation(state, session, std::move(request), Mutation::toggle, id);
}

const char* column_label(Column column)
{
    switch (column) {
    case Column::id: return "ID";
    case Column::name: return "Name";
    case Column::enabled: return "Enable";
    case Column::options:
        return "Actions";
    case Column::traffic_usage: return "Traffic usage";
    case Column::upload_speed: return "Avg upload speed";
    case Column::download_speed: return "Avg download speed";
    case Column::expiry: return "Days Left";
    case Column::group: return "Group";
    }
    return "";
}

constexpr std::array columns{Column::id, Column::name, Column::enabled, Column::options,
                             Column::traffic_usage, Column::upload_speed, Column::download_speed, Column::expiry, Column::group};

void draw_clipped_label(ImVec2 position, float width, std::string_view label, bool tooltip = false)
{
    if (ImGui::IsItemVisible()) {
        const auto height = ImGui::GetTextLineHeight();
        const auto end = label.data() + label.size();
        ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), position, {position.x + width, position.y + height},
                                  position.x + width, label.data(), end, nullptr);
        if ((tooltip || ImGui::CalcTextSize(label.data(), end).x > width) &&
            (ImGui::IsItemHovered() || ImGui::IsItemFocused())) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::clamp(ImGui::GetIO().DisplaySize.x - 40, 1.0f, 480.0f));
            view::text(label);
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }
}

bool clipped_cell(const char* widget, std::string_view label, bool selected, bool tooltip = false)
{
    ImGui::AlignTextToFramePadding();
    const auto position = ImGui::GetCursorScreenPos();
    const auto width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 size{width, ImGui::GetTextLineHeight()};
    bool activated = false;
    if (widget) {
        activated = ImGui::Selectable(widget, selected, ImGuiSelectableFlags_None, size);
    } else {
        ImGui::Dummy(size);
    }
    draw_clipped_label(position, width, label, tooltip);
    return activated;
}

void render_options(ConfigUsersState& state, PreviewSession& session, int config_id, std::string_view node,
                    const UsersRoster* roster, bool ready)
{
    if (!ImGui::BeginPopup("Account options")) {
        return;
    }
    const auto* user = find_row(roster, state.options_id);
    if (!user) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    const auto id = state.options_id;
    const bool offline = state.source == Source::offline;
    const bool detail_allowed =
        ready && !user->limited_detail && can_lookup(state) && (!offline || state.editable);
    if (ImGui::MenuItem("Share", nullptr, false, detail_allowed)) {
        select_account(state, session, id);
        select_user(state, Editor::share);
        clear_user_share(state.share_account, session);
        state.share_account.id = id;
        state.share_account.name = user->name;
        state.share_account.request = request_share_options(session, config_id, node);
        if (!state.share_account.request) {
            state.share_account.error = "The account connection is unavailable.";
        }
    }
    ImGui::Separator();
    if (ImGui::MenuItem(offline ? "Edit" : "Account details", nullptr, false, detail_allowed)) {
        select_account(state, session, id);
        begin_detail(state, session, config_id, node, id, Detail::open);
    }
    if (can_change_password(state) && ImGui::MenuItem("Change password", nullptr, false, ready)) {
        select_account(state, session, id);
        begin_detail(state, session, config_id, node, id, Detail::password);
    }
    const bool can_confirm = offline && ready && can_edit(state);
    const bool reset = ImGui::MenuItem(offline ? "Reset traffic" : "Reset traffic (stop WaterWall first)",
                                       nullptr, false, can_confirm);
    if (ImGui::MenuItem("Copy stats URL", nullptr, false, ready && can_lookup(state))) {
        request_stats_url(state, session, config_id, node, id, StatsUrlAction::copy);
    }
    bool remove = false;
    if (offline) {
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Text, theme::rgba(Color::error));
        remove = ImGui::MenuItem("Delete user", nullptr, false, can_confirm);
        ImGui::PopStyleColor();
    }
    if (remove || reset) {
        select_account(state, session, id);
        select_user(state, reset ? Editor::reset_traffic : Editor::remove,
                    {{"id", id}, {"name", user->name}});
        state.draft_from_roster = true;
    }
    ImGui::EndPopup();
}

void render_rows(ConfigUsersState& state, PreviewSession& session, int config_id, std::string_view node,
                 const UsersRoster* roster, bool narrow)
{
    const bool compact = narrow || ImGui::GetContentRegionAvail().x < 50 * ImGui::GetFontSize();
    const auto flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter |
                       ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable | ImGuiTableFlags_Hideable |
                       ImGuiTableFlags_Sortable | ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY |
                       ImGuiTableFlags_SizingFixedFit;
    const auto table_id = compact ? "Compact users table" : "Users table";
    if (!ImGui::BeginTable(table_id, columns.size(), flags, {0, 0})) {
        return;
    }
    const ImVec2 enable_switch_size{
        ImGui::CalcTextSize(column_label(Column::enabled)).x + ImGui::GetFontSize(), ImGui::GetFrameHeight()};
    for (const auto column : columns) {
        ImGuiTableColumnFlags column_flags = ImGuiTableColumnFlags_WidthFixed;
        float width = 0;
        switch (column) {
        case Column::id:
            column_flags |= ImGuiTableColumnFlags_DefaultSort;
            width = compact ? 48 : 76;
            break;
        case Column::name:
            width = compact ? 90 : 176;
            break;
        case Column::enabled:
            column_flags |= ImGuiTableColumnFlags_NoResize;
            width = enable_switch_size.x;
            break;
        case Column::options:
            column_flags |= ImGuiTableColumnFlags_NoSort | ImGuiTableColumnFlags_NoHide;
            width = compact ? 68 : 88;
            break;
        case Column::traffic_usage:
        case Column::upload_speed:
        case Column::download_speed:
            width = ImGui::CalcTextSize(column_label(column)).x + ImGui::GetFontSize();
            break;
        case Column::expiry:
            width = 135;
            break;
        case Column::group:
            column_flags |= ImGuiTableColumnFlags_DefaultHide;
            width = 86;
            break;
        }
        ImGui::TableSetupColumn(column_label(column), column_flags, width, static_cast<ImGuiID>(column));
    }
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
    if (state.viewed_table != table_id) {
        state.viewed_table = table_id;
        ImGui::TableSetColumnSortDirection(
            static_cast<int>(state.query.sort_column) - 1,
            state.query.descending ? ImGuiSortDirection_Descending : ImGuiSortDirection_Ascending, false);
    }
    for (std::size_t index = 0; index < columns.size(); ++index) {
        if (!ImGui::TableSetColumnIndex(index)) {
            continue;
        }
        const auto column = columns[index];
        ImGui::TableHeader(column == Column::options && state.selecting ? "Select" : column_label(column));
        if (column == Column::traffic_usage) {
            ImGui::SetItemTooltip("Uploaded and downloaded bytes combined, after WaterWall charge multipliers.");
        } else if (column == Column::upload_speed || column == Column::download_speed) {
            ImGui::SetItemTooltip("Average charged bytes per second between this account's last two observed traffic updates.");
        } else if (column == Column::expiry) {
            ImGui::SetItemTooltip("Time until the earliest active expiry. Saved first-use timers require a live accounting clock.");
        }
    }
    if (auto* sort = ImGui::TableGetSortSpecs(); sort && sort->SpecsDirty && sort->SpecsCount == 1) {
        state.query.sort_column = static_cast<Column>(sort->Specs[0].ColumnUserID);
        state.query.descending = sort->Specs[0].SortDirection == ImGuiSortDirection_Descending;
        state.query.dirty = true;
        sort->SpecsDirty = false;
    }
    const auto now = emscripten_get_now();
    state.query.update(roster, now);
    capture_scroll_bounds(state);
    const bool ready = session.ready() && roster->fresh && state.binding_error.empty() &&
                       !state.mutation_request && !state.detail_request && !state.mutation_uncertain;
    const bool offline = state.source == Source::offline;
    const bool show_enable_control =
        (can_edit(state) || (offline && roster->retained_baseline)) && user_field("enabled").is_object();
    const auto row_height = ImGui::GetFrameHeight() + 2 * ImGui::GetStyle().CellPadding.y;
    bool open = false;
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(state.query.ordered_ids.size()), row_height);
    for (; clipper.Step();) {
        for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
            const auto* user = find_row(roster, state.query.ordered_ids[index]);
            if (!user) {
                continue;
            }
            const auto id = std::to_string(user->id);
            const auto selected =
                state.selecting ? state.selected_ids.contains(user->id) : state.selection == id;
            ImGui::PushID(id.c_str());
            ImGui::TableNextRow(ImGuiTableRowFlags_None, row_height);
            if (selected) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, theme::packed(Color::selected));
            }
            bool choose = false;
            if (ImGui::TableSetColumnIndex(0)) {
                choose |= clipped_cell("##select-id", id, selected);
            }
            if (ImGui::TableSetColumnIndex(1)) {
                const bool truncated = user->name_state == "truncated";
                const auto display = user->name.empty() ? (user->name_state == "invalid_encoding" ? "Unavailable" : "—")
                                                       : user->name + (truncated ? "…" : "");
                choose |= clipped_cell("##select-name", display, selected, truncated);
                if (user->limited_detail) {
                    ImGui::SetItemTooltip("This account is too large to edit in Wave.");
                }
            }
            if (choose && !state.selecting) {
                select_account(state, session, id);
            }
            if (ImGui::TableSetColumnIndex(2)) {
                if (!state.selecting && show_enable_control && !user->limited_detail) {
                    ImGui::BeginDisabled(!ready);
                    if (view::toggle_switch("Enable account", enable_switch_size, enable_switch_size, user->enabled)) {
                        toggle_account(state, session, config_id, node, id, user->enabled);
                    }
                    ImGui::SetItemTooltip("%s account %s", user->enabled ? "Disable" : "Enable", id.c_str());
                    ImGui::EndDisabled();
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Text, theme::packed(user->enabled ? Color::success
                                                                                    : Color::secondary_text));
                    clipped_cell(nullptr, user->enabled ? "Enabled" : "Disabled", false);
                    ImGui::PopStyleColor();
                }
            }
            const bool show_actions = ImGui::TableSetColumnIndex(3);
            if (state.selecting) {
                const bool can_select =
                    ready &&
                    (selected || (!user->limited_detail && state.selected_ids.size() < UserBulkState::limit));
                if (show_actions) {
                    ImGui::BeginDisabled(!can_select);
                    bool checked = selected;
                    choose |= ImGui::Checkbox("##select", &checked);
                    const auto label = std::format("{} account {}", selected ? "Deselect" : "Select", id);
                    choose |= node_stats_control("button", label.c_str());
                    ImGui::EndDisabled();
                }
                if (choose && can_select) {
                    if (selected) {
                        state.selected_ids.erase(user->id);
                    } else {
                        state.selected_ids.insert(user->id);
                    }
                }
            } else if (show_actions) {
                const bool options_allowed = can_lookup(state);
                ImGui::BeginDisabled(!ready || !options_allowed);
                if (theme::button("Actions", {-1, enable_switch_size.y})) {
                    select_account(state, session, id);
                    state.options_id = id;
                    open = true;
                }
                if (state.editor == Editor::none) {
                    const auto copy = std::format("Copy stats URL for account {}", id);
                    if (node_stats_control("copy", copy.c_str())) {
                        select_account(state, session, id);
                        request_stats_url(state, session, config_id, node, id, StatsUrlAction::copy);
                    }
                }
                ImGui::EndDisabled();
            }
            if (ImGui::TableSetColumnIndex(4)) {
                clipped_cell(nullptr, usage_label(user->traffic), false);
                if (user->quota == UserQuota::reached || user->quota == UserQuota::near_limit) {
                    ImGui::SetItemTooltip("%s", user->quota == UserQuota::reached
                                                    ? "Traffic quota reached."
                                                    : "At least 90% of a quota used.");
                }
            }
            for (const auto column : {Column::upload_speed, Column::download_speed}) {
                if (ImGui::TableSetColumnIndex(static_cast<int>(column) - 1)) {
                    clipped_cell(nullptr, user->rates ? rate_label(user, column == Column::upload_speed) : "—", false);
                    if (user->rates) {
                        ImGui::SetItemTooltip("Average over %.1f s. Last traffic update %.1f s ago.",
                                              user->rates->interval_ms / 1000, (now - user->traffic_changed_at) / 1000);
                    } else {
                        ImGui::SetItemTooltip("%s", offline ? "Speed estimates require a running core."
                                                           : "Waiting for two observed traffic updates for this account.");
                    }
                }
            }
            if (ImGui::TableSetColumnIndex(7)) {
                clipped_cell(nullptr, expiry_label(effective_expiry(*user, roster->clock, roster->live, now)),
                             false);
            }
            if (ImGui::TableSetColumnIndex(8)) {
                clipped_cell(nullptr, user->group.value_or(0) == 0 ? "Default" : std::to_string(*user->group), false);
            }
            ImGui::PopID();
        }
    }
    ImGui::EndTable();
    if (open) {
        ImGui::OpenPopup("Account options");
    }
    render_options(state, session, config_id, node, roster, ready);
}

void render_database_status(ConfigUsersState& state, bool narrow)
{
    if (!state.status_open) {
        return;
    }
    ImGui::SeparatorText("Database status");
    if (!state.status_error.empty()) {
        view::wrapped(state.status_error, Color::warning);
    }
    const auto& status = state.database_status;
    if (!status.is_object()) {
        return;
    }
    if (begin_fields("Database health", narrow)) {
        const auto metric = [](std::string_view label, std::string_view value) {
            ImGui::TableNextColumn();
            view::wrapped(label, Color::secondary_text);
            view::wrapped(value.empty() ? "Unavailable" : value);
        };
        const auto yes_no = [](const Json& value) -> std::string_view {
            return value.is_boolean() ? value == true ? "Yes" : "No" : "Unavailable";
        };
        metric("Database loaded", yes_no(view::field(status, "database_loaded")));
        metric("Unsaved changes", yes_no(view::field(status, "database_dirty")));
        metric("Primary checkpoint valid", yes_no(view::field(status, "primary_checkpoint_valid")));
        metric("Accounts", decimal(view::field(status, "user_count")));
        metric("Retained producer sessions", decimal(view::field(status, "session_record_count")));
        const auto& save = view::field(status, "primary_save");
        const auto save_result = view::string_field(save, "last_result");
        metric("Last primary save result", save_result == "not_attempted" ? "Not attempted" : save_result);
        if (const auto age = decimal(view::field(save, "last_success_age_ms")); !age.empty()) {
            metric("Last successful primary save", age + " ms before this check");
        }
        if (const auto age = decimal(view::field(save, "last_attempt_age_ms")); !age.empty()) {
            metric("Last primary save attempt", age + " ms before this check");
        }
        const auto& audit = view::field(status, "audit");
        if (audit.is_object()) {
            const auto enabled = view::field(audit, "enabled");
            metric("Audit logging", yes_no(enabled));
            if (enabled == true) {
                metric("Audit healthy", yes_no(view::field(audit, "healthy")));
                metric("Audit records queued", decimal(view::field(audit, "queued_records")));
                metric("Audit records written", decimal(view::field(audit, "written_records")));
                metric("Audit records dropped", decimal(view::field(audit, "dropped_records")));
                metric("Audit write failures", decimal(view::field(audit, "write_failures")));
                if (const auto error = view::string_field(audit, "last_error"); !error.empty()) {
                    metric("Last audit error", error);
                }
            }
        }
        ImGui::EndTable();
    }
}

void lookup_exact(ConfigUsersState& state, PreviewSession& session, int config_id, std::string_view node)
{
    const auto id = exact_id(state.lookup_input);
    if (id.empty() || state.detail_request || !session.ready() || !can_lookup(state)) {
        return;
    }
    clear_config_user_stats_link(state, session);
    state.selection.clear();
    state.selection_from_roster = false;
    state.options_id.clear();
    begin_detail(state, session, config_id, node, id, Detail::lookup);
}

std::string access_description(const ConfigUsersState& state)
{
    if (!state.binding_error.empty()) {
        return state.binding_error;
    }
    if (!state.availability.empty()) {
        return state.availability;
    }
    if (state.source != Source::live) {
        return {};
    }
    std::string options;
    for (const auto& [operation, label] :
         {std::pair{"list-users", "list accounts"}, {"get-user", "look up accounts by ID"},
          {"status", "check database status"}, {"create-user", "create accounts"},
          {"update-user", "edit accounts"}, {"change-user-password", "change passwords"}}) {
        const bool detail_needed = std::string_view(operation) == "update-user" ||
                                   std::string_view(operation) == "change-user-password";
        if (allowed(state, operation) && (!detail_needed || allowed(state, "get-user"))) {
            if (!options.empty()) {
                options += ", ";
            }
            options += label;
        }
    }
    if (options.empty()) {
        return "The current API grants no account tools. Grant an operation for this node and restart.";
    }
    if (allowed(state, "list-users") && allowed(state, "create-user") && can_edit(state) &&
        can_change_password(state) && allowed(state, "status")) {
        return {};
    }
    return "Available live access · " + options + '.';
}

std::string list_notice(const ConfigUsersState& state, const PreviewSession& session, const UsersRoster* roster)
{
    if (can_list(state) && session.ready() && !session.supports_users_roster()) {
        if (session.http_fallback()) {
            return state.source == Source::live && can_lookup(state)
                       ? "The account list requires a WebSocket connection. "
                         "You can still look up an account by its exact ID."
                       : "The account list requires a WebSocket connection.";
        }
        return "This Wave backend does not support the account roster. Update the backend to browse and search names.";
    }
    if (!state.list_error.empty()) {
        return state.list_error;
    }
    return roster && roster->message != state.binding_error ? roster->message : "";
}

bool loading_roster(const UsersRoster* roster)
{
    // A routine delta leaves the committed list on screen until the changed rows arrive.
    return roster && roster->state == UsersRoster::State::loading &&
           !(roster->fresh && roster->transfer && roster->transfer->delta);
}

std::string roster_summary(const ConfigUsersState& state, const UsersRoster* roster)
{
    if (!roster || !state.binding_error.empty()) {
        return {};
    }
    if (loading_roster(roster)) {
        if (roster->has_visible_baseline()) {
            return "Refreshing accounts";
        }
        if (roster->transfer) {
            return std::format("Loading {} of {}", roster->transfer->rows.size(), roster->transfer->total);
        }
        return "Loading users";
    }
    if (roster->state == UsersRoster::State::lost) {
        return {};
    }
    if (!roster->has_visible_baseline()) {
        return roster->state == UsersRoster::State::error ? "Account list unavailable" : "";
    }
    const char* label = list_stale(roster) ? "Stale" : state.source == Source::offline ? "Saved" : "Live";
    if (!state.query.filtered()) {
        return std::format("{} · {} users", label, roster->visible_rows().size());
    }
    return std::format("{} · {} matches of {} users", label, state.query.ordered_ids.size(),
                       roster->visible_rows().size());
}

std::string empty_description(const ConfigUsersState& state, const UsersRoster* roster)
{
    if (roster && roster->has_visible_baseline() && state.query.ordered_ids.empty()) {
        return state.query.filtered() ? "No matches." : "No users.";
    }
    return {};
}

void render_roster_status(ConfigUsersState& state, PreviewSession& session, const UsersRoster* roster,
                          std::string_view progress)
{
    const bool refreshing = roster && roster->has_visible_baseline() && loading_roster(roster);
    const bool busy = state.detail_request || state.mutation_request || state.status_request || refreshing;
    const bool cancel =
        state.detail_request &&
        (state.detail == Detail::open || state.detail == Detail::password || state.detail == Detail::lookup);
    const bool dismiss = state.mutation_uncertain && !state.mutation_request;
    const char* action = cancel ? "Cancel lookup" : dismiss ? "Dismiss outcome" : nullptr;

    auto label = state.mutation_message;
    if (!state.detail_error.empty()) {
        if (!label.empty()) {
            label += ' ';
        }
        label += state.detail_error;
    }
    const bool warning = !label.empty();
    if (label.empty()) {
        label = progress;
    }
    if (label.empty() && !state.selection.empty() && !find_row(roster, state.selection)) {
        label = std::format("Selected account {}", state.selection);
    }
    if (label.empty()) {
        label = roster_summary(state, roster);
        if (const auto empty = empty_description(state, roster); !empty.empty()) {
            label += " · " + empty;
        } else if (!label.empty() && state.source == Source::live) {
            label += " · Avg speeds in charged B/s";
        }
    }
    if (label.empty() && !action && !busy) {
        return;
    }

    const auto& style = ImGui::GetStyle();
    const float gap = style.ItemSpacing.x;
    const float action_space = action ? ImGui::CalcTextSize(action).x + 2 * style.FramePadding.x + gap : 0;
    const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x - action_space -
                                       (busy ? busy_spinner_width + gap : 0));
    const float height = ImGui::GetTextLineHeight();
    const auto position = ImGui::GetCursorScreenPos();
    ImGui::Dummy({width, height});
    if (!label.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, theme::packed(warning ? Color::warning : Color::primary_text));
        draw_clipped_label(position, width, label);
        ImGui::PopStyleColor();
    }
    if (action) {
        ImGui::SameLine();
        if (theme::small_button(action)) {
            if (cancel) {
                session.abandon(state.detail_request);
            } else {
                state.mutation_uncertain = false;
                state.reconcile_needed = false;
                state.mutation_message.clear();
                state.detail_error.clear();
            }
        }
    }
    if (busy) {
        ImGui::SameLine();
        draw_busy_spinner(height);
    }
}

void same_line_if_fits(float width)
{
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right) {
        ImGui::SameLine();
    }
}

void render_node_options_button(ConfigUsersState& state, PreviewSession& session, int config_id,
                                std::string_view node, bool has_previous)
{
    if (has_previous) {
        same_line_if_fits(view::button_width("Node options"));
    }
    const bool open = theme::button("Node options##node-settings");
    const bool native_open = node_stats_control("open", "Node options");
    if (state.focus_options_after_close && state.editor == Editor::none) {
        state.focus_options_after_close = false;
        focus_node_stats_options();
    }
    if (state.editor == Editor::none && !state.detail_request && !state.mutation_request &&
        (native_open || open)) {
        // A native-button click can leave roster search editing in the canvas.
        ImGui::ClearActiveID();
        clear_config_user_stats_link(state, session);
        select_user(state, Editor::options);
        clear_node_options(state, session);
        load_stats_options(state.stats_options, session, config_id, node);
        state.share_options.request = request_share_options(session, config_id, node);
    }
}

constexpr std::array statuses{"Any status", "Enabled", "Disabled"};
constexpr std::array deadlines{"Any expiry",         "Expired",   "Next 7 days",
                               "Awaiting first use", "Unlimited", "Unavailable"};
constexpr std::array quotas{"Any quota",   "90% to under 100%", "Quota reached",
                            "Has a limit", "Unlimited",         "Unavailable"};

std::string filter_summary(const Filters& filters)
{
    std::string summary;
    const auto add = [&](const std::string& value) {
        if (!summary.empty()) {
            summary += " · ";
        }
        summary += value;
    };
    if (filters.status != Filters::Status::any) {
        add(statuses[static_cast<int>(filters.status)]);
    }
    if (!filters.group.empty()) {
        add("Group " + filters.group);
    }
    if (filters.expiry != Filters::Deadline::any) {
        add(std::format("Expiry {}", deadlines[static_cast<int>(filters.expiry)]));
    }
    if (filters.quota != Filters::Quota::any) {
        add(std::format("Traffic {}", quotas[static_cast<int>(filters.quota)]));
    }
    return summary;
}

void render_user_filters(ConfigUsersState& state)
{
    auto& filters = state.query.filters;
    const bool active = filters != Filters{};
    const char* label = active ? "Filters *###filters" : "Filters###filters";
    same_line_if_fits(view::button_width(label));
    const bool clicked = theme::button(label);
    if (node_stats_control("popup", "Filter accounts") || clicked) {
        ImGui::ClearActiveID();
        ImGui::OpenPopup("Account filters");
    }
    if (!ImGui::IsPopupOpen("Account filters")) {
        return;
    }
    // The native button also opens with Enter, when the pointer may be outside the canvas.
    const auto viewport = visible_canvas(false);
    const auto& style = ImGui::GetStyle();
    const float margin = style.ItemSpacing.y;
    const float padding = style.WindowPadding.x * 2 + style.ScrollbarSize + margin;
    const float width = std::clamp(viewport.width - padding - margin, 1.0f, ImGui::GetFontSize() * 18);
    const float right = viewport.left + viewport.width;
    const float bottom = viewport.top + viewport.height;
    const float left = std::min(ImGui::GetItemRectMin().x, right - width - padding);
    const float top =
        std::min(ImGui::GetItemRectMax().y + margin,
                 std::max(viewport.top + margin, bottom - 9 * ImGui::GetFrameHeightWithSpacing()));
    ImGui::SetNextWindowPos({left, top}, ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints({0, 0}, {viewport.width, bottom - top - margin});
    ImGui::SetNextWindowContentSize({width, 0});
    if (!ImGui::BeginPopup("Account filters")) {
        return;
    }
    const auto before = filters;
    const auto combo = []<class Filter>(const char* title, Filter& filter, const auto& choices) {
        int index = static_cast<int>(filter);
        ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 4);
        if (ImGui::Combo(title, &index, choices.data(), choices.size())) {
            filter = static_cast<Filter>(index);
        }
    };
    combo("Status", filters.status, statuses);
    combo("Expiry", filters.expiry, deadlines);
    combo("Quota", filters.quota, quotas);
    ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 4);
    ImGui::InputTextWithHint("Group", "Any group (0 for default)", &filters.group,
                             ImGuiInputTextFlags_CharsDecimal);
    const bool invalid = !filters.group.empty() && !parse_unsigned(filters.group);
    if (invalid) {
        view::wrapped("Enter a whole group ID.", Color::warning);
    }
    ImGui::Checkbox("Compact rows", &state.compact_rows);
    ImGui::BeginDisabled(invalid || filters == Filters{} ||
                         std::ranges::find(state.saved_filters, filters) != state.saved_filters.end());
    if (theme::button("Save filters")) {
        state.saved_filters.push_back(filters);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (theme::button("Clear")) {
        filters = {};
    }
    ImGui::SameLine();
    if (theme::button("Done")) {
        ImGui::CloseCurrentPopup();
    }
    if (!state.saved_filters.empty()) {
        ImGui::SeparatorText("Saved for this tab");
        for (auto it = state.saved_filters.begin(); it != state.saved_filters.end(); ++it) {
            ImGui::PushID(static_cast<int>(it - state.saved_filters.begin()));
            const auto summary = filter_summary(*it);
            if (theme::small_button("Remove")) {
                state.saved_filters.erase(it);
                ImGui::PopID();
                break;
            }
            ImGui::SameLine();
            if (clipped_cell("##apply", summary, filters == *it, true)) {
                filters = *it;
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
        }
    }
    state.query.dirty |= before != filters;
    ImGui::EndPopup();
}

void render_toolbar(ConfigUsersState& state, PreviewSession& session, int config_id, std::string_view node,
                    const UsersRoster* roster, bool narrow)
{
    const bool pending = state.mutation_request || state.detail_request;
    const bool create = can_create(state);
    const bool status = allowed(state, "status");
    const bool offline = state.source == Source::offline;
    const bool show_create = create || (offline && roster && roster->retained_baseline);
    const bool list = can_list(state) && session.supports_users_roster();
    const bool lookup = !state.selecting && (!list || list_stale(roster) || !state.list_error.empty()) &&
                        can_lookup(state) && state.source == Source::live;
    const auto draw_search = [&](float width) {
        ImGui::SetNextItemWidth(width);
        if (ImGui::InputTextWithHint("##Search users", "Search ID or displayed name", &state.query.search)) {
            state.query.dirty = true;
        }
    };
    bool previous = false;
    const auto next_control = [&](float width) {
        if (previous) {
            same_line_if_fits(width);
        }
        previous = true;
    };
    if (show_create) {
        next_control(view::button_width("Create User"));
        ImGui::BeginDisabled(!create || !session.ready() || pending || state.mutation_uncertain ||
                             state.selecting);
        if (theme::button("Create User")) {
            select_user(state, Editor::add);
        }
        ImGui::EndDisabled();
    }
    if (list && !narrow) {
        next_control(270);
        draw_search(std::min(270.0f, ImGui::GetContentRegionAvail().x));
    }
    if (status) {
        next_control(view::button_width("Database status"));
        ImGui::BeginDisabled(state.status_request.has_value() || !session.ready() || state.selecting);
        if (theme::button("Database status")) {
            state.status_open = true;
            state.status_error.clear();
            state.status_request = session.submit(request_for(state, "get_live_config_user_status", config_id, node),
                                                  5000);
            if (!state.status_request) {
                state.status_error = "The database status connection is unavailable.";
            }
        }
        ImGui::EndDisabled();
        if (state.status_open) {
            same_line_if_fits(view::button_width("Close status"));
            if (theme::button("Close status")) {
                session.abandon(state.status_request);
                state.status_open = false;
            }
        }
    }
    const bool retry = !session.ready() || list_stale(roster) || !state.list_error.empty() || !state.binding_error.empty();
    if (retry || (offline && list)) {
        if (!narrow || !previous || (!show_create || !status)) {
            next_control(view::button_width(retry ? "Retry" : "Refresh from disk"));
        }
        ImGui::BeginDisabled(!retry && (!roster || roster->state == UsersRoster::State::loading));
        if (theme::button(retry ? "Retry" : "Refresh from disk")) {
            retry_roster(state, session);
        }
        ImGui::EndDisabled();
    }
    if (lookup) {
        if (previous && !narrow && !list) {
            ImGui::SameLine();
        }
        ImGui::SetNextItemWidth(narrow ? std::max(1.0f, ImGui::GetContentRegionAvail().x - 113) : 215);
        const bool submitted = ImGui::InputTextWithHint("##Lookup account", "Exact account ID", &state.lookup_input,
                                                        ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        ImGui::BeginDisabled(!session.ready() || state.detail_request.has_value() || exact_id(state.lookup_input).empty());
        if (theme::button("Find account") || submitted) {
            lookup_exact(state, session, config_id, node);
        }
        ImGui::EndDisabled();
    }
    ImGui::BeginDisabled(state.selecting);
    render_node_options_button(state, session, config_id, node, previous || lookup);
    ImGui::EndDisabled();
    if (lookup && !allowed(state, "list-users")) {
        view::wrapped("Browsing and name search require listing access.", Color::secondary_text);
    }
    if (list && !state.status_open) {
        render_user_filters(state);
        if (state.selecting || (can_edit(state) && can_lookup(state) && user_field("enabled").is_object())) {
            const char* label = state.selecting ? "Cancel selection" : "Select";
            same_line_if_fits(view::button_width(label));
            const bool available =
                state.selecting || (session.ready() && roster && roster->fresh && roster->sequence &&
                                    !pending && !state.mutation_uncertain);
            ImGui::BeginDisabled(!available);
            const bool clicked = theme::button(label);
            if ((node_stats_control("button", state.selecting ? label : "Select accounts") || clicked) &&
                available && !state.bulk.open()) {
                if (state.selecting) {
                    cancel_bulk_actions(state, session);
                } else {
                    state.selecting = true;
                }
            }
            ImGui::EndDisabled();
        }
    }
    if (list && narrow) {
        draw_search(-1);
    }
}

void render_user_notices(const ConfigUsersState& state, const PreviewSession& session,
                         std::string_view notice)
{
    const auto access = access_description(state);
    if (!access.empty()) {
        view::wrapped(access, state.source == Source::live ? Color::secondary_text : Color::warning);
    }
    if (!session.ready()) {
        view::wrapped("The panel connection is unavailable.", Color::warning);
    } else if (!notice.empty()) {
        view::wrapped(notice, Color::warning);
    }
}

void render_user_roster(ConfigUsersState& state, PreviewSession& session, int config_id,
                        std::string_view node, const UsersRoster* roster, bool narrow)
{
    const auto notice = list_notice(state, session, roster);
    const bool progress =
        roster && !list_stale(roster) && state.binding_error.empty() && state.list_error.empty();
    render_user_notices(state, session, progress ? std::string_view{} : notice);
    const bool accessible = state.source == Source::offline || state.source == Source::live;
    if (accessible) {
        ImGui::BeginDisabled(state.bulk.open());
        render_toolbar(state, session, config_id, node, roster, narrow);
        ImGui::EndDisabled();
        roster = session.users_roster(state.subscription);
        state.query.update(state.binding_error.empty() ? roster : nullptr, emscripten_get_now());
    } else {
        if (!session.ready() && theme::button("Retry")) {
            session.start(true);
        }
        render_node_options_button(state, session, config_id, node, !session.ready());
    }
    const auto* rows = state.binding_error.empty() ? roster : nullptr;
    if (state.selecting && render_bulk_actions(state, session, rows)) {
        return;
    }
    render_roster_status(state, session, rows, progress ? notice : std::string_view{});
    if (state.status_open) {
        if (ImGui::BeginChild("Database status panel", {0, 0}, ImGuiChildFlags_Borders)) {
            capture_scroll_bounds(state);
            render_database_status(state, narrow);
        }
        ImGui::EndChild();
    } else if (rows && (rows->has_visible_baseline() || rows->transfer)) {
        if (state.compact_rows) {
            ImGui::PushStyleVarY(ImGuiStyleVar_CellPadding, 2);
            ImGui::PushStyleVarY(ImGuiStyleVar_FramePadding, 2);
        }
        render_rows(state, session, config_id, node, rows, narrow);
        if (state.compact_rows) {
            ImGui::PopStyleVar(2);
        }
    }
}

void render_user_editor(ConfigUsersState& state, PreviewSession& session, int config_id,
                        std::string_view node, const UsersRoster* roster)
{
    if (state.stats_link.action != StatsUrlAction::display && !state.stats_link.account.empty()) {
        clear_config_user_stats_link(state, session);
    }
    render_user_notices(state, session, list_notice(state, session, roster));
    if ((!session.ready() || list_stale(roster) || !state.binding_error.empty() ||
         !state.list_error.empty()) &&
        theme::button("Retry")) {
        retry_roster(state, session);
    }
    render_editor(state, session, config_id, node);
}

constexpr char picture_copy_failure[] = "Could not copy the QR code picture. Download it instead.";

void render_share_account(ConfigUsersState& state)
{
    auto& share = state.share_account;
    if (share.id.empty()) {
        return;
    }
    if (share.clipboard) {
        const auto result = clipboard_copy_result(share.clipboard);
        if (result != 0) {
            share.clipboard = 0;
            if (share.copying_picture) {
                share.clipboard_status = result > 0 ? "QR code picture copied." : picture_copy_failure;
            } else {
                share.clipboard_status = result > 0 ? "Link copied." : "Clipboard unavailable.";
            }
        }
    }

    const auto label = share.name.empty() ? std::format("Account {}", share.id)
                                          : std::format("{} · ID {}", share.name, share.id);
    const auto available = ImGui::GetContentRegionAvail();
    const auto label_size = ImGui::CalcTextSize(label.c_str(), nullptr, false, available.x);
    float qr_side = 0;
    float feedback_height = 0;
    if (share.qr) {
        qr_side = user_share_qr_side(*share.qr, available.x);
        const float spacing = ImGui::GetStyle().ItemSpacing.y;
        // The label, QR code, and four controls form a group with five gaps.
        const float height = label_size.y + qr_side + 4 * ImGui::GetFrameHeight() + 5 * spacing;
        // Keep space for the longest clipboard message even before a copy.
        feedback_height = ImGui::CalcTextSize(picture_copy_failure, nullptr, false, available.x).y;
        const float remaining = available.y - height;
        const float top_gap = std::min(remaining / 2, remaining - feedback_height - spacing);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + std::max(0.0f, std::floor(top_gap)));
    }
    const float label_left =
        ImGui::GetCursorPosX() + std::max(0.0f, std::floor((available.x - label_size.x) / 2));
    ImGui::SetCursorPosX(label_left);
    ImGui::PushTextWrapPos(label_left + available.x);
    view::text(label);
    ImGui::PopTextWrapPos();
    if (!share.qr) {
        view::wrapped(share.error.empty() ? "Preparing QR code…" : share.error,
                      share.error.empty() ? Color::secondary_text : Color::warning);
        return;
    }
    render_user_share_qr(*share.qr, qr_side);
    const bool download = theme::button("Download QR code", {-1, 0});
    if (node_stats_control("button", "Download QR code") || download) {
        download_user_share_qr(*share.qr);
    }
    ImGui::BeginDisabled(share.clipboard != 0);
    const bool copy_picture = theme::button("Copy QR code picture", {-1, 0});
    // The browser button starts the image write directly inside its click handler.
    node_stats_control("copy-picture", "Copy QR code picture");
    if (copy_picture) {
        copy_config_user_share_picture(state);
    }
    ImGui::EndDisabled();

    render_readonly_link("Share link", share.text, -1);
    ImGui::BeginDisabled(share.clipboard != 0);
    const bool copy = theme::button("Copy link", {-1, 0});
    if (node_stats_control("button", "Copy link") || copy) {
        share.copying_picture = false;
        share.clipboard = request_clipboard_copy(share.text.c_str());
        share.clipboard_status = share.clipboard ? "" : "Clipboard unavailable.";
    }
    ImGui::EndDisabled();
    const auto feedback_position = ImGui::GetCursorScreenPos();
    ImGui::Dummy({0, feedback_height});
    if (!share.clipboard_status.empty()) {
        ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), ImGui::GetFontSize(), feedback_position,
                                            ImGui::GetColorU32(theme::rgba(Color::secondary_text)),
                                            share.clipboard_status.c_str(), nullptr, available.x);
    }
}

void render_auxiliary_drawer(ConfigUsersState& state, PreviewSession& session, bool opening)
{
    ImGui::SeparatorText(editor_title(state));
    const float footer_height = ImGui::GetFrameHeightWithSpacing();
    const bool options = state.editor == Editor::options;
    if (opening) {
        ImGui::SetNextWindowScroll({0, 0});
    }
    if (ImGui::BeginChild("Settings body", {0, -footer_height}, ImGuiChildFlags_NavFlattened)) {
        if (options) {
            render_stats_options(state, session);
            if (state.editor == Editor::options) {
                render_share_options(state, session);
            }
        } else {
            render_share_account(state);
        }
        capture_scroll_bounds(state);
    }
    ImGui::EndChild();
    ImGui::BeginDisabled(drawer_saving(state));
    const bool close = theme::button("Close");
    if (node_stats_control("button", "Close user drawer") || close ||
        (!ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
        if (!drawer_saving(state) && !state.drawer_closing && state.editor != Editor::none) {
            dismiss_editor(state, session);
        }
    }
    ImGui::EndDisabled();
}

} // namespace

void clear_config_user_share(ConfigUsersState& state, PreviewSession& session)
{
    if (state.editor == Editor::share) {
        clear_user_share(state.share_account, session);
        select_user(state, Editor::none);
    }
}

void copy_config_user_share_picture(ConfigUsersState& state)
{
    auto& share = state.share_account;
    if (state.editor != Editor::share || state.drawer_closing || !share.qr || share.clipboard) {
        return;
    }
    share.copying_picture = true;
    share.clipboard = copy_user_share_qr(*share.qr);
    share.clipboard_status = share.clipboard ? "" : picture_copy_failure;
}

void render_config_users_confirmation(ConfigUsersState* state, PreviewSession& session)
{
    if (!state || !confirming_roster_action(state->editor)) {
        // A scope or page change can discard the confirmation between frames.
        if (ImGui::IsPopupOpen(user_confirmation_id)) {
            ImGui::ClosePopupToLevel(ImGui::GetCurrentContext()->BeginPopupStack.Size, true);
        }
        return;
    }

    const auto title = std::string(editor_title(*state)) + user_confirmation_id;
    if (!ImGui::IsPopupOpen(title.c_str())) {
        ImGui::OpenPopup(title.c_str());
    }
    const auto* roster = session.users_roster(state->subscription);
    const bool can_confirm = session.ready() && state->source == Source::offline && can_edit(*state) &&
                             roster && roster->fresh && find_row(roster, state->user_id) &&
                             !state->draft_removed && !state->draft_scope_lost && !state->mutation_request &&
                             !state->detail_request && !state->mutation_uncertain;
    Dialog popup(title.c_str(), 420, {{"No"}, {"Yes", !can_confirm}});
    if (!popup) {
        return;
    }
    view::wrapped(roster_action_prompt(*state));
    if (state->draft_removed) {
        view::wrapped("This account was removed.", Color::warning);
    } else if (!can_confirm) {
        view::wrapped("The saved account is currently unavailable.", Color::warning);
    }

    const int action = popup.footer();
    if (action < 0 && !ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        return;
    }
    ImGui::CloseCurrentPopup();
    if (action == 1) {
        const bool reset = state->editor == Editor::reset_traffic;
        auto request = request_for(*state, reset ? "reset_config_user_traffic" : "delete_config_user",
                                   state->config_id, state->node);
        request["user_id"] = state->user_id;
        start_mutation(*state, session, std::move(request),
                       reset ? Mutation::reset_traffic : Mutation::remove, state->user_id);
    }
    select_user(*state, Editor::none);
}

void render_config_users_drawer(ConfigUsersState& state, PreviewSession& session, float right, float width)
{
    if (!editor_uses_drawer(state.editor)) {
        return;
    }
    state.scroll_bounds = {};
    const auto visible = visible_canvas(false);
    if (visible.height <= 0 || width <= 0) {
        return;
    }
    const auto now = ImGui::GetTime();
    const bool opening = !state.drawer_started;
    // Let browser caret reveal scroll the document while a phone keyboard overlays the drawer.
    if (opening || visible_canvas().height >= visible.height) {
        state.drawer_top = visible.top;
    }
    if (opening) {
        state.drawer_started = prefers_reduced_motion() ? now - drawer_duration : now;
    }
    const auto progress =
        static_cast<float>(std::clamp((now - *state.drawer_started) / drawer_duration, 0.0, 1.0));
    if (state.drawer_closing && progress >= 1.0f) {
        if (state.editor == Editor::options) {
            clear_node_options(state, session);
        }
        select_user(state, Editor::none);
        return;
    }
    const float hidden = state.drawer_closing ? progress : 1.0f - progress;
    const float offset = width * hidden * hidden * hidden;

    const float vertical_gap = std::min(10.0f, visible.height * 0.1f);
    const float top = std::min(state.drawer_top, visible.top) + vertical_gap;
    const float bottom = visible.top + visible.height - vertical_gap;
    ImGui::PushID(state.config_id);
    // Hash the full node name, including any ImGui label delimiters.
    ImGui::PushID(static_cast<int>(ImHashData(state.node.data(), state.node.size())));
    // Catch clicks on the workspace without letting them activate the controls beneath the drawer.
    ImGui::SetNextWindowPos({visible.left, visible.top});
    if (ImGui::BeginChild("User drawer backdrop", {visible.width, visible.height}, ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                              ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNav)) {
        if (ImGui::InvisibleButton("Dismiss user editor", {visible.width, visible.height},
                                   ImGuiButtonFlags_PressedOnClickReleaseAnywhere) &&
            !drawer_saving(state) && !state.drawer_closing) {
            dismiss_editor(state, session);
        }
    }
    ImGui::EndChild();
    if (!editor_uses_drawer(state.editor)) {
        ImGui::PopID();
        ImGui::PopID();
        return;
    }
    // Clip the slide and keep ImGui from batching the drawer background behind earlier workspace children.
    ImGui::SetNextWindowPos({right - width, visible.top});
    if (ImGui::BeginChild("User drawer viewport", {width, visible.height}, ImGuiChildFlags_NavFlattened,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMouseInputs |
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        ImGui::SetNextWindowPos({right - width + offset, top});
        if (opening) {
            ImGui::SetNextWindowFocus();
            if (state.open_account || state.editor == Editor::options || state.editor == Editor::share) {
                ImGui::SetNextWindowScroll({0, 0});
            }
        }
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, theme::pane_radius);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::rgba(Color::inset));
        ImGui::PushStyleColor(ImGuiCol_Border, theme::rgba(Color::divider));
        const bool shown = ImGui::BeginChild("User drawer", {width, bottom - top}, ImGuiChildFlags_Borders);
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar();
        if (shown) {
            ImGui::BeginDisabled(state.drawer_closing);
            if (state.editor == Editor::options || state.editor == Editor::share) {
                render_auxiliary_drawer(state, session, opening);
            } else {
                render_user_editor(state, session, state.config_id, state.node,
                                   session.users_roster(state.subscription));
            }
            ImGui::EndDisabled();
            capture_scroll_bounds(state);
        }
        ImGui::EndChild();
    }
    ImGui::EndChild();
    ImGui::PopID();
    ImGui::PopID();
}

std::optional<LiveCreateReceipt> unconfirmed_create(ConfigUsersState& state, PreviewSession& session)
{
    if (state.mutation != Mutation::create || state.mutation_source != Source::live) {
        return std::nullopt;
    }
    // The roster can report identity loss just before disconnect, before another frame renders the form.
    consume_identity_loss(state, session);
    // A reply can already be buffered when the identity socket disconnects or the database changes.
    if (state.mutation_request) {
        auto reply = session.take_reply(state.mutation_request);
        session.abandon(state.mutation_request);
        apply_mutation(state, session, reply.value_or(PreviewReply{PreviewReply::Status::disconnected, {}}));
    }
    if (!state.mutation_request && !state.mutation_uncertain) {
        return std::nullopt;
    }
    return LiveCreateReceipt{state.mutation_id, state.mutation_run, state.mutation_database};
}

void restore_create_receipt(ConfigUsersState& state, const LiveCreateReceipt& receipt)
{
    state.mutation = Mutation::create;
    state.mutation_source = Source::live;
    state.mutation_run = receipt.run;
    state.mutation_database = receipt.database;
    state.mutation_id = receipt.id;
    state.mutation_uncertain = true;
    state.reconcile_needed = true;
    state.mutation_message = std::format("Outcome unknown for account {}. Check the original database "
                                         "before taking another action.", receipt.id);
}

void sync_config_users(ConfigUsersState& state, PreviewSession& session, const Json& access,
                       std::string_view core_state, bool active, bool legacy_live)
{
    consume_identity_loss(state, session);
    Source source = Source::blocked;
    const auto known = view::string_field(access, "source");
    const auto run = view::string_field(access, "run_id");
    std::string reason(view::string_field(access, "reason"));
    Json grants = view::field(access, "operations");
    if (core_state == "starting" || core_state == "stopping" || known == "transition") {
        source = Source::transition;
        if (reason.empty()) {
            reason = core_state == "starting" ? "WaterWall is starting. User access is paused."
                                             : "WaterWall is stopping. User access is paused.";
        }
    } else if (core_state != "running" && !active && known == "offline" && !run.empty()) {
        source = Source::offline;
    } else if (known == "live" || (known.empty() && active && legacy_live && core_state == "running")) {
        source = Source::live;
        if (known.empty()) {
            grants = Json::array({"list-users"});
        }
    } else if (reason.empty()) {
        if (core_state != "running" && !active) {
            reason = "Reload the workspace to get the saved database scope.";
        } else {
            reason = active ? "This running config needs a local WaterWall API and a grant for this node."
                            : "The selected config is inactive. Stop WaterWall to access its database.";
        }
    }

    const auto generation = view::string_field(access, "database_generation");
    const bool database_changed = !generation.empty() && !state.database_generation.empty() &&
                                  state.database_generation != generation;
    const auto receipt = database_changed ? unconfirmed_create(state, session) : std::nullopt;
    const bool previously_lookup = can_lookup(state);
    const bool scope_changed = state.source != source || state.run_id != run || database_changed;
    const bool connection_lost = state.connected && !session.ready();
    const auto binding_error = source == Source::offline ? view::string_field(access, "binding_error")
                                                         : std::string_view{};
    const bool binding_became_unverified = state.binding_error.empty() && !binding_error.empty();
    state.connected = session.ready();
    state.source = source;
    state.run_id = run;
    state.availability = std::move(reason);
    state.binding_error = binding_error;
    state.grants = std::move(grants);
    if (!generation.empty()) {
        state.database_generation = generation;
    }
    const bool list_permitted = can_list(state);
    const bool list_revoked = state.list_permitted && !list_permitted;
    state.list_permitted = list_permitted;
    const bool live_lookup_revoked = source == Source::live && previously_lookup && !can_lookup(state);
    if (scope_changed || connection_lost || live_lookup_revoked) {
        cancel_bulk_actions(state, session);
        session.unsubscribe_users_roster(state.subscription);
        state.editable = false;
        state.query.dirty = true;
        state.roster_commits = 0;
        state.selection.clear();
        state.selection_from_roster = false;
        state.options_id.clear();
        state.list_error.clear();
        if (state.mutation_request && scope_changed) {
            state.mutation_context_changed = true;
        }
        session.abandon(state.detail_request);
        session.abandon(state.status_request);
        clear_config_user_stats_link(state, session);
        clear_config_user_share(state, session);
        clear_secrets(state);
        if (confirming_roster_action(state.editor)) {
            select_user(state, Editor::none);
        }
        if (connection_lost && source == Source::offline && state.editor == Editor::edit &&
            !state.draft_removed && !state.draft_scope_lost) {
            state.review_required = true;
            state.review_user = nullptr;
            state.detail_error.clear();
        }
        if (scope_changed) {
            state.recent_live_id = 0;
            state.edit_token.clear();
            state.review_user = nullptr;
            state.review_token.clear();
            state.detail_error.clear();
            state.status_error.clear();
            state.database_status = nullptr;
            state.missing_reconciled_create = false;
            state.status_open = false;
            state.draft_from_roster = false;
            if (database_changed) {
                session.abandon(state.mutation_request);
                clear_node_options(state, session);
                select_user(state, Editor::none);
                state.detail_id.clear();
                state.mutation_id.clear();
                state.query = {};
                state.saved_filters.clear();
                state.viewed_table = {};
                state.lookup_input.clear();
                state.reconcile_needed = false;
                state.mutation_uncertain = false;
                state.mutation_context_changed = false;
                state.mutation_message = "The node's database changed. Open the account again.";
                if (receipt) {
                    restore_create_receipt(state, *receipt);
                }
            } else if (state.editor == Editor::password) {
                select_user(state, Editor::none);
            } else if (state.editor == Editor::add || state.editor == Editor::edit) {
                state.review_required = true;
            }
        }
    }
    if (list_revoked && !scope_changed && !connection_lost) {
        session.unsubscribe_users_roster(state.subscription);
        invalidate_roster_access(state, session, UsersRoster::LossCause::permission);
    }
    if (binding_became_unverified) {
        invalidate_roster_access(state, session, UsersRoster::LossCause::config_unverified);
    }
    if (const auto* roster = session.users_roster(state.subscription);
        roster && roster->retained_baseline && !state.binding_error.empty()) {
        session.unsubscribe_users_roster(state.subscription);
    }
}

void hide_config_users(ConfigUsersState& state, PreviewSession& session)
{
    if (state.selecting) {
        cancel_bulk_actions(state, session);
    }
    if (state.drawer_closing || state.editor == Editor::options || state.editor == Editor::share ||
        confirming_roster_action(state.editor)) {
        select_user(state, Editor::none);
    } else {
        state.drawer_started.reset();
    }
    clear_config_user_stats_link(state, session);
    clear_node_options(state, session);
    clear_user_share(state.share_account, session);
    state.focus_options_after_close = false;
    if (state.subscription) {
        session.unsubscribe_users_roster(state.subscription);
        state.options_id.clear();
        state.editable = false;
        state.query.dirty = true;
    }
}

void render_config_users(ConfigUsersState& state, PreviewSession& session, int config_id,
                         std::string_view node, bool narrow)
{
    state.config_id = config_id;
    state.node = node;
    state.scroll_bounds = {};
    ensure_roster(state, session, config_id, node);
    sync_roster(state, session);
    updates(state, session, config_id, node);
    const auto* roster = session.users_roster(state.subscription);

    if (state.editor == Editor::share) {
        if (!session.document_visible() || !session.ready() || !can_lookup(state) ||
            (!state.share_account.id.empty() && roster && roster->fresh && roster->sequence &&
             !find_row(roster, state.share_account.id))) {
            clear_config_user_share(state, session);
        } else {
            update_user_share(state, session);
        }
    }
    const bool drawer_open = editor_uses_drawer(state.editor);
    if (state.editor == Editor::password) {
        state.drawer_started.reset();
        render_user_editor(state, session, config_id, node, roster);
        return;
    }

    if (!drawer_open) {
        update_roster_stats_copy(state, session);
    }
    // Table resize handles flatten child hit testing. Let the drawer take hover over the disabled roster.
    ImGui::PushItemFlag(ImGuiItemFlags_AllowOverlap, drawer_open);
    ImGui::BeginDisabled(drawer_open);
    render_user_roster(state, session, config_id, node, roster, narrow);
    ImGui::EndDisabled();
    ImGui::PopItemFlag();
}

std::string describe_config_users(const ConfigUsersState& state, const PreviewSession& session)
{
    const auto* roster = session.users_roster(state.subscription);
    std::string description(view::string_field(user_ui(), "offline_description", "AuthenticationServer users."));
    const auto append = [&](std::string_view text) {
        if (!text.empty()) {
            description += ' ';
            description += text;
        }
    };
    if (state.editor == Editor::options) {
        const auto& options = state.stats_options;
        append(std::format("User options for {}.", state.node));
        append("Per-user stats options.");
        if (options.request) {
            append(busy_description);
        }
        if (options.loaded) {
            append(options.enabled ? "Enable per-user stats on." : "Enable per-user stats off.");
            append(std::format("Path {}. Port {}.", options.path, options.port));
        }
        append("QR code syntax.");
        if (state.share_options.request) {
            append(busy_description);
        }
        append(state.share_options.error);
        return description;
    }
    if (state.editor == Editor::share) {
        append("Share user.");
        append(state.share_account.error);
        if (state.share_account.qr) {
            append("QR code ready.");
        }
        append(state.share_account.clipboard_status);
        return description;
    }
    append(access_description(state));
    append(list_notice(state, session, roster));
    if (state.editor != Editor::none) {
        const bool confirming = confirming_roster_action(state.editor);
        append(std::string(editor_title(state)) + '.');
        if (confirming) {
            append(roster_action_prompt(state));
        }
        if (state.editor == Editor::add || state.editor == Editor::edit) {
            append(std::format("{} section.", section_name(state.section)));
        }
        if (state.editor == Editor::add && state.numbers.at("/id").empty()) {
            if (const auto suggestion = suggest_create_id(state, session); suggestion.id) {
                append(std::format("Next ID {}.", *suggestion.id));
            }
        }
        if (state.editor == Editor::edit && state.source == Source::live) {
            append(live_account_summary(state, session));
        }
        append(state.validation);
        if (state.draft_removed) {
            append(confirming ? "This account was removed."
                              : "This account was removed. Its draft can no longer be saved.");
        } else if (state.draft_scope_lost) {
            append("The account source could not be verified. Reopen the account before saving.");
        } else if (state.review_required) {
            append("Review current account details before saving.");
            if (state.binding_error.empty() && !can_review_draft(state) &&
                (state.editor == Editor::edit || (state.editor == Editor::password && !state.mutation_uncertain))) {
                append("Access to save this account is unavailable.");
            }
            for (const auto& field : state.changed_fields) {
                append(field_label(field) + " changed.");
            }
        }
    }
    if (state.detail_request) {
        append("Loading account details.");
    }
    if (state.mutation_request) {
        append(busy_description);
    }
    if (state.status_request) {
        append("Loading database status.");
    } else if (state.status_open && state.database_status.is_object()) {
        append("Database status.");
    }
    append(state.status_error);
    append(state.detail_error);
    append(state.mutation_message);
    if (const auto summary = roster_summary(state, roster); !summary.empty()) {
        append(summary + '.');
    }
    if (roster && roster->has_visible_baseline() && state.binding_error.empty()) {
        append(std::format("Sorted by {} {}.", column_label(state.query.sort_column),
                           state.query.descending ? "descending" : "ascending"));
        if (state.query.filters != Filters{}) {
            append("Filters · " + filter_summary(state.query.filters) + '.');
        }
        if (state.compact_rows) {
            append("Compact rows.");
        }
    }
    if (state.selecting) {
        append(describe_bulk_actions(state));
    }
    const auto* rows = state.binding_error.empty() ? roster : nullptr;
    if (const auto* selected = find_row(rows, state.selection)) {
        append("Selected account " + account_summary(*selected, rows->clock, state.source,
                                                      state.source == Source::live && rows->fresh ? selected : nullptr));
    } else if (!state.selection.empty()) {
        append(std::format("Selected account {}.", state.selection));
    }
    append(empty_description(state, rows));
    if (list_stale(roster) && roster->has_visible_baseline() && state.binding_error.empty()) {
        append("Showing stale accounts.");
    }
    if (state.source == Source::live) {
        if (roster && roster->sequence) {
            append("Speeds use average charged bytes per second between observed traffic updates.");
        }
        append("Running core.");
        if (can_lookup(state) && !allowed(state, "list-users")) {
            append("Exact-ID lookup. Browsing and name search require listing access.");
        }
    } else if (state.source == Source::offline) {
        append("Saved database.");
    }
    return description;
}

void abandon_config_users(ConfigUsersState& state, PreviewSession& session)
{
    cancel_bulk_actions(state, session);
    unconfirmed_create(state, session);
    session.unsubscribe_users_roster(state.subscription);
    session.abandon(state.detail_request);
    session.abandon(state.mutation_request);
    session.abandon(state.status_request);
    clear_node_options(state, session);
    clear_user_share(state.share_account, session);
    clear_config_user_stats_link(state, session);
    clear_secrets(state);
    state.edit_token.clear();
    state.review_token.clear();
}

} // namespace wave
