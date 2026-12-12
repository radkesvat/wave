#include "config_nodes_view.h"

#include "browser_ui.h"
#include "config_json_import.h"
#include "core_config_json.h"
#include "dialog.h"
#include "user_panel_config.h"
#include "view_helpers.h"
#include "waterwall_node_links.h"
#include "waterwall_node_settings.h"
#include "waterwall_schematic.h"

#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <map>
#include <ranges>
#include <set>
#include <utility>
#include <vector>

namespace wave {
namespace {

using namespace view;
using theme::Color;
using theme::packed;
using State = ConfigNodesState;
using Bounds = State::Bounds;
namespace spec = node_settings;

constexpr float card_width = 148;
constexpr float card_height = 58;
constexpr float leading = 26;
constexpr float column_width = 205;
constexpr float row_height = 88;
constexpr float zoom_min = 0.2f;
constexpr float zoom_max = 2.f;
constexpr float zoom_step = 1.25f;
constexpr float world_limit = 100000.f;
constexpr double request_timeout = 5000;
constexpr double lifecycle_request_timeout = 30000;
constexpr char schematic_unavailable[] = "The WaterWall schematic is unavailable.";

bool showing_base(const State& state)
{
    return !state.show_draft && (state.active || state.has_persistent_draft() || state.restart_affected);
}

bool can_edit_graph(const State& state, const PreviewSession& session)
{
    if (showing_base(state) || state.request || !session.ready()) {
        return false;
    }
    if (state.show_draft) {
        return state.apply_stage.empty() && state.base_revision == state.draft_base_revision;
    }
    return !state.versioned || state.base_editable;
}

const Json& nodes(const State& state)
{
    return array_field(showing_base(state) ? state.base : state.draft, "nodes");
}

std::string_view name_of(const Json& node)
{
    return string_field(node, "name");
}

bool can_send(const Json& node)
{
    return allows_node_next(string_field(node, "type"), field(node, "settings"));
}

std::string_view database_key(std::string_view type)
{
    const auto& node = waterwall_node(type);
    return bool_field(node, "user_database") ? string_field(node, "database_key") : std::string_view{};
}

std::optional<std::size_t> find_node(const Json& list, std::string_view name)
{
    if (name.empty()) {
        return {};
    }
    const auto found = std::ranges::find(list, name, name_of);
    return found == list.end() ? std::nullopt : std::optional{static_cast<std::size_t>(found - list.begin())};
}

void rename_links(Json& node, std::string_view old_name, std::string_view new_name)
{
    if (string_field(node, "next") == old_name) {
        node["next"] = new_name;
    }
    visit_node_links(node, [&](Json& container, const NodeLinkField&, const char* key) {
        if (string_field(container, key) == old_name) {
            container[key] = new_name;
        }
    });
}

std::string_view settings_reference_from(const Json& list, std::string_view name)
{
    for (const auto& node : list) {
        if (name_of(node) == name) {
            continue;
        }
        bool referenced = false;
        visit_node_links(node, [&](const Json& container, const NodeLinkField& setting, const char* key) {
            referenced |= node_link_active(container, setting) && string_field(container, key) == name;
        });
        if (referenced) {
            return name_of(node);
        }
    }
    return {};
}

struct Link {
    std::size_t from;
    std::size_t to;
    const NodeLinkField* setting = nullptr;

    bool is_chain() const
    {
        return !setting || setting->kind == NodeLinkKind::branch;
    }
};

std::vector<Link> links(const Json& list)
{
    std::map<std::string_view, std::size_t, std::less<>> names;
    for (std::size_t index = 0; index < list.size(); ++index) {
        names.emplace(name_of(list[index]), index);
    }
    std::vector<Link> result;
    for (std::size_t index = 0; index < list.size(); ++index) {
        const auto& node = list[index];
        std::set<std::pair<std::string_view, std::size_t>> shown;
        const auto append = [&](std::string_view target, const NodeLinkField* setting) {
            const auto found = names.find(target);
            if (!target.empty() && found != names.end() &&
                (!setting || shown.emplace(setting->key, found->second).second)) {
                result.push_back({index, found->second, setting});
            }
        };
        if (can_send(node)) {
            append(string_field(node, "next"), nullptr);
        }
        visit_node_links(node, [&](const Json& container, const NodeLinkField& setting, const char* key) {
            if (node_link_active(container, setting)) {
                append(string_field(container, key), &setting);
            }
        });
    }
    return result;
}

struct NodePorts {
    bool input = false;
    bool output = false;
};

std::vector<NodePorts> visible_ports(const Json& list, const std::vector<Link>& edges)
{
    std::vector<NodePorts> ports(list.size());
    for (const auto& edge : edges) {
        if (edge.is_chain()) {
            ports[edge.from].output = true;
            ports[edge.to].input = true;
        }
    }
    for (std::size_t i = 0; i < list.size(); ++i) {
        const auto& node = list[i];
        const auto type = string_field(node, "type");
        const bool adapter = bool_field(field(waterwall_node(type), "ports"), "dual_ended");
        const auto connected = ports[i];
        // A device can be placed at either end. Show both choices until it is connected.
        ports[i] = {allows_node_previous(type) && (!adapter || connected.input || !connected.output),
                    can_send(node) && (!adapter || connected.output || !connected.input)};
    }
    return ports;
}

std::vector<ImVec2> positions(const Json& list, const std::vector<Link>& edges)
{
    std::vector<std::vector<std::size_t>> outgoing(list.size());
    std::vector<std::size_t> incoming(list.size());
    for (const auto& edge : edges) {
        if (!edge.is_chain()) {
            continue;
        }
        outgoing[edge.from].push_back(edge.to);
        ++incoming[edge.to];
    }
    std::vector<std::size_t> queue;
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (incoming[i] == 0) {
            queue.push_back(i);
        }
    }
    std::vector<std::size_t> depths(list.size());
    for (std::size_t i = 0; i < queue.size(); ++i) {
        const auto from = queue[i];
        for (const auto to : outgoing[from]) {
            depths[to] = std::max(depths[to], depths[from] + 1);
            if (--incoming[to] == 0) {
                queue.push_back(to);
            }
        }
    }
    std::vector<std::size_t> depth_rows(list.size() + 1);
    std::vector<ImVec2> result;
    result.reserve(list.size());
    for (std::size_t i = 0; i < list.size(); ++i) {
        const auto& layout = field(list[i], "panel-settings");
        const auto depth = depths[i];
        const auto x = leading + depth * column_width;
        const auto y = leading + depth_rows[depth]++ * row_height;
        result.emplace_back(
            std::clamp(static_cast<float>(numeric_field(layout, "x", x)), -world_limit, world_limit),
            std::clamp(static_cast<float>(numeric_field(layout, "y", y)), -world_limit, world_limit));
    }
    return result;
}

bool missing_node_position(const Json& node)
{
    if (!node.is_object()) {
        return false;
    }
    const auto layout = node.find("panel-settings");
    return layout == node.end() ||
           (layout->is_object() && (!layout->contains("x") || !layout->contains("y")));
}

void record_node_positions(Json& list)
{
    if (std::ranges::none_of(list, missing_node_position)) {
        return;
    }
    // Capture the displayed automatic layout before changing the graph topology.
    // Once a node has coordinates, deleting or reconnecting its neighbors must
    // not move it. Preserve explicit axes and other panel metadata.
    const auto layout = positions(list, links(list));
    for (std::size_t i = 0; i < list.size(); ++i) {
        auto& node = list[i];
        if (!missing_node_position(node)) {
            continue;
        }
        auto& panel = node["panel-settings"];
        if (panel.is_null()) {
            panel = Json::object();
        }
        if (!panel.contains("x")) {
            panel["x"] = layout[i].x;
        }
        if (!panel.contains("y")) {
            panel["y"] = layout[i].y;
        }
    }
}

void change(State& state)
{
    state.dirty = true;
    state.reply.reset();
    state.error.clear();
}

void move_node(State& state, std::size_t index, ImVec2 position, float dx, float dy)
{
    record_node_positions(state.draft["nodes"]);
    auto& layout = state.draft["nodes"][index]["panel-settings"];
    if (!layout.is_object()) {
        layout = Json::object();
    }
    layout["x"] = std::clamp(position.x + dx / state.zoom, -world_limit, world_limit);
    layout["y"] = std::clamp(position.y + dy / state.zoom, -world_limit, world_limit);
    change(state);
}

std::optional<std::size_t> node_at(const State& state, float x, float y)
{
    for (std::size_t i = state.node_bounds.size(); i > 0; --i) {
        if (state.node_bounds[i - 1].contains(x, y)) {
            return i - 1;
        }
    }
    return {};
}

bool makes_cycle(const Json& list, std::size_t source, std::size_t target)
{
    const auto edges = links(list);
    std::vector<bool> visited(list.size());
    std::vector<std::size_t> pending{target};
    for (std::size_t i = 0; i < pending.size(); ++i) {
        const auto from = pending[i];
        if (from == source) {
            return true;
        }
        if (visited[from]) {
            continue;
        }
        visited[from] = true;
        for (const auto& edge : edges) {
            if (edge.from == from && edge.is_chain()) {
                pending.push_back(edge.to);
            }
        }
    }
    return false;
}

void connect(State& state, std::size_t source, std::size_t target)
{
    state.link_from.reset();
    const auto& list = nodes(state);
    if (name_of(list[target]).empty() || !allows_node_previous(string_field(list[target], "type"))) {
        state.error = "This node cannot receive a next connection.";
        return;
    }
    if (makes_cycle(nodes(state), source, target)) {
        state.error = "This connection would make a circular chain.";
        return;
    }
    record_node_positions(state.draft["nodes"]);
    state.draft["nodes"][source]["next"] = name_of(nodes(state)[target]);
    state.selected = source;
    change(state);
}

void submit(State& state, PreviewSession& session, State::Request operation)
{
    using enum State::Request;
    state.operation = operation;
    state.load_requested = true;
    state.reply.reset();
    state.error.clear();
    Json request = {{"id", state.config_id}};
    switch (operation) {
    case load:
    case refresh:
        request["action"] = "get_core_config";
        break;
    case save:
    case save_import:
    case create_draft:
        request["config"] = operation == save_import ? state.import_config : state.draft;
        if (operation == create_draft || state.has_persistent_draft()) {
            request["action"] = "save_core_config_draft";
            request["base_revision"] =
                operation == create_draft ? state.base_revision : state.draft_base_revision;
            request["revision"] = operation == create_draft ? Json{} : state.revision;
        } else {
            request["action"] = "save_core_config";
            request["revision"] = state.revision;
        }
        break;
    case discard_draft:
        request["action"] = "discard_core_config_draft";
        request["revision"] = state.revision;
        break;
    case preflight:
        request["action"] = "preflight_core_config_draft";
        request["revision"] = state.revision;
        break;
    case apply:
        request["action"] = "apply_core_config_draft";
        request["token"] = field(state.preflight, "token");
        break;
    case recover:
        request["action"] = "recover_core_config_draft";
        break;
    }
    const auto timeout =
        operation == apply || operation == recover ? lifecycle_request_timeout : request_timeout;
    state.request = session.submit(std::move(request), timeout);
    if (!state.request) {
        state.error = "The configuration connection is unavailable.";
    }
}

void reset_graph_view(State& state)
{
    state.selected.reset();
    state.link_from.reset();
    state.grabbed.reset();
    state.last_clicked_node.reset();
    state.touch_node.reset();
    state.dragged = false;
    state.pressed_output = false;
    state.viewport = {};
    state.node_bounds.clear();
    state.pan_x = 0;
    state.pan_y = 0;
    state.zoom = 1;
}

const Json& core_status(const PreviewSession& session)
{
    return field(field(session.data(), "server"), "core");
}

void sync_draft_status(State& state, const PreviewSession& session)
{
    const auto& core = core_status(session);
    const auto& configs = array_field(core, "configs");
    const auto row = std::ranges::find_if(
        configs, [&](const Json& config) { return field(config, "id") == state.config_id; });
    if (row == configs.end()) {
        return;
    }
    const auto& apply = field(core, "draft_apply");
    const bool applying_here = field(apply, "id") == state.config_id;
    const auto& affected_configs = array_field(apply, "config_ids");
    const bool restart_affected = applying_here || std::ranges::any_of(affected_configs, [&](const Json& id) {
                                      return id == state.config_id;
                                  });
    const auto stage = applying_here ? string_field(apply, "state") : std::string_view{};
    const bool active = bool_field(*row, "active");
    const bool has_draft = bool_field(*row, "has_draft");
    const auto& revision = field(core, "run_revision");
    const auto run_revision = revision.is_number_unsigned() ? revision.get<std::uint64_t>() : 0;
    const auto previous_stage = std::string_view(state.apply_stage);
    if (state.versioned &&
        (active != state.active || has_draft != state.registry_has_draft ||
         (active && run_revision != state.run_revision) || restart_affected != state.restart_affected ||
         (stage != previous_stage && (stage.empty() || stage == "recovery_available")))) {
        state.refresh_needed = true;
    }
    state.active = active;
    state.registry_has_draft = has_draft;
    state.restart_affected = restart_affected;
    state.run_revision = run_revision;
    state.apply_stage = stage;
    state.startup_error = applying_here ? string_field(apply, "error") : std::string_view{};
}

void add_text(ImDrawList& draw, ImVec2 where, ImU32 color, std::string_view value, float size,
              const ImVec4& clip)
{
    if (!value.empty()) {
        draw.AddText(ImGui::GetFont(), size, where, color, value.data(), value.data() + value.size(), 0,
                     &clip);
    }
}

void draw_link(ImDrawList& draw, ImVec2 start, ImVec2 end, ImU32 color)
{
    const float bend = std::max(22.f, std::abs(end.x - start.x) * 0.46f);
    draw.AddBezierCubic(start, {start.x + bend, start.y}, {end.x - bend, end.y}, end, color, 1.6f);
    draw.AddTriangleFilled(end, {end.x - 7, end.y - 4}, {end.x - 7, end.y + 4}, color);
}

void draw_links(ImDrawList& draw, const State& state, const std::vector<Link>& edges)
{
    std::vector<int> outputs(state.node_bounds.size());
    std::vector<int> inputs(state.node_bounds.size());
    for (const auto& edge : edges) {
        if (edge.setting) {
            ++outputs[edge.from];
            ++inputs[edge.to];
        }
    }
    std::vector<int> output_slots(outputs.size());
    std::vector<int> input_slots(inputs.size());
    const auto offset = [&](int slot, int count) {
        return (8.f + 15.f * slot / std::max(1, count - 1)) * state.zoom;
    };
    for (const auto& edge : edges) {
        const auto& from = state.node_bounds[edge.from];
        const auto& to = state.node_bounds[edge.to];
        ImVec2 start{from.right, (from.top + from.bottom) / 2};
        ImVec2 end{to.left, (to.top + to.bottom) / 2};
        if (!edge.setting) {
            draw_link(draw, start, end, packed(Color::info));
            continue;
        }
        start.y += offset(output_slots[edge.from]++, outputs[edge.from]);
        end.y += offset(input_slots[edge.to]++, inputs[edge.to]);
        const auto color = packed(edge.is_chain() ? Color::warning : Color::secondary_text);
        draw_link(draw, start, end, color);
        if (state.zoom >= 0.48f) {
            const auto* label = edge.setting->label;
            const auto size = std::clamp(12.f * state.zoom, 9.f, 16.f);
            const auto width = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0, label).x;
            const ImVec2 text_at{(start.x + end.x - width) / 2, (start.y + end.y - size) / 2};
            draw.AddRectFilled({text_at.x - 2, text_at.y}, {text_at.x + width + 2, text_at.y + size},
                               packed(Color::canvas));
            draw.AddText(ImGui::GetFont(), size, text_at, color, label);
        }
    }
}

