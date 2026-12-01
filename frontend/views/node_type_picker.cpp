#include "node_type_picker.h"

#include "theme.h"
#include "unicode_casefold.h"
#include "waterwall_schematic.h"

#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <format>
#include <utility>

namespace wave {
namespace {

using theme::Color;
using theme::packed;

std::size_t type_count(const NodeLibraryCategory& category)
{
    std::size_t count = 0;
    for (const auto& family : category.families) {
        count += family.choices.size();
    }
    return count;
}

void choose_category(NodeTypePicker& picker, std::size_t index)
{
    picker.category = index;
    picker.search.clear();
    picker.reset_scroll = true;
}

void category_rail(NodeTypePicker& picker, float width, float height, float scale)
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::rgba(Color::toolbar));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, theme::pane_radius);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {8 * scale, 10 * scale});
    if (ImGui::BeginChild("Categories", {width, height},
                          ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened)) {
        ImGui::TextDisabled("Categories");
        ImGui::Spacing();
        for (std::size_t i = 0; i < picker.categories.size(); ++i) {
            const auto& category = picker.categories[i];
            const bool active = picker.search.empty() && i == picker.category;
            const auto pos = ImGui::GetCursorScreenPos();
            const auto size = ImVec2(ImGui::GetContentRegionAvail().x, 36 * scale);
            if (ImGui::InvisibleButton(category.label.c_str(), size, ImGuiButtonFlags_EnableNav)) {
                choose_category(picker, i);
            }
            const bool hovered = ImGui::IsItemHovered();
            auto& draw = *ImGui::GetWindowDrawList();
            if (active || hovered) {
                draw.AddRectFilled(pos, ImGui::GetItemRectMax(),
                                   packed(active ? Color::selected : Color::hover), theme::control_radius);
            }
            if (active) {
                draw.AddRectFilled({pos.x, pos.y + 8 * scale},
                                   {pos.x + 3 * scale, pos.y + size.y - 8 * scale}, packed(Color::accent), 2);
            }
            const float y = pos.y + (size.y - ImGui::GetFontSize()) / 2;
            draw.AddText({pos.x + 10 * scale, y},
                         packed(active ? Color::primary_text : Color::secondary_text),
                         category.label.c_str());
            const auto count = std::to_string(type_count(category));
            draw.AddText({pos.x + size.x - ImGui::CalcTextSize(count.c_str()).x - 8 * scale, y},
                         packed(active ? Color::accent : Color::secondary_text), count.c_str());
            if (hovered) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

void category_combo(NodeTypePicker& picker)
{
    const char* preview =
        picker.search.empty() ? picker.categories[picker.category].label.c_str() : "All categories";
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##library-category", preview, ImGuiComboFlags_HeightLarge)) {
        for (std::size_t i = 0; i < picker.categories.size(); ++i) {
            if (ImGui::Selectable(picker.categories[i].label.c_str(),
                                  picker.search.empty() && i == picker.category)) {
                choose_category(picker, i);
            }
        }
        ImGui::EndCombo();
    }
}

std::string search_key(std::string_view value)
{
    auto key = unicode_casefold(value);
    std::erase(key, ' ');
    return key;
}

void filter_library(NodeTypePicker& picker)
{
    picker.results.clear();
    picker.result_count = 0;
    const auto query = search_key(picker.search);
    const auto matches = [&](std::string_view value) {
        return search_key(value).find(query) != std::string::npos;
    };
    for (std::size_t i = 0; i < picker.categories.size(); ++i) {
        if (picker.search.empty() && i != picker.category) {
            continue;
        }
        const auto& category = picker.categories[i];
        const bool whole_category = query.empty() || matches(category.label);
        for (const auto& family : category.families) {
            NodeLibraryFamily row{family.label, family.description, {}};
            const bool whole_family = whole_category || matches(family.label);
            for (const auto& choice : family.choices) {
                if (whole_family || matches(choice.type) || matches(family.label + " " + choice.label)) {
                    row.choices.push_back(choice);
                }
            }
            if (!row.choices.empty()) {
                picker.result_count += row.choices.size();
                picker.results.push_back(std::move(row));
            }
        }
    }
}

void choice_tooltip(const NodeLibraryChoice& choice)
{
    if (ImGui::IsItemHovered()) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) ||
        (ImGui::GetIO().NavVisible && ImGui::IsItemFocused())) {
        ImGui::SetTooltip("%s", choice.type.c_str());
    }
}

