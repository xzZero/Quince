add_library(wsmac-cli-lib STATIC
    src/remote_command.cpp
    src/cli_args.cpp
    src/cli_control.cpp
    src/session.cpp
    src/wsmacenv.cpp
    src/cwd.cpp
    src/integrate.cpp
)
target_include_directories(wsmac-cli-lib
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/src/wsm-runtime/include"
    PRIVATE "${PROJECT_BINARY_DIR}/src/wsm-runtime/generated"
)
target_link_libraries(wsmac-cli-lib PUBLIC wsm-core wsm-appman nlohmann_json ws2_32)   # wsm-appman: the share policy

# The exe name comes from wsm::product::kUserCliExe, the single source for it.
file(STRINGS "${PROJECT_SOURCE_DIR}/src/wsm-core/include/wsm/product.hpp" _wsmac_cli_line
     REGEX "kUserCliExe = L\"[A-Za-z0-9_-]+\\.exe\"")
string(REGEX REPLACE ".*L\"([A-Za-z0-9_-]+)\\.exe\".*" "\\1" WSMAC_CLI_NAME "${_wsmac_cli_line}")
if(NOT WSMAC_CLI_NAME MATCHES "^[A-Za-z0-9_-]+$")
    message(FATAL_ERROR "kUserCliExe not found in wsm/product.hpp")
endif()

add_executable(wsmac src/main.cpp)
target_link_libraries(wsmac PRIVATE wsmac-cli-lib)
set_target_properties(wsmac PROPERTIES OUTPUT_NAME "${WSMAC_CLI_NAME}")

# Version resource (ProductVersion = WSM_VERSION_LABEL), read by verify-release.ps1 (A2-7 L3).
# Compiled with rc.exe directly, as wsm.rc is (the Ninja RC rule passes "-I dir", which this rc rejects).
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/wsmac-version.rc.in" "${CMAKE_CURRENT_BINARY_DIR}/wsmac-version.rc" @ONLY)
set(WSMAC_VERSION_RES "${CMAKE_CURRENT_BINARY_DIR}/wsmac-version.res")
add_custom_command(OUTPUT "${WSMAC_VERSION_RES}"
    COMMAND "${CMAKE_RC_COMPILER}" /nologo /fo "${WSMAC_VERSION_RES}" "${CMAKE_CURRENT_BINARY_DIR}/wsmac-version.rc"
    DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/wsmac-version.rc")
add_custom_target(wsmac_version_res DEPENDS "${WSMAC_VERSION_RES}")
add_dependencies(wsmac wsmac_version_res)
target_link_options(wsmac PRIVATE "${WSMAC_VERSION_RES}")
