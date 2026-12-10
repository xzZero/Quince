configure_file("${CMAKE_CURRENT_SOURCE_DIR}/include/wsm/version.hpp.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/wsm/version.hpp" @ONLY)

add_library(wsm-appman STATIC
    src/app_registry.cpp
    src/shell_integration.cpp
    src/provisioner.cpp
    src/runtime_host.cpp
    src/window_streamer.cpp
    src/setup_assistant.cpp
    src/runtime_storage.cpp
    src/app_installer.cpp
    src/webdav_server.cpp
    src/updater.cpp
    src/http_message.cpp
    src/api_router.cpp
    src/http_server.cpp
    src/wsmd_routes.cpp
    src/reims_runner.cpp
    src/port_forwarder.cpp
    src/guest_setup.cpp
    src/job_runner.cpp
    src/storage_move.cpp
    src/resource_change.cpp
    src/share_policy.cpp
    src/vm_paths.cpp
    src/vm_toml.cpp
    src/reims_args.cpp
    src/macos_profile.cpp
    src/instance_archive.cpp
    src/instance_snapshot.cpp
    src/keychain.cpp
    src/runtime_password.cpp   # P4 K1: wsmacd reads the keychain password
    src/gpu_choice.cpp
    src/host_proxy.cpp
    src/git_credential.cpp
)
target_include_directories(wsm-appman PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
)
target_link_libraries(wsm-appman PUBLIC
    nlohmann_json
    wsm-core
    wsm-compositor
    wsm-services
    ws2_32
    ole32
    shell32
    advapi32
    psapi
    winhttp
    bcrypt
    setupapi
    cfgmgr32
)

add_executable(wsm src/wsm_cli.cpp)
target_link_libraries(wsm PRIVATE
    wsm-core
    wsm-compositor
    wsm-services
    wsm-appman
)

add_executable(wsmd src/wsmd.cpp)
target_link_libraries(wsmd PRIVATE
    wsm-core
    wsm-compositor
    wsm-services
    wsm-appman
    ws2_32
)

add_executable(WsmManager WIN32 src/wsm_manager_launcher.cpp src/runtime_password.cpp src/vm_toml.cpp src/vm_paths.cpp)
target_include_directories(WsmManager PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
set(WSM_WEBVIEW2_DIR "${PROJECT_SOURCE_DIR}/third_party/webview2" CACHE PATH "Extracted Microsoft.Web.WebView2 SDK")
# L-201: a fresh worktree has no third_party; say so at configure instead of C1083 at build.
if(NOT EXISTS "${WSM_WEBVIEW2_DIR}/build/native/include/WebView2.h")
    message(FATAL_ERROR "The WebView2 SDK is missing in ${WSM_WEBVIEW2_DIR}. Run scripts/fetch-webview2.ps1, "
                        "or set -DWSM_WEBVIEW2_DIR=<an extracted Microsoft.Web.WebView2 package>.")
endif()
target_include_directories(WsmManager PRIVATE
    "${WSM_WEBVIEW2_DIR}/build/native/include"
)
target_link_libraries(WsmManager PRIVATE
    wsm-core
    "${WSM_WEBVIEW2_DIR}/build/native/x64/WebView2LoaderStatic.lib"
    dwmapi
    ole32
    ws2_32
    shell32
    advapi32
)

# Target of every Mac app's Start menu / Desktop shortcut (GUI subsystem: no console flash).
add_executable(wsmlaunch WIN32 src/wsm_app_launcher.cpp)
target_include_directories(wsmlaunch PRIVATE "${PROJECT_SOURCE_DIR}/src/wsm-core/include")
target_link_libraries(wsmlaunch PRIVATE nlohmann_json ws2_32 shell32)

# App icon: compiled with rc.exe directly (the Ninja RC rule passes "-I dir", which this rc rejects).
set(WSM_RES "${CMAKE_CURRENT_BINARY_DIR}/wsm.res")
add_custom_command(OUTPUT "${WSM_RES}"
    COMMAND "${CMAKE_RC_COMPILER}" /nologo /fo "${WSM_RES}" "${CMAKE_CURRENT_SOURCE_DIR}/wsm.rc"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/wsm.rc" "${CMAKE_SOURCE_DIR}/assets/brand/wsm.ico"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_custom_target(wsm_icon_res DEPENDS "${WSM_RES}")
foreach(t wsm wsmd WsmManager wsmlaunch)
    add_dependencies(${t} wsm_icon_res)
    target_link_options(${t} PRIVATE "${WSM_RES}")
    # UTF-8 code page, long paths, common controls v6 (TD-28): merged into the linker's manifest.
    target_sources(${t} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/wsmac.manifest")
endforeach()

# Binary names that sit beside WSM's (wsmd/WsmManager/wsmlaunch/wsm); target names stay as they are.
set_target_properties(wsm PROPERTIES OUTPUT_NAME wsmacdbg)
set_target_properties(wsmd PROPERTIES OUTPUT_NAME wsmacd)
set_target_properties(WsmManager PROPERTIES OUTPUT_NAME WsmacManager)
set_target_properties(wsmlaunch PROPERTIES OUTPUT_NAME wsmaclaunch)
