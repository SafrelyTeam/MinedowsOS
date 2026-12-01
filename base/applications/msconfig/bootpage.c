/*
 * PROJECT:     MinedowsOS Applications
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * FILE:        base/applications/msconfig/bootpage.c
 * PURPOSE:     Boot configuration page message handler
 * COPYRIGHT:   Copyright 2005-2006 Christoph von Wittich <Christoph@ApiViewer.de>
 *              Copyright 2011      Gregor Schneider <Gregor.Schneider@reactos.org>
 *              Copyright 2026      MinedowsOS Team
 */

#include "precomp.h"
#include <stdlib.h>
#include <wchar.h>
#include "bootpage.h"

HWND hBootPage = NULL;

typedef struct _BOOT_SETTINGS
{
    WCHAR szOsName[256];
    WCHAR szSystemPath[MAX_PATH];
    ULONG TimeOut;
    BOOL bSafeBoot;
    BOOL bNoGuiBoot;
    BOOL bBootLog;
    BOOL bBaseVideo;
    BOOL bSos;
    BOOL bMaxMem;
    ULONG ulMaxMem;
    BOOL bNumProc;
    ULONG ulNumProc;
    BOOL bPciLock;
    BOOL bDebug;
    BOOL bDebugPort;
    WCHAR szDebugPort[32];
    BOOL bBaudRate;
    WCHAR szBaudRate[32];
    BOOL bChannel;
    ULONG ulChannel;
} BOOT_SETTINGS;

static BOOT_SETTINGS Settings;

BOOLEAN BcdOpenSystemStore(BOOLEAN Writable, PHKEY Store);
BOOLEAN BcdGetDefaultObjectId(HKEY Store, PWSTR ObjectId, ULONG Chars);

static VOID
ParseSystemStartOptions(LPCWSTR lpszOptions)
{
    WCHAR szUpper[1024];
    LPWSTR p;

    if (!lpszOptions || !*lpszOptions)
        return;

    StringCbCopyW(szUpper, sizeof(szUpper), lpszOptions);
    _wcsupr(szUpper);

    if (wcsstr(szUpper, L"SAFEBOOT"))
        Settings.bSafeBoot = TRUE;

    if (wcsstr(szUpper, L"NOGUIBOOT"))
        Settings.bNoGuiBoot = TRUE;

    if (wcsstr(szUpper, L"BOOTLOG"))
        Settings.bBootLog = TRUE;

    if (wcsstr(szUpper, L"BASEVIDEO"))
        Settings.bBaseVideo = TRUE;

    if (wcsstr(szUpper, L"SOS"))
        Settings.bSos = TRUE;

    if (wcsstr(szUpper, L"PCILOCK"))
        Settings.bPciLock = TRUE;

    if (wcsstr(szUpper, L"DEBUG"))
        Settings.bDebug = TRUE;

    p = wcsstr(szUpper, L"DEBUGPORT=");
    if (p)
    {
        WCHAR szVal[32];
        ULONG len = 0;
        p += 10;
        while (*p && *p != L' ' && *p != L'/' && len < 31)
        {
            szVal[len++] = *p++;
        }
        szVal[len] = L'\0';
        StringCbCopyW(Settings.szDebugPort, sizeof(Settings.szDebugPort), szVal);
        Settings.bDebugPort = TRUE;
    }

    p = wcsstr(szUpper, L"BAUDRATE=");
    if (p)
    {
        WCHAR szVal[32];
        ULONG len = 0;
        p += 9;
        while (*p && *p != L' ' && *p != L'/' && len < 31)
        {
            szVal[len++] = *p++;
        }
        szVal[len] = L'\0';
        StringCbCopyW(Settings.szBaudRate, sizeof(Settings.szBaudRate), szVal);
        Settings.bBaudRate = TRUE;
    }

    p = wcsstr(szUpper, L"CHANNEL=");
    if (p)
    {
        Settings.ulChannel = _wtoi(p + 8);
        Settings.bChannel = TRUE;
    }

    p = wcsstr(szUpper, L"MAXMEM=");
    if (p)
    {
        Settings.ulMaxMem = _wtoi(p + 7);
        Settings.bMaxMem = TRUE;
    }

    p = wcsstr(szUpper, L"NUMPROC=");
    if (p)
    {
        Settings.ulNumProc = _wtoi(p + 8);
        Settings.bNumProc = TRUE;
    }
}