void draw_graph_corners(ImDrawList& draw, const ImGuiWindow& pane)
{
    const auto bounds = pane.Rect();
    const float radius =
        std::min(pane.WindowRounding, std::min(bounds.GetWidth(), bounds.GetHeight()) / 2 - 1);
    if (radius < 0.5f) {
        return;
    }

    // ImGui clips child content to a rectangle. Cover the parts outside the pane's curves.
    const auto background = packed(Color::canvas);
    draw.PathLineTo({bounds.Min.x, bounds.Max.y});
    draw.PathArcToFast({bounds.Min.x + radius, bounds.Max.y - radius}, radius, 6, 3);
    draw.PathFillConcave(background);
    draw.PathLineTo({bounds.Max.x, bounds.Max.y});
    draw.PathArcToFast({bounds.Max.x - radius, bounds.Max.y - radius}, radius, 3, 0);
    draw.PathFillConcave(background);
    // The pane border was drawn before the graph.
    draw.AddRect(bounds.Min, bounds.Max, packed(Color::divider), radius, pane.WindowBorderSize,
                 ImDrawFlags_RoundBottom);
}

bool draw_graph(State& state, float height, const ImGuiWindow& pane)
{
    const auto corner = ImGui::GetCursorScreenPos();
    state.canvas_origin = corner;
    const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
    const ImVec2 bottom{corner.x + width, corner.y + height};
    auto& draw = *ImGui::GetWindowDrawList();
    const auto mouse = ImGui::GetIO().MousePos;
    const auto& list = nodes(state);
    const auto edges = links(list);
    const auto ports = visible_ports(list, edges);
    const auto layout = positions(list, edges);
    draw.AddRectFilled(corner, bottom, packed(Color::canvas));
    draw.PushClipRect(corner, bottom, true);
    const auto visible_min = draw.GetClipRectMin();
    const auto visible_max = draw.GetClipRectMax();
    state.viewport = {visible_min.x, visible_min.y, visible_max.x, visible_max.y};
    state.node_bounds.clear();
    const auto zoom = state.zoom;
    for (const auto& pos : layout) {
        const auto left = corner.x + state.pan_x + zoom * pos.x;
        const auto top = corner.y + state.pan_y + zoom * pos.y;
        state.node_bounds.push_back({left, top, left + card_width * zoom, top + card_height * zoom});
    }
    const auto hit = node_at(state, mouse.x, mouse.y);
    const auto output_at = [&](std::size_t index) {
        const auto& box = state.node_bounds[index];
        return list[index].is_object() && ports[index].output && mouse.x >= box.right - 16 * zoom &&
               mouse.x <= box.right + 7 &&
               std::abs(mouse.y - (box.top + box.bottom) / 2) <= std::max(9.f, 9 * zoom);
    };
    const auto hit_output = [&]() -> std::optional<std::size_t> {
        for (std::size_t i = state.node_bounds.size(); i > 0; --i) {
            if (output_at(i - 1)) {
                return i - 1;
            }
        }
        return {};
    }();
    const bool clicked = ImGui::InvisibleButton("##node-graph", {width, height});
    bool edit = false;
    if (ImGui::IsItemActivated()) {
        state.pressed_output = state.graph_editable && hit_output.has_value();
        state.grabbed = state.pressed_output ? hit_output : hit;
        state.dragged = false;
        if (state.pressed_output || ImGui::GetMouseClickedCount(ImGuiMouseButton_Left) != 2 ||
            state.last_clicked_node != hit) {
            state.last_clicked_node.reset();
        }
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 4)) {
        const auto delta = ImGui::GetIO().MouseDelta;
        state.dragged = true;
        if (!state.grabbed || !state.graph_editable) {
            state.pan_x += delta.x;
            state.pan_y += delta.y;
        } else if (!state.pressed_output && list[*state.grabbed].is_object()) {
            state.selected = state.grabbed;
            state.link_from.reset();
            move_node(state, *state.grabbed, layout[*state.grabbed], delta.x, delta.y);
        }
    }
    if (clicked && state.graph_editable && state.pressed_output && state.grabbed && state.dragged && hit &&
        hit != state.grabbed) {
        connect(state, *state.grabbed, *hit);
    } else if (clicked && !state.dragged) {
        if (state.graph_editable && state.link_from && hit && hit != state.link_from) {
            connect(state, *state.link_from, *hit);
        } else if (state.graph_editable && hit_output) {
            state.selected = hit_output;
            state.link_from = state.link_from == hit_output ? std::nullopt : hit_output;
        } else {
            state.link_from.reset();
            state.selected = hit;
            const bool card_click = state.graph_editable && hit && state.grabbed == hit &&
                                    !state.pressed_output && list[*hit].is_object();
            edit = card_click && state.last_clicked_node == hit;
            state.last_clicked_node = card_click ? hit : std::nullopt;
        }
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        state.link_from.reset();
    }

    constexpr float grid = 28;
    const auto grid_color = packed(Color::plot_grid);
    for (float x = corner.x + std::fmod(state.pan_x, grid); x < bottom.x; x += grid) {
        draw.AddLineV(std::round(x), corner.y, bottom.y, grid_color);
    }
    for (float y = corner.y + std::fmod(state.pan_y, grid); y < bottom.y; y += grid) {
        draw.AddLineH(corner.x, bottom.x, std::round(y), grid_color);
    }
    const auto accent = packed(Color::accent);
    draw_links(draw, state, edges);
    const auto preview_from = ImGui::IsItemActive() && state.pressed_output ? state.grabbed : state.link_from;
    if (preview_from && state.viewport.contains(mouse.x, mouse.y)) {
        const auto& bounds = state.node_bounds[*preview_from];
        draw_link(draw, {bounds.right, (bounds.top + bounds.bottom) / 2}, mouse, accent);
    }
    const auto border = packed(Color::control_border);
    for (std::size_t i = 0; i < list.size(); ++i) {
        const auto& box = state.node_bounds[i];
        const bool active = state.selected == i;
        const ImVec2 left{box.left, box.top};
        const ImVec2 right{box.right, box.bottom};
        draw.AddRectFilled(left, right, packed(active ? Color::selected : Color::raised),
                           theme::control_radius);
        draw.AddRect(left, right, active ? accent : border, theme::control_radius,
                     active ? theme::selection_width : theme::border_width);
        const float mid = (box.top + box.bottom) / 2;
        const float dot = std::clamp(4 * zoom, 2.f, 6.f);
        if (ports[i].input) {
            draw.AddCircleFilled({box.left, mid}, dot, packed(Color::info));
        }
        if (ports[i].output) {
            draw.AddCircleFilled({box.right, mid}, dot, state.link_from == i ? accent : packed(Color::info));
        }
        if (zoom >= 0.48f) {
            const ImVec4 clip{box.left + 6 * zoom, box.top, box.right - 6 * zoom, box.bottom};
            add_text(draw, {clip.x, box.top + 9 * zoom}, packed(Color::primary_text), name_of(list[i]),
                     std::clamp(16 * zoom, 9.f, 22.f), clip);
            add_text(draw, {clip.x, box.top + 32 * zoom}, packed(Color::secondary_text),
                     string_field(list[i], "type"), std::clamp(13 * zoom, 8.f, 18.f), clip);
        }
    }
    if (list.empty()) {
        constexpr char message[] = "No nodes in this configuration";
        const auto size = ImGui::CalcTextSize(message);
        draw.AddText({corner.x + (width - size.x) / 2, corner.y + (height - size.y) / 2},
                     packed(Color::secondary_text), message);
    }
    draw_graph_corners(draw, pane);
    draw.PopClipRect();
    return edit;
}

constexpr char add_title[] = "Add node";
constexpr char edit_title[] = "Edit node";
constexpr char remove_title[] = "Delete node";
constexpr char json_title[] = "Saved configuration JSON";
constexpr char edit_json_title[] = "Edit configuration JSON";
constexpr char import_title[] = "Resolve and save configuration";
constexpr char reload_title[] = "Reload configuration";
constexpr char discard_draft_title[] = "Discard draft";
constexpr char discard_draft_question[] = "Delete this draft and all of its changes?";
constexpr char review_draft_title[] = "Review draft";
constexpr char save_layout_label[] = "Save layout";
constexpr char save_layout_notice[] =
    "Save the node positions without restarting WaterWall or interrupting connections.";
constexpr char recover_draft_title[] = "Return to previous configuration";

const Json& import_schematic()
{
    return field(field(waterwall_schematic(), "config"), "import");
}

std::string_view import_notice()
{
    // Keep the wording consistent with the complete-document importer, even when
    // an older cached schematic still describes the former node-only import.
    return "Wave replaces variables with their values and discards variable definitions and comments. "
           "Other configuration fields are preserved.";
}

const char* title(State::Dialog dialog)
{
    switch (dialog) {
    case State::Dialog::add:
        return add_title;
    case State::Dialog::edit:
        return edit_title;
    case State::Dialog::remove:
        return remove_title;
    case State::Dialog::json:
        return json_title;
    case State::Dialog::edit_json:
        return edit_json_title;
    case State::Dialog::confirm_import:
        return import_title;
    case State::Dialog::reload:
        return reload_title;
    case State::Dialog::discard_draft:
        return discard_draft_title;
    case State::Dialog::review_draft:
        return review_draft_title;
    case State::Dialog::recover_draft:
        return recover_draft_title;
    case State::Dialog::none:
        return "";
    }
    return "";
}

Json editable_config(Json config)
{
    strip_managed_user_settings(config);
    // Use the same automatic coordinates for the editor and both sides of dirty checks.
    record_node_positions(config["nodes"]);
    return config;
}

void begin_node_settings(State& state, const Json& settings = nullptr, bool custom_json = false)
{
    state.settings_text = settings.is_null() ? "{}" : format_core_config_json(settings);
    state.custom_json = custom_json;
    state.settings_json_view = custom_json || waterwall_node_is_legacy(state.node_type) ||
                               !waterwall_node(state.node_type).is_object() ||
                               (!settings.is_null() && !settings.is_object());
    state.settings_error.clear();
    state.setting_structure_errors.clear();
    state.invalid_setting_inputs.clear();
    state.previous_draft_text_id = ImGui::GetCurrentContext()->InputTextState.ID;
}

const char* settings_text_id(const State& state, const char* label)
{
    // ImGui retains the last text input's undo history when its ID and text match, even across dialogs.
    return ImGui::GetID(label) == state.previous_draft_text_id ? "##fresh-settings-input" : label;
}

void open_dialog(State& state, State::Dialog dialog)
{
    state.dialog = dialog;
    state.error.clear();
    state.dismiss_dialog = false;
    state.link_from.reset();
    state.last_clicked_node.reset();
    state.type_picker.reset();
    state.node_transition = {};
    if (dialog == State::Dialog::add) {
        state.type_picker.emplace("");
        state.node_name.clear();
        state.node_type.clear();
        state.node_next.clear();
        begin_node_settings(state);
    } else if (dialog == State::Dialog::edit) {
        const auto& node = nodes(state)[*state.selected];
        state.node_name = name_of(node);
        state.node_type = string_field(node, "type");
        state.node_next = string_field(node, "next");
        begin_node_settings(state, field(node, "settings"),
                            bool_field(field(node, "panel-settings"), "custom-json"));
    } else if (dialog == State::Dialog::json) {
        auto config = showing_base(state) ? state.base : state.saved;
        strip_managed_user_settings(config);
        state.json_text = format_core_config_json(config);
    } else if (dialog == State::Dialog::edit_json) {
        state.json_text = format_core_config_json(editable_config(state.draft));
        state.import_config = {};
    } else if (dialog == State::Dialog::confirm_import) {
        state.reply.reset();
    }
    ImGui::OpenPopup(title(dialog));
}

void close_dialog(State& state, bool preserve_error = false)
{
    ImGui::CloseCurrentPopup();
    if (state.dialog == State::Dialog::json || state.dialog == State::Dialog::edit_json) {
        close_config_json_editor();
    } else if (state.dialog == State::Dialog::confirm_import) {
        state.import_config = {};
    }
    state.type_picker.reset();
    state.dialog = State::Dialog::none;
    state.dismiss_dialog = false;
    if (!preserve_error) {
        state.error.clear();
    }
}

Json parse_node_settings(std::string_view text, std::string& error)
{
    constexpr std::string_view invalid = "Node settings must be a JSON object.";
    error.clear();
    if (text.size() > max_core_config_bytes) {
        error = "Wave can save configs up to 256 KiB.";
        return {};
    }
    auto settings = parse_plain_core_config_json(text, invalid, error);
    if (error.empty() && !settings.is_object()) {
        error = invalid;
    }
    return settings;
}

void append_node_error(std::string& errors, std::string_view message)
{
    if (!errors.empty()) {
        errors += '\n';
    }
    errors += message;
}

std::string node_editor_errors(const State& state)
{
    auto errors = state.error;
    if (!state.settings_error.empty()) {
        if (state.settings_error != state.error) {
            append_node_error(errors, state.settings_error);
        }
        if (!state.settings_json_view) {
            append_node_error(errors, "Open Settings JSON to correct it.");
        }
    }
    if (!state.custom_json) {
        for (const auto& [path, input] : state.invalid_setting_inputs) {
            append_node_error(
                errors, std::format("Invalid setting {}. {}", std::string_view(path).substr(1), input.error));
        }
    }
    if (!state.settings_json_view && !state.setting_structure_errors.empty()) {
        append_node_error(errors, state.setting_structure_errors);
    }
    return errors;
}

ImVec2 centered_node_position(const State& state, float canvas_top)
{
    const auto visible = visible_canvas();
    auto viewport = state.viewport;
    viewport.top = std::max(canvas_top, ImGui::GetWindowDrawList()->GetClipRectMin().y);
    const Bounds clipped{
        std::max(viewport.left, visible.left),
        std::max(viewport.top, visible.top),
        std::min(viewport.right, visible.left + visible.width),
        std::min(viewport.bottom, visible.top + visible.height),
    };
    const auto& camera = clipped.right > clipped.left && clipped.bottom > clipped.top ? clipped : viewport;
    const float x = ((camera.left + camera.right) / 2 - state.canvas_origin.x - state.pan_x) / state.zoom;
    const float y = ((camera.top + camera.bottom) / 2 - canvas_top - state.pan_y) / state.zoom;
    return {std::clamp(x - card_width / 2, -world_limit, world_limit),
            std::clamp(y - card_height / 2, -world_limit, world_limit)};
}

bool apply_node(State& state, bool adding)
{
    auto draft = state.draft;
    auto& list = draft["nodes"];
    const auto name = std::string_view(state.node_name);
    const auto duplicate = find_node(list, name);
    const auto current = adding ? std::optional<std::size_t>{} : state.selected;
    if (!valid_core_node_name(name)) {
        state.error = "Enter a node name of up to 128 bytes without control characters.";
        return false;
    }
    if (duplicate && duplicate != current) {
        state.error = "A node already uses this name.";
        return false;
    }
    if (state.node_type.empty()) {
        state.error = "Choose a node type.";
        return false;
    }
    auto settings = parse_node_settings(state.settings_text, state.error);
    if (!state.error.empty()) {
        return false;
    }
    if (!state.custom_json && !waterwall_node_is_legacy(state.node_type)) {
        if (!state.invalid_setting_inputs.empty()) {
            return false;
        }
        state.error = spec::validate(state.node_type, settings);
        if (!state.error.empty()) {
            return false;
        }
    }
    const bool allow_next = allows_node_next(state.node_type, settings);
    const auto next = allow_next ? find_node(list, state.node_next) : std::nullopt;
    if (current && next && makes_cycle(list, *current, *next)) {
        state.error = "This connection would make a circular chain.";
        return false;
    }
    record_node_positions(list);
    const auto previous_name = current ? std::string(name_of(list[*current])) : std::string{};
    auto& node = adding ? list.emplace_back(Json::object()) : list[*current];
    const auto previous_settings = node.find("settings");
    node["name"] = state.node_name;
    node["type"] = state.node_type;
    if (!settings.empty() || previous_settings != node.end() || adding) {
        node["settings"] = std::move(settings);
    }
    if (adding) {
        const auto position = state.add_position;
        node["panel-settings"] = {{"x", position.x}, {"y", position.y}};
    }
    auto panel = node.find("panel-settings");
    if (state.custom_json) {
        if (panel != node.end() && !panel->is_object()) {
            state.error = "Node panel-settings must be an object.";
            return false;
        }
        node["panel-settings"]["custom-json"] = true;
    } else if (panel != node.end() && bool_field(*panel, "custom-json")) {
        panel->erase("custom-json");
        if (panel->empty()) {
            node.erase(panel);
        }
    }
    if (state.node_next.empty() || !allow_next) {
        node.erase("next");
    } else {
        node["next"] = state.node_next;
    }
    if (current && previous_name != name && !previous_name.empty()) {
        for (auto& entry : list) {
            rename_links(entry, previous_name, name);
        }
    }
    const auto serialized = draft.dump();
    if (serialized.size() > max_core_config_bytes) {
        state.error = "Wave can save configs up to 256 KiB.";
        return false;
    }
    parse_plain_core_config_json(serialized, "Enter valid configuration JSON.", state.error);
    if (!state.error.empty()) {
        return false;
    }
    state.selected = adding ? list.size() - 1 : *current;
    state.draft = std::move(draft);
    change(state);
    return true;
}

