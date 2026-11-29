# Apply Wave's cpp-httplib 0.67.0 patches in the build directory.
if(HTTPLIB_COMPILE)
    set(httplib_patch_input "${httplib_BINARY_DIR}/out/httplib.cc")
    set(httplib_patch_output "${CMAKE_CURRENT_BINARY_DIR}/httplib.cc")
    set_property(SOURCE "${httplib_patch_input}" TARGET_DIRECTORY httplib PROPERTY HEADER_FILE_ONLY TRUE)
    target_sources(httplib PRIVATE "${httplib_patch_output}")
else()
    set(httplib_patch_input "${httplib_SOURCE_DIR}/httplib.h")
    set(httplib_patch_output "${CMAKE_CURRENT_BINARY_DIR}/httplib/httplib.h")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${httplib_patch_input}")
    target_include_directories(httplib SYSTEM BEFORE INTERFACE
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/httplib>")
endif()

function(wave_replace_httplib original replacement)
    string(FIND "${httplib_patch_source}" "${original}" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "Could not apply the cpp-httplib patch for ${original}")
    endif()
    string(REPLACE "${original}" "${replacement}" result "${httplib_patch_source}")
    set(httplib_patch_source "${result}" PARENT_SCOPE)
endfunction()

file(READ "${httplib_patch_input}" httplib_patch_source)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # Closing a WebSocket wakes a thread that's still reading the current frame.
    wave_replace_httplib("  if (!read_lock.owns_lock()) { return; }" [=[  if (!read_lock.owns_lock()) {
    // Reuse the heartbeat's read interrupt to wake the active frame reader after sending Close.
    pong_timed_out_ = true;
    return;
  }]=])
    wave_replace_httplib("      auto ret = tls::read(session_, ptr, size, err);" [=[      // Already-buffered TLS records can be read without polling the socket.
      if (read_interrupted_ && read_interrupted_()) {
        error_ = Error::Canceled;
        return -1;
      }
      auto ret = tls::read(session_, ptr, size, err);]=])
endif()

wave_replace_httplib([=[      "application/x-javascript",]=] [=[      "application/x-javascript",
      "application/wasm",]=])
wave_replace_httplib([=[    // Higher q-value wins; for equal q, server preference breaks ties]=] [=[
    // Prefer Brotli whenever the client accepts it. Unacceptable encodings were skipped above.
    if (type == EncodingType::Brotli) { quality = 1.0; }

    // Higher q-value wins; for equal q, server preference breaks ties]=])
# Brotli's default level 11 is too slow for on-demand compression of the panel assets.
wave_replace_httplib([=[  state_ = BrotliEncoderCreateInstance(nullptr, nullptr, nullptr);]=] [=[
  state_ = BrotliEncoderCreateInstance(nullptr, nullptr, nullptr);
  if (state_) { BrotliEncoderSetParameter(state_, BROTLI_PARAM_QUALITY, 5); }]=])
file(CONFIGURE OUTPUT "${httplib_patch_output}" CONTENT "@httplib_patch_source@" @ONLY)
