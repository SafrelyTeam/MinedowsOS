/*
 * PROJECT:     LiberNT Desktop Window Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Persistent GPU effect preferences and compositor-thread reload
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif193@gmail.com>
 */

#include "settings.h"
#include <reactos/dwmframe.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static const struct
{
    DWORD Effect;
    const WCHAR *Name;
} DwmPreferences[] =
{
    {DWM_EFFECT_SHADOWS, L"EnableShadows"},
    {DWM_EFFECT_BLUR, L"EnableBlur"},
    {DWM_EFFECT_ACRYLIC, L"EnableAcrylic"},
    {DWM_EFFECT_CONTENT_BLUR, L"EnableContentBlur"}
};

static const WCHAR DwmMicrosoftKey[] = L"Software\\Microsoft\\Windows\\DWM";
static const WCHAR DwmPersonalizeKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";

static DWORD g_settingsDebugTick;
static DWORD g_settingsDebugSuppressed;
static char g_settingsDebugLastMessage[1024];

static HANDLE
DwmSettingsOpenDebugLog(void)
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
DwmSettingsDebugWrite(const char *Message, DWORD Length)
{
    DWORD Written;
    HANDLE File;

    File = DwmSettingsOpenDebugLog();
    if (File == INVALID_HANDLE_VALUE)
        return;
    WriteFile(File, Message, Length, &Written, NULL);
    CloseHandle(File);
}

static void
DwmSettingsDebugLog(const char *Format, ...)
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
    if (strcmp(Buffer, g_settingsDebugLastMessage) == 0 &&
        Now - g_settingsDebugTick < 1000)
    {
        g_settingsDebugSuppressed++;
        return;
    }
    if (g_settingsDebugSuppressed != 0)
    {
        SummaryLength = _snprintf(Summary, sizeof(Summary) - 3,
                                  "DWM settings: suppressed %u repeated debug lines",
                                  g_settingsDebugSuppressed);
        if (SummaryLength > 0)
        {
            Summary[SummaryLength++] = '\r';
            Summary[SummaryLength++] = '\n';
            Summary[SummaryLength] = '\0';
            DwmSettingsDebugWrite(Summary, (DWORD)SummaryLength);
        }
        g_settingsDebugSuppressed = 0;
    }

    for (Index = 0; Index < (UINT)Length &&
                    Index < sizeof(g_settingsDebugLastMessage) - 1; ++Index)
        g_settingsDebugLastMessage[Index] = Buffer[Index];
    g_settingsDebugLastMessage[Index] = '\0';
    g_settingsDebugTick = Now;

    Buffer[Length++] = '\r';
    Buffer[Length++] = '\n';
    Buffer[Length] = '\0';
    DwmSettingsDebugWrite(Buffer, (DWORD)Length);
}

static void
DwmSettingsDebugName(const WCHAR *Name, char *Buffer, DWORD Bytes)
{
    DWORD Index;

    if (Bytes == 0)
        return;
    for (Index = 0; Index + 1 < Bytes && Name != NULL && Name[Index] != 0; ++Index)
        Buffer[Index] = (char)Name[Index];
    Buffer[Index] = '\0';
}

static LONG
DwmSettingsWriteValue(const WCHAR *Name, DWORD Value)
{
    HKEY Key;
    LONG Error;

    Error = RegCreateKeyExW(HKEY_CURRENT_USER, DWM_SETTINGS_KEY, 0, NULL, 0,
                            KEY_SET_VALUE, NULL, &Key, NULL);
    if (Error != ERROR_SUCCESS)
        return Error;
    Error = RegSetValueExW(Key, Name, 0, REG_DWORD,
                           (const BYTE *)&Value, sizeof(Value));
    RegCloseKey(Key);
    return Error;
}

static LONG
DwmSettingsWriteMicrosoftValue(const WCHAR *Name, DWORD Value)
{
    HKEY Key;
    LONG Error;

    Error = RegCreateKeyExW(HKEY_CURRENT_USER, DwmMicrosoftKey, 0, NULL, 0,
                            KEY_SET_VALUE, NULL, &Key, NULL);
    if (Error != ERROR_SUCCESS)
        return Error;
    Error = RegSetValueExW(Key, Name, 0, REG_DWORD,
                           (const BYTE *)&Value, sizeof(Value));
    RegCloseKey(Key);
    return Error;
}

