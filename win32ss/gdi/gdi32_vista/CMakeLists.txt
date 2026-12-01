
include_directories(
    include
    ${REACTOS_SOURCE_DIR}/win32ss/include)

list(APPEND SOURCE
    dc.c
    d3dkmt.c)

add_library(gdi32_vista_static ${SOURCE})
target_link_libraries(gdi32_vista_static win32ksys)
add_dependencies(gdi32_vista_static psdk)
