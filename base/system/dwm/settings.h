/*
 * PROJECT:     LiberNT Desktop Window Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Private live settings contract with the desktop settings panel
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif193@gmail.com>
 */

#pragma once

#include <windows.h>
#include <reactos/dwmsettings.h>

#define DWM_SETTINGS_KEY REACTOS_DWM_SETTINGS_KEY
#define DWM_SETTINGS_CLASS L"ReactOS.Dwm.Settings"
#define DWM_SETTINGS_QUERY (WM_USER + 1)

#define DWM_EFFECT_ANIMATIONS 0x01u
#define DWM_EFFECT_SHADOWS    0x02u
#define DWM_EFFECT_BLUR       0x04u
#define DWM_EFFECT_ACRYLIC    0x08u
#define DWM_EFFECT_CONTENT_BLUR 0x10u
#define DWM_EFFECT_ALL        0x1fu

static inline BOOL
DwmReadLoggingSwitch(void)
{
    static const WCHAR LoggingKey[] = L"Software\\Microsoft\\Windows\\DWM";
    static const WCHAR LoggingValue[] = L"DwmLoggingEnabled";
    HKEY Key;
    DWORD Value;
    DWORD Size;
    DWORD Type;
    LONG Error;

    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, LoggingKey, 0,
                          KEY_QUERY_VALUE | KEY_WOW64_64KEY, &Key);
    if (Error != ERROR_SUCCESS)
        return FALSE;
    Size = sizeof(Value);
    Error = RegQueryValueExW(Key, LoggingValue, NULL, &Type,
                             (BYTE *)&Value, &Size);
    RegCloseKey(Key);
    if (Error != ERROR_SUCCESS || Type != REG_DWORD || Size != sizeof(Value))
        return FALSE;
    return Value != 0;
}

static inline BOOL
DwmDebugLoggingEnabled(void)
{
    static DWORD Tick;
    static BOOL Enabled;
    static BOOL Checked;
    DWORD Now = GetTickCount();

    if (!Checked || Now - Tick >= 1000)
    {
        Enabled = DwmReadLoggingSwitch();
        Tick = Now;
        Checked = TRUE;
    }
    return Enabled;
}

static inline void
DwmDebugOutputA(const char *Message)
{
    if (DwmDebugLoggingEnabled())
        OutputDebugStringA(Message);
}

/* Scalar replies from our message-only window, not a Windows DWM ABI.
 * WM_SETTINGCHANGE reloads preferences; QUERY only reports current state. */
#define DWM_SETTINGS_REPLY   0x44570000u
#define DWM_SETTINGS_GPU     0x00000100u
#define DWM_SETTINGS_ERROR   0x00000200u

typedef struct _DWM_SETTINGS
{
    DWORD Effects;
    BOOL Changed;
    BOOL ColorOnlyChanged;
    BOOL NonColorChanged;
    BOOL (*GpuActive)(void);
    DWORD CornerRadius;
    BOOL CornerRadiusSet;
    DWORD DisableModernBorders;
    BOOL DisableModernBordersSet;
    DWORD AccentColor;
    BOOL AccentColorSet;
    DWORD AccentColorInactive;
    BOOL AccentColorInactiveSet;
    DWORD WindowOutline;
    BOOL WindowOutlineSet;
    DWORD ColorPrevalence;
    DWORD SystemUsesLightTheme;
    DWORD RenderType;
} DWM_SETTINGS;

struct _DWM_WIN;

LONG DwmSettingsRead(DWORD *Effects);
LONG DwmSettingsReadCornerRadius(DWORD *Radius);
LONG DwmSettingsReadDisableModernBorders(DWORD *Value);
LONG DwmSettingsReadRenderType(DWORD *Value);
LONG DwmSettingsWrite(DWORD Effect, BOOL Enabled);
BOOL DwmSettingsCompositionAllowed(void);
BOOL DwmSettingsUseMachineCheck(void);
HWND DwmSettingsCreateWindow(HINSTANCE Instance, DWM_SETTINGS *Settings);
LONG DwmSettingsRefresh(DWM_SETTINGS *Settings);
void DwmSettingsApplyWindow(const DWM_SETTINGS *Settings, struct _DWM_WIN *Window);
