#pragma once

#include <string>
#include <vector>

namespace wave {

struct NodeLibraryChoice {
    std::string label;
    std::string type;
};

struct NodeLibraryFamily {
    std::string label;
    std::string description;
    std::vector<NodeLibraryChoice> choices;
};

struct NodeLibraryCategory {
    std::string label;
    std::vector<NodeLibraryFamily> families;
};

std::vector<NodeLibraryCategory> build_node_library();

} // namespace wave
