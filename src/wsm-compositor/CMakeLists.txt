add_library(wsm-compositor STATIC
    src/compositor.cpp
)

target_include_directories(wsm-compositor PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(wsm-compositor PUBLIC
    wsm-proto
    d3d11
    dxgi
    dcomp
    user32
)

# Header-only product identifiers (window class names).
target_include_directories(wsm-compositor PRIVATE "${PROJECT_SOURCE_DIR}/src/wsm-core/include")