bool apply_config_json(State& state)
{
    const auto text = read_config_json_editor_text();
    if (!text) {
        state.error = "Wave could not read the JSON editor.";
        return false;
    }
    auto [document, needs_confirmation, error] = parse_config_json_import(*text);
    if (!error.empty()) {
        state.error = std::move(error);
        return false;
    }
    auto& imported = document.is_object() ? document["nodes"] : document;
    if (!imported.is_array()) {
        state.error = "Paste a JSON array or a config.json with a nodes array.";
        return false;
    }

    const auto name = string_field(document, "name");
    if (document.is_object() && !valid_core_node_name(name)) {
        state.error = "Enter a valid configuration name of up to 128 bytes.";
        return false;
    }

    std::set<std::string_view> names;
    std::set<std::string_view> local_database_paths;
    for (const auto& node : array_field(state.saved, "nodes")) {
        const auto key = database_key(string_field(node, "type"));
        if (!key.empty()) {
            const auto path = string_field(field(node, "settings"), key);
            if (!path.empty()) {
                local_database_paths.insert(path);
            }
        }
    }
    for (auto& node : imported) {
        const auto name = name_of(node);
        const auto type = string_field(node, "type");
        if (!valid_core_node_name(name) || !valid_core_node_name(type)) {
            state.error = "Each node needs a valid name and type of up to 128 bytes.";
            return false;
        }
        if (!names.insert(name).second) {
            state.error = std::format("Duplicate node name: {}.", name);
            return false;
        }
        // Wave assigns local database paths on save. Keep paths already used by this config.
        auto settings = node.find("settings");
        const auto key = database_key(type);
        if (!key.empty() && settings != node.end() && settings->is_object() &&
            !local_database_paths.contains(string_field(*settings, key))) {
            settings->erase(std::string(key));
        }
        strip_node_user_settings(node);
    }

    auto previous = editable_config(state.draft);
    record_node_positions(imported);
    const bool nodes_changed = imported != array_field(previous, "nodes");
    // A complete config.json is an edit of the complete document. A bare nodes
    // array is the explicit node-only import form.
    Json draft;
    if (document.is_object()) {
        draft = std::move(document);
    } else {
        draft = previous;
        draft["nodes"] = std::move(document);
    }
    if (needs_confirmation) {
        if (const auto key = string_field(import_schematic(), "variables_key"); !key.empty()) {
            draft.erase(std::string(key));
        }
    }
    // Compare serialized values so changes between signed and large unsigned integers survive.
    const auto serialized = draft.dump();
    if (!needs_confirmation && serialized == previous.dump()) {
        return true;
    }
    if (serialized.size() > max_core_config_bytes) {
        state.error = "Wave can save configs up to 256 KiB.";
        return false;
    }
    if (needs_confirmation) {
        state.import_config = std::move(draft);
        return true;
    }
    state.draft = std::move(draft);
    if (nodes_changed) {
        reset_graph_view(state);
    }
    change(state);
    state.dirty = serialized != editable_config(state.saved).dump();
    return true;
}

