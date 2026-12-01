#pragma once

#include "browser_ui.h"

#include <imgui.h>

#include <algorithm>

namespace wave {

class NodeDialogTransition {
  public:
    enum class Direction {
        forward,
        backward
    };

    void start(Direction direction)
    {
        direction_ = direction;
        started_ = prefers_reduced_motion() ? -1.0 : ImGui::GetTime();
    }

    // Both pages occupy the same space. Move the child itself so its controls and hit targets travel
    // together.
    bool begin(const char* page_id, float height)
    {
        const auto origin = ImGui::GetCursorScreenPos();
        const ImVec2 size{std::max(1.0f, ImGui::GetContentRegionAvail().x), std::max(1.0f, height)};
        ImGui::PushClipRect(origin, {origin.x + size.x, origin.y + size.y}, true);
        if (started_ >= 0.0) {
            constexpr double duration = 0.20;
            const float remaining = static_cast<float>(1.0 - (ImGui::GetTime() - started_) / duration);
            if (remaining > 0) {
                const float travel = std::min(size.x * 0.12f, ImGui::GetFontSize() * 3.2f);
                const float offset = travel * remaining * remaining * remaining;
                ImGui::SetCursorScreenPos(
                    {origin.x + (direction_ == Direction::forward ? offset : -offset), origin.y});
            } else {
                started_ = -1.0;
            }
        }
        return ImGui::BeginChild(page_id, size, ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoBackground);
    }

    void end() const
    {
        ImGui::EndChild();
        ImGui::PopClipRect();
    }

  private:
    Direction direction_ = Direction::forward;
    double started_ = -1.0;
};

} // namespace wave