static LONG
DwmSettingsReadMergedDwordEx(const WCHAR *Name, DWORD *Value, const char *Consumer)
{
    char NameA[80], KeyA[80];
    DWORD Size = sizeof(*Value), Type;
    HKEY Key;
    LONG Error;

    DwmSettingsDebugName(Name, NameA, sizeof(NameA));
    DwmSettingsDebugName(DwmMicrosoftKey, KeyA, sizeof(KeyA));

    Error = RegOpenKeyExW(HKEY_CURRENT_USER, DwmMicrosoftKey, 0,
                          KEY_QUERY_VALUE | KEY_WOW64_64KEY, &Key);
    if (Error == ERROR_SUCCESS)
    {
        Error = RegQueryValueExW(Key, Name, NULL, &Type, (BYTE *)Value, &Size);
        RegCloseKey(Key);
        if (Error == ERROR_SUCCESS && Type == REG_DWORD && Size == sizeof(*Value))
        {
            DwmSettingsDebugLog("DWM registry: consumer=%s name=%s key=HKCU\\%s source=HKCU value=%u (0x%08lx)",
                                Consumer, NameA, KeyA, *Value, (unsigned long)*Value);
            return ERROR_SUCCESS;
        }
        if (Error == ERROR_SUCCESS)
            DwmSettingsDebugLog("DWM registry: consumer=%s name=%s key=HKCU\\%s source=HKCU bad-type=%lu size=%lu",
                                Consumer, NameA, KeyA, Type, Size);
        else
            DwmSettingsDebugLog("DWM registry: consumer=%s name=%s key=HKCU\\%s source=HKCU missing lastError=%lu",
                                Consumer, NameA, KeyA, Error);
    }
    else
        DwmSettingsDebugLog("DWM registry: consumer=%s name=%s key=HKCU\\%s source=HKCU open-failed lastError=%lu",
                            Consumer, NameA, KeyA, Error);

    Size = sizeof(*Value);
    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, DwmMicrosoftKey, 0,
                          KEY_QUERY_VALUE | KEY_WOW64_64KEY, &Key);
    if (Error != ERROR_SUCCESS)
    {
        DwmSettingsDebugLog("DWM registry: consumer=%s name=%s key=HKLM\\%s source=HKLM missing lastError=%lu",
                            Consumer, NameA, KeyA, Error);
        return Error;
    }
    Error = RegQueryValueExW(Key, Name, NULL, &Type, (BYTE *)Value, &Size);
    RegCloseKey(Key);
    if (Error != ERROR_SUCCESS)
    {
        DwmSettingsDebugLog("DWM registry: consumer=%s name=%s key=HKLM\\%s source=HKLM missing lastError=%lu",
                            Consumer, NameA, KeyA, Error);
        return Error;
    }
    if (Type != REG_DWORD || Size != sizeof(*Value))
    {
        DwmSettingsDebugLog("DWM registry: consumer=%s name=%s key=HKLM\\%s source=HKLM bad-type=%lu size=%lu",
                            Consumer, NameA, KeyA, Type, Size);
        return ERROR_DATATYPE_MISMATCH;
    }
    DwmSettingsDebugLog("DWM registry: consumer=%s name=%s key=HKLM\\%s source=HKLM value=%u (0x%08lx)",
                        Consumer, NameA, KeyA, *Value, (unsigned long)*Value);
    return ERROR_SUCCESS;
}

static DWORD
DwmSettingsReadPersonalizeDword(LPCWSTR Name, DWORD DefaultValue)
{
    char KeyA[128], NameA[64];
    DWORD Value = DefaultValue;
    DWORD Size = sizeof(Value), Type;
    HKEY Key;
    LONG Error;

    DwmSettingsDebugName(DwmPersonalizeKey, KeyA, sizeof(KeyA));
    DwmSettingsDebugName(Name, NameA, sizeof(NameA));
    Error = RegOpenKeyExW(HKEY_CURRENT_USER, DwmPersonalizeKey, 0, KEY_QUERY_VALUE, &Key);
    if (Error != ERROR_SUCCESS)
    {
        DwmSettingsDebugLog("DWM registry: consumer=Personalize name=%s key=HKCU\\%s source=HKCU open-failed lastError=%lu value=%u",
                            NameA, KeyA, Error, DefaultValue);
        return DefaultValue;
    }
    Error = RegQueryValueExW(Key, Name, NULL, &Type,
                             (BYTE *)&Value, &Size);
    RegCloseKey(Key);
    if (Error != ERROR_SUCCESS)
    {
        DwmSettingsDebugLog("DWM registry: consumer=Personalize name=%s key=HKCU\\%s source=HKCU missing lastError=%lu value=%u",
                            NameA, KeyA, Error, DefaultValue);
        return DefaultValue;
    }
    if (Type != REG_DWORD || Size != sizeof(Value))
    {
        DwmSettingsDebugLog("DWM registry: consumer=Personalize name=%s key=HKCU\\%s source=HKCU bad-type=%lu size=%lu value=%u",
                            NameA, KeyA, Type, Size, DefaultValue);
        return DefaultValue;
    }
    DwmSettingsDebugLog("DWM registry: consumer=Personalize name=%s key=HKCU\\%s source=HKCU value=%u",
                        NameA, KeyA, Value);
    return Value;
}

