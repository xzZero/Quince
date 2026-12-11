add_executable(wsm_core_tests wsm_core_tests.cpp)
target_link_libraries(wsm_core_tests PRIVATE
    wsm-core
    wsm-compositor
    wsm-appman
)
add_test(NAME wsm_core_tests COMMAND wsm_core_tests)

add_executable(wsm_app_sync_tests wsm_app_sync_tests.cpp)
target_link_libraries(wsm_app_sync_tests PRIVATE wsm-appman)
target_compile_definitions(wsm_app_sync_tests PRIVATE WSM_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/setup_assistant")
add_test(NAME wsm_app_sync_tests COMMAND wsm_app_sync_tests)

add_executable(wsm_qmp_input_tests wsm_qmp_input_tests.cpp)
add_executable(wsm_child_process_tests wsm_child_process_tests.cpp)
target_link_libraries(wsm_child_process_tests PRIVATE wsm-appman)
add_test(NAME wsm_child_process_tests COMMAND wsm_child_process_tests)
target_link_libraries(wsm_qmp_input_tests PRIVATE wsm-core)
add_test(NAME wsm_qmp_input_tests COMMAND wsm_qmp_input_tests)

add_executable(wsm_fullscreen_tests wsm_fullscreen_tests.cpp)
target_link_libraries(wsm_fullscreen_tests PRIVATE wsm-compositor)
add_test(NAME wsm_fullscreen_tests COMMAND wsm_fullscreen_tests)

add_executable(wsm_qmp_inheritance_tests wsm_qmp_inheritance_tests.cpp)
target_link_libraries(wsm_qmp_inheritance_tests PRIVATE wsm-core)
add_test(NAME wsm_qmp_inheritance_tests COMMAND wsm_qmp_inheritance_tests)

add_executable(wsm_runtime_storage_tests wsm_runtime_storage_tests.cpp)
target_link_libraries(wsm_runtime_storage_tests PRIVATE wsm-appman)
add_test(NAME wsm_runtime_storage_tests COMMAND wsm_runtime_storage_tests)

# Bundled MSYS2 bash if present, else Git for Windows' bash found through PATH or its default
# folder (L-201: find_test_bash.cmake). -DWSM_TEST_BASH=<bash.exe> overrides the search.
include("${CMAKE_CURRENT_SOURCE_DIR}/find_test_bash.cmake")
if(NOT WSM_TEST_BASH)
    wsm_find_test_bash(_wsm_bash "${PROJECT_SOURCE_DIR}")
    set(WSM_TEST_BASH "${_wsm_bash}" CACHE FILEPATH "bash for the shell tests" FORCE)
endif()
# The path goes into C++ string literals (WSMAC_TEST_BASH=L"..."), where a backslash from
# -DWSM_TEST_BASH=F:\Program Files\... would be an escape: use forward slashes.
file(TO_CMAKE_PATH "${WSM_TEST_BASH}" WSM_TEST_BASH)
# A missing bash fails configure instead of silently dropping the shell tests (L-201).
option(WSM_REQUIRE_BASH_TESTS "Fail configure when no bash is found for the bash tests" ON)
if(WSM_REQUIRE_BASH_TESTS AND NOT WSM_TEST_BASH)
    message(FATAL_ERROR "No bash was found for the shell tests. Install Git for Windows, or set "
                        "-DWSM_TEST_BASH=<path to bash.exe>, or build without them: -DWSM_REQUIRE_BASH_TESTS=OFF")
endif()
add_test(NAME wsmac_find_test_bash_tests COMMAND "${CMAKE_COMMAND}" "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/find-test-bash-work"
         -P "${CMAKE_CURRENT_SOURCE_DIR}/find-test-bash-tests.cmake")
if(WSM_TEST_BASH)
    add_executable(wsm_recovery_script_tests wsm_recovery_script_tests.cpp)
    target_link_libraries(wsm_recovery_script_tests PRIVATE wsm-appman)
    add_test(NAME wsm_recovery_script_tests COMMAND wsm_recovery_script_tests "${WSM_TEST_BASH}")
    # The login-window restart only after a logout, never during a slow first automatic login.
    add_executable(wsmac_desktop_probe_tests wsmac_desktop_probe_tests.cpp)
    target_link_libraries(wsmac_desktop_probe_tests PRIVATE wsm-appman)
    add_test(NAME wsmac_desktop_probe_tests COMMAND wsmac_desktop_probe_tests "${WSM_TEST_BASH}")
    # P3 R2 (TD-18): the erase target is the one disk of the VM's exact size.
    add_test(NAME wsmac_pick_disk_tests COMMAND "${WSM_TEST_BASH}"
        "${CMAKE_CURRENT_SOURCE_DIR}/wsmac-pick-disk-tests.sh"
        "${PROJECT_SOURCE_DIR}/src/wsm-guest/provision/wsm-pick-disk.sh")
    # Dynamic resources D2: the APFS grow after a disk grow names only the system's disk.
    add_test(NAME wsmac_grow_disk_tests COMMAND "${WSM_TEST_BASH}"
        "${CMAKE_CURRENT_SOURCE_DIR}/wsmac-grow-disk-tests.sh"
        "${PROJECT_SOURCE_DIR}/src/wsm-guest/agent/wsm-grow-disk.sh")
    # L-320: a repair sets the existing account's password (an import has its source's).
    add_test(NAME wsmac_offline_setup_tests COMMAND "${WSM_TEST_BASH}"
        "${CMAKE_CURRENT_SOURCE_DIR}/wsmac-offline-setup-tests.sh"
        "${PROJECT_SOURCE_DIR}/src/wsm-guest/provision/wsm-offline-setup.sh")
    add_test(NAME wsm_stage_installer_tests COMMAND "${WSM_TEST_BASH}"
        "${CMAKE_CURRENT_SOURCE_DIR}/wsm-stage-installer-tests.sh"
        "${PROJECT_SOURCE_DIR}/src/wsm-guest/provision/wsm-stage-installer.sh")
endif()

add_executable(wsmac_product_tests wsmac_product_tests.cpp)
target_link_libraries(wsmac_product_tests PRIVATE wsm-appman)
target_compile_definitions(wsmac_product_tests PRIVATE WSM_TEST_VERSION_LABEL="${WSM_VERSION_LABEL}")
add_test(NAME wsmac_product_tests COMMAND wsmac_product_tests)

add_test(NAME fork_hygiene_check
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/fork_hygiene_check.ps1")

# Packaging safety (L-13, GPL source bundle); the script lives with the packaging it checks.
add_test(NAME wsmac_packaging_tests
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${PROJECT_SOURCE_DIR}/packaging/tests/packaging-tests.ps1")

# P3 I3: the instance rule (no wsmac-default or runtime-ready.json literal in src outside
# product.hpp and vm_paths.*) fails on a fixture tree that breaks it and passes on one that does not.
add_test(NAME fork_hygiene_instance_rule_bad
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/fork_hygiene_check.ps1"
    -Root "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/hygiene-instance/bad")
set_tests_properties(fork_hygiene_instance_rule_bad PROPERTIES PASS_REGULAR_EXPRESSION "2 WSM identifier")
add_test(NAME fork_hygiene_instance_rule_allowed
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/fork_hygiene_check.ps1"
    -Root "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/hygiene-instance/allowed")
# Owner 2026-12-10: a root *.md naming WSM's author as a contact (the @ handle) fails; the upstream credit
# (author name without @, link to the upstream repository) passes.
add_test(NAME fork_hygiene_md_contact_bad
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/fork_hygiene_check.ps1"
    -Root "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/hygiene-md/bad")
set_tests_properties(fork_hygiene_md_contact_bad PROPERTIES PASS_REGULAR_EXPRESSION "1 WSM identifier")
# A docs *.md holding a BEL (an escape-processed \a in a Windows path) fails.
add_test(NAME fork_hygiene_docs_control_bad
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/fork_hygiene_check.ps1"
    -Root "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/hygiene-docs/bad")
set_tests_properties(fork_hygiene_docs_control_bad PROPERTIES PASS_REGULAR_EXPRESSION "STATUS.md:4: control character 0x07[\r\n]+fork_hygiene_check: 1 WSM identifier")
# GI1: DEL and the C1 controls (U+0080-U+009F) fail too, and so does a docs *.md that is not
# UTF-8; non-ASCII UTF-8 text (its bytes 0x80-0x9F are inside multibyte sequences) passes.
add_test(NAME fork_hygiene_docs_control_del
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/fork_hygiene_check.ps1"
    -Root "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/hygiene-docs/del")
set_tests_properties(fork_hygiene_docs_control_del PROPERTIES PASS_REGULAR_EXPRESSION "STATUS.md:4: control character 0x7F[\r\n]+fork_hygiene_check: 1 WSM identifier")
add_test(NAME fork_hygiene_docs_control_c1
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/fork_hygiene_check.ps1"
    -Root "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/hygiene-docs/c1")
set_tests_properties(fork_hygiene_docs_control_c1 PROPERTIES PASS_REGULAR_EXPRESSION "STATUS.md:4: control character 0x85[\r\n]+fork_hygiene_check: 1 WSM identifier")
add_test(NAME fork_hygiene_docs_not_utf8
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/fork_hygiene_check.ps1"
    -Root "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/hygiene-docs/notutf8")
set_tests_properties(fork_hygiene_docs_not_utf8 PROPERTIES PASS_REGULAR_EXPRESSION "STATUS.md: not valid UTF-8[\r\n]+fork_hygiene_check: 1 WSM identifier")
add_test(NAME fork_hygiene_docs_utf8_allowed
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/fork_hygiene_check.ps1"
    -Root "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/hygiene-docs/utf8")
add_test(NAME fork_hygiene_md_contact_allowed
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/fork_hygiene_check.ps1"
    -Root "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/hygiene-md/allowed")

# P3 B1: the native build's pins agree with reims_contract.hpp; a bad pins file is refused.
add_test(NAME reims_pins_check
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/reims_pins_check.ps1")
add_test(NAME reims_pins_check_refuses_bad
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/reims_pins_check.ps1"
    -Env "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/reims-pins/bad.env")
set_tests_properties(reims_pins_check_refuses_bad PROPERTIES PASS_REGULAR_EXPRESSION "REIMS_REV .* differs from kReimsRev")

# Alpha checklist: the downloaded-release checker passes a good fake release and fails each broken one.
add_test(NAME wsmac_verify_release_tests
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${PROJECT_SOURCE_DIR}/packaging/tests/verify-release-tests.ps1")
# A2-7 L3: verify-release.ps1 reads the version from wsmac.exe's ProductVersion, so the build sets it:
# the full release version (WSM_VERSION_LABEL) as text, and project(VERSION) as the numeric file version.
add_test(NAME wsmac_cli_product_version
    COMMAND powershell -NoProfile -Command
    "$i = (Get-Item -LiteralPath '$<TARGET_FILE:wsmac>').VersionInfo; $n = '{0}.{1}.{2}' -f $i.FileMajorPart, $i.FileMinorPart, $i.FileBuildPart; if ($i.ProductVersion -ne '${WSM_VERSION_LABEL}' -or $n -ne '${PROJECT_VERSION}' -or $i.FilePrivatePart -ne 0) { Write-Host \"ProductVersion '$($i.ProductVersion)', file version $n.$($i.FilePrivatePart), expected '${WSM_VERSION_LABEL}' and ${PROJECT_VERSION}.0\"; exit 1 }")

# P3 M3.6-F G2: the QEMU ship gate refuses an unpatched or unpinned QEMU.
add_test(NAME wsmac_qemu_gate_tests
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${PROJECT_SOURCE_DIR}/packaging/tests/qemu-gate-tests.ps1")

# A2-14: packaging/release-local.ps1 mirrors every release.yml step and pinned input.
add_test(NAME wsmac_release_drift_tests
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${PROJECT_SOURCE_DIR}/packaging/tests/release-drift-tests.ps1")

add_executable(wsmac_remote_command_tests wsmac_remote_command_tests.cpp)
target_link_libraries(wsmac_remote_command_tests PRIVATE wsmac-cli-lib)
if(WSM_TEST_BASH)
    add_test(NAME wsmac_remote_command_tests COMMAND wsmac_remote_command_tests "${WSM_TEST_BASH}")
else()
    add_test(NAME wsmac_remote_command_tests COMMAND wsmac_remote_command_tests)
endif()

add_executable(wsmac_port_forward_tests wsmac_port_forward_tests.cpp)
target_include_directories(wsmac_port_forward_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/wsm-runtime/include")
add_test(NAME wsmac_port_forward_tests COMMAND wsmac_port_forward_tests)

add_executable(wsmac_paths_tests wsmac_paths_tests.cpp)
target_include_directories(wsmac_paths_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/wsm-runtime/include")
target_compile_definitions(wsmac_paths_tests PRIVATE WSMAC_PATHS_VECTORS="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/wsmac_paths_vectors.tsv"
    WSMAC_SHARES_TABLE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/wsmac_shares.tsv")
target_link_libraries(wsmac_paths_tests PRIVATE wsm-appman)
add_test(NAME wsmac_paths_tests COMMAND wsmac_paths_tests)
if(WSM_TEST_BASH)
    add_test(NAME wsmacpath_tests COMMAND "${WSM_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/wsmacpath-tests.sh"
        "${PROJECT_SOURCE_DIR}/src/wsm-guest/agent/wsmacpath.sh"
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/wsmac_paths_vectors.tsv"
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/wsmac_shares.tsv")
endif()

add_executable(wsmac_config_tests wsmac_config_tests.cpp)
target_include_directories(wsmac_config_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/src/wsm-core/include" "${PROJECT_SOURCE_DIR}/src/wsm-runtime/include")
add_test(NAME wsmac_config_tests COMMAND wsmac_config_tests)
add_executable(wsmac_host_proxy_tests wsmac_host_proxy_tests.cpp)
target_include_directories(wsmac_host_proxy_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/wsm-runtime/include")
add_test(NAME wsmac_host_proxy_tests COMMAND wsmac_host_proxy_tests)
if(WSM_TEST_BASH)
    add_test(NAME wsmac_boot_tests COMMAND "${WSM_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/wsmac-boot-tests.sh"
        "${PROJECT_SOURCE_DIR}/src/wsm-guest/agent/wsmac-boot.sh")
    add_test(NAME wsmac_sim_tests COMMAND "${WSM_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/wsmac-sim-tests.sh"
        "${PROJECT_SOURCE_DIR}/src/wsm-guest/agent/wsmac-sim.sh")
endif()

add_executable(wsmac_http_message_tests wsmac_http_message_tests.cpp)
target_link_libraries(wsmac_http_message_tests PRIVATE wsm-appman)
add_test(NAME wsmac_http_message_tests COMMAND wsmac_http_message_tests)

add_executable(wsmac_api_router_tests wsmac_api_router_tests.cpp)
target_link_libraries(wsmac_api_router_tests PRIVATE wsm-appman)
add_test(NAME wsmac_api_router_tests COMMAND wsmac_api_router_tests)

add_executable(wsmac_secret_tests wsmac_secret_tests.cpp)
target_link_libraries(wsmac_secret_tests PRIVATE wsm-appman)
add_test(NAME wsmac_secret_tests COMMAND wsmac_secret_tests)

add_executable(wsmac_http_server_tests wsmac_http_server_tests.cpp)
target_link_libraries(wsmac_http_server_tests PRIVATE wsm-appman)
add_test(NAME wsmac_http_server_tests COMMAND wsmac_http_server_tests)

add_executable(wsmac_wsmd_routes_tests wsmac_wsmd_routes_tests.cpp)
target_link_libraries(wsmac_wsmd_routes_tests PRIVATE wsm-appman)
add_dependencies(wsmac_wsmd_routes_tests fake_reims_ctl)
add_test(NAME wsmac_wsmd_routes_tests COMMAND wsmac_wsmd_routes_tests $<TARGET_FILE:fake_reims_ctl>)

add_executable(fake_reims_ctl fake_reims_ctl.cpp)
add_executable(wsmac_reims_runner_tests wsmac_reims_runner_tests.cpp)
target_link_libraries(wsmac_reims_runner_tests PRIVATE wsm-appman)
add_dependencies(wsmac_reims_runner_tests fake_reims_ctl)
add_test(NAME wsmac_reims_runner_tests COMMAND wsmac_reims_runner_tests $<TARGET_FILE:fake_reims_ctl>)

add_executable(wsmac_api_client_tests wsmac_api_client_tests.cpp)
target_link_libraries(wsmac_api_client_tests PRIVATE wsm-appman)
add_test(NAME wsmac_api_client_tests COMMAND wsmac_api_client_tests)

add_executable(wsmac_cli_args_tests wsmac_cli_args_tests.cpp)
target_link_libraries(wsmac_cli_args_tests PRIVATE wsmac-cli-lib)
add_test(NAME wsmac_cli_args_tests COMMAND wsmac_cli_args_tests)

add_executable(wsmac_cli_control_tests wsmac_cli_control_tests.cpp)
target_link_libraries(wsmac_cli_control_tests PRIVATE wsmac-cli-lib wsm-appman)
add_test(NAME wsmac_cli_control_tests COMMAND wsmac_cli_control_tests)

add_executable(wsmac_fake_ssh fake_ssh.cpp)
add_executable(wsmac_session_tests wsmac_session_tests.cpp)
target_link_libraries(wsmac_session_tests PRIVATE wsmac-cli-lib)
target_compile_definitions(wsmac_session_tests PRIVATE WSMAC_FAKE_SSH="$<TARGET_FILE:wsmac_fake_ssh>")
add_dependencies(wsmac_session_tests wsmac_fake_ssh)
add_test(NAME wsmac_session_tests COMMAND wsmac_session_tests)

add_executable(wsmac_interop_tests wsmac_interop_tests.cpp)
target_link_libraries(wsmac_interop_tests PRIVATE wsm-appman)
add_test(NAME wsmac_interop_tests COMMAND wsmac_interop_tests)
if(WSM_TEST_BASH)   # Git for Windows: Authenticode-signed, not by Microsoft
    target_compile_definitions(wsmac_interop_tests PRIVATE WSMAC_OTHER_SIGNED=L"${WSM_TEST_BASH}")
endif()

if(WSM_TEST_BASH)
    add_test(NAME wsmac_interop_shim_tests COMMAND "${WSM_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/wsmac-interop-shim-tests.sh"
        "${PROJECT_SOURCE_DIR}/src/wsm-guest/agent/wsmac-interop.sh")
    add_test(NAME wsmac_git_credential_helper_tests COMMAND "${WSM_TEST_BASH}"   # P4 E3
        "${CMAKE_CURRENT_SOURCE_DIR}/wsmac-git-credential-tests.sh"
        "${PROJECT_SOURCE_DIR}/src/wsm-guest/agent/git-credential-wsmac.sh")
endif()

add_executable(wsmac_env_tests wsmac_env_tests.cpp)
target_link_libraries(wsmac_env_tests PRIVATE wsmac-cli-lib)
add_test(NAME wsmac_env_tests COMMAND wsmac_env_tests)

add_executable(wsmac_port_forwarder_tests wsmac_port_forwarder_tests.cpp)
target_link_libraries(wsmac_port_forwarder_tests PRIVATE wsm-appman)
target_compile_definitions(wsmac_port_forwarder_tests PRIVATE WSMAC_FAKE_SSH=L"$<TARGET_FILE:wsmac_fake_ssh>")
add_dependencies(wsmac_port_forwarder_tests wsmac_fake_ssh)
add_test(NAME wsmac_port_forwarder_tests COMMAND wsmac_port_forwarder_tests)
# B-5: manual port rules (HMP lines, checks, the per-QEMU sync, the UDP probe).
add_executable(wsmac_port_rules_tests wsmac_port_rules_tests.cpp)
target_link_libraries(wsmac_port_rules_tests PRIVATE wsm-appman)
add_test(NAME wsmac_port_rules_tests COMMAND wsmac_port_rules_tests)

add_executable(wsmac_guest_setup_tests wsmac_guest_setup_tests.cpp)
target_link_libraries(wsmac_guest_setup_tests PRIVATE wsm-appman)
target_compile_definitions(wsmac_guest_setup_tests PRIVATE WSMAC_FAKE_SSH=L"$<TARGET_FILE:wsmac_fake_ssh>"
    WSMAC_AGENT_DIR=L"${PROJECT_SOURCE_DIR}/src/wsm-guest/agent"
    WSMAC_SETUP_TESTS=L"${CMAKE_CURRENT_SOURCE_DIR}/wsmac-guest-setup-tests.sh")
if(WSM_TEST_BASH)
    target_compile_definitions(wsmac_guest_setup_tests PRIVATE WSMAC_TEST_BASH=L"${WSM_TEST_BASH}")
endif()
add_dependencies(wsmac_guest_setup_tests wsmac_fake_ssh)
add_test(NAME wsmac_guest_setup_tests COMMAND wsmac_guest_setup_tests)

if(WSM_TEST_BASH)   # P4 D1
    add_test(NAME wsmac_devtools_tests COMMAND "${WSM_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/wsmac-devtools-tests.sh"
        "${PROJECT_SOURCE_DIR}/src/wsm-guest/agent/wsmac-devtools.sh")
endif()

if(WSM_TEST_BASH)   # P4 X1
    add_test(NAME wsmac_install_xcode_tests COMMAND "${WSM_TEST_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/wsmac-install-xcode-tests.sh"
        "${PROJECT_SOURCE_DIR}/src/wsm-guest/agent/wsm-install.sh")
endif()

add_executable(wsmac_integrate_tests wsmac_integrate_tests.cpp)
target_link_libraries(wsmac_integrate_tests PRIVATE wsmac-cli-lib wsm-appman)
add_test(NAME wsmac_integrate_tests COMMAND wsmac_integrate_tests)

add_executable(wsmac_share_mount_tests wsmac_share_mount_tests.cpp)
target_link_libraries(wsmac_share_mount_tests PRIVATE wsm-appman)
add_test(NAME wsmac_share_mount_tests COMMAND wsmac_share_mount_tests)

add_executable(wsmac_job_runner_tests wsmac_job_runner_tests.cpp)
target_link_libraries(wsmac_job_runner_tests PRIVATE wsm-appman)
add_test(NAME wsmac_job_runner_tests COMMAND wsmac_job_runner_tests)

add_executable(wsmac_lifecycle_tests wsmac_lifecycle_tests.cpp)
target_link_libraries(wsmac_lifecycle_tests PRIVATE wsm-core)
add_test(NAME wsmac_lifecycle_tests COMMAND wsmac_lifecycle_tests)

add_executable(wsmac_webdav_tests wsmac_webdav_tests.cpp)
target_link_libraries(wsmac_webdav_tests PRIVATE wsm-appman)
add_test(NAME wsmac_webdav_tests COMMAND wsmac_webdav_tests)

add_executable(wsmac_ssh_tests wsmac_ssh_tests.cpp)
target_link_libraries(wsmac_ssh_tests PRIVATE wsm-appman)
add_test(NAME wsmac_ssh_tests COMMAND wsmac_ssh_tests)

add_executable(wsmac_runtime_sockets_tests wsmac_runtime_sockets_tests.cpp)
target_link_libraries(wsmac_runtime_sockets_tests PRIVATE wsm-appman)
add_test(NAME wsmac_runtime_sockets_tests COMMAND wsmac_runtime_sockets_tests)

add_executable(wsmac_setup_payload_tests wsmac_setup_payload_tests.cpp)
target_link_libraries(wsmac_setup_payload_tests PRIVATE wsm-appman)
add_test(NAME wsmac_setup_payload_tests COMMAND wsmac_setup_payload_tests)

add_executable(wsmac_bundle_id_tests wsmac_bundle_id_tests.cpp)
target_link_libraries(wsmac_bundle_id_tests PRIVATE wsm-appman)
add_test(NAME wsmac_bundle_id_tests COMMAND wsmac_bundle_id_tests)

add_executable(wsmac_clipboard_tests wsmac_clipboard_tests.cpp)
target_link_libraries(wsmac_clipboard_tests PRIVATE wsm-services)
add_test(NAME wsmac_clipboard_tests COMMAND wsmac_clipboard_tests)

add_executable(wsmac_updater_tests wsmac_updater_tests.cpp)
target_link_libraries(wsmac_updater_tests PRIVATE wsm-appman)
add_test(NAME wsmac_updater_tests COMMAND wsmac_updater_tests)

add_executable(wsmac_app_registry_json_tests wsmac_app_registry_json_tests.cpp)
target_link_libraries(wsmac_app_registry_json_tests PRIVATE wsm-appman)
add_test(NAME wsmac_app_registry_json_tests COMMAND wsmac_app_registry_json_tests)

add_executable(wsmac_app_quit_tests wsmac_app_quit_tests.cpp)
target_link_libraries(wsmac_app_quit_tests PRIVATE wsm-appman)
add_test(NAME wsmac_app_quit_tests COMMAND wsmac_app_quit_tests)

# Built with the same manifest as WSMac's programs (UTF-8 code page, long paths).
add_executable(wsmac_utf8_paths_tests wsmac_utf8_paths_tests.cpp "${PROJECT_SOURCE_DIR}/src/wsm-runtime/wsmac.manifest")
target_link_libraries(wsmac_utf8_paths_tests PRIVATE wsm-core)
add_test(NAME wsmac_utf8_paths_tests COMMAND wsmac_utf8_paths_tests)

add_executable(wsmac_log_rotation_tests wsmac_log_rotation_tests.cpp)
target_link_libraries(wsmac_log_rotation_tests PRIVATE wsm-appman)
add_test(NAME wsmac_log_rotation_tests COMMAND wsmac_log_rotation_tests)

add_executable(wsmac_vm_paths_tests wsmac_vm_paths_tests.cpp)
target_link_libraries(wsmac_vm_paths_tests PRIVATE wsm-appman)
add_test(NAME wsmac_vm_paths_tests COMMAND wsmac_vm_paths_tests)

add_executable(wsmac_vm_toml_tests wsmac_vm_toml_tests.cpp)
target_link_libraries(wsmac_vm_toml_tests PRIVATE wsm-appman)
target_compile_definitions(wsmac_vm_toml_tests PRIVATE WSMAC_VM_TOML_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/vm.toml")
add_test(NAME wsmac_vm_toml_tests COMMAND wsmac_vm_toml_tests)

add_executable(wsmac_reims_args_tests wsmac_reims_args_tests.cpp)
target_link_libraries(wsmac_reims_args_tests PRIVATE wsm-appman)
add_test(NAME wsmac_reims_args_tests COMMAND wsmac_reims_args_tests)

add_executable(wsmac_macos_profile_tests wsmac_macos_profile_tests.cpp)
target_link_libraries(wsmac_macos_profile_tests PRIVATE wsm-appman)
add_test(NAME wsmac_macos_profile_tests COMMAND wsmac_macos_profile_tests)

# P3 R1: parse ack and retype, stall watchdog, scaled waits, the VM disk's size for the disk pick.
add_executable(wsmac_recovery_robust_tests wsmac_recovery_robust_tests.cpp)
target_link_libraries(wsmac_recovery_robust_tests PRIVATE wsm-appman)
target_compile_definitions(wsmac_recovery_robust_tests PRIVATE WSM_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/setup_assistant")
add_test(NAME wsmac_recovery_robust_tests COMMAND wsmac_recovery_robust_tests)

# P3 R3 (TD-52): GPU list, refusal check, fallback to the next GPU.
add_executable(wsmac_gpu_choice_tests wsmac_gpu_choice_tests.cpp)
target_link_libraries(wsmac_gpu_choice_tests PRIVATE wsm-appman)
target_compile_definitions(wsmac_gpu_choice_tests PRIVATE WSM_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
add_test(NAME wsmac_gpu_choice_tests COMMAND wsmac_gpu_choice_tests)

# P6 N1, N3 (TD-26): wheel notches and virtual key codes.
add_executable(wsmac_input_map_tests wsmac_input_map_tests.cpp)
target_link_libraries(wsmac_input_map_tests PRIVATE wsm-appman)
target_compile_definitions(wsmac_input_map_tests PRIVATE WSM_SOURCE_DIR="${PROJECT_SOURCE_DIR}")   # L-18/L-19 source check
add_test(NAME wsmac_input_map_tests COMMAND wsmac_input_map_tests)
# KB-1 captureSystemKeys: the hook's pure decision logic (no hook is installed).
add_executable(wsmac_system_keys_tests wsmac_system_keys_tests.cpp)
target_link_libraries(wsmac_system_keys_tests PRIVATE wsm-compositor)
add_test(NAME wsmac_system_keys_tests COMMAND wsmac_system_keys_tests)
# H11-2: USB passthrough filter and the re-enumeration-safe usb-host filter.
add_executable(wsmac_usb_filter_tests wsmac_usb_filter_tests.cpp)
target_link_libraries(wsmac_usb_filter_tests PRIVATE wsm-appman)
add_test(NAME wsmac_usb_filter_tests COMMAND wsmac_usb_filter_tests)

add_executable(wsmac_instance_archive_tests wsmac_instance_archive_tests.cpp)
target_link_libraries(wsmac_instance_archive_tests PRIVATE wsm-appman)
add_test(NAME wsmac_instance_archive_tests COMMAND wsmac_instance_archive_tests)

# Manager JS logic (P6), plain node scripts on a small fake DOM (tests/js/fake_dom.js); no npm.
# Dynamic resources M1-M3: storage move (copy, verify, switch, resume, cleanup).
add_executable(wsmac_storage_move_tests wsmac_storage_move_tests.cpp)
target_link_libraries(wsmac_storage_move_tests PRIVATE wsm-appman)
add_test(NAME wsmac_storage_move_tests COMMAND wsmac_storage_move_tests)
# T2 harness on real drives (L-321); built, never run by CTest.
add_executable(storage_move_t2 t2/storage_move_t2.cpp)
target_link_libraries(storage_move_t2 PRIVATE wsm-appman)

# Dynamic resources D1, D2, R1: disk grow, the guest grow step, memory and CPU with restart.
add_executable(fake_qemu_img fake_qemu_img.cpp)
add_executable(wsmac_resource_change_tests wsmac_resource_change_tests.cpp)
target_link_libraries(wsmac_resource_change_tests PRIVATE wsm-appman)
add_dependencies(wsmac_resource_change_tests fake_qemu_img fake_reims_ctl)
add_test(NAME wsmac_resource_change_tests COMMAND wsmac_resource_change_tests $<TARGET_FILE:fake_qemu_img> $<TARGET_FILE:fake_reims_ctl>)

find_program(WSM_TEST_NODE NAMES node)
if(WSM_TEST_NODE)
    add_test(NAME wsmac_manager_setup_js_tests COMMAND "${WSM_TEST_NODE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/js/setup_install_test.js" "${PROJECT_SOURCE_DIR}/src/wsm-manager/setup.js")
    add_test(NAME wsmac_manager_quit_js_tests COMMAND "${WSM_TEST_NODE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/js/quit_notice_test.js" "${PROJECT_SOURCE_DIR}/src/wsm-manager/app.js")
    add_test(NAME wsmac_manager_settings_js_tests COMMAND "${WSM_TEST_NODE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/js/settings_test.js" "${PROJECT_SOURCE_DIR}/src/wsm-manager/app.js")
    add_test(NAME wsmac_manager_setup_access_js_tests COMMAND "${WSM_TEST_NODE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/js/setup_access_test.js" "${PROJECT_SOURCE_DIR}/src/wsm-manager/setup.js")
    # UI settings redesign (UI-3 to UI-6, UI-9); instances: P6 U2; settings_keyboard: KB-2
    foreach(_ui IN ITEMS settings_nav settings_sync settings_pages settings_keyboard instances)
        add_test(NAME wsmac_manager_${_ui}_js_tests COMMAND "${WSM_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/js/${_ui}_test.js" "${PROJECT_SOURCE_DIR}/src/wsm-manager/app.js")
    endforeach()
    add_test(NAME wsmac_manager_contrast_js_tests COMMAND "${WSM_TEST_NODE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/js/contrast_test.js" "${PROJECT_SOURCE_DIR}/src/wsm-manager/styles.css")
    # A2-6: keyboard order, accessible names and roles, focus ring, Orchard leftovers (both styles)
    add_test(NAME wsmac_manager_a11y_js_tests COMMAND "${WSM_TEST_NODE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/js/a11y_test.js" "${PROJECT_SOURCE_DIR}/src/wsm-manager/styles.css")
    add_test(NAME wsmac_manager_library_menu_js_tests COMMAND "${WSM_TEST_NODE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/js/library_menu_test.js" "${PROJECT_SOURCE_DIR}/src/wsm-manager/app.js")
else()
    message(STATUS "node not found: the Manager JS tests are not registered")
endif()

# P5 H1: wsmac-bench's pure parts.
add_executable(wsmac_bench_tests wsmac_bench_tests.cpp)
target_include_directories(wsmac_bench_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/wsmac-bench/include")
target_link_libraries(wsmac_bench_tests PRIVATE nlohmann_json)
add_test(NAME wsmac_bench_tests COMMAND wsmac_bench_tests)

add_executable(wsmac_sleep_ledger_tests wsmac_sleep_ledger_tests.cpp)
target_include_directories(wsmac_sleep_ledger_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/wsm-runtime/include")
add_test(NAME wsmac_sleep_ledger_tests COMMAND wsmac_sleep_ledger_tests)

add_executable(wsmac_stream_dirty_tests wsmac_stream_dirty_tests.cpp)   # P5 W3, W4
target_include_directories(wsmac_stream_dirty_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/wsm-runtime/include")
add_test(NAME wsmac_stream_dirty_tests COMMAND wsmac_stream_dirty_tests)

add_executable(wsmac_guest_clock_tests wsmac_guest_clock_tests.cpp)
target_include_directories(wsmac_guest_clock_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/wsm-runtime/include")
add_test(NAME wsmac_guest_clock_tests COMMAND wsmac_guest_clock_tests)

add_executable(wsmac_instance_snapshot_tests wsmac_instance_snapshot_tests.cpp)   # P4 V1
target_link_libraries(wsmac_instance_snapshot_tests PRIVATE wsm-appman)
target_compile_definitions(wsmac_instance_snapshot_tests PRIVATE WSMAC_SNAPSHOT_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/qemu-img-snapshot-l.txt")
add_test(NAME wsmac_instance_snapshot_tests COMMAND wsmac_instance_snapshot_tests)

add_executable(wsmac_keychain_tests wsmac_keychain_tests.cpp)   # P4 K1
target_link_libraries(wsmac_keychain_tests PRIVATE wsm-appman)
target_compile_definitions(wsmac_keychain_tests PRIVATE WSMAC_FAKE_SSH=L"$<TARGET_FILE:wsmac_fake_ssh>"
    WSMAC_KEYCHAIN_SCRIPT=L"${PROJECT_SOURCE_DIR}/src/wsm-guest/agent/wsmac-keychain.sh"
    WSMAC_KEYCHAIN_TESTS=L"${CMAKE_CURRENT_SOURCE_DIR}/wsmac-keychain-tests.sh")
if(WSM_TEST_BASH)
    target_compile_definitions(wsmac_keychain_tests PRIVATE WSMAC_TEST_BASH=L"${WSM_TEST_BASH}")
endif()
add_dependencies(wsmac_keychain_tests wsmac_fake_ssh)
add_test(NAME wsmac_keychain_tests COMMAND wsmac_keychain_tests)

add_executable(wsmac_git_credential_tests wsmac_git_credential_tests.cpp)   # P4 E3
target_link_libraries(wsmac_git_credential_tests PRIVATE wsm-appman)
add_test(NAME wsmac_git_credential_tests COMMAND wsmac_git_credential_tests "${WSM_TEST_BASH}")

# P6 G1 (TD-23): title-bar buttons, caption and background fill on light and dark frames.
add_executable(wsmac_window_pixels_tests wsmac_window_pixels_tests.cpp)
target_include_directories(wsmac_window_pixels_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/wsm-runtime/include")
target_compile_definitions(wsmac_window_pixels_tests PRIVATE WSM_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/window_pixels")
add_test(NAME wsmac_window_pixels_tests COMMAND wsmac_window_pixels_tests)

# CI runs every wsmac_* test by regex, so a test file that is not registered would be skipped
# without a failure. Every tests/wsmac_<name>_tests.cpp must be a registered test (L-101).
file(GLOB _wsmac_test_sources RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/wsmac_*_tests.cpp")
foreach(_source IN LISTS _wsmac_test_sources)
    string(REGEX REPLACE "\.cpp$" "" _test "${_source}")
    if(NOT TEST ${_test})
        message(FATAL_ERROR "tests/${_source} has no registered test named ${_test}")
    endif()
endforeach()
