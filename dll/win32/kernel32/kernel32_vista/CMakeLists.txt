
# vista.c enforces _WIN32_WINNT == _WIN32_WINNT_VISTA via #error.
remove_definitions(-D_WIN32_WINNT=${REACTOS_TARGET_NT} -DWINVER=${REACTOS_TARGET_NT})
add_definitions(-D_WIN32_WINNT=0x600 -DWINVER=0x600)

add_definitions(-D_KERNEL32_)
include_directories(${REACTOS_SOURCE_DIR}/sdk/include/reactos/subsys ..)

list(APPEND SOURCE
    ApplicationRestart.c
    CompareObjectHandles.c
    DepPolicy.c
    DiscardVirtualMemory.c
    DllDirectory.c
    DynamicTimeZone.c
    EnumSystemLocalesEx.c
    FirefoxCompat.c
    firmware.c
    GetActiveProcessorCount.c
    GetEnabledXStateFeatures.c
    GetOverlappedResultEx.c
    GetLocaleInfoEx.c
    GetFileInformationByHandleEx.c
    GetFinalPathNameByHandle.c
    GetLogicalProcessorInformationEx.c
    GetNamedPipeClientProcessId.c
    GetProcessGroupAffinity.c
    GetSystemDefaultLocaleName.c
    GetTickCount64.c
    GetUserDefaultLocaleName.c
    InitOnce.c
    IsValidLocaleName.c
    LCIDToLocaleName.c
    LocaleNameToLCID.c
    Packages.c
    ProcThreadAttributeList.c
    PrefetchVirtualMemory.c
    ProcessInformation.c
    ProcessMitigationPolicy.c
    ResolveLocaleName.c
    SetDefaultDllDirectories.c
    SetFileInformationByHandle.c
    SetProcessValidCallTargets.c
    sync.c
    ThreadDescription.c
    ThreadGroupAffinity.c
    threadpool.c
    vista.c)

add_library(kernel32_vista_static ${SOURCE})
target_link_libraries(kernel32_vista_static ${PSEH_LIB})
add_dependencies(kernel32_vista_static psdk)