static DWORD
DwmSettingsReadTransparency(void)
{
    return DwmSettingsReadPersonalizeDword(L"EnableTransparency", 1);
}

BOOL
DwmSettingsCompositionAllowed(void)
{
    DWORD Value;

    if (DwmSettingsReadMergedDwordEx(L"Composition", &Value, "CompositionAllowed") ==
            ERROR_SUCCESS && !Value)
        return FALSE;
    if (DwmSettingsReadMergedDwordEx(L"CompositionPolicy", &Value,
                                     "CompositionAllowed") == ERROR_SUCCESS &&
        Value != 2)
        return FALSE;
    return TRUE;
}

BOOL
DwmSettingsUseMachineCheck(void)
{
    DWORD Value;

    if (DwmSettingsReadMergedDwordEx(L"UseMachineCheck", &Value,
                                     "UseMachineCheck") == ERROR_SUCCESS)
        return Value != 0;
    return TRUE;
}

LONG
DwmSettingsReadCornerRadius(DWORD *Radius)
{
    return DwmSettingsReadMergedDwordEx(L"RoundRectRadius", Radius, "CornerRadius");
}

LONG
DwmSettingsReadDisableModernBorders(DWORD *Value)
{
    return DwmSettingsReadMergedDwordEx(L"DisableModernBorders", Value,
                                        "DisableModernBorders");
}

LONG
DwmSettingsReadRenderType(DWORD *Value)
{
    return DwmSettingsReadMergedDwordEx(L"RenderType", Value, "RenderType");
}

LONG
DwmSettingsRead(DWORD *Effects)
{
    ANIMATIONINFO Animation = {sizeof(Animation)};
    HKEY Key;
    LONG Error;
    DWORD Transparency;
    DWORD Value;
    UINT Index;

    *Effects = DWM_EFFECT_ALL;
    Transparency = DwmSettingsReadTransparency();
    if (!SystemParametersInfoW(SPI_GETANIMATION, sizeof(Animation), &Animation, 0))
    {
        DwmSettingsDebugLog("DWM settings: animation query failed lastError=%lu", GetLastError());
        return ERROR_READ_FAULT;
    }
    if (!Animation.iMinAnimate)
        *Effects &= ~DWM_EFFECT_ANIMATIONS;
    if (DwmSettingsReadMergedDwordEx(L"Animations", &Value, "Effects") == ERROR_SUCCESS)
    {
        if (Value)
            *Effects |= DWM_EFFECT_ANIMATIONS;
        else
            *Effects &= ~DWM_EFFECT_ANIMATIONS;
    }
    if (DwmSettingsReadMergedDwordEx(L"Blur", &Value, "Effects") == ERROR_SUCCESS)
    {
        if (Value == 0)
        {
            *Effects &= ~(DWM_EFFECT_BLUR | DWM_EFFECT_ACRYLIC | DWM_EFFECT_CONTENT_BLUR);
        }
        else if (Value == 2)
        {
            *Effects |= DWM_EFFECT_BLUR | DWM_EFFECT_ACRYLIC;
            *Effects &= ~DWM_EFFECT_CONTENT_BLUR;
        }
        else
        {
            *Effects |= DWM_EFFECT_BLUR | DWM_EFFECT_ACRYLIC | DWM_EFFECT_CONTENT_BLUR;
        }
    }
    else if (DwmSettingsReadMergedDwordEx(L"BlurDeviation", &Value, "Effects") ==
                 ERROR_SUCCESS &&
             !Value)
        *Effects &= ~(DWM_EFFECT_BLUR | DWM_EFFECT_ACRYLIC | DWM_EFFECT_CONTENT_BLUR);
    if (!Transparency)
        *Effects &= ~(DWM_EFFECT_BLUR | DWM_EFFECT_ACRYLIC | DWM_EFFECT_CONTENT_BLUR);
    DwmSettingsDebugLog("DWM settings: effects after DWM key=0x%08lx", *Effects);

    Error = RegOpenKeyExW(HKEY_CURRENT_USER, DWM_SETTINGS_KEY, 0, KEY_QUERY_VALUE, &Key);
    if (Error == ERROR_FILE_NOT_FOUND)
    {
        DwmSettingsDebugLog("DWM settings: effects final=0x%08lx preference-key=missing", *Effects);
        return ERROR_SUCCESS;
    }
    if (Error != ERROR_SUCCESS)
    {
        DwmSettingsDebugLog("DWM settings: preference-key open failed lastError=%lu", Error);
        return Error;
    }

    for (Index = 0; Index < ARRAYSIZE(DwmPreferences); ++Index)
    {
        DWORD Value, Type, Size = sizeof(Value);
        Error = RegQueryValueExW(Key, DwmPreferences[Index].Name, NULL, &Type, (BYTE *)&Value, &Size);
        if (Error == ERROR_FILE_NOT_FOUND)
            continue;
        if (Error != ERROR_SUCCESS)
            break;
        if (Type != REG_DWORD || Size != sizeof(Value))
        {
            Error = ERROR_DATATYPE_MISMATCH;
            break;
        }
        if (Value == 0)
            *Effects &= ~DwmPreferences[Index].Effect;
        DwmSettingsDebugLog("DWM registry: consumer=Effects name=%ls source=HKCU\\DWM value=%u",
                            DwmPreferences[Index].Name, Value);
    }
    RegCloseKey(Key);
    DwmSettingsDebugLog("DWM settings: effects final=0x%08lx", *Effects);
    return Error == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : Error;
}

