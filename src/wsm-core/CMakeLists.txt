# Header-only until K2 and K3 add host_probe.cpp, vm_manager.cpp and qmp_unix.cpp (then STATIC).
add_library(wsm-core INTERFACE)
target_include_directories(wsm-core INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(wsm-core INTERFACE nlohmann_json wsm-proto)