std::optional<std::string> family_card(const NodeLibraryFamily& family, std::string_view selected,
                                       float scale, bool compact)
{
    const bool standalone =
        family.choices.size() == 1 && family.choices.front().label == family.choices.front().type;
    const auto pos = ImGui::GetCursorScreenPos();
    const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
    const float pad = 12 * scale;
    const float gap = 6 * scale;
    const float inner = std::max(1.f, width - 2 * pad);
    const float button_h = (compact ? 42 : 36) * scale;
    const float font = ImGui::GetFontSize();
    auto& draw = *ImGui::GetWindowDrawList();

    ImGui::PushID(&family);
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.87f);
    const float small = ImGui::GetFontSize();
    float button_w = 72 * scale;
    for (const auto& choice : family.choices) {
        button_w = std::max(button_w, ImGui::CalcTextSize(choice.label.c_str()).x + 18 * scale);
    }
    const auto count = static_cast<float>(family.choices.size());
    const bool wrap_buttons = !standalone && count * button_w + (count - 1) * gap > inner;
    const float actions_w = standalone ? 18 * scale : count * button_w + (count - 1) * gap;
    const float desc_width = std::max(1.f, inner - actions_w - pad);
    const bool stacked = !standalone && (wrap_buttons || desc_width < 200 * scale);
    const float text_width = stacked ? inner : desc_width;
    const float desc_h = family.description.empty()
                             ? 0
                             : ImGui::CalcTextSize(family.description.c_str(), nullptr, false, text_width).y;
    ImGui::PopFont();
    const float title_h = ImGui::CalcTextSize(family.label.c_str(), nullptr, false, text_width).y;
    const float text_h = title_h + (desc_h ? 3 * scale + desc_h : 0);
    const float actions_h = wrap_buttons ? (button_h + gap) * count - gap : button_h;
    const float height = 2 * pad + (stacked ? text_h + gap + actions_h : std::max(text_h, button_h));

    std::optional<std::string> result;
    bool highlighted = false;
    if (standalone) {
        if (ImGui::InvisibleButton("##choose", {width, height}, ImGuiButtonFlags_EnableNav)) {
            result = family.choices.front().type;
        }
        highlighted = ImGui::IsItemHovered() || (ImGui::GetIO().NavVisible && ImGui::IsItemFocused());
        choice_tooltip(family.choices.front());
    }
    const ImVec2 end{pos.x + width, pos.y + height};
    draw.AddRectFilled(pos, end, packed(highlighted ? Color::hover : Color::toolbar), theme::pane_radius);
    draw.AddRect(pos, end, packed(Color::divider), theme::pane_radius);
    const float text_y = pos.y + (stacked ? pad : (height - text_h) / 2);
    draw.AddText(ImGui::GetFont(), font, {pos.x + pad, text_y}, packed(Color::primary_text),
                 family.label.c_str(), nullptr, text_width);
    if (desc_h) {
        draw.AddText(ImGui::GetFont(), small, {pos.x + pad, text_y + title_h + 3 * scale},
                     packed(Color::secondary_text), family.description.c_str(), nullptr, text_width);
    }
    if (standalone) {
        const float x = end.x - pad - 5 * scale;
        const float y = pos.y + height / 2;
        const ImVec2 chevron[] = {
            {x - 3 * scale, y - 5 * scale}, {x + 2 * scale, y}, {x - 3 * scale, y + 5 * scale}};
        draw.AddPolyline(
            chevron, 3,
            packed(family.choices.front().type == selected ? Color::accent : Color::secondary_text), 0,
            2 * scale);
    } else {
        const float start_x = stacked ? pos.x + pad : end.x - pad - actions_w;
        float x = start_x;
        float y = stacked ? text_y + text_h + gap : pos.y + (height - button_h) / 2;
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.87f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6 * scale);
        for (const auto& choice : family.choices) {
            ImGui::SetCursorScreenPos({x, y});
            ImGui::PushID(&choice);
            ImGui::PushStyleColor(
                ImGuiCol_Border,
                theme::rgba(choice.type == selected ? Color::accent : Color::control_border));
            if (ImGui::Button(choice.label.c_str(), {wrap_buttons ? inner : button_w, button_h})) {
                result = choice.type;
            }
            choice_tooltip(choice);
            ImGui::PopStyleColor();
            ImGui::PopID();
            if (wrap_buttons) {
                y += button_h + gap;
            } else {
                x += button_w + gap;
            }
        }
        ImGui::PopStyleVar();
        ImGui::PopFont();
        ImGui::SetCursorScreenPos(pos);
        ImGui::Dummy({width, height});
    }
    ImGui::PopID();
    return result;
}

} // namespace

