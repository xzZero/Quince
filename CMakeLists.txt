cmake_minimum_required(VERSION 3.25)
project(Quince VERSION 0.1.0 LANGUAGES C CXX)
# The version every binary reports (quince --version, the Manager, /api/health): the project version plus the
# pre-release suffix. Empty the suffix for a final release; build-appimage.sh and verify-release.sh check it.
set(QUINCE_VERSION_SUFFIX "-alpha.1" CACHE STRING "Pre-release suffix of the version, with its leading -")
set(QUINCE_VERSION "${PROJECT_VERSION}${QUINCE_VERSION_SUFFIX}")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Werror=return-type -Wno-missing-field-initializers -pipe)
    # Source and build paths must not reach the binaries (assert and __FILE__ strings): verify-release.sh rejects /home/ in them.
    add_compile_options(-ffile-prefix-map=${PROJECT_SOURCE_DIR}=/quince-src -ffile-prefix-map=${CMAKE_BINARY_DIR}=/quince-build)
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

# Vendored nlohmann/json 3.12.0 (single header, MIT). The pin fails the configure on any change.
file(SHA256 "${PROJECT_SOURCE_DIR}/vendor/nlohmann/json.hpp" _wsmac_json_sha256)
if(NOT _wsmac_json_sha256 STREQUAL "aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63")
    message(FATAL_ERROR "vendor/nlohmann/json.hpp hash mismatch")
endif()
add_library(nlohmann_json INTERFACE)
target_include_directories(nlohmann_json INTERFACE "${PROJECT_SOURCE_DIR}/vendor")

find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)

add_subdirectory(src/wsm-proto)
add_subdirectory(src/wsm-core)

# The asset tree asset_dir() finds beside bin/ (share/quince: guest/, manager/, icons/), staged at
# build time; install and the AppImage (P8) use the same layout.
set(_quince_assets "${CMAKE_BINARY_DIR}/share/quince")
set(_quince_asset_cmds
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${PROJECT_SOURCE_DIR}/src/wsm-guest" "${_quince_assets}/guest"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${PROJECT_SOURCE_DIR}/src/wsm-manager" "${_quince_assets}/manager")
install(DIRECTORY src/wsm-guest/ DESTINATION share/quince/guest USE_SOURCE_PERMISSIONS)
install(DIRECTORY src/wsm-manager/ DESTINATION share/quince/manager USE_SOURCE_PERMISSIONS)
if(EXISTS "${PROJECT_SOURCE_DIR}/assets/icons")   # P3 M2 creates it
    list(APPEND _quince_asset_cmds
        COMMAND "${CMAKE_COMMAND}" -E copy_directory "${PROJECT_SOURCE_DIR}/assets/icons" "${_quince_assets}/icons")
    install(DIRECTORY assets/icons/ DESTINATION share/quince/icons)
endif()
# Remove the staged dirs first, so a file deleted from the source does not stay staged.
add_custom_target(quince-assets ALL
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_quince_assets}/guest" "${_quince_assets}/manager" "${_quince_assets}/icons"
    ${_quince_asset_cmds} VERBATIM)

add_subdirectory(src/wsm-runtime)
add_subdirectory(src/wsmac-cli)
add_subdirectory(src/quince-manager)
add_subdirectory(src/wsmac-bench)

enable_testing()
add_subdirectory(tests)
