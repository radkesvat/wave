include(FetchContent)

FetchContent_Declare(brotli
    URL https://codeload.github.com/google/brotli/tar.gz/refs/tags/v1.2.1
    URL_HASH SHA256=98d35d11a78dc453aebb7d10c3748f3f73ff78c8267c0dc697b8631f67bf7e8f
    OVERRIDE_FIND_PACKAGE
)
FetchContent_Declare(zlib
    URL https://codeload.github.com/madler/zlib/tar.gz/refs/tags/v1.4
    URL_HASH SHA256=4331355048e286908260fdbeaa0b8cf75ceaf2907c75855a093a6487c7032aaa
    OVERRIDE_FIND_PACKAGE
)

function(wave_fetch_http_compression)
    # Keep Brotli's static build and tool options scoped to these dependencies.
    set(BUILD_SHARED_LIBS OFF)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    set(CMAKE_POLICY_DEFAULT_CMP0126 NEW)
    set(BROTLI_BUILD_TOOLS OFF)
    set(BROTLI_BUILD_FOR_PACKAGE OFF)
    set(ZLIB_BUILD_SHARED OFF)
    set(ZLIB_BUILD_STATIC ON)
    set(ZLIB_BUILD_TESTING OFF)
    set(ZLIB_INSTALL OFF)
    FetchContent_MakeAvailable(brotli zlib)
    configure_file("${brotli_SOURCE_DIR}/LICENSE" "${CMAKE_BINARY_DIR}/licenses/brotli.txt" COPYONLY)
    configure_file("${zlib_SOURCE_DIR}/LICENSE" "${CMAKE_BINARY_DIR}/licenses/zlib.txt" COPYONLY)
endfunction()
wave_fetch_http_compression()

# cpp-httplib uses these names for the compression targets.
add_library(Brotli::common ALIAS brotlicommon)
add_library(Brotli::encoder ALIAS brotlienc)
add_library(Brotli::decoder ALIAS brotlidec)
add_library(ZLIB::ZLIB ALIAS zlibstatic)