NodeTypePicker::NodeTypePicker(std::string_view selected)
{
    for (std::size_t i = 0; i < categories.size(); ++i) {
        for (const auto& family : categories[i].families) {
            if (std::ranges::find(family.choices, selected, &NodeLibraryChoice::type) !=
                family.choices.end()) {
                category = i;
                return;
            }
        }
    }
}

std::optional<std::string> draw_node_type_picker(NodeTypePicker& picker, std::string_view selected,
                                                 float height_limit)
{
    const float scale = ImGui::GetFontSize() / theme::secondary_font_size;
    const float width = ImGui::GetContentRegionAvail().x;
    const bool compact = width < 670 * scale;
    const auto top = ImGui::GetCursorScreenPos();
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.48f);
    ImGui::TextUnformatted("Node library");
    ImGui::PopFont();
    const auto title_max = ImGui::GetItemRectMax();
    ImGui::SameLine();
    ImGui::SetCursorScreenPos(
        {ImGui::GetCursorScreenPos().x, title_max.y - ImGui::GetFontSize() - 3 * scale});
    const auto type_total = waterwall_node_types().size();
    ImGui::TextDisabled("%zu %s", type_total, type_total == 1 ? "type" : "types");
    if (!compact) {
        ImGui::SameLine(width * 0.57f);
    }
    if (compact) {
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {8 * scale, 10 * scale});
    }
    const float clear_width = picker.search.empty()
                                  ? 0.f
                                  : ImGui::CalcTextSize("Clear").x + 2 * ImGui::GetStyle().FramePadding.x +
                                        ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetNextItemWidth(-std::max(1.f, clear_width));
    if (ImGui::InputTextWithHint("##library-search", "Search all node types", &picker.search)) {
        picker.reset_scroll = true;
    }
    if (clear_width > 0) {
        ImGui::SameLine();
        if (ImGui::Button("Clear")) {
            picker.search.clear();
            picker.reset_scroll = true;
        }
    }
    ImGui::Spacing();
    if (compact) {
        if (!picker.categories.empty()) {
            category_combo(picker);
        }
        ImGui::PopStyleVar();
    }
    const float height =
        std::clamp(height_limit - (ImGui::GetCursorScreenPos().y - top.y) - 2, 90 * scale, 425 * scale);
    if (!compact) {
        category_rail(picker, 186 * scale, height, scale);
        ImGui::SameLine(0, 14 * scale);
    }
    if (picker.reset_scroll) {
        filter_library(picker);
    }
    const char* heading = "Node types";
    if (!picker.search.empty()) {
        heading = "Search results";
    } else if (!picker.categories.empty()) {
        heading = picker.categories[picker.category].label.c_str();
    }
    const auto total = std::format("{} {}", picker.result_count, picker.result_count == 1 ? "type" : "types");
    picker.results_description = std::format("{}. {}.", heading, total);
    std::optional<std::string> result;
    ImGui::BeginGroup();
    const bool show_heading = !compact || !picker.search.empty();
    if (show_heading) {
        ImGui::TextUnformatted(heading);
        ImGui::SameLine();
        ImGui::TextDisabled("%s", total.c_str());
    }
    const float list_height = height - (show_heading ? ImGui::GetTextLineHeightWithSpacing() : 0);
    if (picker.reset_scroll) {
        ImGui::SetNextWindowScroll({0, 0});
        picker.reset_scroll = false;
    }
    if (ImGui::BeginChild("Library results", {0, list_height}, ImGuiChildFlags_NavFlattened,
                          ImGuiWindowFlags_NoBackground)) {
        for (const auto& family : picker.results) {
            if (auto choice = family_card(family, selected, scale, compact)) {
                result = std::move(choice);
            }
            if (picker.reveal_selection && !selected.empty() && !ImGui::IsItemVisible() &&
                std::ranges::find(family.choices, selected, &NodeLibraryChoice::type) !=
                    family.choices.end()) {
                ImGui::SetScrollHereY(0.5f);
            }
        }
        picker.reveal_selection = false;
        if (picker.results.empty()) {
            ImGui::TextWrapped("%s", picker.search.empty() ? "This schematic has no node types."
                                                           : "No matching node types.");
        }
    }
    ImGui::EndChild();
    ImGui::EndGroup();
    return result;
}

} // namespace wave