static BOOL
LoadBootSettings(HWND hDlg)
{
    HKEY hKey;
    WCHAR szWinDir[MAX_PATH];
    WCHAR szEntry[512];
    WCHAR szOptions[1024];
    DWORD dwType = 0, dwSize = 0;
    HWND hListBox;
    LONG res;

    ZeroMemory(&Settings, sizeof(Settings));
    Settings.TimeOut = 30;

    StringCbCopyW(Settings.szOsName, sizeof(Settings.szOsName), L"MinedowsOS");
    res = RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                        L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                        0, KEY_QUERY_VALUE, &hKey);
    if (res == ERROR_SUCCESS)
    {
        dwSize = sizeof(Settings.szOsName);
        RegQueryValueExW(hKey, L"ProductName", NULL, &dwType,
                         (LPBYTE)Settings.szOsName, &dwSize);
        RegCloseKey(hKey);
    }

    GetWindowsDirectoryW(szWinDir, MAX_PATH);
    StringCbCopyW(Settings.szSystemPath, sizeof(Settings.szSystemPath), szWinDir);

    hListBox = GetDlgItem(hDlg, IDC_LIST_BOX);
    StringCbPrintfW(szEntry, sizeof(szEntry), L"%s (%s) : Current OS; Default OS",
                    Settings.szOsName, Settings.szSystemPath);
    SendMessageW(hListBox, LB_RESETCONTENT, 0, 0);
    SendMessageW(hListBox, LB_ADDSTRING, 0, (LPARAM)szEntry);
    SendMessageW(hListBox, LB_SETCURSEL, 0, 0);

    {
        HKEY hBcdStore = NULL;
        WCHAR szDefaultId[64];
        WCHAR szLoPath[128];
        HKEY hKey = NULL;

        if (BcdOpenSystemStore(FALSE, &hBcdStore) &&
            BcdGetDefaultObjectId(hBcdStore, szDefaultId, ARRAYSIZE(szDefaultId)))
        {
            StringCbPrintfW(szLoPath, sizeof(szLoPath),
                            L"Objects\\%s\\Elements\\12000030", szDefaultId);
            if (RegOpenKeyExW(hBcdStore, szLoPath, 0, KEY_QUERY_VALUE, &hKey) == ERROR_SUCCESS)
            {
                dwSize = sizeof(szOptions);
                LSTATUS st = RegQueryValueExW(hKey, L"Element", NULL, &dwType,
                                              (LPBYTE)szOptions, &dwSize);
                if (st == ERROR_SUCCESS && dwType == REG_SZ)
                {
                    ParseSystemStartOptions(szOptions);
                }
                RegCloseKey(hKey);
            }
            RegCloseKey(hBcdStore);
        }
    }

    CheckDlgButton(hDlg, IDC_CBX_SAFE_BOOT, Settings.bSafeBoot ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hDlg, IDC_CBX_NO_GUI_BOOT, Settings.bNoGuiBoot ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hDlg, IDC_CBX_BOOT_LOG, Settings.bBootLog ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hDlg, IDC_CBX_BASE_VIDEO, Settings.bBaseVideo ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hDlg, IDC_CBX_SOS, Settings.bSos ? BST_CHECKED : BST_UNCHECKED);
    SetDlgItemInt(hDlg, IDC_TXT_BOOT_TIMEOUT, Settings.TimeOut, FALSE);

    EnableWindow(GetDlgItem(hDlg, IDC_CBX_SAFE_BOOT), TRUE);
    EnableWindow(GetDlgItem(hDlg, IDC_CBX_NO_GUI_BOOT), TRUE);
    EnableWindow(GetDlgItem(hDlg, IDC_CBX_BOOT_LOG), TRUE);
    EnableWindow(GetDlgItem(hDlg, IDC_CBX_BASE_VIDEO), TRUE);
    EnableWindow(GetDlgItem(hDlg, IDC_CBX_SOS), TRUE);
    EnableWindow(GetDlgItem(hDlg, IDC_BTN_ADVANCED_OPTIONS), TRUE);
    EnableWindow(GetDlgItem(hDlg, IDC_TXT_BOOT_TIMEOUT), TRUE);

    EnableWindow(GetDlgItem(hDlg, IDC_BTN_CHECK_BOOT_PATH), FALSE);
    EnableWindow(GetDlgItem(hDlg, IDC_BTN_SET_DEFAULT_BOOT), FALSE);
    EnableWindow(GetDlgItem(hDlg, IDC_BTN_MOVE_UP_BOOT_OPTION), FALSE);
    EnableWindow(GetDlgItem(hDlg, IDC_BTN_MOVE_DOWN_BOOT_OPTION), FALSE);

    return TRUE;
}

