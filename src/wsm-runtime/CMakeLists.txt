configure_file("${CMAKE_CURRENT_SOURCE_DIR}/include/wsm/version.hpp.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/wsm/version.hpp" @ONLY)

# The portable core; P1 adds ported sources here.
add_library(quince-core STATIC
    src/api_router.cpp
    src/app_installer.cpp
    src/app_registry.cpp
    src/http_server.cpp
    src/integrate.cpp
    src/git_credential.cpp
    src/gpu_choice.cpp
    src/guest_link.cpp
    src/guest_setup.cpp
    src/log_file.cpp
    src/host_proxy.cpp
    src/http_message.cpp
    src/instance_archive.cpp
    src/instance_snapshot.cpp
    src/job_runner.cpp
    src/keychain.cpp
    src/macos_profile.cpp
    src/port_forwarder.cpp
    src/reims_args.cpp
    src/reims_runner.cpp
    src/resource_change.cpp
    src/runtime_host.cpp
    src/provisioner.cpp
    src/runtime_password.cpp
    src/runtime_storage.cpp
    src/setup_assistant.cpp
    src/share_policy.cpp
    src/icon_png.cpp
    src/shell_integration.cpp
    src/uri_list.cpp
    src/storage_move.cpp
    src/update_check.cpp
    src/vm_paths.cpp
    src/vm_toml.cpp
    src/webdav_server.cpp
    src/wsmd_routes.cpp
    src/wsmd_routes_instances.cpp
    src/wsmd_routes_interop.cpp
    src/wsmd_routes_storage.cpp
)
# P3 D1: the storage move hashes every byte of every VM disk twice; unoptimised, SHA-256 runs at
# about 36 MB/s, so a 32 GB disk took about 30 minutes of CPU per pass (measured). L-407: the import
# hashes each member as it is extracted (sha256.hpp).
set_source_files_properties(src/storage_move.cpp src/instance_archive.cpp PROPERTIES COMPILE_OPTIONS "-O2")
target_include_directories(quince-core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
)
target_link_libraries(quince-core PUBLIC wsm-core nlohmann_json wsm-proto Threads::Threads ZLIB::ZLIB)
# Every binary and test linking quince-core finds the staged asset tree (asset_dir()).
add_dependencies(quince-core quince-assets)

# P3 W0: the Wayland client pieces. Protocol code is generated from the installed wayland-protocols XML (no download).
find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND REQUIRED wayland-client wayland-cursor)
pkg_check_modules(XKB REQUIRED xkbcommon)   # P6 N2a: the host keymap (compose is in the same library)
pkg_check_modules(WL_PROTOCOLS_PKG REQUIRED "wayland-protocols>=1.32")
pkg_get_variable(WL_PROTOCOLS wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
set(_wl_gen "${CMAKE_CURRENT_BINARY_DIR}/generated/wayland")
file(MAKE_DIRECTORY "${_wl_gen}")
set(_wl_c)
foreach(_x IN ITEMS stable/xdg-shell/xdg-shell staging/xdg-activation/xdg-activation-v1 stable/viewporter/viewporter
        unstable/keyboard-shortcuts-inhibit/keyboard-shortcuts-inhibit-unstable-v1
        unstable/text-input/text-input-unstable-v3
        staging/fractional-scale/fractional-scale-v1)
    get_filename_component(_n "${_x}" NAME)
    if(NOT EXISTS "${WL_PROTOCOLS}/${_x}.xml")
        message(FATAL_ERROR "wayland-protocols is missing ${WL_PROTOCOLS}/${_x}.xml (install wayland-protocols >= 1.32)")
    endif()
    add_custom_command(OUTPUT "${_wl_gen}/${_n}-client-protocol.h" "${_wl_gen}/${_n}-protocol.c"
        COMMAND "${WAYLAND_SCANNER}" client-header "${WL_PROTOCOLS}/${_x}.xml" "${_wl_gen}/${_n}-client-protocol.h"
        COMMAND "${WAYLAND_SCANNER}" private-code "${WL_PROTOCOLS}/${_x}.xml" "${_wl_gen}/${_n}-protocol.c"
        DEPENDS "${WL_PROTOCOLS}/${_x}.xml" VERBATIM)
    list(APPEND _wl_c "${_wl_gen}/${_n}-protocol.c" "${_wl_gen}/${_n}-client-protocol.h")
endforeach()
# W7: the desktop route group drives the streamer, so it is built here, not in quince-core.
add_library(quince-wayland STATIC src/wayland_display.cpp src/wayland_host.cpp src/window_streamer.cpp src/wsmd_routes_desktop.cpp ${_wl_c})
target_include_directories(quince-wayland PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" "${_wl_gen}" ${WAYLAND_INCLUDE_DIRS} ${XKB_INCLUDE_DIRS})
target_link_libraries(quince-wayland PUBLIC quince-core ${WAYLAND_LIBRARIES} ${XKB_LIBRARIES})

# A5b: the headless daemon (systemd user unit below).
add_executable(quinced src/wsmd.cpp)
target_link_libraries(quinced PRIVATE quince-core quince-manager-logic quince-wayland)
install(TARGETS quinced)

# C4: the systemd user unit. The dev copy points at the build tree's quinced for verification only.
set(QUINCED_PATH "${CMAKE_INSTALL_PREFIX}/bin/quinced")
configure_file("${PROJECT_SOURCE_DIR}/packaging/systemd/quinced.service.in" "${CMAKE_BINARY_DIR}/quinced.service" @ONLY)
set(QUINCED_PATH "${CMAKE_BINARY_DIR}/bin/quinced")
configure_file("${PROJECT_SOURCE_DIR}/packaging/systemd/quinced.service.in" "${CMAKE_BINARY_DIR}/quinced-dev.service" @ONLY)
install(FILES "${CMAKE_BINARY_DIR}/quinced.service" DESTINATION lib/systemd/user)

# F3: the debug CLI.
add_executable(quince-debug src/wsm_cli.cpp)
set_target_properties(quince-debug PROPERTIES OUTPUT_NAME "quince-debug")   # = wsm::product::kCliExe
target_link_libraries(quince-debug PRIVATE quince-core)
install(TARGETS quince-debug)

# P3 L4: quince-launch, the target of every .desktop Exec (no display library).
add_executable(quince-launch src/wsm_app_launcher.cpp)
target_link_libraries(quince-launch PRIVATE quince-core)
install(TARGETS quince-launch)
