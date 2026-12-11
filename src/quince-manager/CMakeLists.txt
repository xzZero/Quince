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

# P3 M2: renders assets/icons/quince.svg to the committed hicolor PNGs. By hand only:
#   cmake --build build --target quince-render-icons && build/bin/quince-render-icons assets/icons/quince.svg assets/icons
pkg_check_modules(PIXBUF REQUIRED IMPORTED_TARGET gdk-pixbuf-2.0)
add_executable(quince-render-icons EXCLUDE_FROM_ALL "${PROJECT_SOURCE_DIR}/tools/render-icons.cpp")
target_link_libraries(quince-render-icons PRIVATE PkgConfig::PIXBUF)