bool select_target(const State& state, const char* label, std::string& target, bool adding,
                   std::string_view help, const NodeLinkField* setting = nullptr,
                   bool empty_value_is_present = false)
{
    ImGui::PushID(label);
    wrapped(label);
    help_marker(help);
    ImGui::SetNextItemWidth(-1);
    bool changed = false;
    const auto* preview =
        target.empty() ? (empty_value_is_present ? "Invalid value" : "None") : target.c_str();
    if (ImGui::BeginCombo("##target", preview)) {
        if (ImGui::Selectable("None", target.empty() && !empty_value_is_present) &&
            (!target.empty() || empty_value_is_present)) {
            target.clear();
            changed = true;
        }
        const auto& list = nodes(state);
        for (std::size_t i = 0; i < list.size(); ++i) {
            const auto& node = list[i];
            const auto name = name_of(node);
            const auto type = string_field(node, "type");
            const bool compatible =
                setting ? node_link_target_type_matches(*setting, type, field(node, "settings"))
                        : allows_node_previous(type);
            if (name.empty() || (!adding && state.selected == i) || !compatible) {
                continue;
            }
            ImGui::PushID(static_cast<int>(i));
            const auto pos = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##node", target == name, 0, {0, ImGui::GetTextLineHeight()}) &&
                target != name) {
                target = name;
                changed = true;
            }
            ImGui::GetWindowDrawList()->AddText(pos, packed(Color::primary_text), name.data(),
                                                name.data() + name.size());
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
    return changed;
}

bool is_link_container(std::string_view path, const NodeLinkField& link)
{
    for (const char* group : {link.object, link.collection}) {
        if (group) {
            const auto prefix = (Json::json_pointer{} / group).to_string();
            if (!path.starts_with(prefix)) {
                return false;
            }
            path.remove_prefix(prefix.size());
        }
    }
    return link.collection ? path.starts_with('/') && path.size() > 1 &&
                                 path.substr(1).find_first_not_of("0123456789") == path.npos
                           : path.empty();
}

bool edit_setting_link(const State& state, Json& settings, bool adding, const NodeLinkField& setting,
                       std::string_view hint = {})
{
    const auto* key = node_link_key(settings, setting);
    auto target = std::string(string_field(settings, key));
    const std::string_view link_hint = setting.hint && *setting.hint ? setting.hint : hint;
    auto help = std::format("{}\n{}", key,
                            link_hint.empty() ? "Choose another node from this configuration." : link_hint);
    if (setting.activation_setting) {
        help += std::format("\nApplies when {} is {}.", setting.activation_setting,
                            setting.activation_is_boolean ? "enabled" : "set");
    }
    if (!select_target(state, setting.label, target, adding, help, &setting, settings.contains(key))) {
        return false;
    }
    if (target.empty()) {
        erase_node_link(settings, setting);
    } else {
        settings[key] = target;
    }
    return true;
}

std::string setting_help(const spec::Field& setting, std::string_view key)
{
    using enum spec::Kind;
    std::string help = setting.hint;
    const auto append = [&](std::string_view description) {
        if (!help.empty()) {
            help += '\n';
        }
        help += description;
    };
    if (setting.kind == text_or_list) {
        append("Enter one quoted JSON string or an array of quoted strings.");
    } else if (setting.kind == port_range) {
        append("The range includes both endpoints.");
    }
    const bool numeric =
        setting.kind == integer || setting.kind == number || setting.kind == integer_or_boolean;
    const bool bounded_number = numeric && (setting.minimum != std::numeric_limits<std::int32_t>::min() ||
                                            setting.maximum != std::numeric_limits<std::int32_t>::max());
    if ((bounded_number && setting.maximum <= 9007199254740991.) || setting.kind == port ||
        setting.kind == port_list || setting.kind == port_range) {
        append(std::format("Numeric values range from {} through {}.", setting.minimum, setting.maximum));
    }
    return help.empty() ? std::string{} : std::format("{}\n{}", key, help);
}

constexpr char setting_default_hint[] = "(default)";

bool legacy_setting_choice(const spec::Field& setting, const Json& value)
{
    if (setting.legacy_choices.empty() || !value.is_string()) {
        return false;
    }
    auto legacy = setting;
    legacy.choices = setting.legacy_choices;
    return spec::detail::choice_value(value, legacy);
}

bool legacy_setting_alias(const spec::Field& setting, const Json& settings)
{
    return std::ranges::any_of(setting.legacy_aliases, [&](const char* alias) {
        return settings.contains(alias);
    });
}

const char* canonical_setting_choice(const spec::Field& setting, const Json& value)
{
    const auto* text = value.get_ptr<const std::string*>();
    return text ? spec::canonical_choice(setting, *text) : nullptr;
}

bool setting_choice_matches(const spec::Field& setting, const Json& value, std::string_view option)
{
    const auto* canonical = canonical_setting_choice(setting, value);
    return canonical && option == canonical;
}

bool visible_setting_choice(const spec::Field& setting, const char* option)
{
    return !legacy_setting_choice(setting, Json(option)) &&
           setting_choice_matches(setting, Json(option), option);
}

std::string setting_choice_help(const spec::Field& setting, std::string_view option)
{
    const auto aliases = spec::choice_aliases(setting, option);
    if (aliases.empty()) {
        return {};
    }
    auto help = std::format("{}\nAliases: ", option);
    for (std::size_t index = 0; index < aliases.size(); ++index) {
        if (index != 0) {
            help += ", ";
        }
        help += aliases[index];
    }
    help += "\nThese names have the same meaning.";
    return help;
}

bool select_setting_option(const char* label, bool selected, bool is_default,
                           std::string_view aliases_help = {})
{
    if (!is_default && aliases_help.empty()) {
        return ImGui::Selectable(label, selected);
    }

    const auto& style = ImGui::GetStyle();
    const auto position = ImGui::GetCursorScreenPos();
    const float label_width = ImGui::CalcTextSize(label, nullptr, true).x;
    const float offset = label_width + style.ItemSpacing.x;
    float width = is_default ? offset + ImGui::CalcTextSize(setting_default_hint).x : label_width;
    ImGuiSelectableFlags flags = ImGuiSelectableFlags_SpanAvailWidth;
    if (!aliases_help.empty()) {
        const float help_width = style.ItemSpacing.x + ImGui::CalcTextSize(help_marker_label).x;
        width = std::max(width, ImGui::GetContentRegionAvail().x - help_width);
        flags = ImGuiSelectableFlags_None;
    }
    const bool clicked = ImGui::Selectable(label, selected, flags, {width, 0});
    if (is_default && ImGui::IsItemVisible()) {
        ImGui::GetWindowDrawList()->AddText({position.x + offset, position.y},
                                            ImGui::GetColorU32(ImGuiCol_TextDisabled), setting_default_hint);
    }
    if (!aliases_help.empty()) {
        ImGui::SameLine(0, style.ItemSpacing.x);
        help_marker(aliases_help, false);
    }
    return clicked;
}

bool edit_setting_choice(Json& settings, const spec::Field& setting, const char* key)
{
    using enum spec::Kind;
    constexpr const char* boolean_options[] = {"Enabled", "Disabled"};
    const auto options = setting.kind == boolean ? std::span{boolean_options} : setting.choices;
    const auto stored = settings.find(key);
    const bool omitted = stored == settings.end();
    const auto option_value = [&](std::size_t index) -> Json {
        return setting.kind == boolean ? Json(index == 0) : Json(options[index]);
    };
    const auto visible_option = [&](std::size_t index) {
        return setting.kind == boolean || visible_setting_choice(setting, options[index]);
    };
    const auto matches_option = [&](const Json& value, std::size_t index) {
        return setting.kind == boolean ? value == option_value(index)
                                       : setting_choice_matches(setting, value, options[index]);
    };
    std::string unset_label = "Unset";
    const auto* fallback = setting.default_value;
    if (fallback) {
        const auto* canonical = canonical_setting_choice(setting, *fallback);
        const auto value = canonical               ? std::string(canonical)
                           : fallback->is_string() ? fallback->get_ref<const std::string&>()
                                                   : fallback->dump();
        unset_label = std::format("Default: {}", value);
    }
    const char* preview = setting.required ? "Choose a value" : unset_label.c_str();
    if (!omitted) {
        preview = stored->is_null() && setting.nullable ? "Null" : "Invalid value";
        for (std::size_t i = 0; i < options.size(); ++i) {
            if (visible_option(i) && matches_option(*stored, i)) {
                preview = options[i];
                break;
            }
        }
    }
    std::string selected_help;
    const auto* effective = omitted ? fallback : &*stored;
    if (effective && setting.kind == choice) {
        if (const auto* canonical = canonical_setting_choice(setting, *effective)) {
            selected_help = setting_choice_help(setting, canonical);
        }
    }
    if (!selected_help.empty()) {
        const float help_width =
            ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(help_marker_label).x;
        ImGui::SetNextItemWidth(std::max(1.0f, ImGui::CalcItemWidth() - help_width));
    }
    bool changed = false;
    if (ImGui::BeginCombo("##value", preview)) {
        if (ImGui::Selectable(unset_label.c_str(), omitted) && !omitted) {
            settings.erase(setting.key);
            for (const auto* alias : setting.aliases) {
                if (alias) {
                    settings.erase(alias);
                }
            }
            changed = true;
        }
        if (setting.nullable &&
            ImGui::Selectable("Null", field(settings, key).is_null() && settings.contains(key))) {
            settings[key] = nullptr;
            changed = true;
        }
        for (std::size_t i = 0; i < options.size(); ++i) {
            if (!visible_option(i)) {
                continue;
            }
            const bool is_default = fallback && matches_option(*fallback, i);
            const bool selected = matches_option(field(settings, key), i);
            const auto help =
                setting.kind == choice ? setting_choice_help(setting, options[i]) : std::string{};
            if (select_setting_option(options[i], selected, is_default, help) && !selected) {
                settings[key] = option_value(i);
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    help_marker(selected_help);
    return changed;
}

Json parse_setting_input(const spec::Field& setting, const std::string& input, std::string& error)
{
    using enum spec::Kind;
    if (input.size() > max_core_config_bytes) {
        error = "Wave can save configs up to 256 KiB.";
        return {};
    }
    const bool special_port =
        setting.kind == port && (std::ranges::find(setting.choices, input) != setting.choices.end() ||
                                 (setting.allow_random_port && input.starts_with("random(")));
    auto value =
        special_port ? Json(input) : parse_plain_core_config_json(input, "Enter a valid value.", error);
    if (!error.empty() || spec::valid_value(value, setting)) {
        return value;
    }
    if (*setting.hint) {
        error = setting.hint;
    } else if (setting.kind == integer || setting.kind == number || setting.kind == port ||
               setting.kind == integer_or_boolean) {
        error = std::format("Enter a {} from {} to {}.", setting.kind == number ? "number" : "whole number",
                            setting.minimum, setting.maximum);
    } else {
        error = "Enter a supported value.";
    }
    return {};
}

const char* choose_special_value(const spec::Field& setting)
{
    const auto& style = ImGui::GetStyle();
    const float available = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float right = ImGui::GetCursorScreenPos().x + available;
    ImGui::PushFont(nullptr, theme::annotation_font_size);
    ImGui::PushStyleVarY(ImGuiStyleVar_FramePadding, 3.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, {0, 0.5f});

    const auto& padding = style.FramePadding;
    const float hint_width = style.ItemInnerSpacing.x + ImGui::CalcTextSize(setting_default_hint).x;
    float previous_right = right;
    const char* chosen = nullptr;
    for (const auto* option : setting.choices) {
        if (!visible_setting_choice(setting, option)) {
            continue;
        }
        const bool is_default =
            setting.default_value && setting_choice_matches(setting, *setting.default_value, option);
        const auto help = setting_choice_help(setting, option);
        const float help_width =
            help.empty() ? 0 : style.ItemInnerSpacing.x + ImGui::CalcTextSize(help_marker_label).x;
        const float label_width = ImGui::CalcTextSize(option, nullptr, true).x;
        const float full_width = label_width + 2 * padding.x + (is_default ? hint_width : 0);
        const float width = std::min(full_width, std::max(1.0f, available - help_width));
        if (previous_right + style.ItemSpacing.x + width + help_width <= right) {
            ImGui::SameLine();
        }
        if (theme::button(option, {width, 0})) {
            chosen = option;
        }
        const auto min = ImGui::GetItemRectMin();
        const auto max = ImGui::GetItemRectMax();
        if (is_default && ImGui::IsItemVisible()) {
            const ImVec4 clip{min.x, min.y, max.x - padding.x, max.y};
            const ImVec2 position{min.x + padding.x + label_width + style.ItemInnerSpacing.x,
                                  min.y + padding.y};
            const auto ink = ImGui::GetColorU32(ImGuiCol_TextDisabled);
            ImGui::GetWindowDrawList()->AddText(nullptr, 0, position, ink, setting_default_hint, nullptr, 0,
                                                &clip);
        }
        if (width < full_width) {
            ImGui::SetItemTooltip("%s%s", option, is_default ? " (default)" : "");
        }
        help_marker(help);
        previous_right = ImGui::GetItemRectMax().x;
    }
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
    return chosen;
}

bool edit_setting_input(State& state, Json& settings, const spec::Field& setting, const char* key,
                        const std::string& path)
{
    using enum spec::Kind;
    const auto& value = field(settings, key);
    const auto invalid = state.invalid_setting_inputs.find(path);
    const bool plain_text = setting.kind == text;
    const bool multiline = setting.kind == array || setting.kind == object || setting.kind == json ||
                           setting.kind == text_or_list;
    std::string input;
    if (invalid != state.invalid_setting_inputs.end()) {
        input = invalid->second.text;
    } else if (!value.is_null()) {
        if (multiline) {
            input = format_core_config_json(value);
        } else {
            input = value.is_string() ? value.get<std::string>() : value.dump();
        }
    }
    const auto hint = plain_text               ? (value == "" ? "Empty value" : "Enter text")
                      : setting.kind == number ? "Enter a number"
                                               : "Enter a whole number";
    const char* input_hint = hint;
    if (setting.kind == port_list) {
        input_hint = "Enter a port or [port, port]";
    } else if (setting.kind == port_range) {
        input_hint = "Enter [first port, last port]";
    } else if (setting.kind == port && !setting.choices.empty()) {
        input_hint = setting.allow_random_port ? "Enter a port, random(min,max), or select a mode"
                                               : "Enter a port or select a mode";
    }
    const auto id = settings_text_id(state, "##value");
    const bool typed = multiline ? ImGui::InputTextMultiline(id, &input, {-1, 76})
                                 : ImGui::InputTextWithHint(id, input_hint, &input);
    bool changed = false;
    if (typed) {
        state.error.clear();
        state.invalid_setting_inputs.erase(path);
        if (input.empty()) {
            changed = settings.erase(key) != 0;
        } else {
            std::string error;
            auto updated = plain_text ? Json(input) : parse_setting_input(setting, input, error);
            if (legacy_setting_choice(setting, updated)) {
                error = "Edit this compatibility value in Settings JSON.";
            }
            if (error.empty()) {
                settings[key] = std::move(updated);
                changed = true;
            } else {
                state.invalid_setting_inputs[path] = {std::move(input), std::move(error)};
            }
        }
    }
    const auto assign = [&](Json selected) {
        state.invalid_setting_inputs.erase(path);
        settings[key] = std::move(selected);
        changed = true;
    };
    if ((plain_text || setting.kind == port) && !setting.choices.empty()) {
        if (const auto* option = choose_special_value(setting)) {
            state.invalid_setting_inputs.erase(path);
            if (!setting_choice_matches(setting, field(settings, key), option)) {
                assign(option);
            }
        }
    } else if (setting.kind == integer_or_boolean) {
        if (theme::small_button("Enable")) {
            assign(true);
        }
        ImGui::SameLine();
        if (theme::small_button("Disable")) {
            assign(false);
        }
    }
    if (!state.invalid_setting_inputs.contains(path) &&
        (field(settings, key) == "" ||
         (multiline && settings.contains(key) && field(settings, key).is_null())) &&
        theme::small_button("Clear value")) {
        settings.erase(key);
        changed = true;
    }
    return changed;
}

bool edit_setting_fields(State& state, Json& settings, bool adding, std::span<const spec::Field> fields,
                         const std::string& path = {});

bool setting_group_heading(const spec::Field& setting, const char* key, const Json* stored, float height)
{
    std::string status = "Not set";
    if (stored && stored->is_null() && setting.nullable) {
        status = "Null";
    } else if (stored) {
        const auto count = stored->size();
        if (setting.kind == spec::Kind::object && stored->is_object()) {
            status = std::format("{} {}", count, count == 1 ? "field" : "fields");
        } else if (setting.kind != spec::Kind::object && stored->is_array()) {
            status = std::format("{} {}", count, count == 1 ? "entry" : "entries");
        } else {
            status = "Invalid value";
        }
    }
    const auto start = ImGui::GetCursorScreenPos();
    const float right = start.x + ImGui::GetContentRegionAvail().x;
    const auto& style = ImGui::GetStyle();
    const float font = ImGui::GetFontSize();
    const float padding_y = (height - font) / 2;
    // Match the native framed tree's label inset without letting the label overlap the status.
    const float title_x = start.x + font + 3 * style.FramePadding.x;
    const float status_x = right - style.FramePadding.x - ImGui::CalcTextSize(status.c_str()).x;
    const bool show_status = status_x > title_x + 2 * font;
    const float title_limit = show_status ? status_x - style.ItemSpacing.x : right - style.FramePadding.x;
    const auto help = setting_help(setting, key);
    const auto help_width = ImGui::CalcTextSize(help_marker_label).x;
    const float help_x = std::min(title_x + ImGui::CalcTextSize(setting.label).x + style.ItemInnerSpacing.x,
                                  title_limit - help_width);
    const bool inline_help = !help.empty() && help_x > title_x + font;

    ImGui::PushStyleVarY(ImGuiStyleVar_FramePadding, padding_y);
    ImGui::PushStyleColor(ImGuiCol_Header, theme::rgba(Color::raised));
    ImGui::PushStyleColor(ImGuiCol_Border, theme::rgba(Color::divider));
    const auto flags = ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_Framed |
                       (inline_help ? ImGuiTreeNodeFlags_AllowOverlap : ImGuiTreeNodeFlags_None);
    const bool expanded = ImGui::TreeNodeEx("##group", flags, "%s", "");
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
    const float text_y = ImGui::GetItemRectMin().y + padding_y;
    if (ImGui::IsItemVisible()) {
        auto* draw = ImGui::GetWindowDrawList();
        const float label_right = inline_help ? help_x - style.ItemInnerSpacing.x : title_limit;
        ImGui::RenderTextEllipsis(draw, {title_x, text_y}, {label_right, text_y + font}, label_right,
                                  setting.label, nullptr, nullptr);
        if (show_status) {
            draw->AddText({status_x, text_y}, ImGui::GetColorU32(theme::rgba(Color::secondary_text)),
                          status.c_str());
        }
    }
    if (help.empty()) {
        ImGui::SetItemTooltip("%s", key);
    } else if (inline_help) {
        ImGui::SameLine();
        ImGui::SetCursorScreenPos({help_x, text_y});
        help_marker(help, false);
    } else {
        help_marker(help, false);
    }
    return expanded;
}

bool remove_setting_entry(std::size_t index, const char* field_label, float size)
{
    ImGui::PushStyleColor(ImGuiCol_Button, theme::rgba(Color::transparent));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0);
    const bool pressed = ImGui::Button("##remove-entry", {size, size});
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    if (ImGui::IsItemVisible()) {
        const auto origin = ImGui::GetItemRectMin();
        const ImVec2 center{origin.x + size / 2, origin.y + size / 2};
        const float u = ImGui::GetFontSize() / 16.f;
        const auto point = [&](float x, float y) { return ImVec2{center.x + x * u, center.y + y * u}; };
        const bool hovered = ImGui::IsItemHovered();
        const auto color = ImGui::GetColorU32(theme::rgba(hovered ? Color::error : Color::secondary_text));
        auto& draw = *ImGui::GetWindowDrawList();
        draw.AddLine(point(-5.5f, -4), point(5.5f, -4), color, 1.4f * u);
        draw.AddLine(point(-2, -6.5f), point(2, -6.5f), color, 1.4f * u);
        draw.AddRect(point(-4, -3.5f), point(4, 6), color, 1.5f * u, 1.4f * u);
        draw.AddLine(point(-1.3f, -1), point(-1.3f, 3.5f), color, u);
        draw.AddLine(point(1.3f, -1), point(1.3f, 3.5f), color, u);
        if (ImGui::BeginItemTooltip()) {
            help_text(std::format("Remove entry {} from {}", index + 1, field_label));
            ImGui::EndTooltip();
        }
        if (hovered) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
    }
    return pressed;
}

std::string_view entry_identifier(const Json& row, const spec::Field& setting)
{
    // Use identity/target fields for a collapsed row. Other text fields can hold credentials.
    for (const auto& child : setting.children) {
        const std::string_view key = child.key;
        if (child.kind == spec::Kind::node_target || key == "name" || key == "username" || key == "address") {
            const auto value = string_field(row, spec::field_key(row, child));
            if (!value.empty()) {
                return value.substr(0, value.find_first_of("\r\n"));
            }
        }
    }
    return {};
}

bool edit_setting_entries(State& state, Json& rows, bool adding, const spec::Field& setting,
                          const std::string& path, float row_height, int new_entry)
{
    const bool strings = setting.kind == spec::Kind::string_list;
    auto* storage = ImGui::GetStateStorage();
    bool changed = false;
    std::optional<std::size_t> remove;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const int index = static_cast<int>(i);
        int widget_id = index;
        if (!strings) {
            // Keep each object's disclosures, including nested fields, attached to it when a sibling is
            // removed.
            const auto slot = ImGui::GetID(index);
            widget_id = storage->GetInt(slot);
            if (widget_id == 0 || index == new_entry) {
                const auto serial = ImGui::GetID("Last entry ID");
                widget_id = storage->GetInt(serial) + 1;
                storage->SetInt(serial, widget_id);
                storage->SetInt(slot, widget_id);
            }
        }
        ImGui::PushID(widget_id);
        auto& row = rows[i];
        bool expanded = false;
        const auto left = ImGui::GetCursorScreenPos();
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const float value_width = std::max(1.f, ImGui::GetContentRegionAvail().x - row_height - gap);
        const float padding_y = (row_height - ImGui::GetFontSize()) / 2;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {ImGui::GetStyle().FramePadding.x, padding_y});
        if (strings) {
            auto input = row.is_string() ? row.get_ref<const std::string&>() : row.dump();
            ImGui::SetNextItemWidth(value_width);
            if (index == new_entry) {
                ImGui::SetKeyboardFocusHere();
            }
            if (ImGui::InputTextWithHint(settings_text_id(state, "##value"), "Enter a value", &input)) {
                row = std::move(input);
                changed = true;
            }
        } else {
            // Reserve the trailing button's hit area even for very long identifiers.
            ImGui::PushClipRect(left, {left.x + value_width, left.y + row_height}, true);
            ImGui::SetNextItemOpen(index == 0 || index == new_entry,
                                   index == new_entry ? ImGuiCond_Always : ImGuiCond_Once);
            const auto label = std::format("Entry {}", i + 1);
            expanded =
                ImGui::TreeNodeEx("##entry",
                                  ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth |
                                      ImGuiTreeNodeFlags_FramePadding,
                                  "%s", label.c_str());
            const auto summary = entry_identifier(row, setting);
            if (!summary.empty() && ImGui::IsItemVisible()) {
                const float x =
                    left.x + ImGui::GetTreeNodeToLabelSpacing() + ImGui::CalcTextSize(label.c_str()).x + gap;
                ImGui::GetWindowDrawList()->AddText({x, left.y + padding_y},
                                                    ImGui::GetColorU32(theme::rgba(Color::secondary_text)),
                                                    summary.data(), summary.data() + summary.size());
            }
            ImGui::PopClipRect();
        }
        ImGui::PopStyleVar();
        ImGui::SameLine();
        ImGui::SetCursorScreenPos({left.x + value_width + gap, left.y});
        if (remove_setting_entry(i, setting.label, row_height)) {
            remove = i;
        }
        if (expanded) {
            if (row.is_object()) {
                changed |=
                    edit_setting_fields(state, row, adding, setting.children, std::format("{}/{}", path, i));
            } else {
                append_node_error(state.setting_structure_errors,
                                  std::format("Invalid setting {}/{}. This entry needs a JSON object.",
                                              std::string_view(path).substr(1), i));
            }
        }
        ImGui::PopID();
        if (!strings && i + 1 < rows.size()) {
            ImGui::Separator();
        }
    }
    if (remove) {
        rows.erase(rows.begin() + static_cast<Json::difference_type>(*remove));
        state.erase_setting_entry_inputs(path, *remove);
        if (!strings) {
            for (int i = static_cast<int>(*remove); i < static_cast<int>(rows.size()); ++i) {
                storage->SetInt(ImGui::GetID(i), storage->GetInt(ImGui::GetID(i + 1)));
            }
            storage->SetInt(ImGui::GetID(static_cast<int>(rows.size())), 0);
        }
        changed = true;
    }
    return changed;
}

enum class GroupAction {
    none,
    add_entry,
    set_empty,
    unset
};

GroupAction setting_group_actions(spec::Kind kind, bool present, bool valid, float height)
{
    const bool object = kind == spec::Kind::object;
    const bool add = !object && valid;
    const float width = ImGui::GetContentRegionAvail().x;
    const float right = ImGui::GetCursorScreenPos().x + width;
    GroupAction action = GroupAction::none;
    if (add) {
        ImGui::PushStyleColor(ImGuiCol_Text, theme::rgba(Color::accent));
        if (ImGui::Button("+ Add entry", {0, height})) {
            action = GroupAction::add_entry;
        }
        ImGui::PopStyleColor();
    }
    if (present || kind == spec::Kind::string_list || object) {
        const float options_width = button_width("Options");
        if (add && width >= button_width("+ Add entry") + ImGui::GetStyle().ItemSpacing.x + options_width) {
            ImGui::SameLine();
        }
        ImGui::SetCursorScreenPos({right - std::min(width, options_width), ImGui::GetCursorScreenPos().y});
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0);
        ImGui::PushStyleColor(ImGuiCol_Button, theme::rgba(Color::transparent));
        if (ImGui::Button("Options", {std::min(width, options_width), height})) {
            ImGui::OpenPopup("Field options");
        }
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        if (ImGui::BeginPopup("Field options")) {
            if (present) {
                if (ImGui::MenuItem("Unset field")) {
                    action = GroupAction::unset;
                }
            } else if (ImGui::MenuItem(object ? "Set empty object" : "Set empty list")) {
                action = GroupAction::set_empty;
            }
            ImGui::EndPopup();
        }
    }
    return action;
}

