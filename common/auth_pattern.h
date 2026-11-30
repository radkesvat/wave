#pragma once

#include <array>
#include <numeric>
#include <string_view>

namespace wave::auth_pattern {

inline constexpr int side = 4;
inline constexpr int point_count = side * side;
inline constexpr int minimum_points = 6;
inline constexpr std::string_view digits = "0123456789abcdef";

constexpr char encode(int point)
{
    return digits[point];
}

constexpr int decode(char symbol)
{
    const auto point = digits.find(symbol);
    return point == digits.npos ? -1 : static_cast<int>(point);
}

template <typename Visitor>
constexpr void for_each_intermediate(int from, int to, Visitor visit)
{
    const int row = from / side;
    const int column = from % side;
    const int rows = to / side - row;
    const int columns = to % side - column;
    // The divisor gives the number of equal steps between grid centers on this segment.
    const int steps = std::gcd(rows, columns);
    for (int step = 1; step < steps; ++step) {
        visit((row + rows * step / steps) * side + column + columns * step / steps);
    }
}

inline bool valid(std::string_view pattern)
{
    if (pattern.size() < minimum_points || pattern.size() > point_count) {
        return false;
    }
    std::array<bool, point_count> visited{};
    int previous = -1;
    for (char symbol : pattern) {
        const int point = decode(symbol);
        if (point < 0 || visited[point]) {
            return false;
        }
        if (previous >= 0) {
            bool intermediates_visited = true;
            for_each_intermediate(previous, point, [&](int intermediate) {
                intermediates_visited &= visited[intermediate];
            });
            if (!intermediates_visited) {
                return false;
            }
        }
        visited[point] = true;
        previous = point;
    }
    return true;
}

} // namespace wave::auth_pattern
