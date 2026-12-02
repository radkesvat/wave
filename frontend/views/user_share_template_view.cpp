#include "user_share_template_view.h"

#include "view_helpers.h"

#include <misc/cpp/imgui_stdlib.h>

#include <optional>

namespace wave {

void render_user_share_template(UserShareTemplate& settings)
{
    if (view::begin_settings_card("QR code syntax", ImGui::GetContentRegionAvail().x)) {
        ImGui::TextUnformatted("Syntax");
        view::help_marker("Use {password}, {name}, or {id} to insert an account field. Define additional "
                          "variables below. A backslash escapes braces or a colon. Use two backslashes "
                          "to insert a backslash. Clear the syntax to disable sharing.");
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##share-syntax", "vless://{password}@{domain}:{port}", &settings.syntax);
        view::wrapped("Built-in variables {password}, {name}, {id}", theme::Color::secondary_text);

        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const float available = ImGui::GetContentRegionAvail().x;
        const float button = view::button_width("Remove");
        const float fields = available - button - 2 * gap;
        const bool inline_fields = fields >= 2.5f * ImGui::CalcTextSize("Variable name").x;
        std::optional<std::size_t> removed;
        for (std::size_t index = 0; index < settings.variables.size(); ++index) {
            auto& variable = settings.variables[index];
            ImGui::PushID(static_cast<int>(index));
            ImGui::SetNextItemWidth(inline_fields ? fields * 0.4f : -1);
            ImGui::InputTextWithHint("##name", "Variable name", &variable.name);
            if (inline_fields) {
                ImGui::SameLine();
            }
            ImGui::SetNextItemWidth(inline_fields ? fields * 0.6f : available - button - gap);
            ImGui::InputTextWithHint("##value", "Value", &variable.value);
            ImGui::SameLine();
            if (theme::button("Remove", {button, 0})) {
                removed = index;
            }
            ImGui::PopID();
        }
        if (removed) {
            settings.variables.erase(settings.variables.begin() + static_cast<std::ptrdiff_t>(*removed));
        }
        ImGui::BeginDisabled(settings.variables.size() >= user_share_variable_limit);
        if (theme::button("Add variable")) {
            settings.variables.emplace_back();
        }
        ImGui::EndDisabled();
    }
    ImGui::EndChild();
}

} // namespace wave
