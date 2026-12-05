#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace wave {

struct CanvasViewport {
    float left;
    float top;
    float width;
    float height;
};

enum class CoreStartupCue {
    start,
    success,
    failure,
    stop
};

CanvasViewport visible_canvas(bool avoid_keyboard = true);
bool prefers_reduced_motion();
void play_embedded_audio(const char* path);
void play_core_startup_cue(CoreStartupCue cue);
void reveal_canvas_item(float top, float bottom);
void download_workspace_backup();
void choose_workspace_backup();
void apply_workspace_backup(const char* token);
bool backup_request_pending(const char* operation = nullptr);
std::optional<std::string> take_workspace_backup_reply();
void clear_workspace_backup_request();
void show_config_json_editor(const std::string& initial_text, bool read_only, CanvasViewport bounds,
                             CanvasViewport clip);
bool config_json_editor_ready();
std::optional<std::string> read_config_json_editor_text();
void close_config_json_editor();
void finish_config_json_editor_frame();
bool node_stats_control(const char* kind, const char* label, const char* value = "");
void finish_node_stats_controls(bool covered);
void focus_node_stats_options();
int request_clipboard_copy(const char* text);
int clipboard_copy_result(int id, bool cancel = false);

} // namespace wave