VOID
SaveBootSettings(VOID)
{
    WCHAR szOptions[1024];
    WCHAR szDrive[MAX_PATH];
    WCHAR szIniPath[MAX_PATH];
    FILE *fp;

    if (hBootPage)
    {
        Settings.bSafeBoot = (IsDlgButtonChecked(hBootPage, IDC_CBX_SAFE_BOOT) == BST_CHECKED);
        Settings.bNoGuiBoot = (IsDlgButtonChecked(hBootPage, IDC_CBX_NO_GUI_BOOT) == BST_CHECKED);
        Settings.bBootLog = (IsDlgButtonChecked(hBootPage, IDC_CBX_BOOT_LOG) == BST_CHECKED);
        Settings.bBaseVideo = (IsDlgButtonChecked(hBootPage, IDC_CBX_BASE_VIDEO) == BST_CHECKED);
        Settings.bSos = (IsDlgButtonChecked(hBootPage, IDC_CBX_SOS) == BST_CHECKED);
        Settings.TimeOut = GetDlgItemInt(hBootPage, IDC_TXT_BOOT_TIMEOUT, NULL, FALSE);
    }

    StringCbCopyW(szOptions, sizeof(szOptions), L" NOEXECUTE=OPTIN");

    if (Settings.bSafeBoot)
        StringCbCatW(szOptions, sizeof(szOptions), L"  SAFEBOOT:MINIMAL");

    if (Settings.bNoGuiBoot)
        StringCbCatW(szOptions, sizeof(szOptions), L"  NOGUIBOOT");

    if (Settings.bBootLog)
        StringCbCatW(szOptions, sizeof(szOptions), L"  BOOTLOG");

    if (Settings.bBaseVideo)
        StringCbCatW(szOptions, sizeof(szOptions), L"  BASEVIDEO");

    if (Settings.bSos)
        StringCbCatW(szOptions, sizeof(szOptions), L"  SOS");

    if (Settings.bDebug)
        StringCbCatW(szOptions, sizeof(szOptions), L"  DEBUG");

    if (Settings.bDebugPort && Settings.szDebugPort[0])
    {
        StringCbCatW(szOptions, sizeof(szOptions), L"  DEBUGPORT=");
        StringCbCatW(szOptions, sizeof(szOptions), Settings.szDebugPort);
    }

    if (Settings.bBaudRate && Settings.szBaudRate[0])
    {
        StringCbCatW(szOptions, sizeof(szOptions), L"  BAUDRATE=");
        StringCbCatW(szOptions, sizeof(szOptions), Settings.szBaudRate);
    }

    if (Settings.bChannel && Settings.ulChannel)
    {
        WCHAR szChan[32];
        StringCbPrintfW(szChan, sizeof(szChan), L"  CHANNEL=%lu", Settings.ulChannel);
        StringCbCatW(szOptions, sizeof(szOptions), szChan);
    }

    if (Settings.bMaxMem && Settings.ulMaxMem)
    {
        WCHAR szMem[32];
        StringCbPrintfW(szMem, sizeof(szMem), L"  MAXMEM=%lu", Settings.ulMaxMem);
        StringCbCatW(szOptions, sizeof(szOptions), szMem);
    }

    if (Settings.bNumProc && Settings.ulNumProc)
    {
        WCHAR szProc[32];
        StringCbPrintfW(szProc, sizeof(szProc), L"  NUMPROC=%lu", Settings.ulNumProc);
        StringCbCatW(szOptions, sizeof(szOptions), szProc);
    }

    if (Settings.bPciLock)
        StringCbCatW(szOptions, sizeof(szOptions), L"  PCILOCK");

    /* Do not write SystemStartOptions directly; the kernel derives it from
       the BCD store at boot, matching normal Windows behavior. */

    GetWindowsDirectoryW(szDrive, MAX_PATH);
    if (szDrive[0] && szDrive[1] == L':')
    {
        szDrive[2] = L'\\';
        szDrive[3] = L'\0';
        StringCbPrintfW(szIniPath, sizeof(szIniPath), L"%sfreeldr.ini", szDrive);
        fp = _wfopen(szIniPath, L"r+t");
        if (fp)
        {
            fclose(fp);
            WCHAR szTimeoutStr[16];
            StringCbPrintfW(szTimeoutStr, sizeof(szTimeoutStr), L"%lu", Settings.TimeOut);
            WritePrivateProfileStringW(L"FREELOADER", L"TimeOut", szTimeoutStr, szIniPath);
            WritePrivateProfileStringW(L"ReactOS", L"Options", szOptions, szIniPath);
        }
    }

    /* Mirror the debug settings into the system BCD store so UEFI/winload
       boots pick them up (freeldr.ini only covers legacy FreeLoader boots). */
    {
        HKEY hBcdStore = NULL;
        WCHAR szDefaultId[64];

        if (BcdOpenSystemStore(TRUE, &hBcdStore) &&
            BcdGetDefaultObjectId(hBcdStore, szDefaultId, ARRAYSIZE(szDefaultId)))
        {
            BYTE bDebugData[8] = {0};
            WCHAR szPath[128];

            bDebugData[0] = Settings.bDebug ? 1 : 0;

            /* Also publish the full option string via loadoptions so the
               kernel receives DEBUG/DEBUGPORT/BAUDRATE even if the BCD
               debug-settings inheritance chain is missing. */
            {
                WCHAR szLoPath[128];
                StringCbPrintfW(szLoPath, sizeof(szLoPath), L"Objects\\%s\\Elements\\12000030", szDefaultId);
                {
                    HKEY hKey;
                    LSTATUS st = RegCreateKeyExW(hBcdStore, szLoPath, 0, NULL, REG_OPTION_BACKUP_RESTORE, KEY_SET_VALUE | KEY_CREATE_SUB_KEY, NULL, &hKey, NULL);
                    if (st == ERROR_SUCCESS)
                    {
                        RegSetValueExW(hKey, L"Element", 0, REG_SZ, (const BYTE *)szOptions,
                                       (DWORD)((wcslen(szOptions) + 1) * sizeof(WCHAR)));
                        RegCloseKey(hKey);
                    }
                }
            }

            StringCbPrintfW(szPath, sizeof(szPath), L"Objects\\%s\\Elements\\260000a0", szDefaultId);
            {
                HKEY hKey;
                if (RegCreateKeyExW(hBcdStore, szPath, 0, NULL, REG_OPTION_BACKUP_RESTORE, KEY_SET_VALUE | KEY_CREATE_SUB_KEY, NULL, &hKey, NULL) == ERROR_SUCCESS)
                {
                    RegSetValueExW(hKey, L"Element", 0, REG_BINARY, bDebugData, sizeof(bDebugData));
                    RegCloseKey(hKey);
                }
            }

            {
                BYTE bValue[8] = {0};
                bValue[0] = Settings.bSos ? 1 : 0;
                StringCbPrintfW(szPath, sizeof(szPath), L"Objects\\%s\\Elements\\26000091", szDefaultId);
                HKEY hKey;
                if (RegCreateKeyExW(hBcdStore, szPath, 0, NULL, REG_OPTION_BACKUP_RESTORE, KEY_SET_VALUE | KEY_CREATE_SUB_KEY, NULL, &hKey, NULL) == ERROR_SUCCESS)
                {
                    RegSetValueExW(hKey, L"Element", 0, REG_BINARY, bValue, sizeof(bValue));
                    RegCloseKey(hKey);
                }
            }

            {
                BYTE bValue[8] = {0};
                bValue[0] = Settings.bBootLog ? 1 : 0;
                StringCbPrintfW(szPath, sizeof(szPath), L"Objects\\%s\\Elements\\26000090", szDefaultId);
                HKEY hKey;
                if (RegCreateKeyExW(hBcdStore, szPath, 0, NULL, REG_OPTION_BACKUP_RESTORE, KEY_SET_VALUE | KEY_CREATE_SUB_KEY, NULL, &hKey, NULL) == ERROR_SUCCESS)
                {
                    RegSetValueExW(hKey, L"Element", 0, REG_BINARY, bValue, sizeof(bValue));
                    RegCloseKey(hKey);
                }
            }

            {
                BYTE bValue[8] = {0};
                bValue[0] = Settings.bBaseVideo ? 1 : 0;
                StringCbPrintfW(szPath, sizeof(szPath), L"Objects\\%s\\Elements\\26000040", szDefaultId);
                HKEY hKey;
                if (RegCreateKeyExW(hBcdStore, szPath, 0, NULL, REG_OPTION_BACKUP_RESTORE, KEY_SET_VALUE | KEY_CREATE_SUB_KEY, NULL, &hKey, NULL) == ERROR_SUCCESS)
                {
                    RegSetValueExW(hKey, L"Element", 0, REG_BINARY, bValue, sizeof(bValue));
                    RegCloseKey(hKey);
                }
            }

            {
                BYTE bValue[8] = {0};
                bValue[0] = Settings.bNoGuiBoot ? 1 : 0;
                StringCbPrintfW(szPath, sizeof(szPath), L"Objects\\%s\\Elements\\26000041", szDefaultId);
                HKEY hKey;
                if (RegCreateKeyExW(hBcdStore, szPath, 0, NULL, REG_OPTION_BACKUP_RESTORE, KEY_SET_VALUE | KEY_CREATE_SUB_KEY, NULL, &hKey, NULL) == ERROR_SUCCESS)
                {
                    RegSetValueExW(hKey, L"Element", 0, REG_BINARY, bValue, sizeof(bValue));
                    RegCloseKey(hKey);
                }
            }

            {
                StringCbPrintfW(szPath, sizeof(szPath), L"Objects\\%s\\Elements\\25000080", szDefaultId);
                HKEY hKey;
                if (RegCreateKeyExW(hBcdStore, szPath, 0, NULL, REG_OPTION_BACKUP_RESTORE, KEY_SET_VALUE | KEY_CREATE_SUB_KEY, NULL, &hKey, NULL) == ERROR_SUCCESS)
                {
                    if (Settings.bSafeBoot)
                    {
                        ULONGLONG Value = 0;
                        RegSetValueExW(hKey, L"Element", 0, REG_BINARY, (const BYTE *)&Value, sizeof(Value));
                    }
                    else
                    {
                        RegDeleteValueW(hKey, L"Element");
                    }
                    RegCloseKey(hKey);
                }
            }

            {
                StringCbPrintfW(szPath, sizeof(szPath), L"Objects\\%s\\Elements\\25000061", szDefaultId);
                HKEY hKey;
                if (RegCreateKeyExW(hBcdStore, szPath, 0, NULL, REG_OPTION_BACKUP_RESTORE, KEY_SET_VALUE | KEY_CREATE_SUB_KEY, NULL, &hKey, NULL) == ERROR_SUCCESS)
                {
                    if (Settings.bNumProc && Settings.ulNumProc)
                    {
                        ULONGLONG Value = Settings.ulNumProc;
                        RegSetValueExW(hKey, L"Element", 0, REG_BINARY, (const BYTE *)&Value, sizeof(Value));
                    }
                    else
                    {
                        RegDeleteValueW(hKey, L"Element");
                    }
                    RegCloseKey(hKey);
                }
            }
            if (Settings.bDebug && Settings.bDebugPort && Settings.szDebugPort[0] &&
                Settings.bBaudRate && Settings.szBaudRate[0])
            {
                ULONGLONG Port = 0, BaudRate = 0;

                if ((Settings.szDebugPort[0] == L'C' || Settings.szDebugPort[0] == L'c') &&
                    (Settings.szDebugPort[1] == L'O' || Settings.szDebugPort[1] == L'o') &&
                    (Settings.szDebugPort[2] == L'M' || Settings.szDebugPort[2] == L'm') &&
                    Settings.szDebugPort[3] >= L'1' && Settings.szDebugPort[3] <= L'4' &&
                    Settings.szDebugPort[4] == L'\0')
                {
                    Port = Settings.szDebugPort[3] - L'0';
                }

                BaudRate = _wtoi(Settings.szBaudRate);

                if (Port >= 1 && Port <= 4 && BaudRate != 0)
                {
                    ULONGLONG Type = 0;
                    WCHAR szDbgPath[128];

                    StringCbPrintfW(szDbgPath, sizeof(szDbgPath), L"Objects\\{4636856e-540f-4170-a130-a84776f4c654}\\Elements\\15000011");
                    {
                        HKEY hKey;
                        if (RegCreateKeyExW(hBcdStore, szDbgPath, 0, NULL, REG_OPTION_BACKUP_RESTORE, KEY_SET_VALUE, NULL, &hKey, NULL) == ERROR_SUCCESS)
                        {
                            RegSetValueExW(hKey, L"Element", 0, REG_BINARY, (const BYTE *)&Type, sizeof(Type));
                            RegCloseKey(hKey);
                        }
                    }

                    StringCbPrintfW(szDbgPath, sizeof(szDbgPath), L"Objects\\{4636856e-540f-4170-a130-a84776f4c654}\\Elements\\15000013");
                    {
                        HKEY hKey;
                        if (RegCreateKeyExW(hBcdStore, szDbgPath, 0, NULL, REG_OPTION_BACKUP_RESTORE, KEY_SET_VALUE, NULL, &hKey, NULL) == ERROR_SUCCESS)
                        {
                            RegSetValueExW(hKey, L"Element", 0, REG_BINARY, (const BYTE *)&Port, sizeof(Port));
                            RegCloseKey(hKey);
                        }
                    }

                    StringCbPrintfW(szDbgPath, sizeof(szDbgPath), L"Objects\\{4636856e-540f-4170-a130-a84776f4c654}\\Elements\\15000014");
                    {
                        HKEY hKey;
                        if (RegCreateKeyExW(hBcdStore, szDbgPath, 0, NULL, REG_OPTION_BACKUP_RESTORE, KEY_SET_VALUE, NULL, &hKey, NULL) == ERROR_SUCCESS)
                        {
                            RegSetValueExW(hKey, L"Element", 0, REG_BINARY, (const BYTE *)&BaudRate, sizeof(BaudRate));
                            RegCloseKey(hKey);
                        }
                    }
                }
            }

            {
                HANDLE hToken;
                TOKEN_PRIVILEGES Priv, Prev[2];
                LUID Luid;
                DWORD PrevSize = sizeof(Prev[0]);
                if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken))
                {
                    if (LookupPrivilegeValueW(NULL, SE_RESTORE_NAME, &Luid))
                    {
                        Priv.PrivilegeCount = 1;
                        Priv.Privileges[0].Luid = Luid;
                        Priv.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
                        AdjustTokenPrivileges(hToken, FALSE, &Priv, sizeof(Prev[0]), &Prev[0], &PrevSize);
                    }
                    if (LookupPrivilegeValueW(NULL, SE_BACKUP_NAME, &Luid))
                    {
                        Priv.PrivilegeCount = 1;
                        Priv.Privileges[0].Luid = Luid;
                        Priv.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
                        AdjustTokenPrivileges(hToken, FALSE, &Priv, sizeof(Prev[1]), &Prev[1], &PrevSize);
                    }
                    RegFlushKey(hBcdStore);
                    AdjustTokenPrivileges(hToken, FALSE, &Prev[1], 0, NULL, NULL);
                    AdjustTokenPrivileges(hToken, FALSE, &Prev[0], 0, NULL, NULL);
                    CloseHandle(hToken);
                }
                else
                {
                    RegFlushKey(hBcdStore);
                }
            }
            RegCloseKey(hBcdStore);
        }
    }
}

