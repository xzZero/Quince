cmake_minimum_required(VERSION 3.25)
project(WSMac VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W4 /utf-8 /EHsc /MP)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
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

add_subdirectory(src/wsm-proto)
add_subdirectory(src/wsm-core)
add_subdirectory(src/wsm-compositor)
add_subdirectory(src/wsm-services)
add_subdirectory(src/wsm-runtime)
add_subdirectory(src/wsmac-cli)
add_subdirectory(src/wsmac-bench)   # P5 H1: a development tool, never packaged

enable_testing()
add_subdirectory(tests)
