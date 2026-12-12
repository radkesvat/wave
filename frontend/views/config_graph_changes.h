#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace wave {

struct ConfigGraphChanges {
    std::vector<std::string> runtime;
    std::vector<std::string> layout;
    std::size_t moved = 0;
    bool identical = false;
};

ConfigGraphChanges describe_graph_changes(const nlohmann::json& running, const nlohmann::json& draft);
std::string describe_node_moves(std::size_t count);

} // namespace wave
