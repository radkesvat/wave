#pragma once

#include "browser_ui.h"
#include "preview_session.h"
#include "user_share_qr.h"
#include "user_share_template.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace wave {

struct ConfigUsersState {
    enum class Source { offline, live, blocked, transition };
    enum class Editor {
        none,
        add,
        edit,
        remove,
        password,
        reset_traffic,
        options,
        share
    };
    enum class Section {
        account,
        others,
        stats
    };
    enum class Detail {
        open,
        lookup,
        password,
        toggle,
        review,
        reconcile
    };
    enum class Mutation { create, edit, remove, password, toggle, reset_traffic };
    enum class Column : unsigned { id = 1, name, enabled, options, traffic_usage, upload_speed, download_speed, expiry, group };

    enum class StatsUrlAction {
        copy,
        display
    };

    struct StatsOptions {
        std::optional<std::uint64_t> request;
        nlohmann::json previous;
        std::string path;
        std::string port;
        bool loaded = false;
        bool saving = false;
        bool enabled = false;
        bool transport_allowed = false;
    };

    struct ShareOptions {
        std::optional<std::uint64_t> request;
        UserShareTemplate draft;
        UserShareTemplate saved;
        std::string revision;
        std::string error;
        std::string read_only_reason;
        bool editable = false;
        bool saving = false;
    };

    struct ShareAccount {
        std::optional<std::uint64_t> request;
        std::string id;
        std::string name;
        UserShareTemplate settings;
        std::string text;
        std::string error;
        std::string clipboard_status;
        std::optional<UserShareQr> qr;
        int clipboard = 0;
        bool copying_picture = false;
        bool loading_account = false;
    };

    struct StatsLink {
        std::optional<std::uint64_t> request;
        std::string account;
        std::string url;
        std::string error;
        int clipboard = 0;
        StatsUrlAction action = StatsUrlAction::copy;
    };

    struct ExpiryDraft {
        std::string days;
        std::string saved_days;
        bool after_first_use = false;
        bool saved_after_first_use = false;
        bool kept = false;
    };

    Source source = Source::blocked;
    int config_id = 0;
    std::string node;
    std::string run_id;
    std::string database_generation;
    std::string availability;
    std::string binding_error;
    nlohmann::json grants;
    StatsOptions stats_options;
    StatsLink stats_link;
    ShareOptions share_options;
    ShareAccount share_account;
    Editor editor = Editor::none;
    Section section = Section::account;
    Detail detail = Detail::open;
    Mutation mutation = Mutation::edit;
    UsersClockSamples detail_clock;
    std::optional<std::uint64_t> subscription;
    std::optional<std::uint64_t> processed_roster_loss;
    std::vector<std::uint64_t> ordered_ids;
    Column sort_column = Column::id;
    nlohmann::json selected_user;
    nlohmann::json review_user;
    nlohmann::json database_status;
    std::optional<std::uint64_t> detail_request;
    std::optional<std::uint64_t> mutation_request;
    std::optional<std::uint64_t> status_request;
    std::string selection;
    std::string options_id;
    std::string user_id;
    std::string detail_id;
    std::string mutation_id;
    // A live create can confirm an occupied ID before the next roster update arrives.
    std::uint64_t recent_live_id = 0;
    Source mutation_source = Source::blocked;
    std::string mutation_run;
    std::string mutation_database;
    std::string create_target;
    std::string edit_token;
    std::string review_token;
    std::string name;
    std::string email;
    std::string notes;
    std::string network;
    std::string password;
    std::string saved_password;
    ExpiryDraft expiry;
    std::map<std::string, std::string, std::less<>> numbers;
    std::set<std::string, std::less<>> kept_numbers;
    std::string search_key;
    std::string search_input;
    std::string lookup_input;
    std::string validation;
    std::string list_error;
    std::string detail_error;
    std::string status_error;
    std::string mutation_message;
    std::vector<std::string> changed_fields;
    unsigned password_input_id = 0;
    bool connected = false;
    bool list_permitted = false;
    bool selection_from_roster = false;
    bool search_is_id = false;
    bool order_dirty = true;
    bool sort_descending = false;
    std::string_view viewed_table;
    bool draft_from_roster = false;
    bool draft_removed = false;
    bool draft_scope_lost = false;
    bool open_account = false;
    bool hide_password = false;
    bool traffic_by_direction = false;
    bool kept_traffic_mode = false;
    bool enabled = true;
    bool expected_enabled = true;
    bool editable = false;
    bool status_open = false;
    bool review_required = false;
    bool mutation_uncertain = false;
    bool missing_reconciled_create = false;
    bool create_target_lost = false;
    bool reconcile_needed = false;
    bool mutation_context_changed = false;
    bool drawer_closing = false;
    bool focus_options_after_close = false;
    std::size_t roster_generation = 0;
    std::size_t roster_commits = 0;
    double next_expiry_sort = 0;
    double sort_clock = 0;
    std::optional<double> drawer_started;
    float drawer_top = 0;
    CanvasViewport scroll_bounds{};
};

struct LiveCreateReceipt {
    std::string id;
    std::string run;
    std::string database;
};

std::optional<LiveCreateReceipt> unconfirmed_create(ConfigUsersState& state, PreviewSession& session);
void restore_create_receipt(ConfigUsersState& state, const LiveCreateReceipt& receipt);
void sync_config_users(ConfigUsersState& state, PreviewSession& session, const nlohmann::json& access,
                       std::string_view core_state, bool active, bool legacy_live);
void render_config_users(ConfigUsersState& state, PreviewSession& session, int config_id,
                         std::string_view node, bool narrow);
void render_config_users_confirmation(ConfigUsersState* state, PreviewSession& session);
void render_config_users_drawer(ConfigUsersState& state, PreviewSession& session, float left,
                                float content_width, bool narrow);
void clear_config_user_stats_link(ConfigUsersState& state, PreviewSession& session);
void clear_config_user_share(ConfigUsersState& state, PreviewSession& session);
void copy_config_user_share_picture(ConfigUsersState& state);
void hide_config_users(ConfigUsersState& state, PreviewSession& session);
std::string describe_config_users(const ConfigUsersState& state, const PreviewSession& session);
void abandon_config_users(ConfigUsersState& state, PreviewSession& session);

} // namespace wave
