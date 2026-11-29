#pragma once

#include <cstddef>

namespace wave {

// Match cpp-httplib's default WebSocket payload limit.
inline constexpr std::size_t max_snapshot_bytes = 16 * 1024 * 1024;
// Binary snapshots start with the uncompressed length as a big-endian uint32.
inline constexpr std::size_t snapshot_length_bytes = 4;

} // namespace wave