LONG
DwmSettingsWrite(DWORD Effect, BOOL Enabled)
{
    LONG Error;
    UINT Index;

    if (Effect == DWM_EFFECT_ANIMATIONS)
    {
        ANIMATIONINFO Animation = {sizeof(Animation), !!Enabled};
        if (!SystemParametersInfoW(SPI_SETANIMATION, sizeof(Animation), &Animation, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE))
        {
            Error = GetLastError();
            return Error != ERROR_SUCCESS ? Error : ERROR_WRITE_FAULT;
        }
        return DwmSettingsWriteMicrosoftValue(L"Animations", !!Enabled);
    }

    for (Index = 0; Index < ARRAYSIZE(DwmPreferences); ++Index)
    {
        if (DwmPreferences[Index].Effect == Effect)
            break;
    }
    if (Index == ARRAYSIZE(DwmPreferences))
        return ERROR_INVALID_PARAMETER;

    return DwmSettingsWriteValue(DwmPreferences[Index].Name, !!Enabled);
}

LONG
DwmSettingsRefresh(DWM_SETTINGS *Settings)
{
    DWORD Effects, Radius, DisableModernBorders;
    DWORD AccentColor = 0, AccentColorInactive = 0, WindowOutline = 1;
    DWORD ColorPrevalence, SystemUsesLightTheme;
    DWORD RenderType = 0;
    BOOL RadiusSet, ModernBordersSet, AccentSet, AccentInactiveSet, OutlineSet;
    BOOL ColorChanged = FALSE;
    BOOL NonColorChanged = FALSE;
    LONG Error = DwmSettingsRead(&Effects);

    if (Error != ERROR_SUCCESS)
        return Error;
    if (Settings->Effects != Effects)
    {
        Settings->Effects = Effects;
        NonColorChanged = TRUE;
    }
    RadiusSet = DwmSettingsReadCornerRadius(&Radius) == ERROR_SUCCESS;
    if (!RadiusSet)
        Radius = 0;
    if (Settings->CornerRadiusSet != RadiusSet || Settings->CornerRadius != Radius)
    {
        Settings->CornerRadius = Radius;
        Settings->CornerRadiusSet = RadiusSet;
        NonColorChanged = TRUE;
    }
    ModernBordersSet =
        DwmSettingsReadDisableModernBorders(&DisableModernBorders) == ERROR_SUCCESS;
    if (!ModernBordersSet)
        DisableModernBorders = 0;
    if (Settings->DisableModernBordersSet != ModernBordersSet ||
        Settings->DisableModernBorders != DisableModernBorders)
    {
        Settings->DisableModernBorders = DisableModernBorders;
        Settings->DisableModernBordersSet = ModernBordersSet;
        NonColorChanged = TRUE;
    }
    AccentSet = DwmSettingsReadMergedDwordEx(L"AccentColor", &AccentColor,
                                             "AccentColor") == ERROR_SUCCESS;
    AccentInactiveSet = DwmSettingsReadMergedDwordEx(L"AccentColorInactive",
                                                     &AccentColorInactive,
                                                     "AccentColorInactive") == ERROR_SUCCESS;
    if (Settings->AccentColorSet != AccentSet ||
        (AccentSet && Settings->AccentColor != AccentColor))
    {
        Settings->AccentColor = AccentColor;
        Settings->AccentColorSet = AccentSet;
        ColorChanged = TRUE;
    }
    if (Settings->AccentColorInactiveSet != AccentInactiveSet ||
        (AccentInactiveSet && Settings->AccentColorInactive != AccentColorInactive))
    {
        Settings->AccentColorInactive = AccentColorInactive;
        Settings->AccentColorInactiveSet = AccentInactiveSet;
        ColorChanged = TRUE;
    }
    OutlineSet = DwmSettingsReadMergedDwordEx(L"WindowOutline", &WindowOutline,
                                              "WindowOutline") == ERROR_SUCCESS;
    if (!OutlineSet)
        WindowOutline = 1;
    if (Settings->WindowOutlineSet != OutlineSet ||
        Settings->WindowOutline != WindowOutline)
    {
        Settings->WindowOutline = WindowOutline;
        Settings->WindowOutlineSet = OutlineSet;
        NonColorChanged = TRUE;
    }
    ColorPrevalence = DwmSettingsReadPersonalizeDword(L"ColorPrevalence", 0);
    SystemUsesLightTheme = DwmSettingsReadPersonalizeDword(L"SystemUsesLightTheme", 1);
    if (Settings->ColorPrevalence != ColorPrevalence ||
        Settings->SystemUsesLightTheme != SystemUsesLightTheme)
    {
        Settings->ColorPrevalence = ColorPrevalence;
        Settings->SystemUsesLightTheme = SystemUsesLightTheme;
        ColorChanged = TRUE;
    }
    DwmSettingsReadRenderType(&RenderType);
    if (RenderType > 2)
        RenderType = 0;
    if (Settings->RenderType != RenderType)
    {
        Settings->RenderType = RenderType;
        NonColorChanged = TRUE;
    }
    Settings->NonColorChanged |= NonColorChanged;
    Settings->ColorOnlyChanged = ColorChanged && !Settings->NonColorChanged;
    if (ColorChanged || NonColorChanged)
        Settings->Changed = TRUE;
    if (Settings->Changed)
    {
        DwmSettingsDebugLog("DWM settings refresh: effects=0x%08lx radius=%u radiusSet=%d modernBordersSet=%d modernBorders=%u accent=%08lx/%d inactive=%08lx/%d changed=%d",
                            Settings->Effects, Settings->CornerRadius,
                            Settings->CornerRadiusSet, Settings->DisableModernBordersSet,
                            Settings->DisableModernBorders, Settings->AccentColor,
                            Settings->AccentColorSet, Settings->AccentColorInactive,
                            Settings->AccentColorInactiveSet, Settings->Changed);
    }
    return Error;
}

