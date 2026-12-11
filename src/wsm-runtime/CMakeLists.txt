configure_file("${CMAKE_CURRENT_SOURCE_DIR}/include/wsm/version.hpp.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/wsm/version.hpp" @ONLY)

# The portable core; P1 adds ported sources here.
add_library(quince-core STATIC
    src/api_router.cpp
    src/app_installer.cpp
    src/app_registry.cpp
    src/http_server.cpp
    src/git_credential.cpp
    src/gpu_choice.cpp
    src/guest_link.cpp
    src/guest_setup.cpp
    src/log_file.cpp
    src/host_proxy.cpp
    src/http_message.cpp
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
    src/vm_paths.cpp
    src/vm_toml.cpp
    src/webdav_server.cpp
    src/wsmd_routes.cpp
    src/wsmd_routes_interop.cpp
)
target_include_directories(quince-core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
)
target_link_libraries(quince-core PUBLIC wsm-core nlohmann_json wsm-proto Threads::Threads)
# Every binary and test linking quince-core finds the staged asset tree (asset_dir()).
add_dependencies(quince-core quince-assets)

# A5b: the headless daemon (systemd user unit below).
add_executable(quinced src/wsmd.cpp)
target_link_libraries(quinced PRIVATE quince-core)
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
