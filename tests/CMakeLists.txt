set(QUINCE_DEV_ROOT "$ENV{HOME}/Working_2/.quince-dev" CACHE PATH "Root for test temp, data, config, cache and runtime dirs")
foreach(_d tmp data config cache)
    file(MAKE_DIRECTORY "${QUINCE_DEV_ROOT}/${_d}")
endforeach()
file(MAKE_DIRECTORY "${QUINCE_DEV_ROOT}/run" "${QUINCE_DEV_ROOT}/home")
file(CHMOD "${QUINCE_DEV_ROOT}/run" "${QUINCE_DEV_ROOT}/home" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)

foreach(_t wsm_core_tests wsm_runtime_storage_tests)
    add_executable(${_t} ${_t}.cpp)
    target_link_libraries(${_t} PRIVATE quince-core)
    add_test(NAME ${_t} COMMAND ${_t})
endforeach()

add_executable(quince_test_sandbox_check quince_test_sandbox_check.cpp)
target_compile_definitions(quince_test_sandbox_check PRIVATE QUINCE_DEV_ROOT="${QUINCE_DEV_ROOT}")
add_test(NAME quince_test_sandbox_check COMMAND quince_test_sandbox_check)

add_executable(quince_nvidia_check_tests quince_nvidia_check_tests.cpp)
target_link_libraries(quince_nvidia_check_tests PRIVATE quince-core)
add_test(NAME quince_nvidia_check_tests COMMAND quince_nvidia_check_tests)

foreach(_t wsmac_host_proxy_tests wsmac_http_message_tests
        wsmac_port_forward_tests wsmac_app_quit_tests wsmac_bench_tests wsmac_sleep_ledger_tests
        wsmac_stream_dirty_tests wsmac_window_pixels_tests
        wsmac_keyboard_map_tests wsmac_product_tests wsmac_config_tests wsmac_gpu_choice_tests wsmac_macos_profile_tests
        wsmac_reims_args_tests wsmac_vm_paths_tests wsmac_vm_toml_tests
        wsm_qmp_inheritance_tests wsm_qmp_input_tests wsmac_api_router_tests wsmac_secret_tests
        wsmac_http_server_tests wsmac_api_client_tests
        wsmac_job_runner_tests wsmac_log_rotation_tests wsmac_guest_clock_tests wsmac_runtime_sockets_tests
        wsm_app_sync_tests wsmac_webdav_tests wsmac_app_registry_json_tests wsmac_lifecycle_tests
        wsmac_input_map_tests wsmac_storage_move_tests wsmac_update_check_tests)
    add_executable(${_t} ${_t}.cpp)
    target_link_libraries(${_t} PRIVATE quince-core)
    add_test(NAME ${_t} COMMAND ${_t})
