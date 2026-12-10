configure_file("${CMAKE_CURRENT_SOURCE_DIR}/include/wsm/version.hpp.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/wsm/version.hpp" @ONLY)

# The portable core; P1 adds ported sources here.
add_library(quince-core STATIC
    src/gpu_choice.cpp
    src/http_message.cpp
    src/job_runner.cpp
    src/macos_profile.cpp
    src/resource_change.cpp
    src/setup_assistant.cpp
    src/vm_toml.cpp
)
target_include_directories(quince-core PUBLIC
    "${PROJECT_SOURCE_DIR}/src/wsm-core/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
)
target_link_libraries(quince-core PUBLIC nlohmann_json wsm-proto)
