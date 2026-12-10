# P5 H1: wsmac-bench, a development tool. It is never packaged (packaging/build-release.ps1 does
# not copy it); copy it next to a wsmacd.exe to measure that install (the API token goes only to
# the wsmacd.exe beside it).
add_executable(wsmac-bench main.cpp)
target_include_directories(wsmac-bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(wsmac-bench PRIVATE wsm-core nlohmann_json dxgi psapi)
