#pragma once

#include "auth_pattern.h"

#include <imgui.h>

#include <array>
#include <string>
#include <string_view>

namespace wave::view {

inline constexpr float pattern_board_size = 246.0f;
inline constexpr float large_pattern_board_size = pattern_board_size * 1.3f;
inline const std::string pattern_minimum_prompt =
    "Connect at least " + std::to_string(auth_pattern::minimum_points) + " dots";

enum class PatternInputFeedback {
    manual,
    sign_in,
    none
};

struct PatternInputOptions {
    float max_size = pattern_board_size;
    PatternInputFeedback feedback = PatternInputFeedback::manual;
};

struct PatternBoard;

class PatternInput {
  public:
    std::string_view pattern() const;
    bool ready() const;
    void reset();

  private:
    friend void pattern_input(const char*, PatternInput&, PatternInputOptions);

    void append(int point);
    void follow(ImVec2 point, const PatternBoard& board);

    std::array<char, auth_pattern::point_count> points_{};
    int count_ = 0;
    int last_frame_ = -1;
    ImVec2 previous_{};
    bool dragging_ = false;
};

void pattern_input(const char* id, PatternInput& state, PatternInputOptions options = {});

} // namespace wave::view
