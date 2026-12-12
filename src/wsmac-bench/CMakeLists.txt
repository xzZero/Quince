# P5 H1: quince-bench, a development tool. It is never packaged or installed (P8 owns packaging);
# copy it next to another root's `quince` and `quinced` to measure that install (the API token goes
# only to the quinced beside it).
add_executable(quince-bench main.cpp)
target_include_directories(quince-bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_definitions(quince-bench PRIVATE QUINCE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")   # env.label: git describe
target_link_libraries(quince-bench PRIVATE quince-core nlohmann_json)