bool edit_setting_group(State& state, Json& settings, bool adding, const spec::Field& setting,
                        const char* key, const std::string& path)
{
    const auto item = settings.find(key);
    const bool present = item != settings.end();
    const float scale = ImGui::GetFontSize() / theme::secondary_font_size;
    const bool compact = ImGui::GetIO().DisplaySize.x < 670 * scale;
    const float row_height = std::max(ImGui::GetFrameHeight(), (compact ? 40.f : 32.f) * scale);
    if (!setting_group_heading(setting, key, present ? &*item : nullptr, row_height)) {
        return false;
    }
    const bool object = setting.kind == spec::Kind::object;
    const bool use_empty_editor = !present || (item->is_null() && setting.nullable);
    auto value = use_empty_editor ? (object ? Json::object() : Json::array()) : *item;
    const bool valid = object ? value.is_object() : value.is_array();
    const float pad = (compact ? 8.f : 12.f) * scale;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {pad, 8 * scale});
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, theme::pane_radius);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::rgba(Color::pane));
    ImGui::PushStyleColor(ImGuiCol_Border, theme::rgba(Color::divider));
    const bool visible =
        ImGui::BeginChild("Field editor", {0, 0},
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY |
                              ImGuiChildFlags_AlwaysAutoResize | ImGuiChildFlags_NavFlattened,
                          ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    bool changed = false;
    if (visible) {
        auto* storage = ImGui::GetStateStorage();
        const auto new_id = ImGui::GetID("New entry");
        const int new_entry = storage->GetInt(new_id, -1);
        if (new_entry >= 0) {
            storage->SetInt(new_id, -1);
        }
        if (!valid) {
            append_node_error(state.setting_structure_errors,
                              std::format("Invalid setting {}. Repair this value in Settings JSON or choose "
                                          "Options to unset the field.",
                                          std::string_view(path).substr(1)));
        } else if (object) {
            changed = edit_setting_fields(state, value, adding, setting.children, path);
        } else {
            changed = edit_setting_entries(state, value, adding, setting, path, row_height, new_entry);
        }
        if (!valid || object || !value.empty()) {
            ImGui::Separator();
        }
        const auto action = setting_group_actions(setting.kind, present, valid, row_height);
        if (action == GroupAction::add_entry) {
            storage->SetInt(new_id, static_cast<int>(value.size()));
            value.push_back(setting.kind == spec::Kind::string_list ? Json("") : Json::object());
        }
        if (action == GroupAction::unset) {
            const auto prefix = path + '/';
            std::erase_if(state.invalid_setting_inputs,
                          [&](const auto& entry) { return entry.first.starts_with(prefix); });
            settings.erase(key);
            changed = true;
        } else if (changed || action != GroupAction::none) {
            if (setting.kind == spec::Kind::object_list && value.empty()) {
                settings.erase(key);
            } else {
                settings[key] = std::move(value);
            }
            changed = true;
        }
    }
    ImGui::EndChild();
    return changed;
}

bool edit_setting_fields(State& state, Json& settings, bool adding, std::span<const spec::Field> fields,
                         const std::string& path)
{
    using enum spec::Kind;
    bool changed = false;
    const auto links = node_link_fields(state.node_type);
    const auto matches = [&](const spec::Field& field, const NodeLinkField& link) {
        return field.kind == node_target && std::string_view(field.key) == link.key &&
               is_link_container(path, link);
    };
    const auto add_group_gap = [] {
        ImGui::PushStyleVarY(ImGuiStyleVar_ItemSpacing, 0.6f * ImGui::GetStyle().ItemSpacing.y);
        ImGui::Spacing();
        ImGui::PopStyleVar();
    };
    bool previous_group = false;
    for (const auto& setting : fields) {
        if (setting.legacy || legacy_setting_alias(setting, settings) ||
            legacy_setting_choice(setting, field(settings, spec::field_key(settings, setting)))) {
            continue;
        }
        const bool group = (setting.kind == object && !setting.children.empty()) ||
                           setting.kind == object_list || setting.kind == string_list;
        if (group || previous_group) {
            add_group_gap();
        }
        previous_group = group;
        if (setting.kind == node_target) {
            const auto link =
                std::ranges::find_if(links, [&](const auto& link) { return matches(setting, link); });
            if (link != links.end()) {
                changed |= edit_setting_link(state, settings, adding, *link, setting.hint);
            } else {
                const NodeLinkField reference{setting.key, setting.label, NodeLinkKind::reference, nullptr,
                                              nullptr,     nullptr,       setting.aliases};
                changed |= edit_setting_link(state, settings, adding, reference, setting.hint);
            }
            continue;
        }
        ImGui::PushID(&setting);
        const auto* key = spec::field_key(settings, setting);
        const auto child_path = path + (Json::json_pointer{} / setting.key).to_string();
        if (path.empty() && database_key(state.node_type) == setting.key) {
            wrapped("Wave assigns the user database path when you save.", Color::secondary_text);
        } else if (group) {
            changed |= edit_setting_group(state, settings, adding, setting, key, child_path);
        } else {
            wrapped(setting.label);
            const auto help = setting_help(setting, key);
            if (help.empty()) {
                ImGui::SetItemTooltip("%s", key);
            } else {
                help_marker(help);
            }
            ImGui::SetNextItemWidth(-1);
            if (setting.kind == boolean || setting.kind == choice) {
                changed |= edit_setting_choice(settings, setting, key);
            } else {
                changed |= edit_setting_input(state, settings, setting, key, child_path);
            }
        }
        ImGui::PopID();
    }
    if (previous_group) {
        add_group_gap();
    }
    for (const auto& link : links) {
        if (is_link_container(path, link) &&
            std::ranges::none_of(fields, [&](const auto& field) { return matches(field, link); })) {
            changed |= edit_setting_link(state, settings, adding, link);
        }
    }
    return changed;
}

void node_details(State& state, bool adding, const Json& settings)
{
    ImGui::TextUnformatted("Node details");
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::TextUnformatted("Name");
    help_marker("Names must be unique in this configuration. Renaming updates the links and named references "
                "Wave recognizes.");
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputTextWithHint("##node-name", "Enter a unique name", &state.node_name)) {
        state.error.clear();
    }
    if (!state.node_type.empty() && allows_node_next(state.node_type, settings)) {
        ImGui::Spacing();
        const auto& next = field(waterwall_node(state.node_type), "next_field");
        const auto label = string_field(next, "label", "Next node");
        const auto hint = string_field(
            next, "hint", "Choose the next node in this chain. The graph shows this connection in blue.");
        if (select_target(state, label.data(), state.node_next, adding, hint)) {
            state.error.clear();
        }
    }
}

void draw_node_error_box(std::string_view errors, bool compact, float scale)
{
    if (errors.empty()) {
        return;
    }
    const float height = 76 * scale;
    if (!compact) {
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() +
                             std::max(0.f, ImGui::GetContentRegionAvail().y - height));
    }
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, theme::pane_radius);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {10 * scale, 8 * scale});
    auto background = theme::rgba(Color::inset);
    background.w *= 0.35f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, background);
    const bool visible =
        ImGui::BeginChild("Node validation", {0, height},
                          ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if (visible) {
        wrapped(errors, Color::error);
    }
    ImGui::EndChild();
}

void draw_node_settings_tabs(State& state, bool compact, float inset)
{
    constexpr std::array labels{"Fields", "Settings JSON"};
    const bool legacy = waterwall_node_is_legacy(state.node_type);
    const std::size_t first = legacy ? 1 : 0;
    if (legacy) {
        state.settings_json_view = true;
    }
    const float height = compact ? 40.f : ImGui::GetFrameHeight();
    const auto origin = ImGui::GetCursorScreenPos();
    const float top = origin.y;
    const float bottom = top + height;
    const auto& pane = *ImGui::GetCurrentWindowRead();
    const auto frame = pane.Rect();
    auto* draw = ImGui::GetWindowDrawList();
    // Frame the form from the tab divider down so the strip has an open top edge.
    draw->PushClipRect(pane.OuterRectClipped.Min, pane.OuterRectClipped.Max);
    draw->AddRect({frame.Min.x, bottom - theme::border_width}, frame.Max,
                  ImGui::GetColorU32(packed(Color::divider)), theme::pane_radius, theme::border_width,
                  ImDrawFlags_RoundCornersBottom);
    theme::draw_tab_strip(frame.Min, {frame.Max.x, bottom}, Color::inset, theme::pane_radius);
    draw->PopClipRect();
    ImGui::SetCursorScreenPos({origin.x + inset, top});

    ImDrawListSplitter layers;
    layers.Split(draw, 2);
    layers.SetCurrentChannel(draw, 1);
    const auto transparent = theme::rgba(Color::transparent);
    ImGui::PushStyleColor(ImGuiCol_Button, transparent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, transparent);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, transparent);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0);
    std::array<ImRect, labels.size()> bounds;
    std::array<bool, labels.size()> hovered;
    std::array<int, labels.size() + 1> label_vertices;
    for (std::size_t i = first; i < labels.size(); ++i) {
        if (i != first) {
            ImGui::SameLine();
        }
        const auto* label = labels[i];
        label_vertices[i] = draw->VtxBuffer.Size;
        if (ImGui::Button(label, {button_width(label) + 10, height})) {
            state.settings_json_view = i != 0;
        }
        bounds[i] = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
        hovered[i] = ImGui::IsItemHovered();
    }
    label_vertices.back() = draw->VtxBuffer.Size;
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);

    if (!legacy) {
        const std::size_t inactive = state.settings_json_view ? 0 : 1;
        theme::dim_tab_label(*draw, label_vertices[inactive], label_vertices[inactive + 1]);
    }
    layers.SetCurrentChannel(draw, 0);
    draw->PushClipRect({draw->GetClipRectMin().x, top}, {draw->GetClipRectMax().x, bottom}, true);
    for (std::size_t i = first; i < labels.size(); ++i) {
        theme::draw_tab(*draw, bounds[i].Min, bounds[i].Max, (i != 0) == state.settings_json_view, hovered[i],
                        Color::toolbar);
    }
    draw->PopClipRect();
    layers.Merge(draw);
    ImGui::SetCursorScreenPos({origin.x, bottom});
}

void node_settings_controls(State& state, bool adding, Json& settings, const std::string& settings_error,
                            bool compact, ImVec2 padding)
{
    draw_node_settings_tabs(state, compact, padding.x);

    // Pad the fields inside their child so the desktop scrollbar sits against the frame.
    // On phones the fields grow with the form and scroll together with Node details.
    auto child_flags = ImGuiChildFlags_NavFlattened | ImGuiChildFlags_AlwaysUseWindowPadding;
    ImGuiWindowFlags window_flags = ImGuiWindowFlags_NoBackground;
    if (compact) {
        child_flags |= ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysAutoResize;
        window_flags |= ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    }
    if (!compact && ImGui::IsWindowAppearing()) {
        ImGui::SetNextWindowScroll({0, 0});
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, theme::pane_radius - theme::border_width);
    const bool show_contents = ImGui::BeginChild(state.settings_json_view ? "JSON editor" : "Guided fields",
                                                 {}, child_flags, window_flags);
    ImGui::PopStyleVar(2);
    if (show_contents) {
        if (waterwall_node_is_legacy(state.node_type)) {
            wrapped("This legacy node is editable only through Settings JSON.", Color::secondary_text);
        } else if (state.settings_json_view || state.custom_json) {
            if (ImGui::Checkbox("Custom JSON", &state.custom_json)) {
                state.error.clear();
                if (!state.custom_json && !settings_error.empty()) {
                    state.custom_json = true;
                    state.error = settings_error;
                }
                state.invalid_setting_inputs.clear();
            }
            help_marker(
                "Editing Settings JSON enables Custom JSON and pauses the fields, including named targets. "
                "Clear the checkbox to use the fields once the JSON is valid. Name and Next stay editable.");
        }
        if (state.settings_json_view) {
            const float editor_height = compact ? 180.f : std::max(90.f, ImGui::GetContentRegionAvail().y);
            if (ImGui::InputTextMultiline(settings_text_id(state, "##node-settings"), &state.settings_text,
                                          {-1, editor_height})) {
                state.custom_json = true;
                state.invalid_setting_inputs.clear();
                state.error.clear();
            }
        } else {
            const auto fields = spec::fields(state.node_type);
            if (fields.empty() && node_link_fields(state.node_type).empty()) {
                const bool known = waterwall_node(state.node_type).is_object();
                wrapped(known ? std::format("WaterWall {} exposes no settings for this node.",
                                            waterwall_version())
                              : "Use Settings JSON to edit this imported node’s settings.",
                        Color::secondary_text);
            } else {
                if (state.custom_json && settings_error.empty()) {
                    wrapped("Clear Custom JSON to edit these fields.", Color::secondary_text);
                }
                ImGui::BeginDisabled(state.custom_json || !settings_error.empty());
                const bool changed = edit_setting_fields(state, settings, adding, fields);
                ImGui::EndDisabled();
                if (changed && !state.custom_json && settings_error.empty()) {
                    state.settings_text = format_core_config_json(settings);
                    state.error.clear();
                }
            }
        }
    }
    ImGui::EndChild();
}

constexpr float node_panel_padding_x = 12;

bool begin_node_panel(const char* id, float width, bool compact, ImVec2 padding,
                      ImGuiWindowFlags window_flags = 0, Color border = Color::divider)
{
    auto flags = ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened;
    if (compact) {
        flags |= ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysAutoResize;
    }
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::rgba(Color::toolbar));
    ImGui::PushStyleColor(ImGuiCol_Border, theme::rgba(border));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, theme::pane_radius);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
    const bool visible = ImGui::BeginChild(id, {width, 0}, flags, window_flags);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    return visible;
}

std::string node_docs_url(std::string_view type)
{
    constexpr std::string_view reference = "https://radkesvat.github.io/WaterWall-Docs/docs/noderefs/";
    if (type == "Template") {
        return "https://radkesvat.github.io/WaterWall-Docs/docs/devguides/doc1#a-minimal-tunnel-skeleton";
    }
    const bool reference_name = !type.empty() && std::ranges::all_of(type, [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    });
    return std::string(reference).append(reference_name && waterwall_node(type).is_object() ? type
                                                                                            : "all-nodes");
}

void draw_node_docs_button(std::string_view type, float size, float scale)
{
    const bool clicked = theme::button("##read-node-docs", {size, size});
    if (ImGui::IsItemVisible()) {
        const auto min = ImGui::GetItemRectMin();
        const ImVec2 center{min.x + size / 2, min.y + size / 2};
        const auto point = [&](float x, float y) {
            return ImVec2{center.x + x * scale, center.y + y * scale};
        };
        const auto ink = ImGui::GetColorU32(ImGuiCol_Text);
        const float stroke = 1.6f * scale;
        auto& draw = *ImGui::GetWindowDrawList();
        draw.PathLineTo(point(0, -5));
        draw.PathBezierQuadraticCurveTo(point(-4, -8), point(-9, -7));
        draw.PathLineTo(point(-9, 5));
        draw.PathBezierQuadraticCurveTo(point(-4, 4), point(0, 7));
        draw.PathBezierQuadraticCurveTo(point(4, 4), point(9, 5));
        draw.PathLineTo(point(9, -7));
        draw.PathBezierQuadraticCurveTo(point(4, -8), point(0, -5));
        draw.PathStroke(ink, stroke);
        draw.AddLine(point(0, -5), point(0, 7), ink, stroke);

        if (ImGui::IsItemHovered()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        if ((ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) ||
             (ImGui::GetIO().NavVisible && ImGui::IsItemFocused())) &&
            ImGui::BeginTooltip()) {
            help_text("Read the docs");
            ImGui::EndTooltip();
        }
    }
    if (clicked) {
        if (const auto open_link = ImGui::GetPlatformIO().Platform_OpenInShellFn) {
            const auto url = node_docs_url(type);
            open_link(ImGui::GetCurrentContext(), url.c_str());
        }
    }
}