endforeach()
target_link_libraries(wsmac_stream_dirty_tests PRIVATE quince-wayland)   # window_script (P5 D2)
target_include_directories(wsmac_bench_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/wsmac-bench/include")
target_compile_definitions(wsmac_window_pixels_tests PRIVATE WSM_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/window_pixels")
target_compile_definitions(wsm_app_sync_tests PRIVATE WSM_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/setup_assistant")
target_compile_definitions(wsmac_gpu_choice_tests PRIVATE WSM_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
target_compile_definitions(wsmac_vm_toml_tests PRIVATE WSMAC_VM_TOML_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/vm.toml")
target_compile_definitions(wsmac_input_map_tests PRIVATE WSM_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

add_executable(fake_reims_ctl fake_reims_ctl.cpp)
add_executable(wsmac_reims_runner_tests wsmac_reims_runner_tests.cpp)
target_link_libraries(wsmac_reims_runner_tests PRIVATE quince-core)
add_dependencies(wsmac_reims_runner_tests fake_reims_ctl)
add_test(NAME wsmac_reims_runner_tests COMMAND wsmac_reims_runner_tests $<TARGET_FILE:fake_reims_ctl>)

add_executable(wsmac_fake_ssh fake_ssh.cpp)
add_executable(wsm_child_process_tests wsm_child_process_tests.cpp)
target_link_libraries(wsm_child_process_tests PRIVATE quince-core)
target_compile_definitions(wsm_child_process_tests PRIVATE WSMAC_FAKE_SSH="$<TARGET_FILE:wsmac_fake_ssh>")
add_dependencies(wsm_child_process_tests wsmac_fake_ssh)
add_test(NAME wsm_child_process_tests COMMAND wsm_child_process_tests)
add_executable(wsmac_ssh_tests wsmac_ssh_tests.cpp)
target_link_libraries(wsmac_ssh_tests PRIVATE quince-core)
target_compile_definitions(wsmac_ssh_tests PRIVATE WSMAC_FAKE_SSH="$<TARGET_FILE:wsmac_fake_ssh>")
add_dependencies(wsmac_ssh_tests wsmac_fake_ssh)
add_test(NAME wsmac_ssh_tests COMMAND wsmac_ssh_tests)
# G1: the guest link, the share mount and the guest setup through the fake ssh.
# A6: the app library and installer (the installer through the fake ssh).
foreach(_t wsmac_guest_link_tests wsmac_guest_setup_tests wsmac_app_installer_tests)
    add_executable(${_t} ${_t}.cpp)
    target_link_libraries(${_t} PRIVATE quince-core)
    target_compile_definitions(${_t} PRIVATE WSMAC_FAKE_SSH="$<TARGET_FILE:wsmac_fake_ssh>")
    add_dependencies(${_t} wsmac_fake_ssh)
    add_test(NAME ${_t} COMMAND ${_t})
endforeach()
add_executable(wsmac_share_mount_tests wsmac_share_mount_tests.cpp)
target_link_libraries(wsmac_share_mount_tests PRIVATE quince-core)
add_test(NAME wsmac_share_mount_tests COMMAND wsmac_share_mount_tests)

find_program(QUINCE_TEST_BASH NAMES bash REQUIRED)
# C2: setup. fake_qemu_img stands in for qemu-img (info, convert, create, resize, check).
add_executable(fake_qemu_img fake_qemu_img.cpp)
# P4 A2: offline snapshots; the round trip spawns fake_qemu_img.
add_executable(wsmac_instance_snapshot_tests wsmac_instance_snapshot_tests.cpp)
target_link_libraries(wsmac_instance_snapshot_tests PRIVATE quince-core)
target_compile_definitions(wsmac_instance_snapshot_tests PRIVATE WSMAC_SNAPSHOT_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/qemu-img-snapshot-l.txt" WSMAC_FAKE_QEMU_IMG="$<TARGET_FILE:fake_qemu_img>")
add_dependencies(wsmac_instance_snapshot_tests fake_qemu_img)
add_test(NAME wsmac_instance_snapshot_tests COMMAND wsmac_instance_snapshot_tests)
# P4 A1: export, import, clone; GNU tar and sha256sum spawned without a shell, qemu-img info from fake_qemu_img.
add_executable(wsmac_instance_archive_tests wsmac_instance_archive_tests.cpp)
target_link_libraries(wsmac_instance_archive_tests PRIVATE quince-core)
target_compile_definitions(wsmac_instance_archive_tests PRIVATE WSMAC_FAKE_QEMU_IMG="$<TARGET_FILE:fake_qemu_img>")
add_dependencies(wsmac_instance_archive_tests fake_qemu_img)
add_test(NAME wsmac_instance_archive_tests COMMAND wsmac_instance_archive_tests)
# P4 X1: disk grow, memory and CPU changes; RuntimeHost::grow_disk runs fake_qemu_img, the start gate runs fake_reims_ctl.
add_executable(wsmac_resource_change_tests wsmac_resource_change_tests.cpp)
target_link_libraries(wsmac_resource_change_tests PRIVATE quince-core)
add_dependencies(wsmac_resource_change_tests fake_qemu_img fake_reims_ctl)
add_test(NAME wsmac_resource_change_tests COMMAND wsmac_resource_change_tests $<TARGET_FILE:fake_qemu_img> $<TARGET_FILE:fake_reims_ctl>)
add_executable(wsmac_recovery_robust_tests wsmac_recovery_robust_tests.cpp)
target_link_libraries(wsmac_recovery_robust_tests PRIVATE quince-core)
add_test(NAME wsmac_recovery_robust_tests COMMAND wsmac_recovery_robust_tests)
# K5: the create step runs the fake reims-ctl, which records its argv.
add_executable(wsmac_setup_payload_tests wsmac_setup_payload_tests.cpp)
target_link_libraries(wsmac_setup_payload_tests PRIVATE quince-core)
add_dependencies(wsmac_setup_payload_tests fake_reims_ctl)
add_test(NAME wsmac_setup_payload_tests COMMAND wsmac_setup_payload_tests $<TARGET_FILE:fake_reims_ctl>)
# A5a: the core route table on a temp root, with the fake reims-ctl.
add_executable(wsmac_wsmd_routes_tests wsmac_wsmd_routes_tests.cpp)
target_link_libraries(wsmac_wsmd_routes_tests PRIVATE quince-core)
add_dependencies(wsmac_wsmd_routes_tests fake_reims_ctl)
add_test(NAME wsmac_wsmd_routes_tests COMMAND wsmac_wsmd_routes_tests $<TARGET_FILE:fake_reims_ctl>)
# P4 R1: the instances route group, with fake_reims_ctl and fake_qemu_img.
add_executable(wsmac_wsmd_routes_instances_tests wsmac_wsmd_routes_instances_tests.cpp)
target_link_libraries(wsmac_wsmd_routes_instances_tests PRIVATE quince-core)
add_dependencies(wsmac_wsmd_routes_instances_tests fake_reims_ctl fake_qemu_img)
add_test(NAME wsmac_wsmd_routes_instances_tests COMMAND wsmac_wsmd_routes_instances_tests $<TARGET_FILE:fake_reims_ctl> $<TARGET_FILE:fake_qemu_img>)
target_compile_definitions(wsmac_recovery_robust_tests PRIVATE WSM_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/setup_assistant")
add_executable(wsm_recovery_script_tests wsm_recovery_script_tests.cpp)
target_link_libraries(wsm_recovery_script_tests PRIVATE quince-core)
add_test(NAME wsm_recovery_script_tests COMMAND wsm_recovery_script_tests "${QUINCE_TEST_BASH}")
target_compile_definitions(wsmac_guest_setup_tests PRIVATE WSMAC_AGENT_DIR="${PROJECT_SOURCE_DIR}/src/wsm-guest/agent"
    QUINCE_TEST_BASH="${QUINCE_TEST_BASH}" WSMAC_SETUP_TESTS="${CMAKE_CURRENT_SOURCE_DIR}/wsmac-guest-setup-tests.sh")
add_executable(wsmac_desktop_probe_tests wsmac_desktop_probe_tests.cpp)
target_link_libraries(wsmac_desktop_probe_tests PRIVATE quince-core)
add_test(NAME wsmac_desktop_probe_tests COMMAND wsmac_desktop_probe_tests "${QUINCE_TEST_BASH}")

set(_sh_registered porting-map-check-tests.sh quince-cleanup-tests.sh quince-asset-tree-tests.sh quince-icon-tests.sh quince-no-tool-joins-tests.sh
    wsmac-guest-setup-tests.sh quinced-unit-check.sh quinced-smoke-tests.sh quinced-display-libs.sh qemu-scripts-tests.sh)   # run by wsmac_guest_setup_tests
foreach(_s IN ITEMS
        "wsmac-boot-tests.sh|src/wsm-guest/agent/wsmac-boot.sh"
        "wsmac-grow-disk-tests.sh|src/wsm-guest/agent/wsm-grow-disk.sh"
        "wsmac-offline-setup-tests.sh|src/wsm-guest/provision/wsm-offline-setup.sh"
        "wsmac-pick-disk-tests.sh|src/wsm-guest/provision/wsm-pick-disk.sh"
        "wsm-stage-installer-tests.sh|src/wsm-guest/provision/wsm-stage-installer.sh"
        "wsmac-devtools-tests.sh|src/wsm-guest/agent/wsmac-devtools.sh"
        "wsmac-git-credential-tests.sh|src/wsm-guest/agent/git-credential-wsmac.sh"
        "wsmac-install-xcode-tests.sh|src/wsm-guest/agent/wsm-install.sh"
        "wsmac-sim-tests.sh|src/wsm-guest/agent/wsmac-sim.sh"
        "wsmac-interop-shim-tests.sh|src/wsm-guest/agent/wsmac-interop.sh")
    string(REPLACE "|" ";" _p "${_s}")
    list(GET _p 0 _test)
    list(APPEND _sh_registered ${_test})
    list(GET _p 1 _script)
    string(REGEX REPLACE "\\.sh$" "" _name "${_test}")
    string(REPLACE "-" "_" _name "${_name}")
    add_test(NAME ${_name} COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/${_test}" "${PROJECT_SOURCE_DIR}/${_script}")
endforeach()
add_test(NAME porting_map_check_tests COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/porting-map-check-tests.sh" "${PROJECT_SOURCE_DIR}/scripts/porting-map-check.sh")
add_test(NAME quince_cleanup_tests COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/quince-cleanup-tests.sh" "${PROJECT_SOURCE_DIR}/scripts/quince-cleanup.sh")
add_test(NAME quince_no_tool_joins COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/quince-no-tool-joins-tests.sh" "${PROJECT_SOURCE_DIR}")
add_test(NAME quince_asset_tree COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/quince-asset-tree-tests.sh"
    "${CMAKE_BINARY_DIR}/share/quince" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/asset-tree.txt")
add_test(NAME quince_icon_set COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/quince-icon-tests.sh" "${PROJECT_SOURCE_DIR}/assets/icons")

# C4: the unit files; the dev unit's ExecStart must be the built quinced (A5b).
add_test(NAME quinced_unit_check COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/quinced-unit-check.sh"
    "${CMAKE_BINARY_DIR}/quinced.service" "${CMAKE_BINARY_DIR}/quinced-dev.service" $<TARGET_FILE:quinced>)
# A5b: the daemon itself, sandboxed (own root, runtime dir and dev port).
# P8 merge: quinced links libwayland-client (P3 W0) but must still start with no display.
add_test(NAME quinced_smoke_tests COMMAND env -u WAYLAND_DISPLAY -u DISPLAY "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/quinced-smoke-tests.sh" $<TARGET_FILE:quinced>)
# F3: the debug CLI (usage, doctor line format).
add_test(NAME quince_debug_usage COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/quince-debug-tests.sh" $<TARGET_FILE:quince-debug>)
add_test(NAME qemu_scripts_syntax COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/qemu-scripts-tests.sh" "${PROJECT_SOURCE_DIR}")
add_test(NAME quince_packaging_patches COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/packaging-patches-tests.sh" "${PROJECT_SOURCE_DIR}")
add_test(NAME quince_packaging_notices COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/notices-tests.sh" "${PROJECT_SOURCE_DIR}")
add_test(NAME quince_packaging_qemu_gate COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/qemu-gate-tests.sh" "${PROJECT_SOURCE_DIR}")
add_test(NAME quince_packaging_apprun COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/appimage-apprun-tests.sh" "${PROJECT_SOURCE_DIR}")
add_test(NAME quince_packaging_verify_release COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/verify-release-tests.sh" "${PROJECT_SOURCE_DIR}"
    $<TARGET_FILE:wsmac> $<TARGET_FILE:quinced> $<TARGET_FILE:quince-debug>)
add_test(NAME quince_packaging_source_bundle COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/source-bundle-tests.sh" "${PROJECT_SOURCE_DIR}")
add_test(NAME quince_packaging_checklist COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/packaging-checklist-tests.sh" "${PROJECT_SOURCE_DIR}")
# A1: build-appimage.sh --dry-run on fake inputs (stub ldd/readelf/file), against the real staged share/quince.
add_test(NAME quince_packaging_appimage COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/appimage-build-tests.sh" "${PROJECT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/share/quince")
add_test(NAME quinced_display_libs COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/quinced-display-libs.sh" $<TARGET_FILE:quinced>)
# W0 (X-I5): lane a gets the session display, lanes b and c stay headless (stub systemd-run).
list(APPEND _sh_registered quince-t2-env-tests.sh)
add_test(NAME quince_t2_env_lanes COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/quince-t2-env-tests.sh" "${PROJECT_SOURCE_DIR}/tests/t2/quince-t2-env.sh")
list(APPEND _sh_registered quince-t2-lane-tests.sh)
add_test(NAME quince_t2_lane_tests COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/quince-t2-lane-tests.sh" "${PROJECT_SOURCE_DIR}/tests/t2/quince-t2-lane.sh" "${PROJECT_SOURCE_DIR}/tests/t2/quince-t2-env.sh")
# P5 K1: the disk-chain helper parses, and its dry run prints the exact qemu-img, probe and quince-bench lines.
add_test(NAME bench_disk_chain_syntax COMMAND "${QUINCE_TEST_BASH}" -n "${PROJECT_SOURCE_DIR}/scripts/bench-disk-chain.sh")
list(APPEND _sh_registered bench-disk-chain-tests.sh)
add_test(NAME bench_disk_chain_dry COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/bench-disk-chain-tests.sh" "${PROJECT_SOURCE_DIR}/scripts/bench-disk-chain.sh")
# W0: lazy Wayland display lookup.
add_executable(quince_wayland_display_tests quince_wayland_display_tests.cpp)
target_link_libraries(quince_wayland_display_tests PRIVATE quince-wayland)
add_test(NAME quince_wayland_display_tests COMMAND quince_wayland_display_tests)
# W1: WaylandHost pure parts, display loss over a socketpair peer, FakeSink lines (no compositor).
add_executable(quince_wayland_host_tests quince_wayland_host_tests.cpp)
target_link_libraries(quince_wayland_host_tests PRIVATE quince-wayland)
add_test(NAME quince_wayland_host_tests COMMAND quince_wayland_host_tests)
# P6 N2a: host keys to QEMU keys or text (text_route.hpp; valid_utf8 and xkbcommon come with quince-wayland).
add_executable(wsmac_text_route_tests wsmac_text_route_tests.cpp)
target_link_libraries(wsmac_text_route_tests PRIVATE quince-wayland)
add_test(NAME wsmac_text_route_tests COMMAND wsmac_text_route_tests)
# P6 N2b: the text channel (chunks, input hold, Command+V, helper script, watcher transient check).
add_executable(wsmac_text_channel_tests wsmac_text_channel_tests.cpp)
target_link_libraries(wsmac_text_channel_tests PRIVATE quince-wayland)
add_test(NAME wsmac_text_channel_tests COMMAND wsmac_text_channel_tests)
# W2: the window streamer against a FakeSink and fake VNC/QMP peers; spawns go to a counting stub.
add_executable(quince_window_streamer_tests quince_window_streamer_tests.cpp)
target_link_libraries(quince_window_streamer_tests PRIVATE quince-wayland)
add_test(NAME quince_window_streamer_tests COMMAND quince_window_streamer_tests)
# M1: the Manager's display-free logic (no GTK); the binary only for --version and its libraries.
add_executable(quince_manager_tests quince_manager_tests.cpp)
target_link_libraries(quince_manager_tests PRIVATE quince-manager-logic)
add_test(NAME quince_manager_tests COMMAND quince_manager_tests)
add_test(NAME quince_manager_version COMMAND "${QUINCE_TEST_BASH}" -c [=[out=$("$1" --version) && [ "$out" = "$2" ]]=]
    _ $<TARGET_FILE:quince-manager> "${QUINCE_VERSION}")
add_test(NAME quince_manager_links COMMAND "${QUINCE_TEST_BASH}" -c
    [[l=$(ldd "$1") && grep -q 'libwebkitgtk-6\.0' <<<"$l" && grep -q 'libadwaita-1' <<<"$l"]] _ $<TARGET_FILE:quince-manager>)

# W7: the desktop route group (lazy display, launch dedupe, the moved WSMac checks), with fake_reims_ctl.
add_executable(wsmac_wsmd_routes_desktop_tests wsmac_wsmd_routes_desktop_tests.cpp)
target_link_libraries(wsmac_wsmd_routes_desktop_tests PRIVATE quince-wayland)
add_dependencies(wsmac_wsmd_routes_desktop_tests fake_reims_ctl)
target_compile_definitions(wsmac_wsmd_routes_desktop_tests PRIVATE WSM_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
add_test(NAME wsmac_wsmd_routes_desktop_tests COMMAND wsmac_wsmd_routes_desktop_tests $<TARGET_FILE:fake_reims_ctl>)

# D2: the beta.1 USB filter, and the sysfs enumeration and reims-ctl usb arguments on a fake sysfs tree.
add_executable(wsmac_usb_filter_tests wsmac_usb_filter_tests.cpp)
target_link_libraries(wsmac_usb_filter_tests PRIVATE quince-core)
add_test(NAME wsmac_usb_filter_tests COMMAND wsmac_usb_filter_tests)
add_executable(quince_usb_sysfs_tests quince_usb_sysfs_tests.cpp)
target_link_libraries(quince_usb_sysfs_tests PRIVATE quince-core)
add_test(NAME quince_usb_sysfs_tests COMMAND quince_usb_sysfs_tests)

# W5: clipboard pure parts, caps, echo, the guest paste through wsmac_fake_ssh.
add_executable(quince_clipboard_tests quince_clipboard_tests.cpp)
target_link_libraries(quince_clipboard_tests PRIVATE quince-wayland)
target_compile_definitions(quince_clipboard_tests PRIVATE WSMAC_FAKE_SSH="$<TARGET_FILE:wsmac_fake_ssh>")
add_dependencies(quince_clipboard_tests wsmac_fake_ssh)
add_test(NAME quince_clipboard_tests COMMAND quince_clipboard_tests)
add_test(NAME quince_packaging_release_workflow COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/release-workflow-tests.sh" "${PROJECT_SOURCE_DIR}")

# C1: host <-> guest path mapping, C++ and the guest quincepath tool against one vector table.
add_executable(wsmac_paths_tests wsmac_paths_tests.cpp)
target_link_libraries(wsmac_paths_tests PRIVATE quince-core)
target_compile_definitions(wsmac_paths_tests PRIVATE WSMAC_PATHS_VECTORS="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/wsmac_paths_vectors.tsv"
    WSMAC_SHARES_TABLE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/wsmac_shares.tsv")
add_test(NAME wsmac_paths_tests COMMAND wsmac_paths_tests)
list(APPEND _sh_registered wsmacpath-tests.sh quince-debug-tests.sh)
list(APPEND _sh_registered packaging-patches-tests.sh notices-tests.sh qemu-gate-tests.sh appimage-apprun-tests.sh verify-release-tests.sh packaging-checklist-tests.sh appimage-build-tests.sh source-bundle-tests.sh)
list(APPEND _sh_registered release-workflow-tests.sh)
add_test(NAME wsmacpath_tests COMMAND "${QUINCE_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/wsmacpath-tests.sh"
    "${PROJECT_SOURCE_DIR}/src/wsm-guest/agent/wsmacpath.sh" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/wsmac_paths_vectors.tsv"
    "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/wsmac_shares.tsv")

find_program(QUINCE_TEST_NODE NAMES node)
if(QUINCE_TEST_NODE)
    foreach(_j IN ITEMS setup_install:setup.js quit_notice:app.js settings:app.js setup_access:setup.js
            settings_nav:app.js settings_sync:app.js settings_pages:app.js linux_wording:app.js contrast:styles.css
            settings_keyboard:app.js version_badge:app.js ssh_page:app.js instances:app.js new_instance:app.js library_menu:app.js a11y:styles.css theme_tokens:styles.css update_bar:app.js)
        string(REPLACE ":" ";" _p "${_j}")
        list(GET _p 0 _n)
        list(GET _p 1 _f)
        add_test(NAME js_${_n}_tests COMMAND "${QUINCE_TEST_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/js/${_n}_test.js" "${PROJECT_SOURCE_DIR}/src/wsm-manager/${_f}")
    endforeach()
else()
    message(WARNING "node not found: the Manager JS tests are not registered")
endif()

# A2: quince argument parsing and control verbs (the control tests serve the API in-process).
foreach(_t wsmac_cli_args_tests wsmac_cli_control_tests)
    add_executable(${_t} ${_t}.cpp)
    target_link_libraries(${_t} PRIVATE wsmac-cli-lib quince-core)
    add_test(NAME ${_t} COMMAND ${_t})
endforeach()
# B1: the guest command wrapper (argv[1]: bash for the pipe-watchdog case).
add_executable(wsmac_remote_command_tests wsmac_remote_command_tests.cpp)
target_link_libraries(wsmac_remote_command_tests PRIVATE wsmac-cli-lib quince-core)
add_test(NAME wsmac_remote_command_tests COMMAND wsmac_remote_command_tests "${QUINCE_TEST_BASH}")
# B2: the session runner over the fake ssh (signals, exit codes, hard kill).
add_executable(wsmac_session_tests wsmac_session_tests.cpp)
target_link_libraries(wsmac_session_tests PRIVATE wsmac-cli-lib quince-core)
target_compile_definitions(wsmac_session_tests PRIVATE WSMAC_FAKE_SSH="$<TARGET_FILE:wsmac_fake_ssh>")
add_dependencies(wsmac_session_tests wsmac_fake_ssh)
add_test(NAME wsmac_session_tests COMMAND wsmac_session_tests)
# C3: the guest working folder (realpath against the share roots).
add_executable(wsmac_cwd_tests wsmac_cwd_tests.cpp)
target_link_libraries(wsmac_cwd_tests PRIVATE wsmac-cli-lib quince-core)
add_test(NAME wsmac_cwd_tests COMMAND wsmac_cwd_tests)
# D3: QUINCEENV.
add_executable(wsmac_env_tests wsmac_env_tests.cpp)
target_link_libraries(wsmac_env_tests PRIVATE wsmac-cli-lib quince-core)
add_test(NAME wsmac_env_tests COMMAND wsmac_env_tests)

# F2: --integrate (ssh Include block, desktop launcher) and the --ssh-proxy relay, under $TMPDIR only.
add_executable(wsmac_integrate_tests wsmac_integrate_tests.cpp)
target_link_libraries(wsmac_integrate_tests PRIVATE wsmac-cli-lib quince-core)
add_test(NAME wsmac_integrate_tests COMMAND wsmac_integrate_tests)

# P3 L1: .desktop launchers (also holds the ported wsmac_bundle_id checks).
add_executable(quince_desktop_entry_tests quince_desktop_entry_tests.cpp)
target_link_libraries(quince_desktop_entry_tests PRIVATE quince-core)
add_test(NAME quince_desktop_entry_tests COMMAND quince_desktop_entry_tests)
# P3 L3: document types from Info.plist as MimeType= entries.
add_executable(quince_doc_types_tests quince_doc_types_tests.cpp)
target_link_libraries(quince_doc_types_tests PRIVATE quince-core)
add_test(NAME quince_doc_types_tests COMMAND quince_doc_types_tests)

# P3 L4: quince-launch (args, GVariant quoting, notify argv, run_launcher against a fake quinced and fake notifier).
add_executable(quince_app_launcher_tests quince_app_launcher_tests.cpp ${PROJECT_SOURCE_DIR}/src/wsm-runtime/src/wsm_app_launcher.cpp)
target_compile_definitions(quince_app_launcher_tests PRIVATE QUINCE_LAUNCH_NO_MAIN)
target_link_libraries(quince_app_launcher_tests PRIVATE quince-core)
add_test(NAME quince_app_launcher_tests COMMAND quince_app_launcher_tests)
add_test(NAME quince_launch_links COMMAND "${QUINCE_TEST_BASH}" -c
    [[l=$(ldd "$1") && ! grep -Eqi 'wayland|libX11|libgtk|libxcb' <<<"$l"]] _ $<TARGET_FILE:quince-launch>)

# P3 L2: guest app icons, validated and rebuilt (PNGs built with zlib in the test).
add_executable(quince_icon_png_tests quince_icon_png_tests.cpp)
target_link_libraries(quince_icon_png_tests PRIVATE quince-core ZLIB::ZLIB)
add_test(NAME quince_icon_png_tests COMMAND quince_icon_png_tests)
# D1: guest-to-Linux interop (plan, launch argv) and its routes; the host git credential run (R1).
foreach(_t wsmac_interop_tests wsmac_wsmd_routes_interop_tests wsmac_git_credential_tests)
    add_executable(${_t} ${_t}.cpp)
    target_link_libraries(${_t} PRIVATE quince-core)
endforeach()
add_test(NAME wsmac_interop_tests COMMAND wsmac_interop_tests)
add_test(NAME wsmac_wsmd_routes_interop_tests COMMAND wsmac_wsmd_routes_interop_tests)
# wsmac-git-credential-tests.sh has the name wsmac_git_credential_tests (the guest helper).
add_test(NAME wsmac_git_credential_host_tests COMMAND wsmac_git_credential_tests)
# E2: the port forwarder (sleep children in place of ssh, the watcher fed through a pipe).
add_executable(wsmac_port_forwarder_tests wsmac_port_forwarder_tests.cpp)
target_link_libraries(wsmac_port_forwarder_tests PRIVATE quince-core)
add_test(NAME wsmac_port_forwarder_tests COMMAND wsmac_port_forwarder_tests)
add_executable(wsmac_port_rules_tests wsmac_port_rules_tests.cpp)
target_link_libraries(wsmac_port_rules_tests PRIVATE quince-core)
add_test(NAME wsmac_port_rules_tests COMMAND wsmac_port_rules_tests)
# X2: the developer tools stdin, result parsing and the MacPorts pin (wsmac-devtools-tests.sh has the name wsmac_devtools_tests).
add_executable(wsmac_devtools_tests wsmac_devtools_tests.cpp)
target_link_libraries(wsmac_devtools_tests PRIVATE quince-core)
add_test(NAME wsmac_devtools_host_tests COMMAND wsmac_devtools_tests)

# X1: keychain stdin, the fake ssh, and wsmac-keychain.sh under /bin/sh (wsmac-keychain-tests.sh).
add_executable(wsmac_keychain_tests wsmac_keychain_tests.cpp)
target_link_libraries(wsmac_keychain_tests PRIVATE quince-core)
target_compile_definitions(wsmac_keychain_tests PRIVATE WSMAC_FAKE_SSH="$<TARGET_FILE:wsmac_fake_ssh>" WSMAC_TEST_SH="/bin/sh"
    WSMAC_KEYCHAIN_SCRIPT="${PROJECT_SOURCE_DIR}/src/wsm-guest/agent/wsmac-keychain.sh" WSMAC_KEYCHAIN_TESTS="${CMAKE_CURRENT_SOURCE_DIR}/wsmac-keychain-tests.sh")
add_dependencies(wsmac_keychain_tests wsmac_fake_ssh)
add_test(NAME wsmac_keychain_tests COMMAND wsmac_keychain_tests)
list(APPEND _sh_registered wsmac-keychain-tests.sh)

# The storage move's crash harness (beta.1 L-321, P3 D1): a manual T2 tool, not a CTest test.
add_executable(storage_move_t2 EXCLUDE_FROM_ALL t2/storage_move_t2.cpp)
target_link_libraries(storage_move_t2 PRIVATE quince-core)

# Test sources not registered yet (P1-P4). Each task removes its tests here in the commit that registers them.
set(QUINCE_TESTS_NOT_PORTED
)

# Every test source is registered above or listed in QUINCE_TESTS_NOT_PORTED, never both.
get_directory_property(_all_tests TESTS)
file(GLOB _sources RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/wsm_*_tests.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/wsmac_*_tests.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/quince_*_tests.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/*-tests.sh")
foreach(_f IN LISTS _sources)
    set(_registered FALSE)
    if(_f MATCHES "\\.cpp$")
        string(REGEX REPLACE "\\.cpp$" "" _n "${_f}")
        if(TARGET ${_n})   # not the test name: wsmac-git-credential-tests.sh registers wsmac_git_credential_tests
            set(_registered TRUE)
        endif()
    else()
        if(_f IN_LIST _sh_registered)   # a test's COMMAND is not readable, so the .sh registrations are recorded
            set(_registered TRUE)
        endif()
    endif()
    if(_f IN_LIST QUINCE_TESTS_NOT_PORTED)
        if(_registered)
            message(FATAL_ERROR "tests/${_f} is registered: remove it from QUINCE_TESTS_NOT_PORTED")
        endif()
    elseif(NOT _registered)
        message(FATAL_ERROR "tests/${_f} is neither a registered test nor in QUINCE_TESTS_NOT_PORTED")
    endif()
endforeach()

# One call: every test above gets the sandbox env.
set_tests_properties(${_all_tests} PROPERTIES ENVIRONMENT
    "TMPDIR=${QUINCE_DEV_ROOT}/tmp;XDG_DATA_HOME=${QUINCE_DEV_ROOT}/data;XDG_CONFIG_HOME=${QUINCE_DEV_ROOT}/config;XDG_CACHE_HOME=${QUINCE_DEV_ROOT}/cache;XDG_RUNTIME_DIR=${QUINCE_DEV_ROOT}/run;HOME=${QUINCE_DEV_ROOT}/home"
    ENVIRONMENT_MODIFICATION "QUINCE_ROOT=unset:;WAYLAND_DISPLAY=unset:;DISPLAY=unset:")