set(wave_auth_default OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(wave_auth_default ON)
endif()
option(WAVE_ENABLE_AUTH "Enable native HTTPS support" ${wave_auth_default})
# Authentication uses OpenSSL Crypto on both HTTP and HTTPS builds.
find_package(OpenSSL 3 REQUIRED COMPONENTS Crypto)
set(HTTPLIB_USE_OPENSSL_IF_AVAILABLE OFF)
set(HTTPLIB_REQUIRE_OPENSSL ${WAVE_ENABLE_AUTH})
set(HTTPLIB_REQUIRE_ZLIB ON)
set(HTTPLIB_REQUIRE_BROTLI ON)
set(HTTPLIB_USE_ZSTD_IF_AVAILABLE OFF)
set(HTTPLIB_INSTALL OFF)
FetchContent_Declare(httplib
    URL https://codeload.github.com/yhirose/cpp-httplib/tar.gz/refs/tags/v0.67.0
    URL_HASH SHA256=be711ddaf7a3655d8f23aa5655709250b24d247aedd4b2629989d18b6164e5be
)
FetchContent_MakeAvailable(httplib)
include(httplib_patches.cmake)

# Argon2 reference implementation, release 20190702.
FetchContent_Declare(argon2
    URL https://codeload.github.com/P-H-C/phc-winner-argon2/tar.gz/refs/tags/20190702
    URL_HASH SHA256=daf972a89577f8772602bf2eb38b6a3dd3d922bf5724d45e7f9589b5e830442c
)
FetchContent_MakeAvailable(argon2)
find_package(Threads REQUIRED)
add_library(wave-argon2 STATIC
    ${argon2_SOURCE_DIR}/src/argon2.c
    ${argon2_SOURCE_DIR}/src/core.c
    ${argon2_SOURCE_DIR}/src/encoding.c
    ${argon2_SOURCE_DIR}/src/ref.c
    ${argon2_SOURCE_DIR}/src/thread.c
    ${argon2_SOURCE_DIR}/src/blake2/blake2b.c
)
target_include_directories(wave-argon2 PUBLIC "${argon2_SOURCE_DIR}/include")
target_link_libraries(wave-argon2 PRIVATE Threads::Threads)

# zxcvbn-c v2.7. Embed its dictionary in the backend for offline password checks.
FetchContent_Declare(zxcvbn
    URL https://codeload.github.com/tsyrogit/zxcvbn-c/tar.gz/refs/tags/v2.7
    URL_HASH SHA256=0548647d8cda5c0d52e6e00cd6896005f2813869f9ed93c245536129e3bd3f4b
    SOURCE_SUBDIR wave-embedded
)
FetchContent_MakeAvailable(zxcvbn)
add_executable(wave-zxcvbn-dict "${zxcvbn_SOURCE_DIR}/dict-generate.cpp")
target_compile_features(wave-zxcvbn-dict PRIVATE cxx_std_11)
set(zxcvbn_words
    words-eng_wiki.txt words-female.txt words-male.txt words-passwd.txt words-surname.txt words-tv_film.txt
)
list(TRANSFORM zxcvbn_words PREPEND "${zxcvbn_SOURCE_DIR}/")
set(zxcvbn_dictionary "${CMAKE_CURRENT_BINARY_DIR}/dict-src.h")
add_custom_command(
    OUTPUT "${zxcvbn_dictionary}"
    COMMAND wave-zxcvbn-dict -o "${zxcvbn_dictionary}" ${zxcvbn_words}
    DEPENDS wave-zxcvbn-dict ${zxcvbn_words}
    VERBATIM
)
add_library(wave-zxcvbn STATIC "${zxcvbn_SOURCE_DIR}/zxcvbn.c" "${zxcvbn_dictionary}")
target_include_directories(wave-zxcvbn PUBLIC "${zxcvbn_SOURCE_DIR}" PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
if(UNIX)
    target_link_libraries(wave-zxcvbn PRIVATE m)
endif()

# Miniz 3.1.2 supplies the in-memory ZIP reader and writer.
FetchContent_Declare(miniz
    URL https://codeload.github.com/richgel999/miniz/tar.gz/refs/tags/3.1.2
    URL_HASH SHA256=98468f8924934b723276680f85238b6c78bf1f8b49b4459cc9b7214a20e2e9fb
    SOURCE_SUBDIR wave-embedded
)
FetchContent_MakeAvailable(miniz)
add_library(wave-miniz STATIC
    "${miniz_SOURCE_DIR}/miniz.c"
    "${miniz_SOURCE_DIR}/miniz_tdef.c"
    "${miniz_SOURCE_DIR}/miniz_tinfl.c"
    "${miniz_SOURCE_DIR}/miniz_zip.c"
)
include(GenerateExportHeader)
generate_export_header(wave-miniz BASE_NAME MINIZ EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/miniz_export.h")
target_include_directories(wave-miniz PUBLIC "${miniz_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(wave-miniz PUBLIC MINIZ_NO_STDIO MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
add_library(wave-backup-archive STATIC backup_archive.cpp)
target_compile_features(wave-backup-archive PRIVATE cxx_std_20)
target_link_libraries(wave-backup-archive PRIVATE wave-miniz)

add_executable(wave-backend
    main.cpp local_cli.cpp panel_settings.cpp panel_update.cpp preview.cpp linux_metrics.cpp auth.cpp auth_store.cpp
    workspace_backup.cpp
    waterwall.cpp waterwall_install.cpp waterwall_logs.cpp waterwall_users.cpp users_roster.cpp users_roster_stream.cpp
    core_config_files.cpp core_config_graph.cpp core_config_users.cpp console.cpp
    waterwall_schematic_file.cpp waterwall_schematic_catalog.cpp "${PROJECT_SOURCE_DIR}/common/waterwall_schematic.cpp"
)
set_target_properties(wave-backend PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)
target_include_directories(wave-backend PRIVATE "${PROJECT_SOURCE_DIR}/common" "${PROJECT_BINARY_DIR}/generated")
target_link_libraries(wave-backend PRIVATE
    httplib::httplib nlohmann_json::nlohmann_json OpenSSL::Crypto Threads::Threads wave-argon2 wave-zxcvbn wave-utf8proc
    wave-backup-archive
)
if(WIN32)
    target_link_libraries(wave-backend PRIVATE advapi32)
endif()

if(WAVE_ENABLE_AUTH)
    if(NOT UNIX)
        message(FATAL_ERROR "Wave native HTTPS support requires POSIX PEM file handling")
    endif()
    target_sources(wave-backend PRIVATE tls.cpp)
    target_compile_definitions(wave-backend PRIVATE WAVE_ENABLE_AUTH)
endif()

set(waterwall_schematic_source "${CMAKE_CURRENT_SOURCE_DIR}/schematics/waterwall-1.6.0.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${waterwall_schematic_source}")
# Encode the source bytes so JSON text and line endings survive the C++ compiler verbatim.
file(READ "${waterwall_schematic_source}" schematic_hex HEX)
string(REGEX REPLACE "(..)" "\\\\x\\1" schematic_bytes "${schematic_hex}")
configure_file(bundled_waterwall_schematic.h.in
    "${PROJECT_BINARY_DIR}/generated/bundled_waterwall_schematic.h" @ONLY)
configure_file("${utf8proc_SOURCE_DIR}/LICENSE.md" "${CMAKE_BINARY_DIR}/licenses/utf8proc.txt" COPYONLY)
configure_file("${miniz_SOURCE_DIR}/LICENSE" "${CMAKE_BINARY_DIR}/licenses/miniz.txt" COPYONLY)
configure_file("${httplib_SOURCE_DIR}/LICENSE" "${CMAKE_BINARY_DIR}/licenses/cpp-httplib.txt" COPYONLY)
configure_file("${argon2_SOURCE_DIR}/LICENSE" "${CMAKE_BINARY_DIR}/licenses/argon2.txt" COPYONLY)
configure_file("${zxcvbn_SOURCE_DIR}/LICENSE.txt" "${CMAKE_BINARY_DIR}/licenses/zxcvbn-c.txt" COPYONLY)