void draw_node_settings(State& state, bool adding)
{
    const float scale = ImGui::GetFontSize() / theme::secondary_font_size;
    const float width = ImGui::GetContentRegionAvail().x;
    const bool compact = width < 670 * scale;
    const float docs_size = std::max(ImGui::GetFrameHeight(), (compact ? 42.f : 32.f) * scale);
    const float left = ImGui::GetCursorPosX();
    const float top = ImGui::GetCursorPosY();
    const float panel_inset = node_panel_padding_x * scale;
    const float title_x = left + panel_inset;
    const float docs_x = left + width - panel_inset - docs_size;
    const float docs_y = top + 5 * scale;
    const float title_end = docs_x - ImGui::GetStyle().ItemSpacing.x;
    const float title_width = title_end - title_x;
    const bool header_fits = title_width > 0;
    const std::string_view node_title =
        state.node_type.empty() ? std::string_view{"Node settings"} : state.node_type;
    ImGui::SetCursorPosX(title_x);
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.48f);
    if (header_fits) {
        const auto size =
            ImGui::CalcTextSize(node_title.data(), node_title.data() + node_title.size(), false, title_width);
        ImGui::SetCursorPosY(std::max(top, docs_y + (docs_size - size.y) * 0.5f));
    }
    ImGui::PushTextWrapPos(header_fits ? title_end : 0);
    text(node_title);
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    if (header_fits) {
        ImGui::SameLine();
        ImGui::SetCursorPos({docs_x, docs_y});
    }
    draw_node_docs_button(state.node_type, docs_size, scale);
    ImGui::Spacing();
    auto settings = parse_node_settings(state.settings_text, state.settings_error);
    if (!state.settings_error.empty()) {
        settings = Json::object();
    }

    const ImVec2 field_padding{panel_inset, 10 * scale};
    if (begin_node_panel("Node details", compact ? 0.f : 218.f * scale, compact, field_padding)) {
        node_details(state, adding, settings);
        draw_node_error_box(node_editor_errors(state), compact, scale);
    }
    ImGui::EndChild();
    if (!compact) {
        ImGui::SameLine(0, 12 * scale);
    }
    // Keep the previous fields pass's diagnostics available until Node details has rendered.
    state.setting_structure_errors.clear();
    constexpr float border = theme::border_width;
    if (begin_node_panel("Node options", 0, compact, {border, border},
                         ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse,
                         Color::transparent)) {
        node_settings_controls(state, adding, settings, state.settings_error, compact,
                               {field_padding.x - border, field_padding.y});
    }
    ImGui::EndChild();
}

void edit_node(State& state, bool adding)
{
    using Direction = NodeDialogTransition::Direction;
    const bool library = state.type_picker.has_value();
    const bool return_to_settings = library && !adding;
    const std::array actions{DialogAction{"Cancel"},
                             DialogAction{return_to_settings ? "Back to settings" : "Back"},
                             DialogAction{adding ? "Add node" : "Apply changes"}};
    const auto action_count = library ? (return_to_settings ? 2 : 1) : actions.size();
    const float scale = ImGui::GetFontSize() / theme::secondary_font_size;
    const bool compact = visible_canvas().width < 670 * scale + 48;
    Dialog popup(title(state.dialog), 860, std::span(actions).first(action_count),
                 {.preferred_height = compact ? 643.f : 550.f, .left_align_first_action = true});
    if (!popup) {
        return;
    }
    std::optional<std::string> choice;
    ImGuiWindow* settings_page = nullptr;
    const float height = popup.body_height_limit();
    if (state.node_transition.begin(library ? "Node library page" : "Node settings page", height)) {
        if (ImGui::IsWindowAppearing()) {
            ImGui::SetScrollY(0);
        }
        if (library) {
            choice = draw_node_type_picker(*state.type_picker, state.node_type);
        } else {
            settings_page = ImGui::GetCurrentWindow();
            draw_node_settings(state, adding);
        }
    }
    state.node_transition.end();
    const auto action = popup.footer();
    if (action == 0) {
        close_dialog(state);
    } else if (library) {
        const bool escape = ImGui::Shortcut(ImGuiKey_Escape);
        if (choice || (return_to_settings && (action == 1 || escape))) {
            if (choice && state.node_type != *choice) {
                state.node_type = std::move(*choice);
                begin_node_settings(state);
                state.error.clear();
            }
            state.type_picker.reset();
            state.node_transition.start(Direction::forward);
        } else if (escape) {
            close_dialog(state);
        }
    } else if (action == 1) {
        state.type_picker.emplace(state.node_type);
        state.node_transition.start(Direction::backward);
    } else if (action == 2) {
        if (apply_node(state, adding)) {
            close_dialog(state);
        } else if (settings_page && settings_page->ScrollbarY) {
            ImGui::SetScrollY(settings_page, 0.f);
        }
    }
}

void draw_config_json_editor(const std::string& initial_text, bool read_only)
{
    const auto visible = visible_canvas();
    const auto origin = ImGui::GetCursorScreenPos();
    const ImVec2 size{std::max(1.0f, ImGui::GetContentRegionAvail().x),
                      std::clamp(visible.height - 200.0f, 120.0f, 420.0f)};
    ImGui::Dummy(size);
    const auto& window_clip = ImGui::GetCurrentWindowRead()->ClipRect;
    const float left = std::max(visible.left, window_clip.Min.x);
    const float top = std::max(visible.top, window_clip.Min.y);
    const float right = std::min(visible.left + visible.width, window_clip.Max.x);
    const float bottom = std::min(visible.top + visible.height, window_clip.Max.y);
    show_config_json_editor(initial_text, read_only, {origin.x, origin.y, size.x, size.y},
                            {left, top, std::max(0.0f, right - left), std::max(0.0f, bottom - top)});
}

std::vector<std::string> preflight_details(const State& state)
{
    std::vector<std::string> details;
    for (const auto& check : array_field(state.preflight, "checks")) {
        const auto status = string_field(check, "status");
        const auto label = string_field(check, "label");
        const auto message = string_field(check, "message");
        if (label.empty()) {
            continue;
        }
        const auto prefix = status == "passed" ? "Passed" : status == "failed" ? "Failed" : "Pending";
        auto line = std::format("{} · {}", prefix, label);
        if (!message.empty()) {
            line += std::format(". {}", message);
        }
        details.push_back(std::move(line));
    }
    return details;
}

void start_preflight(State& state, PreviewSession& session)
{
    state.preflight = {};
    submit(state, session, State::Request::preflight);
}

bool can_discard_draft(const State& state, const PreviewSession& session)
{
    return state.has_persistent_draft() && !state.request && state.apply_stage.empty() && session.ready();
}

