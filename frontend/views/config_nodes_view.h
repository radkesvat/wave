#pragma once

#include "config_graph_changes.h"
#include "node_dialog_transition.h"
#include "node_type_picker.h"
#include "preview_session.h"

#include <imgui.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wave {

struct ConfigNodesState {
    struct SettingInput {
        std::string text;
        std::string error;
    };

    struct Bounds {
        float left = 0;
        float top = 0;
        float right = 0;
        float bottom = 0;

        bool contains(float x, float y) const;
    };

    enum class Request {
        load,
        refresh,
        save,
        save_import,
        create_draft,
        discard_draft,
        preflight,
        apply,
        recover
    };
    enum class Dialog {
        none,
        add,
        edit,
        remove,
        json,
        edit_json,
        confirm_import,
        reload,
        discard_draft,
        review_draft,
        recover_draft
    };

    int config_id = 0;
    nlohmann::json saved;
    nlohmann::json draft;
    nlohmann::json revision;
    nlohmann::json base;
    nlohmann::json base_revision;
    nlohmann::json draft_base_revision;
    std::optional<std::uint64_t> request;
    Request operation = Request::load;
    bool load_requested = false;
    bool dirty = false;
    bool graph_editable = false;
    bool schematic_unavailable = false;
    std::optional<PreviewReply> reply;

    bool versioned = false;
    bool active = false;
    bool registry_has_draft = false;
    bool base_editable = false;
    bool restart_affected = false;
    bool show_draft = false;
    bool refresh_needed = false;
    bool dismiss_dialog = false;
    bool layout_expanded = false;
    std::uint64_t run_revision = 0;
    std::string apply_stage;
    std::string startup_error;
    std::string applied_feedback;
    std::string draft_error;
    nlohmann::json preflight;
    ConfigGraphChanges changes;

    Dialog dialog = Dialog::none;
    ImVec2 add_position;
    std::string node_name;
    std::string node_type;
    std::optional<NodeTypePicker> type_picker;
    NodeDialogTransition node_transition;
    bool settings_json_view = false;
    std::string node_next;
    bool custom_json = false;
    std::string settings_text;
    std::string settings_error;
    std::string setting_structure_errors;
    ImGuiID previous_draft_text_id = 0;
    std::map<std::string, SettingInput, std::less<>> invalid_setting_inputs;
    std::string json_text;
    nlohmann::json import_config;
    std::string error;

    std::optional<std::size_t> selected;
    std::optional<std::size_t> link_from;
    std::optional<std::size_t> grabbed;
    std::optional<std::size_t> last_clicked_node;
    std::optional<std::size_t> touch_node;
    std::optional<std::size_t> context_node;
    bool dragged = false;
    bool pressed_output = false;
    Bounds viewport;
    ImVec2 canvas_origin;
    std::vector<Bounds> node_bounds;
    float pan_x = 0;
    float pan_y = 0;
    float zoom = 1.0f;

    void erase_setting_entry_inputs(std::string_view list_path, std::size_t removed_index);
    bool zoom_at(float x, float y, float steps);
    bool begin_touch(float x, float y);
    void drag_touch(float dx, float dy);
    void end_touch()
    {
        touch_node.reset();
    }
    bool has_persistent_draft() const
    {
        return !draft_base_revision.is_null();
    }
    bool has_unsaved_persistent_draft() const;
};

void update_config_nodes(ConfigNodesState& state, PreviewSession& session);
void sync_hidden_config_nodes(ConfigNodesState& state, PreviewSession& session);
void save_config_nodes(ConfigNodesState& state, PreviewSession& session);
void render_config_nodes(ConfigNodesState& state, PreviewSession& session, int config_id, bool narrow);
std::string describe_config_nodes(const ConfigNodesState& state);

} // namespace wave
