/*
 * PROJECT:     LiberNT Desktop Window Manager
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     DWM application host and native-compatible startup sequence
 */

#define COBJMACROS
#include <ntstatus.h>
#define WIN32_NO_STATUS
#include <windows.h>
#include <objbase.h>
#include <d3dkmthk.h>
#include <reactos/dwmcore.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "settings.h"

typedef struct _DWM_APP_HOST
{
    IUnknown IUnknown_iface;
    LONG References;
    IDwmSettingsManager Settings;
    DWORD PolicyBits;
    DWORD PreferenceBits;
    HMIL_CONNECTION *Connection;
} DWM_APP_HOST;

typedef struct _DWM_APP_HOST_VTBL
{
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(IUnknown *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(IUnknown *);
    ULONG (STDMETHODCALLTYPE *Release)(IUnknown *);
    IDwmSettingsManager *(STDMETHODCALLTYPE *GetSettingsManager)(IUnknown *);
} DWM_APP_HOST_VTBL;

static HANDLE
DwmHostOpenDebugLog(void)
{
    WCHAR Directory[MAX_PATH], Path[MAX_PATH];
    DWORD DirectoryLength, PathLength;

    DirectoryLength = ExpandEnvironmentStringsW(L"%windir%\\TEMP", Directory,
                                                sizeof(Directory) / sizeof(Directory[0]));
    if (DirectoryLength == 0 ||
        DirectoryLength > sizeof(Directory) / sizeof(Directory[0]))
        return INVALID_HANDLE_VALUE;
    PathLength = ExpandEnvironmentStringsW(L"%windir%\\TEMP\\dwm-debug.log", Path,
                                           sizeof(Path) / sizeof(Path[0]));
    if (PathLength == 0 ||
        PathLength > sizeof(Path) / sizeof(Path[0]))
        return INVALID_HANDLE_VALUE;
    CreateDirectoryW(Directory, NULL);
    return CreateFileW(Path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

static void
DwmHostDebugLog(const char *Format, ...)
{
    if (!DwmDebugLoggingEnabled())
        return;

    va_list Arguments;
    char Buffer[1024];
    DWORD Written;
    HANDLE File;
    int Length;

    File = DwmHostOpenDebugLog();
    if (File == INVALID_HANDLE_VALUE)
        return;
    va_start(Arguments, Format);
    Length = _vsnprintf(Buffer, sizeof(Buffer) - 3, Format, Arguments);
    va_end(Arguments);
    if (Length < 0)
        Length = (int)sizeof(Buffer) - 3;
    Buffer[Length++] = '\r';
    Buffer[Length++] = '\n';
    Buffer[Length] = '\0';
    WriteFile(File, Buffer, (DWORD)Length, &Written, NULL);
    CloseHandle(File);
}

static DWORD g_hostDebugTick;
static DWORD g_hostDebugSuppressed;
static char g_hostDebugLastMessage[1024];

static void
DwmHostDebugWrite(const char *Message, DWORD Length)
{
    DWORD Written;
    HANDLE File;

    File = DwmHostOpenDebugLog();
    if (File == INVALID_HANDLE_VALUE)
        return;
    WriteFile(File, Message, Length, &Written, NULL);
    CloseHandle(File);
}

static void
DwmHostDebugLogThrottled(const char *Format, ...)
{
    if (!DwmDebugLoggingEnabled())
        return;

    va_list Arguments;
    char Buffer[1024];
    char Summary[80];
    DWORD Now;
    int Length;
    int SummaryLength;
    UINT Index;

    va_start(Arguments, Format);
    Length = _vsnprintf(Buffer, sizeof(Buffer) - 3, Format, Arguments);
    va_end(Arguments);
    if (Length < 0)
        Length = (int)sizeof(Buffer) - 3;
    Buffer[Length] = '\0';

    Now = GetTickCount();
    if (strcmp(Buffer, g_hostDebugLastMessage) == 0 &&
        Now - g_hostDebugTick < 1000)
    {
        g_hostDebugSuppressed++;
        return;
    }
    if (g_hostDebugSuppressed != 0)
    {
        SummaryLength = _snprintf(Summary, sizeof(Summary) - 3,
                                  "DWM host: suppressed %u repeated debug lines",
                                  g_hostDebugSuppressed);
        if (SummaryLength > 0)
        {
            Summary[SummaryLength++] = '\r';
            Summary[SummaryLength++] = '\n';
            Summary[SummaryLength] = '\0';
            DwmHostDebugWrite(Summary, (DWORD)SummaryLength);
        }
        g_hostDebugSuppressed = 0;
    }

    for (Index = 0; Index < (UINT)Length &&
                    Index < sizeof(g_hostDebugLastMessage) - 1; ++Index)
        g_hostDebugLastMessage[Index] = Buffer[Index];
    g_hostDebugLastMessage[Index] = '\0';
    g_hostDebugTick = Now;

    Buffer[Length++] = '\r';
    Buffer[Length++] = '\n';
    Buffer[Length] = '\0';
    DwmHostDebugWrite(Buffer, (DWORD)Length);
}

typedef HRESULT (CDECL *PFN_MIL_UNINITIALIZE)(HMIL_CONNECTION *);

static const GUID IID_IDwmApplicationHost =
    {0x3ae5dff1, 0x7681, 0x484a, {0x95, 0x6a, 0x6f, 0xd0, 0x6c, 0x8e, 0x67, 0x1e}};
static const GUID IID_IWeakReference =
    {0x00000037, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

static const WCHAR DwmInstanceMutex[] = L"Local\\MinedowsOS.Dwm.SingleInstance";
static const WCHAR DwmPreferencesKey[] = L"Software\\Microsoft\\Windows\\DWM";
static const WCHAR DwmPoliciesKey[] = L"Software\\Policies\\Microsoft\\Windows\\DWM";
static const WCHAR DwmPersonalizeKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";

extern VOID DwmRequestThemeFrameReload(VOID);

static HRESULT
DwmUninitializeEngine(HMIL_CONNECTION *Connection)
{
    HMODULE Core = GetModuleHandleW(L"dwmcore.dll");
    PFN_MIL_UNINITIALIZE Uninitialize;

    if (Core == NULL)
        return HRESULT_FROM_WIN32(GetLastError());
    Uninitialize = (PFN_MIL_UNINITIALIZE)GetProcAddress(
        Core, "MilCompositionEngine_Uninitialize");
    if (Uninitialize == NULL)
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    return Uninitialize(Connection);
}

static void
DwmSignalComposition(void)
{
    HMODULE Core = GetModuleHandleW(L"dwmcore.dll");
    void (CDECL *SignalStartNow)(void);

    if (Core == NULL)
        return;
    SignalStartNow = (void (CDECL *)(void))GetProcAddress(
        Core, (LPCSTR)(ULONG_PTR)1001);
    if (SignalStartNow != NULL)
        SignalStartNow();
}

static LRESULT CALLBACK
DwmNotificationWindowProc(HWND Window, UINT Message, WPARAM WParam,
                          LPARAM LParam)
{
    DWM_APP_HOST *Host = (DWM_APP_HOST *)GetWindowLongPtrW(Window, GWLP_USERDATA);

    switch (Message)
    {
        case WM_NCCREATE:
            Host = (DWM_APP_HOST *)((CREATESTRUCTW *)LParam)->lpCreateParams;
            SetWindowLongPtrW(Window, GWLP_USERDATA, (LONG_PTR)Host);
            return TRUE;

        case WM_COPYDATA:
        {
            HMODULE Core = GetModuleHandleW(L"dwmcore.dll");
            LRESULT (WINAPI *Dispatch)(HWND, HWND, const COPYDATASTRUCT *);
            Dispatch = Core ? (void *)GetProcAddress(Core, "DwmPresentationTraceDispatch") : NULL;
            return Dispatch ? Dispatch(Window, (HWND)WParam, (const COPYDATASTRUCT *)LParam) : FALSE;
        }

        case WM_QUERYENDSESSION:
            return TRUE;

        case WM_ENDSESSION:
            if (WParam)
                DestroyWindow(Window);
            return 0;

        case WM_CLOSE:
            DestroyWindow(Window);
            return 0;

        case WM_DESTROY:
        {
            HRESULT Result = S_OK;

            /* Release mapped composition buffers before acknowledging shutdown. */
            if (Host && Host->Connection)
            {
                HMIL_CONNECTION *Connection = Host->Connection;
                Host->Connection = NULL;
                Result = DwmUninitializeEngine(Connection);
            }
            DwmHostDebugLog("DWM: WM_DESTROY uninitialize 0x%08lx lastError=%lu",
                            Result, GetLastError());
            SendNotifyMessageW(HWND_BROADCAST, WM_DWMCOMPOSITIONCHANGED, 0, 0);
            PostQuitMessage(0);
            return 0;
        }

        case WM_DISPLAYCHANGE:
        case WM_SYSCOLORCHANGE:
        case WM_DWMCOMPOSITIONCHANGED:
            DwmSignalComposition();
            return 0;

        case WM_SETTINGCHANGE:
        {
            HWND SettingsWindow = FindWindowExW(HWND_MESSAGE, NULL, DWM_SETTINGS_CLASS, NULL);
            if (SettingsWindow == NULL)
                SettingsWindow = FindWindowW(DWM_SETTINGS_CLASS, NULL);
            if (SettingsWindow != NULL)
                SendMessageW(SettingsWindow, WM_SETTINGCHANGE, WParam, LParam);
            DwmRequestThemeFrameReload();
            DwmSignalComposition();
            return 0;
        }

        case WM_THEMECHANGED:
            DwmHostDebugLog("DWM: WM_THEMECHANGED queued frame reload");
            DwmRequestThemeFrameReload();
            DwmSignalComposition();
            return 0;

        case WM_HOTKEY:
        {
            HMODULE Core = GetModuleHandleW(L"dwmcore.dll");
            BOOL (WINAPI *Toggle)(void) = Core != NULL ?
                (BOOL (WINAPI *)(void))GetProcAddress(Core, "DwmToggleFlip3D") : NULL;

            if (Toggle != NULL)
            {
                BOOL Enabled = Toggle();
                DwmHostDebugLog("DWM: Flip 3D %s", Enabled ? "on" : "off");
            }
            DwmSignalComposition();
            return 0;
        }

        default:
            return DefWindowProcW(Window, Message, WParam, LParam);
    }
}

static HWND
DwmCreateNotificationWindow(HINSTANCE Instance, DWM_APP_HOST *Host)
{
    static const WCHAR ClassName[] = L"ReactOS.Dwm.Notification";
    WNDCLASSEXW Class;

    ZeroMemory(&Class, sizeof(Class));
    Class.cbSize = sizeof(Class);
    Class.lpfnWndProc = DwmNotificationWindowProc;
    Class.hInstance = Instance;
    Class.lpszClassName = ClassName;
    if (!RegisterClassExW(&Class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return NULL;

    /* A message-only window does not receive session-ending notifications. */
    return CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, ClassName,
                           L"DWM Notification", WS_POPUP,
                           0, 0, 0, 0, NULL, NULL, Instance, Host);
}

static HRESULT
DwmQueryRegistryValue(HKEY Root, const WCHAR *SubKey, const WCHAR *Name,
                      DWORD ExpectedType, void *Data, DWORD *Bytes)
{
    const char *RootName;
    HKEY Key;
    DWORD Type = 0;
    LONG Error;
    HRESULT Result;

    if (Name == NULL || Data == NULL || Bytes == NULL)
        return E_INVALIDARG;

    RootName = Root == HKEY_CURRENT_USER ? "HKCU" :
               Root == HKEY_LOCAL_MACHINE ? "HKLM" : "other";
    Error = RegOpenKeyExW(Root, SubKey, 0, KEY_QUERY_VALUE, &Key);
    if (Error != ERROR_SUCCESS)
    {
        DwmHostDebugLogThrottled("DWM settings query: root=%s key=%ls name=%ls result=open-failed lastError=%lu",
                                 RootName, SubKey, Name, Error);
        return HRESULT_FROM_WIN32(Error);
    }
    Error = RegQueryValueExW(Key, Name, NULL, &Type, Data, Bytes);
    RegCloseKey(Key);
    Result = HRESULT_FROM_WIN32(Error);
    if (Error != ERROR_SUCCESS)
    {
        DwmHostDebugLogThrottled("DWM settings query: root=%s key=%ls name=%ls result=query-failed lastError=%lu",
                                 RootName, SubKey, Name, Error);
        return Result;
    }
    if (Type != ExpectedType)
    {
        DwmHostDebugLogThrottled("DWM settings query: root=%s key=%ls name=%ls result=bad-type got=%lu expected=%lu",
                                 RootName, SubKey, Name, Type, ExpectedType);
        return HRESULT_FROM_WIN32(ERROR_DATATYPE_MISMATCH);
    }
    if (ExpectedType == REG_DWORD)
        DwmHostDebugLogThrottled("DWM settings query: root=%s key=%ls name=%ls result=ok value=%u",
                                 RootName, SubKey, Name, *(const DWORD *)Data);
    else
        DwmHostDebugLogThrottled("DWM settings query: root=%s key=%ls name=%ls result=ok bytes=%lu",
                                 RootName, SubKey, Name, *Bytes);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE
DwmSettings_GetPolicyDword(IDwmSettingsManager *Interface,
                           const WCHAR *Name, DWORD *Value)
{
    HRESULT Result;
    DWORD Bytes = sizeof(*Value);
    UNREFERENCED_PARAMETER(Interface);

    *Value = 0;
    Result = DwmQueryRegistryValue(HKEY_LOCAL_MACHINE, DwmPoliciesKey, Name,
                                   REG_DWORD, Value, &Bytes);
    DwmHostDebugLogThrottled("DWM settings consumer=GetPolicyDword name=%ls result=0x%08lx value=%u",
                             Name, Result, *Value);
    return Result;
}

static HRESULT STDMETHODCALLTYPE
DwmSettings_GetPreferenceDword(IDwmSettingsManager *Interface,
                               const WCHAR *Name, DWORD *Value)
{
    HRESULT Result;
    DWORD Bytes = sizeof(*Value);
    UNREFERENCED_PARAMETER(Interface);

    *Value = 0;
    Result = DwmQueryRegistryValue(HKEY_CURRENT_USER, DwmPreferencesKey, Name,
                                   REG_DWORD, Value, &Bytes);
    if (SUCCEEDED(Result))
    {
        DwmHostDebugLogThrottled("DWM settings consumer=GetPreferenceDword name=%ls source=HKCU value=%u",
                                 Name, *Value);
        return Result;
    }
    Bytes = sizeof(*Value);
    Result = DwmQueryRegistryValue(HKEY_LOCAL_MACHINE, DwmPreferencesKey, Name,
                                   REG_DWORD, Value, &Bytes);
    DwmHostDebugLogThrottled("DWM settings consumer=GetPreferenceDword name=%ls source=HKLM result=0x%08lx value=%u",
                             Name, Result, *Value);
    return Result;
}

static HRESULT STDMETHODCALLTYPE
DwmSettings_SetPreferenceDword(IDwmSettingsManager *Interface,
                               const WCHAR *Name, DWORD Value)
{
    HKEY Key;
    DWORD Disposition;
    LONG Error;
    UNREFERENCED_PARAMETER(Interface);

    if (Name == NULL)
        return E_INVALIDARG;
    Error = RegCreateKeyExW(HKEY_CURRENT_USER, DwmPreferencesKey, 0, NULL, 0,
                            KEY_SET_VALUE, NULL, &Key, &Disposition);
    if (Error != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(Error);
    Error = RegSetValueExW(Key, Name, 0, REG_DWORD,
                           (const BYTE *)&Value, sizeof(Value));
    RegCloseKey(Key);
    DwmHostDebugLogThrottled("DWM settings consumer=SetPreferenceDword name=%ls value=%u lastError=%lu",
                             Name, Value, Error);
    return HRESULT_FROM_WIN32(Error);
}

static HRESULT STDMETHODCALLTYPE
DwmSettings_GetThemesPersonalizeDword(IDwmSettingsManager *Interface,
                                      const WCHAR *Name, DWORD *Value)
{
    HRESULT Result;
    DWORD Bytes = sizeof(*Value);
    UNREFERENCED_PARAMETER(Interface);

    *Value = 0;
    Result = DwmQueryRegistryValue(HKEY_CURRENT_USER, DwmPersonalizeKey, Name,
                                   REG_DWORD, Value, &Bytes);
    DwmHostDebugLogThrottled("DWM settings consumer=GetThemesPersonalizeDword key=%ls name=%ls result=0x%08lx value=%u",
                             DwmPersonalizeKey, Name, Result, *Value);
    return Result;
}

static HRESULT STDMETHODCALLTYPE
DwmSettings_GetPreferenceFloat(IDwmSettingsManager *Interface,
                               const WCHAR *Name, float *Value)
{
    HRESULT Result;
    DWORD Bytes = sizeof(*Value);
    UNREFERENCED_PARAMETER(Interface);

    Result = DwmQueryRegistryValue(HKEY_CURRENT_USER, DwmPreferencesKey, Name,
                                   REG_BINARY, Value, &Bytes);
    if (SUCCEEDED(Result))
    {
        DwmHostDebugLogThrottled("DWM settings consumer=GetPreferenceFloat name=%ls source=HKCU",
                                 Name);
        return Result;
    }
    Bytes = sizeof(*Value);
    Result = DwmQueryRegistryValue(HKEY_LOCAL_MACHINE, DwmPreferencesKey, Name,
                                   REG_BINARY, Value, &Bytes);
    DwmHostDebugLogThrottled("DWM settings consumer=GetPreferenceFloat name=%ls source=HKLM result=0x%08lx",
                             Name, Result);
    return Result;
}

static HRESULT STDMETHODCALLTYPE
DwmSettings_ReadRegistryDwords(IDwmSettingsManager *Interface,
                               UINT Type, void *Settings, UINT Count)
{
    UNREFERENCED_PARAMETER(Interface);
    UNREFERENCED_PARAMETER(Type);
    DwmHostDebugLogThrottled("DWM settings consumer=ReadRegistryDwords type=%u count=%u result=E_NOTIMPL",
                             Type, Count);
    if (Settings == NULL && Count != 0)
        return E_INVALIDARG;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE
DwmSettings_GetPreferenceString(IDwmSettingsManager *Interface,
                                const WCHAR *Name, UINT CharacterCount,
                                WCHAR *Value)
{
    DWORD Bytes;
    HRESULT Result;
    UNREFERENCED_PARAMETER(Interface);

    if (Value == NULL || CharacterCount == 0 ||
        CharacterCount > MAXDWORD / sizeof(WCHAR))
        return E_INVALIDARG;
    Value[0] = UNICODE_NULL;
    Bytes = CharacterCount * sizeof(WCHAR);
    Result = DwmQueryRegistryValue(HKEY_CURRENT_USER, DwmPreferencesKey, Name,
                                   REG_SZ, Value, &Bytes);
    if (SUCCEEDED(Result))
    {
        DwmHostDebugLogThrottled("DWM settings consumer=GetPreferenceString name=%ls source=HKCU",
                                 Name);
        return Result;
    }
    Value[0] = UNICODE_NULL;
    Bytes = CharacterCount * sizeof(WCHAR);
    Result = DwmQueryRegistryValue(HKEY_LOCAL_MACHINE, DwmPreferencesKey, Name,
                                   REG_SZ, Value, &Bytes);
    DwmHostDebugLogThrottled("DWM settings consumer=GetPreferenceString name=%ls source=HKLM result=0x%08lx",
                             Name, Result);
    return Result;
}

static BOOL STDMETHODCALLTYPE
DwmSettings_ReadOnlyMode(IDwmSettingsManager *Interface, UINT Type)
{
    UNREFERENCED_PARAMETER(Interface);
    UNREFERENCED_PARAMETER(Type);
    return FALSE;
}

static BOOL STDMETHODCALLTYPE
DwmSettings_CheckPolicy(IDwmSettingsManager *Interface, DWORD Mask)
{
    DWM_APP_HOST *Host = CONTAINING_RECORD(Interface, DWM_APP_HOST, Settings);
    BOOL Result = (Host->PolicyBits & Mask) != 0;

    DwmHostDebugLogThrottled("DWM settings consumer=CheckPolicy mask=0x%08lx bits=0x%08lx result=%d",
                             Mask, Host->PolicyBits, Result);
    return Result;
}

static BOOL STDMETHODCALLTYPE
DwmSettings_CheckPreference(IDwmSettingsManager *Interface, DWORD Mask)
{
    DWM_APP_HOST *Host = CONTAINING_RECORD(Interface, DWM_APP_HOST, Settings);
    BOOL Result = (Host->PreferenceBits & Mask) != 0;

    DwmHostDebugLogThrottled("DWM settings consumer=CheckPreference mask=0x%08lx bits=0x%08lx result=%d",
                             Mask, Host->PreferenceBits, Result);
    return Result;
}

static const IDwmSettingsManagerVtbl g_DwmSettingsVtbl =
{
    DwmSettings_GetPolicyDword,
    DwmSettings_GetPreferenceDword,
    DwmSettings_SetPreferenceDword,
    DwmSettings_GetThemesPersonalizeDword,
    DwmSettings_GetPreferenceFloat,
    DwmSettings_ReadRegistryDwords,
    DwmSettings_GetPreferenceString,
    DwmSettings_ReadOnlyMode,
    DwmSettings_CheckPolicy,
    DwmSettings_CheckPreference
};

static HRESULT STDMETHODCALLTYPE
DwmAppHost_QueryInterface(IUnknown *Interface, REFIID InterfaceId, PVOID *Object)
{
    if (Object == NULL)
        return E_POINTER;
    *Object = NULL;
    if (!IsEqualIID(InterfaceId, &IID_IUnknown) &&
        !IsEqualIID(InterfaceId, &IID_IDwmApplicationHost) &&
        !IsEqualIID(InterfaceId, &IID_IWeakReference))
        return E_NOINTERFACE;

    *Object = Interface;
    IUnknown_AddRef(Interface);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE
DwmAppHost_AddRef(IUnknown *Interface)
{
    DWM_APP_HOST *Host = CONTAINING_RECORD(Interface, DWM_APP_HOST,
                                           IUnknown_iface);
    return (ULONG)InterlockedIncrement(&Host->References);
}

static ULONG STDMETHODCALLTYPE
DwmAppHost_Release(IUnknown *Interface)
{
    DWM_APP_HOST *Host = CONTAINING_RECORD(Interface, DWM_APP_HOST,
                                           IUnknown_iface);
    LONG References = InterlockedDecrement(&Host->References);

    /* The application host has process lifetime. */
    if (References < 1)
    {
        Host->References = 1;
        References = 1;
    }
    return (ULONG)References;
}

static IDwmSettingsManager *STDMETHODCALLTYPE
DwmAppHost_GetSettingsManager(IUnknown *Interface)
{
    DWM_APP_HOST *Host = CONTAINING_RECORD(Interface, DWM_APP_HOST,
                                           IUnknown_iface);
    return &Host->Settings;
}

static DWM_APP_HOST_VTBL g_DwmAppHostVtbl =
{
    DwmAppHost_QueryInterface,
    DwmAppHost_AddRef,
    DwmAppHost_Release,
    DwmAppHost_GetSettingsManager
};

int WINAPI
wWinMain(HINSTANCE Instance, HINSTANCE PreviousInstance,
         LPWSTR CommandLine, int ShowCommand)
{
    DWM_APP_HOST Host;
    HWND NotificationWindow;
    HANDLE InstanceMutex;
    HRESULT Result;
    MSG Message;
    BOOL MessageResult;

    UNREFERENCED_PARAMETER(Instance);
    UNREFERENCED_PARAMETER(PreviousInstance);
    UNREFERENCED_PARAMETER(CommandLine);
    UNREFERENCED_PARAMETER(ShowCommand);

    DwmHostDebugLog("DWM wWinMain: start");
    {
        HKEY Key;
        DWORD Value = 0, Size = sizeof(Value), Type = 0;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                          L"SOFTWARE\\Microsoft\\Windows\\DWM", 0,
                          KEY_QUERY_VALUE, &Key) == ERROR_SUCCESS)
        {
            if (RegQueryValueExW(Key, L"DwmForceKill", NULL, &Type,
                                 (LPBYTE)&Value, &Size) == ERROR_SUCCESS &&
                Type == REG_DWORD && Value == 1)
            {
                DwmHostDebugLog("DWM is Disabled in: 'HKLM\\\\SOFTWARE\\\\Microsoft\\\\Windows\\\\DWM'");
                RegCloseKey(Key);
                return 0;
            }
            RegCloseKey(Key);
        }
    }
    InstanceMutex = CreateMutexW(NULL, TRUE, DwmInstanceMutex);
    if (InstanceMutex != NULL && GetLastError() == ERROR_ALREADY_EXISTS)
    {
        DwmHostDebugLog("DWM wWinMain: already running");
        CloseHandle(InstanceMutex);
        return 0;
    }
    if (InstanceMutex == NULL)
        DwmHostDebugLog("DWM wWinMain: mutex failed %u", GetLastError());
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    /* Composition must not wait behind applications' queued GPU work. */
    (void)D3DKMTSetProcessSchedulingPriorityClass(
        GetCurrentProcess(), D3DKMT_SCHEDULINGPRIORITYCLASS_REALTIME);

    ZeroMemory(&Host, sizeof(Host));
    Host.IUnknown_iface.lpVtbl = (IUnknownVtbl *)&g_DwmAppHostVtbl;
    Host.References = 1;
    Host.Settings.lpVtbl = &g_DwmSettingsVtbl;

    NotificationWindow = DwmCreateNotificationWindow(Instance, &Host);
    if (NotificationWindow == NULL)
    {
        DwmHostDebugLog("DWM wWinMain: notification window failed %u", GetLastError());
        if (InstanceMutex != NULL)
            CloseHandle(InstanceMutex);
        return (int)HRESULT_FROM_WIN32(GetLastError());
    }
    DwmHostDebugLog("DWM wWinMain: notification window created");
    if (!RegisterHotKey(NotificationWindow, 1, MOD_WIN, VK_TAB) &&
        !RegisterHotKey(NotificationWindow, 1, MOD_WIN, VK_F3))
        DwmHostDebugLog("DWM wWinMain: Flip 3D hotkey registration failed %u", GetLastError());

    Result = MilCompositionEngine_Initialize(0x0F, &Host.Connection);
    if (FAILED(Result))
    {
        DwmHostDebugLog("DWM wWinMain: MilCompositionEngine_Initialize failed 0x%08lx", Result);
        DestroyWindow(NotificationWindow);
        if (InstanceMutex != NULL)
            CloseHandle(InstanceMutex);
        return (int)Result;
    }
    DwmHostDebugLog("DWM wWinMain: composition engine ready");

    Result = DwmClientStartup(&Host.IUnknown_iface);
    if (FAILED(Result))
    {
        DwmHostDebugLog("DWM wWinMain: DwmClientStartup failed 0x%08lx", Result);
        DestroyWindow(NotificationWindow);
        if (InstanceMutex != NULL)
            CloseHandle(InstanceMutex);
        return (int)Result;
    }
    DwmHostDebugLog("DWM wWinMain: client startup complete");

    ZeroMemory(&Message, sizeof(Message));
    while ((MessageResult = GetMessageW(&Message, NULL, 0, 0)) != FALSE &&
           MessageResult != (BOOL)-1)
    {
        TranslateMessage(&Message);
        DispatchMessageW(&Message);
    }
    if (IsWindow(NotificationWindow))
        DestroyWindow(NotificationWindow);
    if (MessageResult == (BOOL)-1)
    {
        Result = HRESULT_FROM_WIN32(GetLastError());
        DwmHostDebugLog("DWM wWinMain: message loop failed 0x%08lx", Result);
        if (InstanceMutex != NULL)
            CloseHandle(InstanceMutex);
        return (int)Result;
    }
    DwmHostDebugLog("DWM wWinMain: exit message=0x%08lx lastError=%lu",
                    (ULONG)Message.wParam, GetLastError());
    if (InstanceMutex != NULL)
        CloseHandle(InstanceMutex);
    return (int)Message.wParam;
}
