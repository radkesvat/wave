#include "browser_ui.h"

#include <emscripten.h>

#include <array>
#include <cstdlib>
#include <imgui_internal.h>

namespace wave {
namespace {

bool config_editor_open = false;
bool config_editor_drawn = false;
bool config_editor_ready = false;

// clang-format off
EM_JS(bool, browser_prefers_reduced_motion, (), {
    if (!Module['motionPreference']) {
        Module['motionPreference'] = matchMedia('(prefers-reduced-motion: reduce)');
    }
    return Module['motionPreference'].matches;
});

EM_JS(void, read_visible_canvas, (bool avoid_keyboard, float* left, float* top, float* width, float* height), {
    const canvas = Module['canvas'].getBoundingClientRect();
    const view = Module['contentViewport'](avoid_keyboard);
    HEAPF32[left >> 2] = Math.max(0, view.left - canvas.left);
    HEAPF32[top >> 2] = Math.max(0, view.top - canvas.top);
    HEAPF32[width >> 2] = Math.max(0, Math.min(view.left + view.width, canvas.right) -
        Math.max(view.left, canvas.left));
    HEAPF32[height >> 2] = Math.max(0, Math.min(view.top + view.height, canvas.bottom) -
        Math.max(view.top, canvas.top));
});

EM_JS(void, reveal_canvas_item_in_document, (float top, float bottom), {
    const canvas = Module['canvas'].getBoundingClientRect();
    const { top: viewportTop, height: viewportHeight } = Module['contentViewport']();
    if (canvas.height <= viewportHeight) return;
    const itemTop = canvas.top + top - viewportTop;
    const itemBottom = canvas.top + bottom - viewportTop;
    if (itemTop < 0) window.scrollBy(0, itemTop - 8);
    else if (itemBottom > viewportHeight) window.scrollBy(0, itemBottom - viewportHeight + 8);
});

EM_JS_DEPS(play_audio, "$FS");
EM_JS(void, play_audio, (const char* path, bool core_startup), {
    try {
        const bytes = path ? FS.readFile(UTF8ToString(path)).buffer : null;
        Module['playEmbeddedAudio'](bytes, !!core_startup);
    } catch {
        // Audio feedback is optional.
    }
});

EM_JS(void, start_backup_download, (), { Module['startBackupRequest']('download'); });

EM_JS(void, choose_backup_file, (), { Module['chooseWorkspaceBackup'](512 * 1024 * 1024); });

EM_JS(void, start_backup_apply, (const char* token), {
    Module['startBackupRequest']('apply', UTF8ToString(token));
});

EM_JS(bool, pending_backup_request, (const char* operation), {
    return Module['backupRequestPending'](operation ? UTF8ToString(operation) : undefined);
});

EM_JS_DEPS(take_backup_reply, "$stringToNewUTF8");
EM_JS(char*, take_backup_reply, (), {
    const reply = Module['takeWorkspaceBackupReply']();
    return reply === null ? 0 : stringToNewUTF8(reply);
});

EM_JS(void, clear_backup_request, (), { Module['clearWorkspaceBackupRequest'](); });

EM_JS(void, open_config_editor, (const char* text, bool read_only), {
    Module['openConfigJsonEditor'](UTF8ToString(text), !!read_only);
});

EM_JS(bool, position_config_editor,
      (float left, float top, float width, float height,
       float clip_left, float clip_top, float clip_right, float clip_bottom, bool read_only), {
    return Module['positionConfigJsonEditor'](left, top, width, height,
        clip_left, clip_top, clip_right, clip_bottom, !!read_only);
});

EM_JS_DEPS(read_config_editor, "$lengthBytesUTF8,$stringToNewUTF8");
EM_JS(char*, read_config_editor, (int* length), {
    const text = Module['configJsonEditorText']();
    if (text === null) return 0;
    HEAP32[length >> 2] = lengthBytesUTF8(text);
    return stringToNewUTF8(text);
});

EM_JS(void, close_config_editor, (), { Module['closeConfigJsonEditor'](); });

EM_JS(bool, update_node_stats_control, (unsigned id, const char* kind, const char* label, const char* value,
                                       bool disabled, float x, float y, float w, float h,
                                       float x0, float y0, float x1, float y1), {
    return Module['nodeStats'].show(id, UTF8ToString(kind), UTF8ToString(label), UTF8ToString(value),
                                    !!disabled, x, y, w, h, x0, y0, x1, y1);
});
EM_JS(void, finish_stats_controls, (bool covered), { Module['nodeStats'].finish(!!covered); });
EM_JS(void, focus_stats_options, (), { Module['nodeStats'].focusOptions(); });

EM_JS(int, start_browser_clipboard_copy, (const char* text), {
    return Module['requestClipboardCopy'](UTF8ToString(text));
});

EM_JS(int, read_browser_clipboard_copy, (int id, bool cancel), {
    return Module['clipboardCopyResult'](id, !!cancel);
});
// clang-format on

} // namespace

void play_embedded_audio(const char* path)
{
    play_audio(path, false);
}

void play_core_startup_cue(CoreStartupCue cue)
{
    constexpr std::array<const char*, 4> paths{"/core/start.mp3", "/core/success.mp3", "/core/failure.mp3",
                                               nullptr};
    play_audio(paths[static_cast<std::size_t>(cue)], true);
}

CanvasViewport visible_canvas(bool avoid_keyboard)
{
    CanvasViewport viewport{};
    read_visible_canvas(avoid_keyboard, &viewport.left, &viewport.top, &viewport.width, &viewport.height);
    return viewport;
}

bool prefers_reduced_motion()
{
    return browser_prefers_reduced_motion();
}

void reveal_canvas_item(float top, float bottom)
{
    reveal_canvas_item_in_document(top, bottom);
}

void download_workspace_backup()
{
    start_backup_download();
}

void choose_workspace_backup()
{
    choose_backup_file();
}

void apply_workspace_backup(const char* token)
{
    start_backup_apply(token);
}

bool backup_request_pending(const char* operation)
{
    return pending_backup_request(operation);
}

std::optional<std::string> take_workspace_backup_reply()
{
    auto* text = take_backup_reply();
    if (!text) {
        return std::nullopt;
    }
    std::string result(text);
    std::free(text);
    return result;
}

void clear_workspace_backup_request()
{
    clear_backup_request();
}

void show_config_json_editor(const std::string& initial_text, bool read_only, CanvasViewport bounds,
                             CanvasViewport clip)
{
    if (!config_editor_open) {
        open_config_editor(initial_text.c_str(), read_only);
        config_editor_open = true;
    }
    config_editor_drawn = true;
    config_editor_ready =
        position_config_editor(bounds.left, bounds.top, bounds.width, bounds.height, clip.left, clip.top,
                               clip.left + clip.width, clip.top + clip.height, read_only);
}

bool config_json_editor_ready()
{
    return config_editor_ready;
}

std::optional<std::string> read_config_json_editor_text()
{
    int length = 0;
    auto* text = read_config_editor(&length);
    if (!text) {
        return std::nullopt;
    }
    std::string result(text, length);
    std::free(text);
    return result;
}

void close_config_json_editor()
{
    if (config_editor_open) {
        close_config_editor();
        config_editor_open = false;
        config_editor_ready = false;
    }
}

void finish_config_json_editor_frame()
{
    if (!config_editor_drawn) {
        close_config_json_editor();
    }
    config_editor_drawn = false;
}

bool node_stats_control(const char* kind, const char* label, const char* value)
{
    if (!ImGui::IsItemVisible()) {
        return false;
    }
    const auto position = ImGui::GetItemRectMin();
    const auto size = ImGui::GetItemRectSize();
    const auto clip = ImGui::GetCurrentWindow()->ClipRect;
    const bool disabled = ImGui::GetItemFlags() & ImGuiItemFlags_Disabled;
    return update_node_stats_control(ImHashStr(kind, 0, ImGui::GetItemID()), kind, label, value, disabled,
                                     position.x, position.y, size.x, size.y, clip.Min.x, clip.Min.y,
                                     clip.Max.x, clip.Max.y);
}

void finish_node_stats_controls(bool covered)
{
    finish_stats_controls(covered);
}

void focus_node_stats_options()
{
    focus_stats_options();
}

int request_clipboard_copy(const char* text)
{
    return start_browser_clipboard_copy(text);
}

int clipboard_copy_result(int id, bool cancel)
{
    return read_browser_clipboard_copy(id, cancel);
}

} // namespace wave