static INT_PTR CALLBACK
BootAdvancedPageWndProc(HWND hDlg, UINT message, WPARAM wParam, LPARAM lParam)
{
    SYSTEM_INFO si;
    WCHAR szBuf[32];
    ULONG i;
    INT iSel;

    switch (message)
    {
        case WM_INITDIALOG:
            GetSystemInfo(&si);

            SendDlgItemMessageW(hDlg, IDC_DRP_NUM_PROC, CB_RESETCONTENT, 0, 0);
            for (i = 1; i <= max(si.dwNumberOfProcessors, 1); ++i)
            {
                StringCbPrintfW(szBuf, sizeof(szBuf), L"%lu", i);
                SendDlgItemMessageW(hDlg, IDC_DRP_NUM_PROC, CB_ADDSTRING, 0, (LPARAM)szBuf);
            }
            if (Settings.bNumProc && Settings.ulNumProc >= 1 && Settings.ulNumProc <= si.dwNumberOfProcessors)
                SendDlgItemMessageW(hDlg, IDC_DRP_NUM_PROC, CB_SETCURSEL, Settings.ulNumProc - 1, 0);
            else
                SendDlgItemMessageW(hDlg, IDC_DRP_NUM_PROC, CB_SETCURSEL, 0, 0);

            CheckDlgButton(hDlg, IDC_CBX_NUM_PROC, Settings.bNumProc ? BST_CHECKED : BST_UNCHECKED);
            EnableWindow(GetDlgItem(hDlg, IDC_DRP_NUM_PROC), Settings.bNumProc);

            CheckDlgButton(hDlg, IDC_CBX_MAX_MEM, Settings.bMaxMem ? BST_CHECKED : BST_UNCHECKED);
            if (Settings.bMaxMem && Settings.ulMaxMem)
                SetDlgItemInt(hDlg, IDC_TXT_MAX_MEM, Settings.ulMaxMem, FALSE);
            EnableWindow(GetDlgItem(hDlg, IDC_TXT_MAX_MEM), Settings.bMaxMem);
            EnableWindow(GetDlgItem(hDlg, IDC_SCR_MAX_MEM), Settings.bMaxMem);

            CheckDlgButton(hDlg, IDC_CBX_PCI_LOCK, Settings.bPciLock ? BST_CHECKED : BST_UNCHECKED);
            CheckDlgButton(hDlg, IDC_CBX_DEBUG, Settings.bDebug ? BST_CHECKED : BST_UNCHECKED);

            SendDlgItemMessageW(hDlg, IDC_DRP_DEBUG_PORT, CB_RESETCONTENT, 0, 0);
            SendDlgItemMessageW(hDlg, IDC_DRP_DEBUG_PORT, CB_ADDSTRING, 0, (LPARAM)L"COM1");
            SendDlgItemMessageW(hDlg, IDC_DRP_DEBUG_PORT, CB_ADDSTRING, 0, (LPARAM)L"COM2");
            SendDlgItemMessageW(hDlg, IDC_DRP_DEBUG_PORT, CB_ADDSTRING, 0, (LPARAM)L"COM3");
            SendDlgItemMessageW(hDlg, IDC_DRP_DEBUG_PORT, CB_ADDSTRING, 0, (LPARAM)L"COM4");
            SendDlgItemMessageW(hDlg, IDC_DRP_DEBUG_PORT, CB_ADDSTRING, 0, (LPARAM)L"1394");
            SendDlgItemMessageW(hDlg, IDC_DRP_DEBUG_PORT, CB_ADDSTRING, 0, (LPARAM)L"USB");
            if (Settings.bDebugPort && Settings.szDebugPort[0])
            {
                iSel = (INT)SendDlgItemMessageW(hDlg, IDC_DRP_DEBUG_PORT, CB_FINDSTRINGEXACT,
                                                (WPARAM)-1, (LPARAM)Settings.szDebugPort);
                SendDlgItemMessageW(hDlg, IDC_DRP_DEBUG_PORT, CB_SETCURSEL,
                                    (iSel == CB_ERR) ? 0 : iSel, 0);
            }
            else
                SendDlgItemMessageW(hDlg, IDC_DRP_DEBUG_PORT, CB_SETCURSEL, 0, 0);

            CheckDlgButton(hDlg, IDC_CBX_DEBUG_PORT, Settings.bDebugPort ? BST_CHECKED : BST_UNCHECKED);
            EnableWindow(GetDlgItem(hDlg, IDC_DRP_DEBUG_PORT), Settings.bDebugPort);

            SendDlgItemMessageW(hDlg, IDC_DRP_DRP_BAUD_RATE, CB_RESETCONTENT, 0, 0);
            SendDlgItemMessageW(hDlg, IDC_DRP_DRP_BAUD_RATE, CB_ADDSTRING, 0, (LPARAM)L"9600");
            SendDlgItemMessageW(hDlg, IDC_DRP_DRP_BAUD_RATE, CB_ADDSTRING, 0, (LPARAM)L"19200");
            SendDlgItemMessageW(hDlg, IDC_DRP_DRP_BAUD_RATE, CB_ADDSTRING, 0, (LPARAM)L"38400");
            SendDlgItemMessageW(hDlg, IDC_DRP_DRP_BAUD_RATE, CB_ADDSTRING, 0, (LPARAM)L"57600");
            SendDlgItemMessageW(hDlg, IDC_DRP_DRP_BAUD_RATE, CB_ADDSTRING, 0, (LPARAM)L"115200");
            if (Settings.bBaudRate && Settings.szBaudRate[0])
            {
                iSel = (INT)SendDlgItemMessageW(hDlg, IDC_DRP_DRP_BAUD_RATE, CB_FINDSTRINGEXACT,
                                                (WPARAM)-1, (LPARAM)Settings.szBaudRate);
                SendDlgItemMessageW(hDlg, IDC_DRP_DRP_BAUD_RATE, CB_SETCURSEL,
                                    (iSel == CB_ERR) ? 4 : iSel, 0);
            }
            else
                SendDlgItemMessageW(hDlg, IDC_DRP_DRP_BAUD_RATE, CB_SETCURSEL, 4, 0);

            CheckDlgButton(hDlg, IDC_CBX_BAUD_RATE, Settings.bBaudRate ? BST_CHECKED : BST_UNCHECKED);
            EnableWindow(GetDlgItem(hDlg, IDC_DRP_DRP_BAUD_RATE), Settings.bBaudRate);

            CheckDlgButton(hDlg, IDC_CBX_CHANNEL, Settings.bChannel ? BST_CHECKED : BST_UNCHECKED);
            if (Settings.bChannel && Settings.ulChannel)
                SetDlgItemInt(hDlg, IDC_TXT_CHANNEL, Settings.ulChannel, FALSE);
            EnableWindow(GetDlgItem(hDlg, IDC_TXT_CHANNEL), Settings.bChannel);
            EnableWindow(GetDlgItem(hDlg, IDC_SCR_CHANNEL), Settings.bChannel);

            return TRUE;

        case WM_COMMAND:
            switch (LOWORD(wParam))
            {
                case IDC_CBX_NUM_PROC:
                    if (HIWORD(wParam) == BN_CLICKED)
                        CheckDlgButton(hDlg, IDC_CBX_NUM_PROC,
                            IsDlgButtonChecked(hDlg, IDC_CBX_NUM_PROC) == BST_CHECKED ? BST_UNCHECKED : BST_CHECKED);
                    EnableWindow(GetDlgItem(hDlg, IDC_DRP_NUM_PROC),
                                 IsDlgButtonChecked(hDlg, IDC_CBX_NUM_PROC) == BST_CHECKED);
                    break;

                case IDC_CBX_MAX_MEM:
                    if (HIWORD(wParam) == BN_CLICKED)
                        CheckDlgButton(hDlg, IDC_CBX_MAX_MEM,
                            IsDlgButtonChecked(hDlg, IDC_CBX_MAX_MEM) == BST_CHECKED ? BST_UNCHECKED : BST_CHECKED);
                    EnableWindow(GetDlgItem(hDlg, IDC_TXT_MAX_MEM),
                                 IsDlgButtonChecked(hDlg, IDC_CBX_MAX_MEM) == BST_CHECKED);
                    EnableWindow(GetDlgItem(hDlg, IDC_SCR_MAX_MEM),
                                 IsDlgButtonChecked(hDlg, IDC_CBX_MAX_MEM) == BST_CHECKED);
                    break;

                case IDC_CBX_PCI_LOCK:
                    if (HIWORD(wParam) == BN_CLICKED)
                        CheckDlgButton(hDlg, IDC_CBX_PCI_LOCK,
                            IsDlgButtonChecked(hDlg, IDC_CBX_PCI_LOCK) == BST_CHECKED ? BST_UNCHECKED : BST_CHECKED);
                    break;

                case IDC_CBX_DEBUG:
                    if (HIWORD(wParam) == BN_CLICKED)
                        CheckDlgButton(hDlg, IDC_CBX_DEBUG,
                            IsDlgButtonChecked(hDlg, IDC_CBX_DEBUG) == BST_CHECKED ? BST_UNCHECKED : BST_CHECKED);
                    break;

                case IDC_CBX_DEBUG_PORT:
                    if (HIWORD(wParam) == BN_CLICKED)
                        CheckDlgButton(hDlg, IDC_CBX_DEBUG_PORT,
                            IsDlgButtonChecked(hDlg, IDC_CBX_DEBUG_PORT) == BST_CHECKED ? BST_UNCHECKED : BST_CHECKED);
                    EnableWindow(GetDlgItem(hDlg, IDC_DRP_DEBUG_PORT),
                                 IsDlgButtonChecked(hDlg, IDC_CBX_DEBUG_PORT) == BST_CHECKED);
                    break;

                case IDC_CBX_BAUD_RATE:
                    if (HIWORD(wParam) == BN_CLICKED)
                        CheckDlgButton(hDlg, IDC_CBX_BAUD_RATE,
                            IsDlgButtonChecked(hDlg, IDC_CBX_BAUD_RATE) == BST_CHECKED ? BST_UNCHECKED : BST_CHECKED);
                    EnableWindow(GetDlgItem(hDlg, IDC_DRP_DRP_BAUD_RATE),
                                 IsDlgButtonChecked(hDlg, IDC_CBX_BAUD_RATE) == BST_CHECKED);
                    break;

                case IDC_CBX_CHANNEL:
                    if (HIWORD(wParam) == BN_CLICKED)
                        CheckDlgButton(hDlg, IDC_CBX_CHANNEL,
                            IsDlgButtonChecked(hDlg, IDC_CBX_CHANNEL) == BST_CHECKED ? BST_UNCHECKED : BST_CHECKED);
                    EnableWindow(GetDlgItem(hDlg, IDC_TXT_CHANNEL),
                                 IsDlgButtonChecked(hDlg, IDC_CBX_CHANNEL) == BST_CHECKED);
                    EnableWindow(GetDlgItem(hDlg, IDC_SCR_CHANNEL),
                                 IsDlgButtonChecked(hDlg, IDC_CBX_CHANNEL) == BST_CHECKED);
                    break;

                case IDOK:
                case IDC_OK:
                    Settings.bNumProc = (IsDlgButtonChecked(hDlg, IDC_CBX_NUM_PROC) == BST_CHECKED);
                    if (Settings.bNumProc)
                    {
                        GetDlgItemTextW(hDlg, IDC_DRP_NUM_PROC, szBuf, ARRAYSIZE(szBuf));
                        Settings.ulNumProc = _wtoi(szBuf);
                    }

                    Settings.bMaxMem = (IsDlgButtonChecked(hDlg, IDC_CBX_MAX_MEM) == BST_CHECKED);
                    if (Settings.bMaxMem)
                        Settings.ulMaxMem = GetDlgItemInt(hDlg, IDC_TXT_MAX_MEM, NULL, FALSE);

                    Settings.bPciLock = (IsDlgButtonChecked(hDlg, IDC_CBX_PCI_LOCK) == BST_CHECKED);
                    Settings.bDebug = (IsDlgButtonChecked(hDlg, IDC_CBX_DEBUG) == BST_CHECKED);

                    Settings.bDebugPort = (IsDlgButtonChecked(hDlg, IDC_CBX_DEBUG_PORT) == BST_CHECKED);
                    if (Settings.bDebugPort)
                        GetDlgItemTextW(hDlg, IDC_DRP_DEBUG_PORT, Settings.szDebugPort, ARRAYSIZE(Settings.szDebugPort));

                    Settings.bBaudRate = (IsDlgButtonChecked(hDlg, IDC_CBX_BAUD_RATE) == BST_CHECKED);
                    if (Settings.bBaudRate)
                        GetDlgItemTextW(hDlg, IDC_DRP_DRP_BAUD_RATE, Settings.szBaudRate, ARRAYSIZE(Settings.szBaudRate));

                    Settings.bChannel = (IsDlgButtonChecked(hDlg, IDC_CBX_CHANNEL) == BST_CHECKED);
                    if (Settings.bChannel)
                        Settings.ulChannel = GetDlgItemInt(hDlg, IDC_TXT_CHANNEL, NULL, FALSE);

                    EndDialog(hDlg, IDOK);
                    return TRUE;

                case IDCANCEL:
                case IDC_CANCEL:
                    EndDialog(hDlg, IDCANCEL);
                    return TRUE;
            }
            break;
    }
    return FALSE;
}

