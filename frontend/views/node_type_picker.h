#pragma once

#include "node_library.h"

#include <optional>
#include <string_view>

namespace wave {

struct NodeTypePicker {
    explicit NodeTypePicker(std::string_view selected);

    std::vector<NodeLibraryCategory> categories = build_node_library();
    std::size_t category = 0;
    std::string search;
    std::vector<NodeLibraryFamily> results;
    std::size_t result_count = 0;
    std::string results_description;
    bool reveal_selection = true;
    bool reset_scroll = true;
};

std::optional<std::string> draw_node_type_picker(NodeTypePicker& picker, std::string_view selected,
                                                 float height_limit);

} // namespace wave
