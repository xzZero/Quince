# P3 M1: quince-manager. The display-free logic is a static library on quince-core only (no GTK),
# so CTest and CI test it without a compositor; main.cpp is the GTK glue.
add_library(quince-manager-logic STATIC manager_logic.cpp)
target_include_directories(quince-manager-logic PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(quince-manager-logic PUBLIC quince-core)

find_package(PkgConfig REQUIRED)
pkg_check_modules(MGR REQUIRED IMPORTED_TARGET webkitgtk-6.0 libadwaita-1 gtk4)
add_executable(quince-manager main.cpp)
target_link_libraries(quince-manager PRIVATE quince-manager-logic PkgConfig::MGR)
install(TARGETS quince-manager)