void render_draft_dialog(State& state, PreviewSession& session)
{
    const bool pending = state.request.has_value();
    const bool can_submit = !pending && session.ready();
    if (state.dialog == State::Dialog::review_draft) {
        const bool current = can_submit && !state.refresh_needed;
        const bool save_only = field(state.preflight, "apply_mode") == "save";
        const bool layout = field(state.preflight, "apply_mode") == "layout";
        const auto& affected = array_field(state.preflight, "affected_configs");
        const bool matches_state = save_only ? !state.active : state.active && (layout || !affected.empty());
        const bool can_apply = current && matches_state &&
                               field(core_status(session), "draft_apply").is_null() &&
                               field(state.preflight, "token").is_string() && !state.changes.identical;
        const auto apply_label = layout         ? save_layout_label
                                 : state.active ? "Apply and restart"
                                                : "Apply draft";
        Dialog popup(review_draft_title, 640,
                     {{"Cancel", pending && state.operation == State::Request::apply},
                      {"Run checks again", !current},
                      {apply_label, !can_apply}},
                     {.busy = pending});
        if (!popup) {
            return;
        }
        if (state.dismiss_dialog) {
            close_dialog(state);
            return;
        }
        wrapped(state.active ? "Compare Running and Draft" : "Compare Saved and Draft");
        ImGui::Spacing();
        if (state.changes.runtime.empty()) {
            wrapped("No traffic-affecting changes.", Color::secondary_text);
        } else {
            for (const auto& line : state.changes.runtime) {
                wrapped(line);
            }
        }
        if (!state.changes.layout.empty()) {
            ImGui::SetNextItemOpen(state.layout_expanded, ImGuiCond_Always);
            state.layout_expanded = ImGui::TreeNode("Layout changes");
            if (state.changes.moved) {
                wrapped(describe_node_moves(state.changes.moved), Color::secondary_text);
            }
            if (state.layout_expanded) {
                for (const auto& line : state.changes.layout) {
                    wrapped(line);
                }
                ImGui::TreePop();
            }
        }
        if (layout) {
            ImGui::Separator();
            wrapped(save_layout_notice);
        } else if (save_only) {
            ImGui::Separator();
            wrapped("Applying this draft saves the configuration without starting or restarting WaterWall.");
        } else if (!affected.empty()) {
            ImGui::Separator();
            wrapped("Applying this draft restarts the shared WaterWall process and interrupts these "
                    "configurations.",
                    Color::warning);
            for (const auto& config : affected) {
                ImGui::Bullet();
                ImGui::SameLine();
                wrapped(string_value(config));
            }
        }
        const auto checks = preflight_details(state);
        if (!checks.empty()) {
            ImGui::Separator();
            wrapped("Validation");
            for (const auto& check : checks) {
                wrapped(check, Color::secondary_text);
            }
        }
        if (state.changes.identical) {
            wrapped("This draft matches the base graph.", Color::secondary_text);
        }
        if (!state.error.empty()) {
            wrapped(state.error, Color::error);
        }
        if (state.refresh_needed) {
            wrapped("The configuration changed. Close and reopen this review to check the current versions.",
                    Color::warning);
        }
        const auto action = popup.footer();
        if (action == 0 || (!(pending && state.operation == State::Request::apply) &&
                            ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
            if (state.operation == State::Request::preflight) {
                session.abandon(state.request);
            }
            close_dialog(state);
        } else if (action == 1) {
            start_preflight(state, session);
        } else if (action == 2) {
            submit(state, session, State::Request::apply);
        }
        return;
    }

    const bool recovering = state.dialog == State::Dialog::recover_draft;
    const bool can_confirm = recovering ? can_submit && state.apply_stage == "recovery_available"
                                        : can_discard_draft(state, session);
    const auto* label = recovering ? recover_draft_title : discard_draft_title;
    Dialog popup(label, recovering ? 610 : 470, {{"Cancel", pending}, {label, !can_confirm}},
                 {.busy = pending});
    if (!popup) {
        return;
    }
    if (state.dismiss_dialog) {
        close_dialog(state);
        return;
    }
    if (recovering) {
        wrapped("Restart WaterWall with the configuration from before this apply. Wave will keep the draft "
                "and use the current account databases and traffic records.");
    } else {
        wrapped(discard_draft_question);
    }
    if (!state.error.empty()) {
        wrapped(state.error, Color::error);
    }
    const auto action = popup.footer();
    if (action == 0 || (!pending && ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
        close_dialog(state);
    } else if (action == 1) {
        submit(state, session, recovering ? State::Request::recover : State::Request::discard_draft);
    }
}

void render_dialog(State& state, PreviewSession& session, bool reload_finished)
{
    if (state.dialog == State::Dialog::none) {
        return;
    }
    if (state.dialog == State::Dialog::review_draft || state.dialog == State::Dialog::recover_draft ||
        state.dialog == State::Dialog::discard_draft) {
        render_draft_dialog(state, session);
        return;
    }
    if (!ImGui::IsPopupOpen(title(state.dialog))) {
        if (state.dialog == State::Dialog::confirm_import) {
            state.import_config = {};
        }
        state.dialog = State::Dialog::none;
        if (!reload_finished) {
            state.error.clear();
        }
        return;
    }
    if (state.dialog == State::Dialog::add || state.dialog == State::Dialog::edit) {
        if (state.graph_editable) {
            edit_node(state, state.dialog == State::Dialog::add);
        } else {
            Dialog popup(title(state.dialog), 440, {{"Close"}});
            if (popup) {
                wrapped("The configuration is read-only.", Color::warning);
                if (popup.footer() == 0) {
                    close_dialog(state);
                }
            }
        }
        return;
    }
    if (state.dialog == State::Dialog::json) {
        Dialog popup(json_title, 740, {{"Close"}, {"Copy JSON"}});
        if (popup) {
            draw_config_json_editor(state.json_text, true);
            const auto action = popup.footer();
            if (action == 0) {
                close_dialog(state);
            } else if (action == 1) {
                ImGui::SetClipboardText(state.json_text.c_str());
            }
        }
        return;
    }
    if (state.dialog == State::Dialog::edit_json) {
        bool confirm_import = false;
        {
            Dialog popup(edit_json_title, 740,
                         {{"Cancel"}, {"Apply JSON", !state.graph_editable || !config_json_editor_ready()}});
            if (popup) {
                wrapped("Use Text mode to paste a config.json or nodes array. Applying a config.json replaces "
                        "the complete configuration; an array replaces only its nodes.");
                draw_config_json_editor(state.json_text, !state.graph_editable);
                if (!state.error.empty()) {
                    wrapped(state.error, Color::error);
                }
                const auto action = popup.footer();
                if (action == 0 || (action == 1 && apply_config_json(state))) {
                    confirm_import = state.import_config.is_object();
                    close_dialog(state);
                }
            }
        }
        if (confirm_import) {
            open_dialog(state, State::Dialog::confirm_import);
        }
        return;
    }
    if (state.dialog == State::Dialog::confirm_import) {
        const bool pending = state.request.has_value();
        Dialog popup(import_title, 500, {{"Cancel", pending}, {"Resolve and save", !state.graph_editable}},
                     {.busy = pending});
        if (popup) {
            if (state.reply && state.reply->ok()) {
                close_dialog(state);
                return;
            }
            wrapped(import_notice());
            if (!state.error.empty()) {
                wrapped(state.error, Color::error);
            }
            const auto action = popup.footer();
            if (action == 0) {
                close_dialog(state);
            } else if (action == 1) {
                submit(state, session, State::Request::save_import);
            }
        }
        return;
    }
    if (state.dialog == State::Dialog::reload) {
        const bool pending = state.request.has_value();
        Dialog popup(reload_title, 460, {{"Cancel", pending}, {"Reload", pending || !session.ready()}},
                     {.busy = pending});
        if (popup) {
            if (reload_finished) {
                close_dialog(state, true);
                return;
            }
            wrapped("Reload the saved configuration and discard your unsaved changes?");
            const auto action = popup.footer();
            if (action == 0) {
                close_dialog(state);
            } else if (action == 1) {
                submit(state, session, State::Request::load);
                if (!state.request) {
                    close_dialog(state, true);
                }
            }
        }
        return;
    }
    auto& list = state.draft["nodes"];
    const auto name = name_of(list[*state.selected]);
    const auto referring_node = settings_reference_from(list, name);
    Dialog popup(remove_title, 460,
                 {{"Cancel"}, {"Delete node", !state.graph_editable || !referring_node.empty()}});
    if (!popup) {
        return;
    }
    if (!referring_node.empty()) {
        wrapped(
            std::format("Remove the reference in {}'s settings before deleting {}.", referring_node, name),
            Color::warning);
    } else {
        wrapped(std::format("Delete {} and its connections from this configuration?", name));
    }
    const auto action = popup.footer();
    if (action == 1) {
        record_node_positions(list);
        for (auto& entry : list) {
            if (!name.empty() && string_field(entry, "next") == name) {
                entry.erase("next");
            }
        }
        list.erase(list.begin() + static_cast<std::ptrdiff_t>(*state.selected));
        state.selected.reset();
        change(state);
    }
    if (action >= 0) {
        close_dialog(state);
    }
}

void zoom_by(State& state, float factor, ImVec2 anchor = {})
{
    const auto zoom = std::clamp(state.zoom * factor, zoom_min, zoom_max);
    const float scale_delta = zoom / state.zoom - 1.f;
    state.pan_x += (state.pan_x - anchor.x) * scale_delta;
    state.pan_y += (state.pan_y - anchor.y) * scale_delta;
    state.zoom = zoom;
}

void fit_graph(State& state, float width, float height)
{
    const auto layout = positions(nodes(state), links(nodes(state)));
    if (layout.empty()) {
        return;
    }
    const auto [left, right] = std::ranges::minmax_element(layout, {}, &ImVec2::x);
    const auto [top, bottom] = std::ranges::minmax_element(layout, {}, &ImVec2::y);
    constexpr float inset = 24;
    const auto zoom_x = std::max(1.f, width - 2 * inset) / (right->x - left->x + card_width);
    const auto zoom_y = std::max(1.f, height - 2 * inset) / (bottom->y - top->y + card_height);
    state.zoom = std::clamp(std::min(zoom_x, zoom_y), zoom_min, 1.f);
    state.pan_x = inset - left->x * state.zoom;
    state.pan_y = inset - top->y * state.zoom;
}

struct GraphStatus {
    std::string_view message;
    Color color = Color::secondary_text;
};

constexpr char unsaved_status[] = "Unsaved changes";
constexpr char creating_draft_status[] = "Creating draft";
constexpr char draft_switch_locked[] = "Save or discard draft changes to switch versions.";

GraphStatus graph_status(const State& state)
{
    if (!state.error.empty() && state.dialog == State::Dialog::none) {
        return {state.error, Color::error};
    }
    if (state.reply && !state.reply->ok() && !state.reply->message.empty()) {
        return {state.reply->message, Color::error};
    }
    if (state.active && !state.versioned) {
        return {"Stop the core to edit this configuration.", Color::warning};
    }
    if (state.link_from) {
        return {"Select the node to connect."};
    }
    if (state.request && state.operation == State::Request::create_draft) {
        return {creating_draft_status};
    }
    if (state.has_persistent_draft() && state.show_draft) {
        if (state.request &&
            (state.operation == State::Request::save || state.operation == State::Request::save_import)) {
            return {"Saving draft"};
        }
        return state.dirty ? GraphStatus{"Unsaved draft changes", Color::warning}
                           : GraphStatus{"Draft saved", Color::success};
    }
    return {state.dirty ? unsaved_status : ""};
}

std::optional<ImVec2> menu_status_position(std::string_view message)
{
    if (message.empty() || message.find('\n') != std::string_view::npos) {
        return {};
    }
    const auto start = message.data();
    const auto end = start + message.size();
    const auto cursor = ImGui::GetCursorScreenPos();
    const auto& style = ImGui::GetStyle();
    const float x = ImGui::GetWindowDrawList()->GetClipRectMax().x - style.FramePadding.x -
                    ImGui::CalcTextSize(start, end).x;
    if (x < cursor.x + style.ItemSpacing.x) {
        return {};
    }
    return ImVec2{x, cursor.y + style.FramePadding.y};
}

void save_menu_item(State& state, PreviewSession& session)
{
    if (state.versioned && (state.active || state.has_persistent_draft())) {
        return;
    }
    if (state.dirty) {
        ImGui::PushStyleColor(ImGuiCol_Text, theme::rgba(Color::warning));
    }
    const bool save = ImGui::MenuItem("Save", nullptr, false, state.graph_editable && state.dirty);
    if (state.dirty) {
        ImGui::PopStyleColor();
    }
    if (save) {
        save_config_nodes(state, session);
    }
}

State::Dialog node_edit_menu_items(State& state, std::optional<std::size_t> target)
{
    const auto& list = nodes(state);
    const bool editable =
        state.graph_editable && target && *target < list.size() && list[*target].is_object();
    if (ImGui::MenuItem("Edit node", nullptr, false, editable)) {
        state.selected = target;
        return State::Dialog::edit;
    }
    if (ImGui::MenuItem("Delete node", nullptr, false, editable)) {
        state.selected = target;
        return State::Dialog::remove;
    }
    return State::Dialog::none;
}

State::Dialog graph_context_menu(State& state, PreviewSession& session, float width, float height)
{
    constexpr char id[] = "##graph-context-menu";
    if (state.dialog == State::Dialog::none && !ImGui::IsItemActive() && ImGui::OpenPopupOnItemClick(id)) {
        const auto mouse = ImGui::GetIO().MousePos;
        state.context_node = node_at(state, mouse.x, mouse.y);
    }
    auto dialog = State::Dialog::none;
    if (ImGui::BeginPopup(id)) {
        if (ImGui::MenuItem("Add node", nullptr, false, state.graph_editable)) {
            dialog = State::Dialog::add;
        }
        save_menu_item(state, session);
        if (ImGui::MenuItem("Fit graph", nullptr, false, !nodes(state).empty())) {
            fit_graph(state, width, height);
        }
        if (state.context_node) {
            ImGui::Separator();
            const auto edit_dialog = node_edit_menu_items(state, state.context_node);
            if (edit_dialog != State::Dialog::none) {
                dialog = edit_dialog;
            }
        }
        ImGui::EndPopup();
    }
    return dialog;
}

void select_graph_version(State& state, bool draft)
{
    if (state.show_draft != draft) {
        state.show_draft = draft;
        state.selected.reset();
        state.link_from.reset();
        state.grabbed.reset();
        state.last_clicked_node.reset();
        state.touch_node.reset();
        state.context_node.reset();
    }
}

bool graph_version_switch(const char* baseline, bool show_draft, float height)
{
    constexpr char draft_label[] = "Draft";
    const auto base_size = ImGui::CalcTextSize(baseline);
    const auto draft_size = ImGui::CalcTextSize(draft_label);
    const float half_width = std::max(base_size.x, draft_size.x) + 2.f * ImGui::GetStyle().FramePadding.x;
    const float track_height = height > 0 ? height : ImGui::GetFrameHeight();
    const bool pressed =
        ImGui::InvisibleButton("Graph version", {2.f * half_width, track_height}, ImGuiButtonFlags_EnableNav);
    const auto min = ImGui::GetItemRectMin();
    const auto max = ImGui::GetItemRectMax();
    const float middle = min.x + half_width;
    if (!ImGui::IsItemVisible()) {
        return show_draft;
    }

    const auto color = [](Color value) { return ImGui::GetColorU32(packed(value)); };
    auto& draw = *ImGui::GetWindowDrawList();
    const bool hovered = ImGui::IsItemHovered();
    const float radius = track_height / 2.f;
    draw.AddRectFilled(min, max, color(hovered ? Color::hover : Color::inset), radius);
    draw.AddRect(min, max, color(Color::control_border), radius);
    constexpr float inset = 2.f;
    const ImVec2 selected_min{(show_draft ? middle : min.x) + inset, min.y + inset};
    const ImVec2 selected_max{(show_draft ? max.x : middle) - inset, max.y - inset};
    draw.AddRectFilled(selected_min, selected_max, color(Color::selected), radius - inset);
    draw.AddRect(selected_min, selected_max, color(Color::accent), radius - inset);
    const auto draw_label = [&](const char* label, ImVec2 size, float left, bool selected) {
        draw.AddText({left + (half_width - size.x) / 2.f, min.y + (track_height - size.y) / 2.f},
                     color(selected ? Color::primary_text : Color::secondary_text), label);
    };
    draw_label(baseline, base_size, min.x, !show_draft);
    draw_label(draft_label, draft_size, middle, show_draft);
    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    if (!pressed) {
        return show_draft;
    }
    // The clicked label selects a side. Keyboard activation switches to the other version.
    return ImGui::IsMouseReleased(ImGuiMouseButton_Left) ? ImGui::GetIO().MousePos.x >= middle : !show_draft;
}

const char* base_version_label(const State& state)
{
    if (state.apply_stage == "recovery_available" || state.apply_stage == "recovering") {
        return "Previous";
    }
    return state.active ? "Running" : "Saved";
}

void render_version_bar(State& state, PreviewSession& session, bool narrow)
{
    constexpr char save_label[] = "Save draft";
    constexpr char review_label[] = "Review and apply";
    constexpr float vertical_gap = 6.f;
    const bool has_draft = state.has_persistent_draft();
    if (!has_draft && !state.draft_error.empty()) {
        wrapped(state.draft_error, Color::error);
    }
    if (!has_draft && (!state.active || !state.versioned)) {
        return;
    }

    const char* baseline = base_version_label(state);
    const float height = narrow ? 44.f : 0.f;
    const float inset = narrow ? 4.f : 10.f;
    const bool idle = !state.request && session.ready();
    const bool unsaved_draft = state.has_unsaved_persistent_draft();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + vertical_gap);
    ImGui::Indent(inset);
    const bool can_select =
        idle && !unsaved_draft && (has_draft || (state.apply_stage.empty() && state.draft_error.empty()));
    ImGui::BeginDisabled(!can_select);
    const bool draft_selected = graph_version_switch(baseline, has_draft && state.show_draft, height);
    ImGui::EndDisabled();
    if (unsaved_draft &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", draft_switch_locked);
    }
    if (!has_draft) {
        if (draft_selected) {
            submit(state, session, State::Request::create_draft);
        }
        ImGui::Unindent(inset);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + vertical_gap);
        return;
    }

    select_graph_version(state, draft_selected);

    const auto& style = ImGui::GetStyle();
    const auto button_space = [&](const char* label) { return button_width(label) + style.ItemSpacing.x; };
    const float group_gap = style.ItemSpacing.x + (narrow ? 4.f : 8.f);
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x - inset;
    const float action_width =
        group_gap + (state.show_draft ? button_space(save_label) + button_width(review_label)
                                      : button_width(discard_draft_title));
    if (right - ImGui::GetItemRectMax().x >= action_width) {
        ImGui::SameLine(0.f, group_gap);
    }
    if (state.show_draft) {
        ImGui::BeginDisabled(!state.graph_editable || !state.dirty);
        if (theme::button(save_label, {0, height})) {
            save_config_nodes(state, session);
        }
        ImGui::EndDisabled();
        if (right - ImGui::GetItemRectMax().x >= button_space(review_label)) {
            ImGui::SameLine();
        }
        ImGui::BeginDisabled(!idle || state.dirty || !field(core_status(session), "draft_apply").is_null());
        if (theme::button(review_label, {0, height})) {
            state.changes = describe_graph_changes(state.base, state.saved);
            state.layout_expanded = false;
            open_dialog(state, State::Dialog::review_draft);
            start_preflight(state, session);
        }
        ImGui::EndDisabled();
        if (right - ImGui::GetItemRectMax().x >= button_space(discard_draft_title)) {
            ImGui::SameLine();
        }
    }
    ImGui::BeginDisabled(!can_discard_draft(state, session));
    ImGui::PushStyleColor(ImGuiCol_Text, theme::rgba(Color::error));
    if (theme::button(discard_draft_title, {0, height})) {
        open_dialog(state, State::Dialog::discard_draft);
    }
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    if (state.apply_stage.empty() && state.base_revision != state.draft_base_revision) {
        wrapped("The base configuration changed. You can review, copy, or discard this draft.",
                Color::warning);
    }
    ImGui::Unindent(inset);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + vertical_gap);
}

void render_recovery_notice(State& state, PreviewSession& session, bool narrow)
{
    if (state.apply_stage == "recovery_available") {
        wrapped(state.startup_error.empty() ? "WaterWall stopped during startup after applying the draft."
                                            : std::string_view(state.startup_error),
                Color::error);
        ImGui::BeginDisabled(state.request.has_value() || !session.ready());
        if (theme::button(recover_draft_title, {0, narrow ? 44.f : 0.f})) {
            open_dialog(state, State::Dialog::recover_draft);
        }
        ImGui::EndDisabled();
    }
}

void render_graph_pane(State& state, PreviewSession& session, bool narrow)
{
    auto& pane = *ImGui::GetCurrentWindow();
    const auto previous_content_max = pane.DC.CursorMaxPos;
    const auto spacing = ImGui::GetStyle().ItemSpacing.y;
    const auto border = pane.WindowBorderSize;
    const ImVec2 origin{pane.InnerRect.Min.x + border, ImGui::GetCursorScreenPos().y - spacing};
    const float width = std::max(1.f, pane.InnerRect.Max.x - border - origin.x);
    const float height = std::max((narrow ? 230.f : 280.f) + ImGui::GetFrameHeight(),
                                  pane.InnerRect.Max.y - border - pane.Scroll.y - origin.y);

    ImGui::SetCursorScreenPos(origin);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::PushStyleColor(ImGuiCol_Border, theme::rgba(Color::divider));
    constexpr auto flags = ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoScrollbar |
                           ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground;
    const bool visible =
        ImGui::BeginChild("Graph pane", {width, height}, ImGuiChildFlags_NavFlattened, flags);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    auto dialog = State::Dialog::none;
    if (visible) {
        bool fit = false;
        bool unsaved_status_below_menu = false;
        GraphStatus status;
        if (ImGui::BeginMenuBar()) {
            save_menu_item(state, session);
            if (ImGui::BeginMenu("Nodes")) {
                const bool add = ImGui::MenuItem("Add node", nullptr, false, state.graph_editable);
                const auto edit_dialog = node_edit_menu_items(state, state.selected);
                dialog = add ? State::Dialog::add : edit_dialog;
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Config")) {
                if (ImGui::MenuItem("Edit JSON", nullptr, false, state.graph_editable)) {
                    dialog = State::Dialog::edit_json;
                }
                const char* json_label = showing_base(state) && state.active && state.versioned
                                             ? "View running JSON"
                                         : state.show_draft ? "View saved draft JSON"
                                                            : "View saved JSON";
                if (ImGui::MenuItem(json_label)) {
                    dialog = State::Dialog::json;
                }
                if (ImGui::MenuItem("Reload", nullptr, false, !state.request && session.ready())) {
                    if (state.dirty) {
                        dialog = State::Dialog::reload;
                    } else {
                        submit(state, session, State::Request::load);
                    }
                }
                if (state.has_persistent_draft() &&
                    ImGui::MenuItem(discard_draft_title, nullptr, false, can_discard_draft(state, session))) {
                    dialog = State::Dialog::discard_draft;
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("View")) {
                if (ImGui::MenuItem("Zoom in", nullptr, false, state.zoom < zoom_max)) {
                    zoom_by(state, zoom_step);
                }
                if (ImGui::MenuItem("Zoom out", nullptr, false, state.zoom > zoom_min)) {
                    zoom_by(state, 1.f / zoom_step);
                }
                fit = ImGui::MenuItem("Fit graph", nullptr, false, !nodes(state).empty());
                ImGui::EndMenu();
            }
            if (state.request && state.dialog != State::Dialog::confirm_import &&
                state.dialog != State::Dialog::reload) {
                draw_busy_spinner(ImGui::GetFrameHeight());
            }
            status = graph_status(state);
            if (const auto position = menu_status_position(status.message)) {
                ImGui::GetWindowDrawList()->AddText(*position, packed(status.color), status.message.data(),
                                                    status.message.data() + status.message.size());
                status.message = {};
            }
            unsaved_status_below_menu =
                state.dialog == State::Dialog::add && !menu_status_position(unsaved_status);
            ImGui::EndMenuBar();
        }
        float add_canvas_top = ImGui::GetCursorScreenPos().y;
        const float status_inset = pane.WindowPadding.x - border;
        if (unsaved_status_below_menu) {
            // The draft status can take a row above the graph once Add is confirmed.
            const float wrap_width = std::max(1.f, ImGui::GetContentRegionAvail().x - status_inset);
            const float status_height = ImGui::CalcTextSize(unsaved_status, nullptr, false, wrap_width).y;
            add_canvas_top = std::trunc(add_canvas_top + status_height + ImGui::GetStyle().ItemSpacing.y);
        }
        if (!status.message.empty()) {
            ImGui::Indent(status_inset);
            wrapped(status.message, status.color);
            ImGui::Unindent(status_inset);
        }
        const auto available = ImGui::GetContentRegionAvail();
        const float canvas_height = std::max(1.f, available.y);
        if (fit) {
            fit_graph(state, available.x, canvas_height);
        }
        if (draw_graph(state, canvas_height, pane)) {
            dialog = State::Dialog::edit;
        }
        if (state.dialog == State::Dialog::add) {
            state.add_position = centered_node_position(state, add_canvas_top);
        }
        const auto context_dialog = graph_context_menu(state, session, available.x, canvas_height);
        if (context_dialog != State::Dialog::none) {
            dialog = context_dialog;
        }
    }
    ImGui::EndChild();
    // Drawing into the workspace padding should not add to its scrollable area.
    const float content_bottom = origin.y + height - std::max(0.f, pane.WindowPadding.y - border);
    pane.DC.CursorMaxPos.x = std::max(previous_content_max.x, pane.InnerRect.Max.x - pane.WindowPadding.x);
    pane.DC.CursorMaxPos.y = std::max(previous_content_max.y, content_bottom);
    pane.DC.CursorPos.y = content_bottom + spacing;

    if (dialog != State::Dialog::none) {
        open_dialog(state, dialog);
    }
}

} // namespace

