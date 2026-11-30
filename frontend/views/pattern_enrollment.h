#pragma once

#include "pattern_input.h"
#include "view_helpers.h"

#include <optional>

namespace wave::view {

inline constexpr char pattern_mismatch[] = "Patterns do not match.";
inline constexpr char pattern_confirmation_help[] = "Draw the same pattern twice to confirm it.";
inline constexpr char pattern_repeat_prompt[] = "Repeat the pattern or use Reset.";
inline constexpr char pattern_sign_in_help[] =
    "Sign in with your pattern alone. Wave allows five pattern attempts per minute. After 30 consecutive "
    "failed attempts, pattern sign-in is locked and you can sign in with your username and password.";

struct PatternEnrollment {
    PatternInput first;
    PatternInput input;

    bool confirmed() const
    {
        return first.ready() && input.ready() && first.pattern() == input.pattern();
    }

    bool mismatch() const
    {
        return first.ready() && input.ready() && first.pattern() != input.pattern();
    }

    bool can_reset() const
    {
        return first.ready() || !input.pattern().empty();
    }

    std::string_view description() const
    {
        if (!first.ready()) {
            return pattern_confirmation_help;
        }
        if (mismatch()) {
            return pattern_mismatch;
        }
        return confirmed() ? "Pattern confirmed." : pattern_repeat_prompt;
    }

    void reset()
    {
        first.reset();
        input.reset();
    }
};

inline void render_pattern_enrollment(PatternEnrollment& state,
                                      std::optional<float> body_height = std::nullopt)
{
    const float top = ImGui::GetCursorPosY();
    ImGui::TextUnformatted(state.first.ready() ? "Confirm pattern" : "Choose a pattern");
    wrapped(pattern_confirmation_help, theme::Color::secondary_text);

    const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float feedback_height = ImGui::CalcTextSize(pattern_repeat_prompt, nullptr, false, width).y;
    const float spacing = ImGui::GetStyle().ItemSpacing.y;
    float board_size = large_pattern_board_size;
    if (body_height) {
        const float header_height = ImGui::GetCursorPosY() - top;
        board_size = std::clamp(*body_height - header_height - feedback_height - 2 * spacing, 160.0f,
                                large_pattern_board_size);
    }
    pattern_input("##New pattern", state.input,
                  {.max_size = board_size, .feedback = PatternInputFeedback::none});
    if (!state.first.ready() && state.input.ready()) {
        state.first = state.input;
        state.input.reset();
    }

    const auto feedback =
        state.first.ready() ? state.description() : std::string_view(pattern_minimum_prompt);
    const auto color = state.mismatch()    ? theme::Color::error
                       : state.confirmed() ? theme::Color::success
                                           : theme::Color::secondary_text;
    const float text_width = ImGui::CalcTextSize(feedback.data(), feedback.data() + feedback.size()).x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (width - text_width) * 0.5f));
    wrapped(feedback, color);
    // Keep the grid in place when a feedback message wraps on a narrow screen.
    if (const float extra = feedback_height - ImGui::GetItemRectSize().y; extra > 0) {
        ImGui::Dummy({0, std::max(0.0f, extra - spacing)});
    }
}

} // namespace wave::view