static LRESULT CALLBACK
DwmSettingsWindowProc(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam)
{
    DWM_SETTINGS *Settings = (DWM_SETTINGS *)GetWindowLongPtrW(Window, GWLP_USERDATA);
    LONG Error = ERROR_SUCCESS;

    if (Message == WM_NCCREATE)
    {
        Settings = (DWM_SETTINGS *)((CREATESTRUCTW *)LParam)->lpCreateParams;
        SetWindowLongPtrW(Window, GWLP_USERDATA, (LONG_PTR)Settings);
        return TRUE;
    }
    if (Settings != NULL && (Message == WM_SETTINGCHANGE || Message == DWM_SETTINGS_QUERY))
    {
        if (Message == WM_SETTINGCHANGE)
            Error = DwmSettingsRefresh(Settings);
        return DWM_SETTINGS_REPLY | Settings->Effects |
               (Settings->GpuActive() ? DWM_SETTINGS_GPU : 0) |
               (Error != ERROR_SUCCESS ? DWM_SETTINGS_ERROR : 0);
    }
    return DefWindowProcW(Window, Message, WParam, LParam);
}

HWND
DwmSettingsCreateWindow(HINSTANCE Instance, DWM_SETTINGS *Settings)
{
    WNDCLASSW Class = {0};

    Class.lpfnWndProc = DwmSettingsWindowProc;
    Class.hInstance = Instance;
    Class.lpszClassName = DWM_SETTINGS_CLASS;
    if (!RegisterClassW(&Class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return NULL;
    return CreateWindowExW(0, DWM_SETTINGS_CLASS, NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, Instance, Settings);
}

void
DwmSettingsApplyWindow(const DWM_SETTINGS *Settings, DWM_WIN *Window)
{
    DWORD Blur = DWM_EFFECT_BLUR;

    if (Window->LayerFlags &
        (DWM_WINDOW_FRAME_ALPHA | DWM_WINDOW_THEMED_FRAME))
    {
        if (Settings->Effects & DWM_EFFECT_BLUR)
            Window->BlurFlags |= DWM_BLUR_ENABLE;
        else
            Window->BlurFlags &= ~DWM_BLUR_ENABLE;
    }
    if (!(Window->LayerFlags &
          (DWM_WINDOW_LEGACY_RENDERING | DWM_WINDOW_FORCE_BORDERS)))
    {
        if (!Settings->DisableModernBordersSet || !Settings->DisableModernBorders)
            Window->LayerFlags |= DWM_WINDOW_NO_MODERN_BORDER;
        else
            Window->LayerFlags &= ~DWM_WINDOW_NO_MODERN_BORDER;
    }

    if (Settings->CornerRadiusSet &&
        !(Window->LayerFlags & DWM_WINDOW_CORNER_EXPLICIT))
    {
        DWORD Radius = Settings->CornerRadius;

        if (Radius == 0)
            Radius = 1;
        if (Window->cx > 0 && Radius > (DWORD)(Window->cx / 2))
            Radius = (DWORD)(Window->cx / 2);
        if (Window->cy > 0 && Radius > (DWORD)(Window->cy / 2))
            Radius = (DWORD)(Window->cy / 2);
        Window->CornerRadius = Radius;
    }

    if (!(Settings->Effects & DWM_EFFECT_SHADOWS))
        Window->LayerFlags &= ~DWM_WINDOW_NC_SHADOW;
    if (Window->ContentBackdrop &&
        Window->BackdropRegion == DWM_BACKDROP_REGION_WINDOW)
    {
        if (Settings->Effects & DWM_EFFECT_CONTENT_BLUR)
            Blur = DWM_EFFECT_CONTENT_BLUR;
        else
            Window->BlurFlags &= ~DWM_BLUR_ENABLE;
    }
    Window->BlurFlags &= ~DWM_BLUR_DISABLE_FILTER;
    if (!(Settings->Effects & Blur) ||
        !(Settings->Effects & DWM_EFFECT_ACRYLIC))
    {
        /* DWM_BLUR_ENABLE also marks textures with meaningful pixel alpha.
         * Suppress filtering regions without changing that blending rule. */
        Window->BlurFlags &= ~DWM_BLUR_REGION_ENTIRE_WINDOW;
        Window->BlurFlags |= DWM_BLUR_DISABLE_FILTER;
        Window->BlurRectCount = 0;
    }
    if (!(Settings->Effects & DWM_EFFECT_ACRYLIC) && Window->BackdropType == DWM_BACKDROP_TRANSIENT)
    {
        Window->BackdropType = DWM_BACKDROP_NONE;
        Window->BackdropRegion = 0;
        Window->BackdropOpacity = 255;
    }
    DwmSettingsDebugLog("DWM apply surf=%u rect=%ld,%ld,%ldx%ld client=%ld,%ld,%ldx%ld flags=0x%08lx blur=0x%08lx corner=%u frame=%d noModernBorder=%d effects=0x%08lx",
                        Window->SurfaceId, Window->x, Window->y, Window->cx, Window->cy,
                        Window->ClientX, Window->ClientY, Window->ClientWidth,
                        Window->ClientHeight, Window->LayerFlags, Window->BlurFlags,
                        Window->CornerRadius,
                        (Window->LayerFlags &
                         (DWM_WINDOW_FRAME_ALPHA | DWM_WINDOW_THEMED_FRAME)) != 0,
                        (Window->LayerFlags & DWM_WINDOW_NO_MODERN_BORDER) != 0,
                        Settings->Effects);
}