void ConfigNodesState::erase_setting_entry_inputs(std::string_view list_path, std::size_t removed_index)
{
    const auto prefix = std::string(list_path) + '/';
    decltype(invalid_setting_inputs) shifted;
    for (auto it = invalid_setting_inputs.lower_bound(prefix);
         it != invalid_setting_inputs.end() && it->first.starts_with(prefix);) {
        const auto suffix = std::string_view(it->first).substr(prefix.size());
        const auto row = suffix.substr(0, suffix.find('/'));
        std::size_t index = 0;
        const auto end = row.data() + row.size();
        const auto parsed = std::from_chars(row.data(), end, index);
        if (parsed.ec != std::errc{} || parsed.ptr != end || index < removed_index) {
            ++it;
            continue;
        }
        auto entry = invalid_setting_inputs.extract(it++);
        if (index > removed_index) {
            entry.key().replace(prefix.size(), row.size(), std::to_string(index - 1));
            shifted.insert(std::move(entry));
        }
    }
    // Decimal indices sort lexically, so a shifted key can still be occupied during the loop.
    invalid_setting_inputs.merge(shifted);
}

bool ConfigNodesState::Bounds::contains(float x, float y) const
{
    return x >= left && x < right && y >= top && y < bottom;
}

bool ConfigNodesState::zoom_at(float x, float y, float steps)
{
    if (!viewport.contains(x, y)) {
        return false;
    }
    zoom_by(*this, std::pow(zoom_step, steps), {x - canvas_origin.x, y - canvas_origin.y});
    return true;
}

bool ConfigNodesState::begin_touch(float x, float y)
{
    if (dialog != Dialog::none || !viewport.contains(x, y)) {
        return false;
    }
    touch_node = graph_editable ? node_at(*this, x, y) : std::nullopt;
    return true;
}

void ConfigNodesState::drag_touch(float dx, float dy)
{
    if (touch_node && graph_editable && !request && *touch_node < nodes(*this).size() &&
        nodes(*this)[*touch_node].is_object()) {
        auto layout = positions(nodes(*this), links(nodes(*this)));
        move_node(*this, *touch_node, layout[*touch_node], dx, dy);
        selected = touch_node;
        link_from.reset();
    } else {
        pan_x += dx;
        pan_y += dy;
    }
}

bool ConfigNodesState::has_unsaved_persistent_draft() const
{
    if (has_persistent_draft()) {
        return dirty || (request && operation == Request::save_import);
    }
    return dirty && request && operation == Request::create_draft;
}

void update_config_nodes(ConfigNodesState& state, PreviewSession& session)
{
    using enum State::Request;
    auto result = session.take_reply(state.request);
    if (!result) {
        return;
    }
    const auto operation = state.operation;
    const bool loading = operation == load || operation == refresh;
    const bool saving_draft = operation == create_draft || ((operation == save || operation == save_import) &&
                                                            state.has_persistent_draft());
    const bool workflow =
        operation == preflight || operation == discard_draft || operation == apply || operation == recover;
    if (operation == preflight && result->result.is_object()) {
        state.preflight = result->result;
    }
    if (result->ok()) {
        if (workflow) {
            const auto& mode = field(state.preflight, "apply_mode");
            if (operation == apply && (mode == "save" || mode == "layout")) {
                state.refresh_needed = true;
            }
            if (operation == discard_draft) {
                state.draft_base_revision = {};
                select_graph_version(state, false);
                state.saved = state.base;
                state.draft = state.base;
                state.revision = state.base_revision;
                state.dirty = false;
            }
            state.dismiss_dialog = operation != preflight;
            return;
        }
        const auto& config = field(result->result, "config");
        const auto& revision = field(result->result, "revision");
        const auto& draft = field(result->result, "draft");
        const auto& draft_config = field(draft, "config");
        const auto& draft_revision = field(draft, "revision");
        const auto& draft_base_revision = field(draft, "base_revision");
        if (!config.is_object() || !field(config, "nodes").is_array() || revision.is_null() ||
            ((saving_draft || !draft.is_null()) &&
             (!draft_config.is_object() || !field(draft_config, "nodes").is_array() ||
              draft_revision.is_null() || draft_base_revision.is_null()))) {
            state.error = "Wave did not return the configuration and its revision. Reload before retrying.";
            return;
        }
        state.versioned |= result->result.contains("draft");
        state.base = config;
        state.base_revision = revision;
        state.base_editable = bool_field(result->result, "editable", !state.active);
        state.draft_error = string_field(result->result, "draft_error");
        state.refresh_needed = false;
        if (operation == refresh && state.dirty) {
            if (!state.has_persistent_draft() && draft.is_object()) {
                state.error = "Another operator created a draft. Reload to open it.";
            }
            return;
        }
        state.draft_base_revision = draft_base_revision;
        state.saved = draft.is_object() ? draft_config : config;
        state.draft = state.saved;
        state.revision = draft.is_object() ? draft_revision : revision;
        state.dirty = false;
        if (operation == load || operation == create_draft || !state.has_persistent_draft()) {
            select_graph_version(state, state.has_persistent_draft());
        }
        state.context_node.reset();
        if (operation == save_import) {
            reset_graph_view(state);
            state.reply = PreviewReply{PreviewReply::Status::accepted, {}};
        } else {
            state.link_from.reset();
            state.grabbed.reset();
            state.last_clicked_node.reset();
            state.touch_node.reset();
            if (state.selected && *state.selected >= nodes(state).size()) {
                state.selected.reset();
            }
        }
    } else if (loading || saving_draft || workflow) {
        if (result->status == PreviewReply::Status::timed_out) {
            result->message = "Wave did not confirm the request. Reload to check the saved configuration.";
        } else if (result->status == PreviewReply::Status::disconnected) {
            result->message = "The configuration connection closed. Reconnect to continue.";
        }
        if (workflow) {
            state.error = std::move(result->message);
            if (operation == apply) {
                if (result->result.is_object()) {
                    state.preflight = std::move(result->result);
                }
                state.preflight.erase("token");
            }
        } else {
            state.reply = std::move(result);
            if (operation == save_import) {
                state.error = state.reply->message;
            }
        }
    }
}

void save_config_nodes(ConfigNodesState& state, PreviewSession& session)
{
    if (state.dirty && !state.request) {
        submit(state, session, State::Request::save);
    }
}

static void refresh_or_autosave(State& state, PreviewSession& session)
{
    if (!state.load_requested || !session.ready() || state.request || state.dialog != State::Dialog::none) {
        return;
    }
    if (state.refresh_needed) {
        state.refresh_needed = false;
        submit(state, session, State::Request::refresh);
        return;
    }
    const bool dragging = state.grabbed && state.dragged && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    if (state.has_persistent_draft() && state.dirty && state.base_revision == state.draft_base_revision &&
        state.apply_stage.empty() && !state.touch_node && !dragging && !state.reply && state.error.empty()) {
        save_config_nodes(state, session);
    }
}

void sync_hidden_config_nodes(ConfigNodesState& state, PreviewSession& session)
{
    sync_draft_status(state, session);
    update_config_nodes(state, session);
    refresh_or_autosave(state, session);
}

void render_config_nodes(ConfigNodesState& state, PreviewSession& session, int config_id, bool narrow)
{
    if (state.config_id != config_id) {
        session.abandon(state.request);
        state = {};
        state.config_id = config_id;
    }
    state.viewport = {};
    sync_draft_status(state, session);
    state.schematic_unavailable = session.ready() && waterwall_version().empty();
    if (state.schematic_unavailable) {
        state.graph_editable = false;
        wrapped(schematic_unavailable, Color::warning);
        return;
    }
    if (!state.load_requested && session.ready()) {
        submit(state, session, State::Request::load);
    }
    const bool was_reloading = state.dialog == State::Dialog::reload && state.request.has_value();
    update_config_nodes(state, session);
    refresh_or_autosave(state, session);
    render_recovery_notice(state, session, narrow);
    if (session.status() == PreviewStatus::unavailable) {
        wrapped("The configuration connection is unavailable.", Color::warning);
        if (theme::button("Reconnect")) {
            state.load_requested = state.saved.is_object();
            state.refresh_needed = state.versioned && state.load_requested;
            state.reply.reset();
            state.error.clear();
            session.start(true);
        }
    }
    if (!state.saved.is_object()) {
        if (state.request || session.status() == PreviewStatus::loading) {
            return;
        }
        if (session.ready()) {
            wrapped("The configuration could not be loaded.", Color::warning);
            if (theme::button("Retry")) {
                submit(state, session, State::Request::load);
            }
        }
        if (state.reply && !state.reply->message.empty()) {
            wrapped(state.reply->message, Color::error);
        }
        if (!state.error.empty()) {
            wrapped(state.error, Color::error);
        }
        render_dialog(state, session, false);
        return;
    }

    state.graph_editable = can_edit_graph(state, session);
    render_version_bar(state, session, narrow);
    state.graph_editable = can_edit_graph(state, session);
    render_graph_pane(state, session, narrow);
    render_dialog(state, session, was_reloading && !state.request);
}

std::string describe_config_nodes(const ConfigNodesState& state)
{
    if (state.schematic_unavailable) {
        return std::string("Nodes. ") + schematic_unavailable;
    }
    if (!state.saved.is_object()) {
        if (state.reply && !state.reply->message.empty()) {
            return "Nodes. " + state.reply->message;
        }
        return state.error.empty() ? "Nodes. Loading configuration." : "Nodes. " + state.error;
    }
    const auto& list = nodes(state);
    const auto count = list.size();
    auto description = std::format("Nodes. {} {}.", count, count == 1 ? "node" : "nodes");
    if (state.versioned && (state.active || state.has_persistent_draft())) {
        description += std::format(" {} version.", state.show_draft ? "Draft" : base_version_label(state));
        if (state.has_persistent_draft()) {
            description +=
                std::format(" Draft available. {} and Draft version switch.", base_version_label(state));
            if (state.show_draft) {
                description += " Review and apply.";
            }
            description += " Discard draft.";
            if (state.apply_stage.empty() && state.base_revision != state.draft_base_revision) {
                description +=
                    " The base configuration changed. You can review, copy, or discard this draft.";
            }
            if (state.dirty) {
                description += state.request ? " Saving draft." : " Unsaved draft changes.";
            } else {
                description += " Draft saved.";
            }
            if (state.has_unsaved_persistent_draft()) {
                description += std::format(" {}", draft_switch_locked);
            }
        } else if (state.active && state.draft_error.empty()) {
            description += " Running and Draft version switch.";
            if (state.request && state.operation == State::Request::create_draft) {
                description += std::format(" {}.", creating_draft_status);
            } else {
                description += " Select Draft to create it.";
            }
        }
    }
    if (!state.draft_error.empty()) {
        description += ' ' + state.draft_error;
    }
    if (state.apply_stage == "recovery_available") {
        description += std::format(" {} {}.", state.startup_error, recover_draft_title);
    }
    if (state.selected && *state.selected < count) {
        const auto& node = list[*state.selected];
        description += std::format(" Selected {}. Type {}.", name_of(node), string_field(node, "type"));
        if (const auto next = string_field(node, "next"); can_send(node) && !next.empty()) {
            description += std::format(" Next {}.", next);
        }
        visit_node_links(node, [&](const Json& container, const NodeLinkField& setting, const char* key) {
            if (const auto target = string_field(container, key);
                node_link_active(container, setting) && !target.empty()) {
                description += std::format(" {} {}.", setting.label, target);
            }
        });
    }
    if (state.dialog != State::Dialog::none) {
        description += std::format(" {}.", title(state.dialog));
        if (state.type_picker &&
            (state.dialog == State::Dialog::add || state.dialog == State::Dialog::edit)) {
            description += " Node library. " + state.type_picker->results_description;
        } else if ((state.dialog == State::Dialog::add || state.dialog == State::Dialog::edit) &&
                   !state.node_type.empty()) {
            description += std::format(" Editing type {}.", state.node_type);
        }
        if (state.dialog == State::Dialog::confirm_import) {
            description += ' ';
            description += import_notice();
        } else if (state.dialog == State::Dialog::discard_draft) {
            description += ' ';
            description += discard_draft_question;
        }
        if (state.dialog == State::Dialog::review_draft) {
            const auto append_lines = [&](const auto& lines) {
                constexpr std::size_t limit = 12;
                for (const auto& line : lines | std::views::take(limit)) {
                    description += ' ' + line;
                }
                if (lines.size() > limit) {
                    description += std::format(" {} additional changes.", lines.size() - limit);
                }
            };
            if (state.changes.runtime.empty()) {
                description += " No traffic-affecting changes.";
            }
            append_lines(state.changes.runtime);
            if (!state.changes.layout.empty()) {
                description +=
                    state.layout_expanded ? " Layout changes expanded." : " Layout changes collapsed.";
                if (state.changes.moved) {
                    description += ' ' + describe_node_moves(state.changes.moved);
                }
                if (state.layout_expanded) {
                    append_lines(state.changes.layout);
                }
            }
            const auto& affected = array_field(state.preflight, "affected_configs");
            if (field(state.preflight, "apply_mode") == "layout") {
                description += std::format(" {} {}.", save_layout_notice, save_layout_label);
            } else if (field(state.preflight, "apply_mode") == "save") {
                description += " Applying this draft saves the configuration without starting or restarting WaterWall.";
                description += " Apply draft.";
            } else if (!affected.empty()) {
                description += " Applying this draft restarts the shared WaterWall process and interrupts "
                               "these configurations.";
                for (const auto& config : affected) {
                    description += std::format(" {}.", string_value(config));
                }
            }
            append_lines(preflight_details(state));
            if (state.refresh_needed) {
                description +=
                    " The configuration changed. Close and reopen this review to check the current versions.";
            }
        }
        if ((state.dialog == State::Dialog::add || state.dialog == State::Dialog::edit) &&
            state.custom_json) {
            description += " Custom JSON enabled.";
        }
        if (!state.type_picker && (state.dialog == State::Dialog::add || state.dialog == State::Dialog::edit)) {
            description += state.settings_json_view ? " Settings JSON view." : " Fields view.";
            if (waterwall_node_is_legacy(state.node_type)) {
                description += " This legacy node is editable only through Settings JSON.";
            }
        }
    }
    if (state.dirty && !state.has_persistent_draft()) {
        description += " Unsaved changes.";
    }
    if (state.request) {
        description += ' ';
        description += busy_description;
    } else if (state.reply && !state.reply->message.empty()) {
        description += ' ' + state.reply->message;
    }
    if (!state.type_picker && (state.dialog == State::Dialog::add || state.dialog == State::Dialog::edit)) {
        if (const auto errors = node_editor_errors(state); !errors.empty()) {
            description += ' ' + errors;
        }
    } else if (!state.error.empty()) {
        description += ' ' + state.error;
    }
    return description;
}

} // namespace wave