INT_PTR CALLBACK
BootPageWndProc(HWND hDlg, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
        case WM_INITDIALOG:
            hBootPage = hDlg;
            SetWindowPos(hDlg, NULL, 10, 32, 0, 0,
                         SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSIZE | SWP_NOZORDER);
            LoadBootSettings(hDlg);
            return TRUE;

        case WM_COMMAND:
            switch (LOWORD(wParam))
            {
                case IDC_BTN_ADVANCED_OPTIONS:
                    if (DialogBoxW(hInst, MAKEINTRESOURCEW(IDD_FREELDR_ADVANCED_PAGE),
                                   hDlg, BootAdvancedPageWndProc) == IDOK)
                    {
                        if (hMainWnd)
                            EnableWindow(GetDlgItem(hMainWnd, IDC_BTN_APPLY), TRUE);
                    }
                    return TRUE;

                case IDC_CBX_SAFE_BOOT:
                case IDC_CBX_NO_GUI_BOOT:
                case IDC_CBX_BOOT_LOG:
                case IDC_CBX_BASE_VIDEO:
                case IDC_CBX_SOS:
                    if (HIWORD(wParam) == BN_CLICKED)
                        CheckDlgButton(hDlg, LOWORD(wParam),
                            IsDlgButtonChecked(hDlg, LOWORD(wParam)) == BST_CHECKED ? BST_UNCHECKED : BST_CHECKED);
                    if (hMainWnd)
                        EnableWindow(GetDlgItem(hMainWnd, IDC_BTN_APPLY), TRUE);
                    return TRUE;

                case IDC_TXT_BOOT_TIMEOUT:
                    if (HIWORD(wParam) == EN_CHANGE && hMainWnd)
                        EnableWindow(GetDlgItem(hMainWnd, IDC_BTN_APPLY), TRUE);
                    return TRUE;
            }
            break;
    }
    return FALSE;
}
