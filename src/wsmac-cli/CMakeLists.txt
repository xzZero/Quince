add_library(wsmac-cli-lib STATIC
    src/remote_command.cpp
    src/cli_args.cpp
    src/cli_control.cpp
    # shortcut: added in B2: src/session.cpp
    # shortcut: added in C3: src/cwd.cpp
    # shortcut: added in D3: src/wsmacenv.cpp
    # shortcut: added in F2: src/integrate.cpp
)
target_include_directories(wsmac-cli-lib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(wsmac-cli-lib PUBLIC quince-core nlohmann_json)   # quince-core: the share policy, guest paths

# The exe name comes from wsm::product::kUserCliExe, the single source for it.
file(STRINGS "${PROJECT_SOURCE_DIR}/src/wsm-core/include/wsm/product.hpp" _wsmac_cli_line
     REGEX "kUserCliExe = \"[A-Za-z0-9_-]+\"")
string(REGEX REPLACE ".*kUserCliExe = \"([A-Za-z0-9_-]+)\".*" "\\1" WSMAC_CLI_NAME "${_wsmac_cli_line}")
if(NOT WSMAC_CLI_NAME MATCHES "^[A-Za-z0-9_-]+$")
    message(FATAL_ERROR "kUserCliExe not found in wsm/product.hpp")
endif()

# Written to ${CMAKE_BINARY_DIR}/bin (CMAKE_RUNTIME_OUTPUT_DIRECTORY) beside quinced, which ensure_service trusts.
add_executable(wsmac src/main.cpp)
target_link_libraries(wsmac PRIVATE wsmac-cli-lib)
set_target_properties(wsmac PROPERTIES OUTPUT_NAME "${WSMAC_CLI_NAME}")
