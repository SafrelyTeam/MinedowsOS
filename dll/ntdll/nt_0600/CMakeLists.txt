
add_definitions(
    -D__NTDLL__
    -D_NTOSKRNL_
    -DCRTDLL)

include_directories(
    BEFORE include
    ${REACTOS_SOURCE_DIR}/sdk/include/reactos/subsys)

list(APPEND SOURCE
    ldr/ldrinit.c
    ldr/ldrnotify.c)

add_library(ntdll_vista_static ${SOURCE})
target_link_libraries(ntdll_vista_static)
add_dependencies(ntdll_vista_static psdk)
