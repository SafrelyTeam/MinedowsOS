/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS uxtheme.dll
 * FILE:            dll/win32/uxtheme/nonclient.c
 * PURPOSE:         uxtheme non client area management
 * PROGRAMMER:      Giannis Adamopoulos
 */

#include "uxthemep.h"
#include <winreg.h>
#include <reactos/dwmframe.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define UX_DEBUG_INTERVAL_MS 1000
#define UX_DEBUG_MAX_LINES 32

static DWORD g_uxDebugLastTick;
static DWORD g_uxDebugSuppressed;
static DWORD g_uxDebugWindowTick;
static DWORD g_uxDebugWindowLines;
static char g_uxDebugLastMessage[1024];

static const WCHAR UxLoggingKey[] = L"Software\\Microsoft\\Windows\\DWM";
static const WCHAR UxLoggingValue[] = L"DwmLoggingEnabled";
static DWORD g_uxLoggingTick;
static BOOL g_uxLoggingEnabled;
static BOOL g_uxLoggingChecked;

static BOOL
UxReadLoggingSwitch(void)
{
    HKEY Key;
    DWORD Value;
    DWORD Size;
    DWORD Type;
    LONG Error;

    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, UxLoggingKey, 0,
                          KEY_QUERY_VALUE | KEY_WOW64_64KEY, &Key);
    if (Error != ERROR_SUCCESS)
        return FALSE;
    Size = sizeof(Value);
    Error = RegQueryValueExW(Key, UxLoggingValue, NULL, &Type,
                             (BYTE *)&Value, &Size);
    RegCloseKey(Key);
    if (Error != ERROR_SUCCESS || Type != REG_DWORD || Size != sizeof(Value))
        return FALSE;
    return Value != 0;
}

static BOOL
UxLoggingEnabled(void)
{
    DWORD Now = GetTickCount();

    if (!g_uxLoggingChecked || Now - g_uxLoggingTick >= 1000)
    {
        g_uxLoggingEnabled = UxReadLoggingSwitch();
        g_uxLoggingTick = Now;
        g_uxLoggingChecked = TRUE;
    }
    return g_uxLoggingEnabled;
}

static HANDLE
UxOpenDebugLog(void)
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
UxDebugWrite(const char *Message, DWORD Length)
{
    DWORD Written;
    HANDLE File;

    File = UxOpenDebugLog();
    if (File == INVALID_HANDLE_VALUE)
        return;
    WriteFile(File, Message, Length, &Written, NULL);
    CloseHandle(File);
}

static void
UxDebugLog(const char *Format, ...)
{
    if (!UxLoggingEnabled())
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
    if (strcmp(Buffer, g_uxDebugLastMessage) == 0 &&
        Now - g_uxDebugLastTick < UX_DEBUG_INTERVAL_MS)
    {
        g_uxDebugSuppressed++;
        return;
    }
    if (Now - g_uxDebugWindowTick >= UX_DEBUG_INTERVAL_MS)
    {
        g_uxDebugWindowTick = Now;
        g_uxDebugWindowLines = 0;
    }
    if (g_uxDebugWindowLines >= UX_DEBUG_MAX_LINES)
    {
        g_uxDebugSuppressed++;
        return;
    }
    g_uxDebugWindowLines++;
    if (g_uxDebugSuppressed != 0)
    {
        SummaryLength = _snprintf(Summary, sizeof(Summary) - 3,
                                  "uxtheme: suppressed %u repeated debug lines",
                                  g_uxDebugSuppressed);
        if (SummaryLength > 0)
        {
            Summary[SummaryLength++] = '\r';
            Summary[SummaryLength++] = '\n';
            Summary[SummaryLength] = '\0';
            UxDebugWrite(Summary, (DWORD)SummaryLength);
        }
        g_uxDebugSuppressed = 0;
    }

    for (Index = 0; Index < (UINT)Length && Index < sizeof(g_uxDebugLastMessage) - 1; ++Index)
        g_uxDebugLastMessage[Index] = Buffer[Index];
    g_uxDebugLastMessage[Index] = '\0';
    g_uxDebugLastTick = Now;

    Buffer[Length++] = '\r';
    Buffer[Length++] = '\n';
    Buffer[Length] = '\0';
    UxDebugWrite(Buffer, (DWORD)Length);
}

#ifndef TMT_DISKSTREAM
#define TMT_DISKSTREAM 213
#endif
#ifndef TMT_ATLASRECT
#define TMT_ATLASRECT 8002
#endif
#ifndef SBP_SIZEBOXBKGND
#define SBP_SIZEBOXBKGND 11
#endif

static const WCHAR DwmSettingsKey[] = L"Software\\Microsoft\\Windows\\DWM";
static const WCHAR ThemesPersonalizeKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";

static const BYTE DefaultAccentPalette[32] =
{
    0x99, 0xEB, 0xFF, 0x00, 0x4C, 0xC2, 0xFF, 0x00, 0x00, 0x91, 0xF8, 0x00, 0x00, 0x78, 0xD4, 0x00,
    0x00, 0x67, 0xC0, 0x00, 0x00, 0x3E, 0x92, 0x00, 0x00, 0x1A, 0x68, 0x00, 0xF7, 0x63, 0x0C, 0x00,
};

static void
UxDebugName(LPCWSTR Name, char *Buffer, DWORD Bytes)
{
    DWORD Index;

    if (Bytes == 0)
        return;
    for (Index = 0; Index + 1 < Bytes && Name != NULL && Name[Index] != 0; ++Index)
        Buffer[Index] = (char)Name[Index];
    Buffer[Index] = '\0';
}

static BOOL
ThemeDwmReadDword(LPCWSTR Name, DWORD *Value)
{
    char NameA[80], KeyA[80];
    DWORD Size = sizeof(*Value), Type;
    HKEY Key;
    LONG Error;

    UxDebugName(Name, NameA, sizeof(NameA));
    UxDebugName(DwmSettingsKey, KeyA, sizeof(KeyA));

    Error = RegOpenKeyExW(HKEY_CURRENT_USER, DwmSettingsKey, 0,
                          KEY_QUERY_VALUE | KEY_WOW64_64KEY, &Key);
    if (Error == ERROR_SUCCESS)
    {
        Error = RegQueryValueExW(Key, Name, NULL, &Type, (BYTE *)Value, &Size);
        RegCloseKey(Key);
        if (Error == ERROR_SUCCESS && Type == REG_DWORD && Size == sizeof(*Value))
        {
            UxDebugLog("ThemeDwmReadDword: name=%s key=HKCU\\%s source=HKCU value=%u (0x%08lx)",
                       NameA, KeyA, *Value, (unsigned long)*Value);
            return TRUE;
        }
        if (Error == ERROR_SUCCESS)
            UxDebugLog("ThemeDwmReadDword: name=%s key=HKCU\\%s source=HKCU bad-type=%lu size=%lu",
                       NameA, KeyA, Type, Size);
        else
            UxDebugLog("ThemeDwmReadDword: name=%s key=HKCU\\%s source=HKCU missing lastError=%lu",
                       NameA, KeyA, Error);
    }
    else
        UxDebugLog("ThemeDwmReadDword: name=%s key=HKCU\\%s source=HKCU open-failed lastError=%lu",
                   NameA, KeyA, Error);

    Size = sizeof(*Value);
    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, DwmSettingsKey, 0,
                          KEY_QUERY_VALUE | KEY_WOW64_64KEY, &Key);
    if (Error != ERROR_SUCCESS)
    {
        UxDebugLog("ThemeDwmReadDword: name=%s key=HKLM\\%s source=HKLM missing lastError=%lu",
                   NameA, KeyA, Error);
        return FALSE;
    }
    Error = RegQueryValueExW(Key, Name, NULL, &Type, (BYTE *)Value, &Size);
    RegCloseKey(Key);
    if (Error != ERROR_SUCCESS)
    {
        UxDebugLog("ThemeDwmReadDword: name=%s key=HKLM\\%s source=HKLM missing lastError=%lu",
                   NameA, KeyA, Error);
        return FALSE;
    }
    if (Type != REG_DWORD || Size != sizeof(*Value))
    {
        UxDebugLog("ThemeDwmReadDword: name=%s key=HKLM\\%s source=HKLM bad-type=%lu size=%lu",
                   NameA, KeyA, Type, Size);
        return FALSE;
    }
    UxDebugLog("ThemeDwmReadDword: name=%s key=HKLM\\%s source=HKLM value=%u (0x%08lx)",
               NameA, KeyA, *Value, (unsigned long)*Value);
    return TRUE;
}

static BOOL
ThemeDwmModernBordersEnabled(HWND hWnd)
{
    DWORD Value = 0;
    BOOL Set = ThemeDwmReadDword(L"DisableModernBorders", &Value);
    BOOL Enabled = Set && Value != 0;

    UxDebugLog("ThemeDwmModernBorders: set=%d value=%u enabled=%d",
               Set, Value, Enabled);
    return Enabled;
}

static BOOL
ThemeDwmTextGlowEnabled(void)
{
    DWORD Value = 0;
    BOOL Set = ThemeDwmReadDword(L"TextGlowMode", &Value);
    BOOL Enabled = Set && Value != 0;

    UxDebugLog("ThemeDwmTextGlow: set=%d value=%u enabled=%d",
               Set, Value, Enabled);
    return Enabled;
}

static ULONG
ThemeDwmFrameFlags(HWND hWnd)
{
    ULONG Flags = 0;

    if ((ULONG_PTR)GetPropW(hWnd, DWM_PROP_BORDER_COLOR) == DWM_BORDER_COLOR_NONE)
        Flags |= DWM_WINDOW_NO_BORDER_COLOR;
    if (!ThemeDwmModernBordersEnabled(hWnd))
        Flags |= DWM_WINDOW_NO_MODERN_BORDER;
    return Flags;
}

static BOOL
ThemeDwmReadTransparency(DWORD *Value)
{
    char KeyA[128];
    DWORD Size = sizeof(*Value), Type;
    HKEY Key;
    LONG Error;

    *Value = 1;
    UxDebugName(ThemesPersonalizeKey, KeyA, sizeof(KeyA));
    Error = RegOpenKeyExW(HKEY_CURRENT_USER, ThemesPersonalizeKey, 0, KEY_QUERY_VALUE, &Key);
    if (Error != ERROR_SUCCESS)
    {
        UxDebugLog("ThemeDwmReadTransparency: key=HKCU\\%s name=EnableTransparency source=HKCU open-failed lastError=%lu value=1",
                   KeyA, Error);
        return FALSE;
    }
    Error = RegQueryValueExW(Key, L"EnableTransparency", NULL, &Type,
                             (BYTE *)Value, &Size);
    RegCloseKey(Key);
    if (Error != ERROR_SUCCESS)
    {
        *Value = 1;
        UxDebugLog("ThemeDwmReadTransparency: key=HKCU\\%s name=EnableTransparency source=HKCU missing lastError=%lu value=1",
                   KeyA, Error);
        return FALSE;
    }
    if (Type != REG_DWORD || Size != sizeof(*Value))
    {
        *Value = 1;
        UxDebugLog("ThemeDwmReadTransparency: key=HKCU\\%s name=EnableTransparency source=HKCU bad-type=%lu size=%lu value=1",
                   KeyA, Type, Size);
        return FALSE;
    }
    UxDebugLog("ThemeDwmReadTransparency: key=HKCU\\%s name=EnableTransparency source=HKCU value=%u",
               KeyA, *Value);
    return TRUE;
}

static BOOL
ThemeDwmReadPersonalizeDword(LPCWSTR Name, DWORD DefaultValue, DWORD *Value)
{
    char NameA[80], KeyA[128];
    DWORD ReadValue = DefaultValue;
    DWORD Size = sizeof(ReadValue);
    LONG Error;

    if (Value == NULL)
        return FALSE;
    *Value = DefaultValue;
    UxDebugName(Name, NameA, sizeof(NameA));
    UxDebugName(ThemesPersonalizeKey, KeyA, sizeof(KeyA));
    Error = RegGetValueW(HKEY_CURRENT_USER, ThemesPersonalizeKey, Name,
                         RRF_RT_REG_DWORD, NULL, &ReadValue, &Size);
    if (Error != ERROR_SUCCESS || Size != sizeof(ReadValue))
    {
        UxDebugLog("ThemeDwmReadPersonalizeDword: key=HKCU\\%s name=%s source=HKCU missing lastError=%lu value=%u",
                   KeyA, NameA, (unsigned long)Error, DefaultValue);
        return FALSE;
    }
    *Value = ReadValue;
    UxDebugLog("ThemeDwmReadPersonalizeDword: key=HKCU\\%s name=%s source=HKCU value=%u",
               KeyA, NameA, ReadValue);
    return TRUE;
}

static DWORD
ThemeDwmPersonalizedCaptionValue(BOOL LightTheme)
{
    return LightTheme ? 0xDDF5F5F5u : 0xDD252526u;
}

static BOOL
ThemeDwmUsePersonalizedCaption(DWORD *LightTheme)
{
    DWORD ColorPrevalence = 0;

    if (LightTheme == NULL)
        return FALSE;
    *LightTheme = 0;
    (void)ThemeDwmReadPersonalizeDword(L"ColorPrevalence", 0, &ColorPrevalence);
    if (ColorPrevalence)
        return FALSE;
    return ThemeDwmReadPersonalizeDword(L"SystemUsesLightTheme", 1, LightTheme);
}

static BOOL
ThemeDwmReadFirstDword(LPCWSTR First, LPCWSTR Second, DWORD *Value)
{
    if (ThemeDwmReadDword(First, Value))
        return TRUE;
    return Second != NULL && ThemeDwmReadDword(Second, Value);
}

static COLORREF
ThemeDwmColorRef(DWORD Value, BOOL Abgr)
{
    if (Abgr)
        return RGB(Value & 0xFFu, (Value >> 8) & 0xFFu, (Value >> 16) & 0xFFu);
    return RGB((Value >> 16) & 0xFFu, (Value >> 8) & 0xFFu, Value & 0xFFu);
}

BOOL WINAPI
ThemeDwmFrameColor(BOOL Active, COLORREF *Color)
{
    const char *Source = "syscolor";
    DWORD Value;
    DWORD LightTheme = 0;

    if (Color == NULL)
        return FALSE;
    if (!IsCompositionActive())
        return FALSE;
    if (ThemeDwmReadFirstDword(L"OverrideGlassAccent", L"GlassOverrideAccent", &Value) &&
        !Value)
    {
        UxDebugLog("ThemeDwmFrameColor: Active=%d source=override-disabled value=0x%08lx",
                   Active, (unsigned long)Value);
        return FALSE;
    }
    if (ThemeDwmUsePersonalizedCaption(&LightTheme))
    {
        Value = ThemeDwmPersonalizedCaptionValue(LightTheme != 0);
        *Color = ThemeDwmColorRef(Value, FALSE);
        Source = LightTheme ? "Personalize-light" : "Personalize-dark";
        UxDebugLog("ThemeDwmFrameColor: Active=%d source=%s raw=0x%08lx color=0x%06lx",
                   Active, Source, (unsigned long)Value, (unsigned long)*Color);
        return TRUE;
    }
    if (ThemeDwmReadDword(Active ? L"AccentColor" : L"AccentColorInactive", &Value))
    {
        *Color = ThemeDwmColorRef(Value, TRUE);
        Source = Active ? "AccentColor" : "AccentColorInactive";
        UxDebugLog("ThemeDwmFrameColor: Active=%d source=%s raw=0x%08lx color=0x%06lx",
                   Active, Source, (unsigned long)Value, (unsigned long)*Color);
        return TRUE;
    }
    if (ThemeDwmReadDword(Active ? L"ColorizationColor" : L"ColorizationColorInactive", &Value))
    {
        *Color = ThemeDwmColorRef(Value, FALSE);
        Source = Active ? "ColorizationColor" : "ColorizationColorInactive";
        UxDebugLog("ThemeDwmFrameColor: Active=%d source=%s raw=0x%08lx color=0x%06lx",
                   Active, Source, (unsigned long)Value, (unsigned long)*Color);
        return TRUE;
    }
    {
        BYTE Palette[32];
        DWORD Size = sizeof(Palette);
        const BYTE *Entry;
        LONG Error;

        Error = RegGetValueW(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent",
                             L"AccentPalette", RRF_RT_REG_BINARY, NULL, Palette, &Size);
        if (Error == ERROR_SUCCESS && (Size == sizeof(Palette) || Size == 28))
        {
            Entry = &Palette[(Active ? 3 : (Size == sizeof(Palette) ? 7 : 6)) * 4];
            *Color = RGB(Entry[0], Entry[1], Entry[2]);
            UxDebugLog("ThemeDwmFrameColor: Active=%d source=AccentPalette color=0x%06lx",
                       Active, (unsigned long)*Color);
            return TRUE;
        }
        if (Error != ERROR_SUCCESS)
            UxDebugLog("ThemeDwmFrameColor: Active=%d source=AccentPalette missing lastError=%lu",
                       Active, (unsigned long)Error);
        else
            UxDebugLog("ThemeDwmFrameColor: Active=%d source=AccentPalette bad-size=%lu",
                       Active, (unsigned long)Size);
        Entry = &DefaultAccentPalette[(Active ? 3 : 7) * 4];
        *Color = RGB(Entry[0], Entry[1], Entry[2]);
        UxDebugLog("ThemeDwmFrameColor: Active=%d source=default-accent-palette color=0x%06lx",
                   Active, (unsigned long)*Color);
        return TRUE;
    }
}

static DWORD
ThemeDwmFrameAlpha(BOOL Active)
{
    const char *Source = "default-255";
    DWORD Transparency = 1;
    DWORD Blur = 1;
    DWORD Value;
    DWORD LightTheme = 0;
    DWORD Alpha = 255;
    BOOL HasAlpha = FALSE;

    if (!IsCompositionActive())
        return 255;
    if (ThemeDwmUsePersonalizedCaption(&LightTheme))
    {
        Value = ThemeDwmPersonalizedCaptionValue(LightTheme != 0);
        Alpha = Value >> 24;
        UxDebugLog("ThemeDwmFrameAlpha: Active=%d source=personalize alpha=%u light=%u",
                   Active, Alpha, LightTheme);
        return Alpha;
    }
    (void)ThemeDwmReadTransparency(&Transparency);
    if (Transparency == 0)
    {
        UxDebugLog("ThemeDwmFrameAlpha: Active=%d source=transparency-disabled alpha=255 blur=%u",
                   Active, Blur);
        return 255;
    }
    ThemeDwmReadDword(L"Blur", &Blur);
    if (ThemeDwmReadDword(Active ? L"AccentColor" : L"AccentColorInactive", &Value))
    {
        Alpha = Value >> 24;
        HasAlpha = TRUE;
        Source = Active ? "AccentColor-high" : "AccentColorInactive-high";
        if (Alpha < 255)
        {
            UxDebugLog("ThemeDwmFrameAlpha: Active=%d source=%s alpha=%u blur=%u",
                       Active, Source, Alpha, Blur);
            return Alpha;
        }
    }
    if (ThemeDwmReadDword(Active ? L"ColorizationColor" : L"ColorizationColorInactive", &Value))
    {
        Value >>= 24;
        if (Value < 255)
        {
            Source = Active ? "ColorizationColor-high" : "ColorizationColorInactive-high";
            Alpha = Value;
            UxDebugLog("ThemeDwmFrameAlpha: Active=%d source=%s alpha=%u blur=%u",
                       Active, Source, Alpha, Blur);
            return Alpha;
        }
        if (!HasAlpha)
            Alpha = Value;
    }
    if (!HasAlpha || Alpha == 255)
    {
        if (ThemeDwmReadDword(Active ? L"GlassOpacity" : L"GlassOpacityInactive", &Value))
        {
            Source = Active ? "GlassOpacity" : "GlassOpacityInactive";
            if (Value != 0)
                Alpha = Value;
        }
        else if (ThemeDwmReadDword(L"ColorizationOpacity", &Value))
        {
            Source = "ColorizationOpacity";
            if (Value != 0)
                Alpha = Value;
        }
    }
    UxDebugLog("ThemeDwmFrameAlpha: Active=%d source=%s alpha=%u blur=%u",
               Active, Source, Alpha, Blur);
    return Alpha;
}

static BOOL
ThemeDwmColorIsDark(COLORREF Color)
{
    DWORD Luminance, Red, Green, Blue, Max, Min, Saturation;

    Red = GetRValue(Color);
    Green = GetGValue(Color);
    Blue = GetBValue(Color);
    Luminance = (Red * 299 + Green * 587 + Blue * 114) / 1000;
    Max = max(Red, max(Green, Blue));
    Min = min(Red, min(Green, Blue));
    Saturation = Max != 0 ? (Max - Min) * 100 / Max : 0;
    return Luminance >= (Saturation >= 25 ? 140u : 160u);
}

static BOOL
ThemeDwmUseDarkText(BOOL Active)
{
    DWORD Value;
    DWORD LightTheme = 0;
    COLORREF Color;
    BOOL Result;

    if (ThemeDwmUsePersonalizedCaption(&LightTheme))
    {
        Color = ThemeDwmColorRef(ThemeDwmPersonalizedCaptionValue(LightTheme != 0), FALSE);
        Result = ThemeDwmColorIsDark(Color);
        UxDebugLog("ThemeDwmUseDarkText: Active=%d source=personalize color=0x%06lx dark=%d",
                   Active, (unsigned long)Color, Result);
        return Result;
    }
    if (ThemeDwmReadDword(Active ? L"ColorizationColorCaption" :
                                    L"ColorizationColorCaptionInactive", &Value) &&
        Value != 0xFFFFFFFFu && Value != 0xFFFFFFFDu && Value != 0xFFFFFFFEu)
        Color = ThemeDwmColorRef(Value, TRUE);
    else
    {
        Color = GetSysColor(Active ? COLOR_ACTIVECAPTION : COLOR_INACTIVECAPTION);
        ThemeDwmFrameColor(Active, &Color);
    }

    Result = ThemeDwmColorIsDark(Color);
    UxDebugLog("ThemeDwmUseDarkText: Active=%d color=0x%06lx dark=%d",
               Active, (unsigned long)Color, Result);
    return Result;
}

static BOOL
ThemeDwmUseDarkGlyph(BOOL Active)
{
    BOOL Result = ThemeDwmUseDarkText(Active);

    UxDebugLog("ThemeDwmUseDarkGlyph: Active=%d source=caption-text dark=%d",
               Active, Result);
    return Result;
}

static COLORREF
ThemeDwmCaptionTextColor(PDRAW_CONTEXT pcontext)
{
    DWORD Value;
    DWORD LightTheme = 0;
    COLORREF Color;
    BOOL HasValue;

    if (!IsCompositionActive())
    {
        if (SUCCEEDED(GetThemeColor(pcontext->theme, WP_CAPTION,
                                    pcontext->Active ? CS_ACTIVE : CS_INACTIVE,
                                    TMT_TEXTCOLOR, &Color)))
            return Color;
        return GetThemeSysColor(pcontext->theme, pcontext->Active ?
                                COLOR_CAPTIONTEXT : COLOR_INACTIVECAPTIONTEXT);
    }
    if (ThemeDwmUsePersonalizedCaption(&LightTheme))
    {
        Color = ThemeDwmUseDarkText(pcontext->Active) ? RGB(0, 0, 0) : RGB(255, 255, 255);
        UxDebugLog("ThemeDwmCaptionTextColor: Active=%d source=personalize-contrast light=%u color=0x%06lx",
                   pcontext->Active, LightTheme, (unsigned long)Color);
        return Color;
    }
    HasValue = pcontext->Active ?
        ThemeDwmReadDword(L"ColorizationColorCaption", &Value) :
        (ThemeDwmReadDword(L"ColorizationColorCaptionInactive", &Value) ||
         ThemeDwmReadDword(L"ColorizationColorCaption", &Value));

    if (!HasValue || Value == 0xFFFFFFFFu || Value == 0xFFFFFFFDu)
    {
        Color = ThemeDwmUseDarkText(pcontext->Active) ? RGB(0, 0, 0) : RGB(255, 255, 255);
        UxDebugLog("ThemeDwmCaptionTextColor: Active=%d has=%d raw=0x%08lx source=contrast color=0x%06lx",
                   pcontext->Active, HasValue, (unsigned long)Value, (unsigned long)Color);
        return Color;
    }
    if (Value == 0xFFFFFFFEu)
    {
        if (SUCCEEDED(GetThemeColor(pcontext->theme, WP_CAPTION,
                                    pcontext->Active ? CS_ACTIVE : CS_INACTIVE,
                                    TMT_TEXTCOLOR, &Color)))
        {
            UxDebugLog("ThemeDwmCaptionTextColor: Active=%d has=%d raw=0x%08lx source=theme color=0x%06lx",
                       pcontext->Active, HasValue, (unsigned long)Value, (unsigned long)Color);
            return Color;
        }
        Color = GetThemeSysColor(pcontext->theme, pcontext->Active ?
                                 COLOR_CAPTIONTEXT : COLOR_INACTIVECAPTIONTEXT);
        UxDebugLog("ThemeDwmCaptionTextColor: Active=%d has=%d raw=0x%08lx source=syscolor color=0x%06lx",
                   pcontext->Active, HasValue, (unsigned long)Value, (unsigned long)Color);
        return Color;
    }
    Color = ThemeDwmColorRef(Value, TRUE);
    UxDebugLog("ThemeDwmCaptionTextColor: Active=%d has=%d raw=0x%08lx source=registry color=0x%06lx",
               pcontext->Active, HasValue, (unsigned long)Value, (unsigned long)Color);
    return Color;
}

#if defined(__REACTOS__) && defined(ENABLE_PNG_SUPPORT)
static BOOL ThemeDwmGetFrameAtlas(HTHEME *pTheme, HBITMAP *pBitmap);
static BOOL ThemeDwmDrawAtlasButton(HDC hDC, const RECT *prc, UINT Button,
                                    ULONG State, BOOL Active, BOOL Dark,
                                    BOOL HasFill, COLORREF Fill,
                                    HTHEME theme, HBITMAP atlas);
static BOOL ThemeUseDwmFrame(HWND hWnd, DWORD Style);
#endif
BOOL WINAPI ThemeDwmDrawCaptionButton(HDC hDC, const RECT *prc, UINT Button,
                                      ULONG State, BOOL Active, BOOL Dark,
                                      BOOL HasFill, COLORREF Fill);

#define NC_PREVIEW_MSGBOX_HALF_WIDTH 75
#define NC_PREVIEW_MSGBOX_OFFSET_X -29
#define NC_PREVIEW_MSGBOX_OFFSET_Y 71

/* Shared with DwmSetWindowAttribute in dwmapi.dll. */
static const WCHAR immersive_dark_mode_propW[] = L"ReactOS.Dwm.ImmersiveDarkMode";

#define CAPTION_GLOW_RADIUS 5
#define CAPTION_GLOW_PASSES 3
#define CAPTION_GLOW_GAIN   3
#define CAPTION_GLOW_LIGHT  21

#define CAPTION_BUTTON_WIDTH_UNITS  46
#define CAPTION_BUTTON_HEIGHT_UNITS 32
#define CAPTION_BUTTON_HOT_LIFT     24
#define CAPTION_BUTTON_PRESSED_LIFT 14
#define CAPTION_BUTTON_EDGE_UNITS   4

static BOOL
ThemeGetGlassKey(HWND hWnd, COLORREF *pcrKey)
{
    ULONG_PTR color;

    if (!GetPropW(hWnd, DWM_PROP_BACKDROP_REGION))
        return FALSE;
    color = (ULONG_PTR)GetPropW(hWnd, DWM_PROP_BACKDROP_COLOR);
    if (!color)
        return FALSE;
    *pcrKey = (COLORREF)(color - 1);
    return TRUE;
}

static void
ThemeGlowBlur(BYTE *pMask, BYTE *pTemp, INT cx, INT cy, INT nRadius)
{
    INT x, y, i, nSum, nWindow = nRadius * 2 + 1;

    for (y = 0; y < cy; y++)
    {
        const BYTE *pSrc = pMask + y * cx;
        BYTE *pDst = pTemp + y * cx;

        nSum = 0;
        for (i = 0; i <= nRadius && i < cx; i++)
            nSum += pSrc[i];
        for (x = 0; x < cx; x++)
        {
            pDst[x] = (BYTE)(nSum / nWindow);
            if (x + nRadius + 1 < cx)
                nSum += pSrc[x + nRadius + 1];
            if (x - nRadius >= 0)
                nSum -= pSrc[x - nRadius];
        }
    }
    for (x = 0; x < cx; x++)
    {
        nSum = 0;
        for (i = 0; i <= nRadius && i < cy; i++)
            nSum += pTemp[i * cx + x];
        for (y = 0; y < cy; y++)
        {
            pMask[y * cx + x] = (BYTE)(nSum / nWindow);
            if (y + nRadius + 1 < cy)
                nSum += pTemp[(y + nRadius + 1) * cx + x];
            if (y - nRadius >= 0)
                nSum -= pTemp[(y - nRadius) * cx + x];
        }
    }
}

static void
ThemeGlowGain(BYTE *pMask, INT nCount, INT nGain)
{
    INT i;

    for (i = 0; i < nCount; i++)
    {
        INT v = pMask[i] * nGain;

        pMask[i] = (BYTE)(v > 255 ? 255 : v);
    }
}

static INT
ThemeGlowLift(INT nValue, INT nKey, INT nLift)
{
    INT nLimit = nKey + DWM_MATERIAL_TINT_BAND;

    if (nLimit > 255)
        nLimit = 255;
    if (nValue + nLift > nLimit)
        nLift = nLimit - nValue;
    return nLift > 0 ? nLift : 0;
}

static BOOL
ThemeDrawGlowText(HDC hDC, const RECT *prcText, const RECT *prcClip, COLORREF crKey,
                  COLORREF crText, LPCWSTR pszText, INT cch, DWORD dwFlags)
{
    BITMAPINFO bmi;
    RECT rc, rcText;
    HDC hdcMem;
    HBITMAP hbmMem, hbmOld;
    DWORD *pBits;
    BYTE *pMask, *pTemp;
    INT cx, cy, i, nRadius, nCount;
    INT nKeyR = GetRValue(crKey), nKeyG = GetGValue(crKey), nKeyB = GetBValue(crKey);

    nRadius = MulDiv(CAPTION_GLOW_RADIUS, GetDeviceCaps(hDC, LOGPIXELSY), 96);
    if (nRadius < 1)
        nRadius = 1;
    rc = *prcText;
    InflateRect(&rc, nRadius * (CAPTION_GLOW_PASSES + 1),
                nRadius * (CAPTION_GLOW_PASSES + 1));
    if (!IntersectRect(&rc, &rc, prcClip))
        return FALSE;
    cx = rc.right - rc.left;
    cy = rc.bottom - rc.top;
    if (cx <= 0 || cy <= 0 || cx > MAXLONG / 4 / cy)
        return FALSE;

    hdcMem = CreateCompatibleDC(hDC);
    if (!hdcMem)
        return FALSE;

    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = cx;
    bmi.bmiHeader.biHeight = -cy;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    hbmMem = CreateDIBSection(hdcMem, &bmi, DIB_RGB_COLORS, (void **)&pBits, NULL, 0);
    nCount = cx * cy;
    pMask = hbmMem ? HeapAlloc(GetProcessHeap(), 0, nCount * 2) : NULL;
    if (!pMask)
    {
        if (hbmMem)
            DeleteObject(hbmMem);
        DeleteDC(hdcMem);
        return FALSE;
    }
    pTemp = pMask + nCount;

    hbmOld = SelectObject(hdcMem, hbmMem);
    SelectObject(hdcMem, GetCurrentObject(hDC, OBJ_FONT));
    SetBkMode(hdcMem, TRANSPARENT);

    rcText = *prcText;
    OffsetRect(&rcText, -rc.left, -rc.top);

    for (i = 0; i < nCount; i++)
        pBits[i] = 0;
    SetTextColor(hdcMem, RGB(255, 255, 255));
    DrawTextW(hdcMem, pszText, cch, &rcText, dwFlags);
    GdiFlush();
    for (i = 0; i < nCount; i++)
        pMask[i] = (BYTE)(pBits[i] & 0xff);

    for (i = 0; i < CAPTION_GLOW_PASSES; i++)
    {
        ThemeGlowBlur(pMask, pTemp, cx, cy, nRadius);
        if (i + 1 < CAPTION_GLOW_PASSES)
            ThemeGlowGain(pMask, nCount, CAPTION_GLOW_GAIN);
    }

    BitBlt(hdcMem, 0, 0, cx, cy, hDC, rc.left, rc.top, SRCCOPY);
    GdiFlush();
    for (i = 0; i < nCount; i++)
    {
        INT lift = pMask[i] * CAPTION_GLOW_LIGHT / 255;
        INT r = (pBits[i] >> 16) & 0xff;
        INT g = (pBits[i] >> 8) & 0xff;
        INT b = pBits[i] & 0xff;

        r += ThemeGlowLift(r, nKeyR, lift);
        g += ThemeGlowLift(g, nKeyG, lift);
        b += ThemeGlowLift(b, nKeyB, lift);
        pBits[i] = (r << 16) | (g << 8) | b;
    }

    SetTextColor(hdcMem, crText);
    rcText = *prcText;
    OffsetRect(&rcText, -rc.left, -rc.top);
    DrawTextW(hdcMem, pszText, cch, &rcText, dwFlags);
    UxDebugLog("ThemeDrawGlowText: rc=%d,%d,%d,%d crKey=0x%06lx crText=0x%06lx sample=0x%08lx",
               rc.left, rc.top, rc.right, rc.bottom,
               (unsigned long)crKey, (unsigned long)crText,
               nCount > 0 ? (unsigned long)pBits[0] : 0ul);
    BitBlt(hDC, rc.left, rc.top, cx, cy, hdcMem, 0, 0, SRCCOPY);

    SelectObject(hdcMem, hbmOld);
    DeleteObject(hbmMem);
    DeleteDC(hdcMem);
    HeapFree(GetProcessHeap(), 0, pMask);
    return TRUE;
}

static BOOL
ThemeIsBasicRendering(HWND hWnd)
{
    HWND Root = GetAncestor(hWnd, GA_ROOT);

    if (GetPropW(Root, DWM_PROP_FORCED_BASIC_THEME) != NULL)
        return TRUE;
    return (ULONG_PTR)GetPropW(Root, DWM_PROP_NC_RENDERING_POLICY) ==
           DWM_NC_RENDERING_DISABLED;
}

static BOOL
ThemeUseDwmFrame(HWND hWnd, DWORD Style)
{
    HWND Root = GetAncestor(hWnd, GA_ROOT);

    if ((GetWindowLongW(hWnd, GWL_EXSTYLE) & WS_EX_MDICHILD) ||
        ThemeIsBasicRendering(hWnd) ||
        GetPropW(Root, DWM_PROP_LEGACY_RENDERING) != NULL ||
        GetPropW(Root, DWM_PROP_FORCED_LEGACY_RENDERING) != NULL)
        return FALSE;
#if defined(__REACTOS__) && defined(ENABLE_PNG_SUPPORT)
    HTHEME theme;
    HBITMAP atlas;

    if (!IsCompositionActive() || !UXTHEME_IsAppThemed())
        return FALSE;
    if (!(GetThemeAppProperties() & STAP_ALLOW_NONCLIENT))
        return FALSE;
    if ((Style & WS_CAPTION) != WS_CAPTION)
        return FALSE;
    return ThemeDwmGetFrameAtlas(&theme, &atlas);
#else
    UNREFERENCED_PARAMETER(Style);
    return FALSE;
#endif
}

static BOOL
ThemeHasCompositedFrame(void)
{
    PTHEME_CLASS liquid;
    BOOL composited = FALSE;

    if (!IsCompositionActive() || !UXTHEME_IsAppThemed())
        return FALSE;
    liquid = MSSTYLES_OpenThemeClass(L"NonClient", L"Liquid", 96);
    if (!liquid)
        return FALSE;
    if (FAILED(GetThemeBool(liquid, 0, 0, TMT_COMPOSITED, &composited)))
        composited = FALSE;
    MSSTYLES_CloseThemeClass(liquid);
    return composited;
}

static LRESULT
ThemeHitTestCaptionButtons(HWND hWnd, const WINDOWINFO *wi, POINT Point)
{
    PWND_DATA pwndData;
    POINT pt;

    if ((wi->dwStyle & (WS_CAPTION | WS_SYSMENU)) != (WS_CAPTION | WS_SYSMENU))
        return HTNOWHERE;
    pwndData = ThemeGetWndData(hWnd);
    if (!pwndData)
        return HTNOWHERE;
    pt.x = Point.x - wi->rcWindow.left;
    pt.y = Point.y - wi->rcWindow.top;
    if (PtInRect(&pwndData->rcCaptionButtons[CLOSEBUTTON], pt))
        return HTCLOSE;
    if (PtInRect(&pwndData->rcCaptionButtons[MAXBUTTON], pt))
        return HTMAXBUTTON;
    if (PtInRect(&pwndData->rcCaptionButtons[MINBUTTON], pt))
        return HTMINBUTTON;
    return HTNOWHERE;
}

static BOOL
IsWindowActive(HWND hWnd, DWORD ExStyle)
{
    BOOL ret;

    if (ExStyle & WS_EX_MDICHILD)
    {
        ret = IsChild(GetForegroundWindow(), hWnd);
        if (ret)
            ret = (hWnd == (HWND)SendMessageW(GetParent(hWnd), WM_MDIGETACTIVE, 0, 0));
    }
    else
    {
        ret = (GetForegroundWindow() == hWnd);
    }

    return ret;
}

BOOL
IsScrollBarVisible(HWND hWnd, INT hBar)
{
  SCROLLBARINFO sbi = {sizeof(SCROLLBARINFO)};

  if (!GetScrollBarInfo(hWnd, hBar, &sbi))
    return FALSE;

  return !(sbi.rgstate[0] & STATE_SYSTEM_OFFSCREEN);
}

static BOOL
UserHasWindowEdge(DWORD Style, DWORD ExStyle)
{
    if (Style & WS_MINIMIZE)
        return TRUE;
    if (ExStyle & WS_EX_DLGMODALFRAME)
        return TRUE;
    if (ExStyle & WS_EX_STATICEDGE)
        return FALSE;
    if (Style & WS_THICKFRAME)
        return TRUE;
    Style &= WS_CAPTION;
    if (Style == WS_DLGFRAME || Style == WS_CAPTION)
        return TRUE;
   return FALSE;
}

static HICON
UserGetWindowIcon(PDRAW_CONTEXT pcontext)
{
    HICON hIcon = NULL;

    SendMessageTimeout(pcontext->hWnd, WM_GETICON, ICON_SMALL2, 0, SMTO_ABORTIFHUNG, 1000, (PDWORD_PTR)&hIcon);

    if (!hIcon)
        SendMessageTimeout(pcontext->hWnd, WM_GETICON, ICON_SMALL, 0, SMTO_ABORTIFHUNG, 1000, (PDWORD_PTR)&hIcon);

    if (!hIcon)
        SendMessageTimeout(pcontext->hWnd, WM_GETICON, ICON_BIG, 0, SMTO_ABORTIFHUNG, 1000, (PDWORD_PTR)&hIcon);

    if (!hIcon)
        hIcon = (HICON)GetClassLongPtr(pcontext->hWnd, GCLP_HICONSM);

    if (!hIcon)
        hIcon = (HICON)GetClassLongPtr(pcontext->hWnd, GCLP_HICON);

    // See also win32ss/user/ntuser/nonclient.c!NC_IconForWindow
    if (!hIcon && !(pcontext->wi.dwExStyle & WS_EX_DLGMODALFRAME))
        hIcon = LoadIconW(NULL, (LPCWSTR)IDI_WINLOGO);

    return hIcon;
}

HRESULT WINAPI ThemeDrawCaptionText(PDRAW_CONTEXT pcontext, RECT* pRect, int iPartId, int iStateId)
{
    HRESULT hr;
    DTTOPTS options = { sizeof(options) };
    HFONT hFont = NULL;
    HGDIOBJ oldFont = NULL;
    LOGFONTW logfont;
    COLORREF textColor;
    COLORREF oldTextColor;
    COLORREF crKey;
    RECT rcText;
    int align = CA_LEFT;
    int drawStyles = DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS;
    BOOL drawn = FALSE;

    WCHAR buffer[50];
    WCHAR *pszText = buffer;
    INT len;

    len = InternalGetWindowText(pcontext->hWnd, NULL, 0);
    if (!len)
        return S_OK;

    len++; /* From now on this is the size of the buffer so include the null */

    if (len > ARRAYSIZE(buffer))
    {
        pszText = HeapAlloc(GetProcessHeap(), 0, len  * sizeof(WCHAR));
        if (!pszText)
            return E_OUTOFMEMORY;
    }

    InternalGetWindowText(pcontext->hWnd, pszText, len);

    hr = GetThemeSysFont(pcontext->theme, TMT_CAPTIONFONT, &logfont);
    if (SUCCEEDED(hr))
        hFont = CreateFontIndirectW(&logfont);

    if (hFont)
        oldFont = SelectObject(pcontext->hDC, hFont);

    if (pcontext->DwmFrame)
        textColor = ThemeDwmCaptionTextColor(pcontext);
    else if (pcontext->DarkMode)
        textColor = pcontext->Active ? RGB(255, 255, 255) : RGB(160, 160, 160);
    else if (FAILED(GetThemeColor(pcontext->theme, WP_CAPTION, pcontext->Active ? CS_ACTIVE : CS_INACTIVE,
                                  TMT_TEXTCOLOR, &textColor)))
        textColor = GetThemeSysColor(pcontext->theme, pcontext->Active ? COLOR_CAPTIONTEXT : COLOR_INACTIVECAPTIONTEXT);

    GetThemeEnumValue(pcontext->theme, iPartId, iStateId, TMT_CONTENTALIGNMENT, &align);
    if (pcontext->DwmFrame)
    {
        DWORD CenterCaption = 0;

        ThemeDwmReadDword(L"CenterCaption", &CenterCaption);
        align = CenterCaption ? CA_CENTER : CA_LEFT;
    }
    rcText = *pRect;
    if (align == CA_CENTER)
    {
        RECT rcCalc = rcText;
        int width;

        DrawTextW(pcontext->hDC, pszText, len - 1, &rcCalc,
                  (drawStyles & ~DT_END_ELLIPSIS) | DT_CALCRECT);
        width = rcCalc.right - rcCalc.left;
        if (width < rcText.right - rcText.left)
        {
            int left = (pcontext->wi.rcWindow.right -
                        pcontext->wi.rcWindow.left - width) / 2;

            if (left < rcText.left)
                left = rcText.left;
            if (left + width > rcText.right)
                left = rcText.right - width;
            rcText.left = left;
            rcText.right = left + width;
        }
    }
    else if (align == CA_RIGHT)
        drawStyles |= DT_RIGHT;

    UxDebugLog("ThemeDrawCaptionText: hwnd=%p DwmFrame=%d Active=%d align=%d color=0x%06lx",
               pcontext->hWnd, pcontext->DwmFrame, pcontext->Active, align,
               (unsigned long)textColor);
    oldTextColor = SetTextColor(pcontext->hDC, textColor);
    if (ThemeGetGlassKey(pcontext->hWnd, &crKey) && ThemeDwmTextGlowEnabled())
    {
        RECT rcClip;

        rcClip.left = 0;
        rcClip.top = 0;
        rcClip.right = pRect->right;
        rcClip.bottom = pcontext->CaptionHeight;
        drawn = ThemeDrawGlowText(pcontext->hDC, &rcText, &rcClip, crKey, textColor,
                                  pszText, len - 1, drawStyles);
    }
    if (!drawn && pcontext->DarkMode)
    {
        options.dwFlags = DTT_TEXTCOLOR;
        options.crText = textColor;
        DrawThemeTextEx(pcontext->theme, pcontext->hDC, iPartId, iStateId,
                        pszText, len - 1, drawStyles, &rcText, &options);
    }
    else if (!drawn)
    {
        DrawThemeText(pcontext->theme, pcontext->hDC, iPartId, iStateId,
                      pszText, len - 1, drawStyles, 0, &rcText);
    }
    SetTextColor(pcontext->hDC, oldTextColor);

    if (hFont)
    {
        SelectObject(pcontext->hDC, oldFont);
        DeleteObject(hFont);
    }
    if (pszText != buffer)
    {
        HeapFree(GetProcessHeap(), 0, pszText);
    }
    return S_OK;
}

void
ThemeInitDrawContext(PDRAW_CONTEXT pcontext,
                     HWND hWnd,
                     HRGN hRgn)
{
    RECT ClientRect;

    pcontext->wi.cbSize = sizeof(pcontext->wi);
    GetWindowInfo(hWnd, &pcontext->wi);
    pcontext->hWnd = hWnd;
    pcontext->Active = IsWindowActive(hWnd, pcontext->wi.dwExStyle);
    pcontext->DarkMode = GetPropW(hWnd, immersive_dark_mode_propW) != NULL;
    pcontext->DwmFrame = ThemeUseDwmFrame(hWnd, pcontext->wi.dwStyle);
    pcontext->theme = GetNCCaptionTheme(hWnd, pcontext->wi.dwStyle);
    if (pcontext->DarkMode && pcontext->theme)
    {
        COLORREF fill;

        if (SUCCEEDED(GetThemeColor(pcontext->theme, WP_CAPTION, FS_ACTIVE, TMT_FILLCOLORHINT, &fill)) &&
            (GetRValue(fill) * 299 + GetGValue(fill) * 587 + GetBValue(fill) * 114) / 1000 < 128)
            pcontext->DarkMode = FALSE;
    }
    pcontext->scrolltheme = GetNCScrollbarTheme(hWnd, pcontext->wi.dwStyle);

    pcontext->CaptionHeight = pcontext->wi.cyWindowBorders;
    pcontext->CaptionHeight += GetSystemMetrics(pcontext->wi.dwExStyle & WS_EX_TOOLWINDOW ? SM_CYSMCAPTION : SM_CYCAPTION);

    if (hRgn <= (HRGN)1)
    {
        hRgn = CreateRectRgnIndirect(&pcontext->wi.rcWindow);
        pcontext->hRgn = hRgn;
    }
    else
    {
        pcontext->hRgn = NULL;
    }

    pcontext->hDC = GetDCEx(hWnd, hRgn, DCX_WINDOW | DCX_INTERSECTRGN | DCX_USESTYLE | DCX_KEEPCLIPRGN);
    ClientRect = pcontext->wi.rcClient;
    OffsetRect(&ClientRect, -pcontext->wi.rcWindow.left, -pcontext->wi.rcWindow.top);
    ExcludeClipRect(pcontext->hDC, ClientRect.left, ClientRect.top, ClientRect.right, ClientRect.bottom);
}

void
ThemeCleanupDrawContext(PDRAW_CONTEXT pcontext)
{
    ReleaseDC(pcontext->hWnd ,pcontext->hDC);

    if (pcontext->hRgn != NULL)
    {
        DeleteObject(pcontext->hRgn);
    }
}

static void
ThemeStartBufferedPaint(PDRAW_CONTEXT pcontext, int cx, int cy)
{
    HBITMAP hbmp;

    pcontext->hDCScreen = pcontext->hDC;
    pcontext->hDC = CreateCompatibleDC(pcontext->hDCScreen);
    hbmp = CreateCompatibleBitmap(pcontext->hDCScreen, cx, cy);
    pcontext->hbmpOld = (HBITMAP)SelectObject(pcontext->hDC, hbmp);
}

static void
ThemeEndBufferedPaint(PDRAW_CONTEXT pcontext, int x, int y, int cx, int cy)
{
    HBITMAP hbmp;
    BitBlt(pcontext->hDCScreen, 0, 0, cx, cy, pcontext->hDC, x, y, SRCCOPY);
    hbmp = (HBITMAP) SelectObject(pcontext->hDC, pcontext->hbmpOld);
    DeleteObject(pcontext->hDC);
    DeleteObject(hbmp);

    pcontext->hDC = pcontext->hDCScreen;
}

static BOOL
ThemeGetCaptionButtonPlacement(HTHEME hTheme, INT iPartId, POINT *Offset, INT *OffsetType)
{
    return SUCCEEDED(GetThemePosition(hTheme, iPartId, 0, TMT_OFFSET, Offset)) &&
           SUCCEEDED(GetThemeEnumValue(hTheme, iPartId, 0, TMT_OFFSETTYPE, OffsetType));
}

static BOOL
ThemePlaceCaptionButton(RECT *ButtonRect, const RECT *WindowRect, const RECT *CaptionRect,
                        const RECT *LastButtonRect, BOOL HasLastButton,
                        INT Width, INT Height, const POINT *Offset, INT OffsetType)
{
    INT x, y;

    switch (OffsetType)
    {
        case OT_TOPLEFT:
            x = WindowRect->left + Offset->x;
            y = WindowRect->top + Offset->y;
            break;
        case OT_TOPRIGHT:
            x = WindowRect->right - Offset->x;
            y = WindowRect->top + Offset->y;
            break;
        case OT_TOPMIDDLE:
            x = (WindowRect->left + WindowRect->right) / 2 + Offset->x;
            y = WindowRect->top + Offset->y;
            break;
        case OT_BOTTOMLEFT:
            x = WindowRect->left + Offset->x;
            y = WindowRect->bottom - Offset->y;
            break;
        case OT_BOTTOMRIGHT:
            x = WindowRect->right - Offset->x;
            y = WindowRect->bottom - Offset->y;
            break;
        case OT_BOTTOMMIDDLE:
            x = (WindowRect->left + WindowRect->right) / 2 + Offset->x;
            y = WindowRect->bottom - Offset->y;
            break;
        case OT_MIDDLELEFT:
            x = WindowRect->left + Offset->x;
            y = (WindowRect->top + WindowRect->bottom) / 2 + Offset->y;
            break;
        case OT_MIDDLERIGHT:
            x = WindowRect->right - Offset->x;
            y = (WindowRect->top + WindowRect->bottom) / 2 + Offset->y;
            break;
        case OT_LEFTOFCAPTION:
            x = CaptionRect->left - Offset->x - Width;
            y = CaptionRect->top + Offset->y;
            break;
        case OT_RIGHTOFCAPTION:
            x = CaptionRect->right + Offset->x;
            y = CaptionRect->top + Offset->y;
            break;
        case OT_LEFTOFLASTBUTTON:
            if (!HasLastButton)
                return FALSE;
            x = LastButtonRect->left - Offset->x - Width;
            y = LastButtonRect->top + Offset->y;
            break;
        case OT_RIGHTOFLASTBUTTON:
            if (!HasLastButton)
                return FALSE;
            x = LastButtonRect->right + Offset->x;
            y = LastButtonRect->top + Offset->y;
            break;
        case OT_ABOVELASTBUTTON:
            if (!HasLastButton)
                return FALSE;
            x = LastButtonRect->left + Offset->x;
            y = LastButtonRect->top - Offset->y - Height;
            break;
        case OT_BELOWLASTBUTTON:
            if (!HasLastButton)
                return FALSE;
            x = LastButtonRect->left + Offset->x;
            y = LastButtonRect->bottom + Offset->y;
            break;
        default:
            return FALSE;
    }

    SetRect(ButtonRect, x, y, x + Width, y + Height);
    return ButtonRect->left >= WindowRect->left && ButtonRect->top >= WindowRect->top &&
           ButtonRect->right <= WindowRect->right && ButtonRect->bottom <= WindowRect->bottom;
}

static INT
ThemeGetMaximizedTopOverhang(const WINDOWINFO *wi)
{
    MONITORINFO mi = { sizeof(mi) };
    HMONITOR hMonitor;
    INT overhang;

    if (!(wi->dwStyle & WS_MAXIMIZE) || (wi->dwStyle & WS_CHILD))
        return 0;

    hMonitor = MonitorFromRect(&wi->rcWindow, MONITOR_DEFAULTTONEAREST);
    if (!hMonitor || !GetMonitorInfoW(hMonitor, &mi))
        return 0;

    overhang = mi.rcWork.top - wi->rcWindow.top;
    return max(0, min(overhang, (INT)wi->cyWindowBorders));
}

static BOOL
ThemeCaptionButtonIsLeft(INT OffsetType, const RECT *ButtonRect, const RECT *WindowRect, BOOL LastButtonLeft)
{
    switch (OffsetType)
    {
        case OT_TOPLEFT:
        case OT_BOTTOMLEFT:
        case OT_MIDDLELEFT:
        case OT_LEFTOFCAPTION:
            return TRUE;
        case OT_TOPRIGHT:
        case OT_BOTTOMRIGHT:
        case OT_MIDDLERIGHT:
        case OT_RIGHTOFCAPTION:
            return FALSE;
        case OT_LEFTOFLASTBUTTON:
        case OT_RIGHTOFLASTBUTTON:
        case OT_ABOVELASTBUTTON:
        case OT_BELOWLASTBUTTON:
            return LastButtonLeft;
        default:
            return (ButtonRect->left + ButtonRect->right) / 2 < (WindowRect->left + WindowRect->right) / 2;
    }
}

static BOOL
ThemeDwmCaptionPresetSize(UINT Style, INT Cy, UINT Button, BOOL Lone,
                          INT *Width, INT *Height)
{
    INT Numerator;

    if (Cy <= 0 || Style > 3)
        return FALSE;

    switch (Style)
    {
        case 0:
        {
            DWORD CustomWidth = 0;

            *Height = Cy;
            if (ThemeDwmReadDword(L"CaptionButtonsWidth", &CustomWidth) && CustomWidth > 0)
                *Width = (INT)CustomWidth;
            else
                *Width = MulDiv(Cy, CAPTION_BUTTON_WIDTH_UNITS,
                                CAPTION_BUTTON_HEIGHT_UNITS);
            return TRUE;
        }
        case 1:
            *Height = MulDiv(Cy, 18, 19);
            Numerator = Lone || Button == DWM_CAPTION_BUTTON_CLOSE ? 44 :
                        Button == DWM_CAPTION_BUTTON_MAXIMIZE ? 25 : 26;
            *Width = MulDiv(Cy, Numerator, 19);
            return TRUE;
        case 2:
            *Height = MulDiv(Cy, 20, 21);
            Numerator = Lone || Button == DWM_CAPTION_BUTTON_CLOSE ? 49 :
                        Button == DWM_CAPTION_BUTTON_MAXIMIZE ? 27 : 29;
            *Width = MulDiv(Cy, Numerator, 21);
            return TRUE;
        case 3:
            *Height = MulDiv(Cy, 21, 22);
            if (Lone)
                Numerator = 36;
            else if (Button == DWM_CAPTION_BUTTON_CLOSE)
                Numerator = 49;
            else if (Button == DWM_CAPTION_BUTTON_MAXIMIZE)
                Numerator = 27;
            else
                Numerator = 29;
            *Width = MulDiv(Cy, Numerator, 22);
            return TRUE;
        default:
            return FALSE;
    }
}

static void ThemeCalculateCaptionButtonsPosEx(WINDOWINFO* wi, HWND hWnd, HTHEME htheme, INT buttonHeight)
{
    PWND_DATA pwndData;
    DWORD style;
    DWORD CaptionButtons = 0;
    DWORD CaptionButtonWidthSetting = 0;
    INT captionBtnWidth, captionBtnHeight, iPartId, i, topOverhang;
    INT PresetHeight;
    RECT rcCurrent, rcWindow, rcLastButton;
    SIZE ButtonSize;
    BOOL hasLastButton = FALSE;
    BOOL lastButtonLeft = FALSE;
    BOOL composited;
    BOOL DwmFrame;
    BOOL PresetButtons = FALSE;
    UINT dpi;

    /* First of all check if we have something to do here */
    style = GetWindowLongW(hWnd, GWL_STYLE);
    if ((style & (WS_CAPTION | WS_SYSMENU)) != (WS_CAPTION | WS_SYSMENU))
        return;

    /* Get theme data for this window */
    pwndData = ThemeGetWndData(hWnd);
    if (pwndData == NULL)
        return;

    if (!htheme)
    {
        htheme = GetNCCaptionTheme(hWnd, style);
        if (!htheme)
            return;
    }

    /* Calculate the area of the caption */
    rcCurrent.top = wi->cyWindowBorders;
    rcCurrent.right = wi->rcWindow.right - wi->rcWindow.left - wi->cxWindowBorders - 1;
    rcCurrent.bottom = wi->rcWindow.bottom - wi->rcWindow.top;
    rcCurrent.left = wi->cxWindowBorders;
    SetRect(&rcWindow, 0, 0,
            wi->rcWindow.right - wi->rcWindow.left,
            wi->rcWindow.bottom - wi->rcWindow.top);

    composited = ThemeHasCompositedFrame();
    topOverhang = composited ? ThemeGetMaximizedTopOverhang(wi) : 0;
    if (composited)
    {
        rcCurrent.top = topOverhang;
        rcCurrent.right = wi->rcWindow.right - wi->rcWindow.left - wi->cxWindowBorders;
        captionBtnHeight = buttonHeight + wi->cyWindowBorders - topOverhang;
        if (captionBtnHeight < buttonHeight)
            captionBtnHeight = buttonHeight;
    }
    else
        captionBtnHeight = buttonHeight - 4;
    dpi = MSSTYLES_GetThemeDPI((PTHEME_CLASS)htheme);
    if (!dpi)
        dpi = 96;
    PresetHeight = composited ? captionBtnHeight : buttonHeight;
    DwmFrame = ThemeUseDwmFrame(hWnd, wi->dwStyle);
    PresetButtons = ThemeDwmReadDword(L"CaptionButtons", &CaptionButtons) &&
                    CaptionButtons <= 3 &&
                    (CaptionButtons != 0 || DwmFrame);
    if (PresetButtons && CaptionButtons == 0 &&
        ThemeDwmReadDword(L"CaptionButtonsWidth", &CaptionButtonWidthSetting))
    {
        UxDebugLog("ThemeCaptionButtons: CaptionButtonsWidth=%u",
                   CaptionButtonWidthSetting);
    }

    for (i = CLOSEBUTTON; i <= HELPBUTTON; i++)
    {
        static const int rgPart[] = { WP_CLOSEBUTTON, WP_MAXBUTTON, WP_MINBUTTON, WP_HELPBUTTON };
        POINT offset;
        INT offsetType;
        BOOL hasPlacement;
        BOOL buttonLeft = FALSE;

        iPartId = rgPart[i - CLOSEBUTTON];
        if (i == CLOSEBUTTON && (wi->dwExStyle & WS_EX_TOOLWINDOW))
            iPartId = WP_SMALLCLOSEBUTTON;
        else if (i == MAXBUTTON && (style & WS_MAXIMIZE))
            iPartId = WP_RESTOREBUTTON;
        else if (i == MINBUTTON && (style & WS_MINIMIZE))
            iPartId = WP_RESTOREBUTTON;

        if (PresetButtons && i <= MINBUTTON)
        {
            INT Width, Height, Available;
            BOOL Lone = i == CLOSEBUTTON && (wi->dwExStyle & WS_EX_TOOLWINDOW);

            if (ThemeDwmCaptionPresetSize(CaptionButtons, PresetHeight, i, Lone,
                                          &Width, &Height))
            {
                Available = rcCurrent.right - rcCurrent.left;
                if (Available < 1)
                    Available = 1;
                if (CaptionButtons == 0 && CaptionButtonWidthSetting != 0)
                {
                    if (CaptionButtonWidthSetting > (DWORD)Available)
                        Width = Available;
                    else
                        Width = (INT)CaptionButtonWidthSetting;
                }
                if (Width > Available)
                    Width = Available;
                SetRect(&pwndData->rcCaptionButtons[i],
                        rcCurrent.right - Width, rcCurrent.top,
                        rcCurrent.right, rcCurrent.top + Height);
                if (pwndData->rcCaptionButtons[i].top < topOverhang)
                    OffsetRect(&pwndData->rcCaptionButtons[i], 0,
                               topOverhang - pwndData->rcCaptionButtons[i].top);
                pwndData->CaptionButtonLeft[i] = FALSE;
                rcCurrent.right = pwndData->rcCaptionButtons[i].left;
                rcLastButton = pwndData->rcCaptionButtons[i];
                hasLastButton = TRUE;
                lastButtonLeft = FALSE;
                continue;
            }
        }

        if (FAILED(GetThemePartSize(htheme, NULL, iPartId, 0, NULL, TS_MIN, &ButtonSize)) ||
            ButtonSize.cy <= 0)
            ButtonSize.cx = ButtonSize.cy = captionBtnHeight;

        captionBtnWidth = MulDiv(ButtonSize.cx, captionBtnHeight, ButtonSize.cy);

        hasPlacement = ThemeGetCaptionButtonPlacement(htheme, iPartId, &offset, &offsetType);
        if (DwmFrame && !hasPlacement)
        {
            DWORD CustomWidth = 0;

            if (ThemeDwmReadDword(L"CaptionButtonsWidth", &CustomWidth) && CustomWidth > 0)
                captionBtnWidth = MulDiv((INT)CustomWidth, dpi, 96);
            else
                captionBtnWidth = MulDiv(captionBtnHeight, CAPTION_BUTTON_WIDTH_UNITS,
                                         CAPTION_BUTTON_HEIGHT_UNITS);
        }
        if (hasPlacement)
        {
            offset.x = MulDiv(offset.x, dpi, 96);
            offset.y = MulDiv(offset.y, dpi, 96);
            if (composited)
            {
                captionBtnHeight = MulDiv(ButtonSize.cy, dpi, 96);
                captionBtnWidth = MulDiv(ButtonSize.cx, dpi, 96);
            }
        }

        if (!hasPlacement ||
            !ThemePlaceCaptionButton(&pwndData->rcCaptionButtons[i], &rcWindow, &rcCurrent,
                                     &rcLastButton, hasLastButton, captionBtnWidth,
                                     captionBtnHeight, &offset, offsetType))
        {
            SetRect(&pwndData->rcCaptionButtons[i],
                    rcCurrent.right - captionBtnWidth,
                    rcCurrent.top,
                    rcCurrent.right,
                    rcCurrent.top + captionBtnHeight);
        }
        else
        {
            buttonLeft = ThemeCaptionButtonIsLeft(offsetType, &pwndData->rcCaptionButtons[i],
                                                  &rcWindow, lastButtonLeft);
        }
        if (pwndData->rcCaptionButtons[i].top < topOverhang)
        {
            OffsetRect(&pwndData->rcCaptionButtons[i], 0,
                       topOverhang - pwndData->rcCaptionButtons[i].top);
        }

        pwndData->CaptionButtonLeft[i] = buttonLeft;
        rcLastButton = pwndData->rcCaptionButtons[i];
        hasLastButton = TRUE;
        lastButtonLeft = buttonLeft;
        if (buttonLeft)
            rcCurrent.left = max(rcCurrent.left, rcLastButton.right);
        else
            rcCurrent.right = min(rcCurrent.right, rcLastButton.left);
    }
    UxDebugLog("ThemeCaptionButtons: hwnd=%p dwm=%d preset=%d style=%u custom=%u height=%d overhang=%d close=%d,%d,%d,%d max=%d,%d,%d,%d min=%d,%d,%d,%d",
               hWnd, DwmFrame, PresetButtons, CaptionButtons, CaptionButtonWidthSetting, captionBtnHeight, topOverhang,
               pwndData->rcCaptionButtons[CLOSEBUTTON].left,
               pwndData->rcCaptionButtons[CLOSEBUTTON].top,
               pwndData->rcCaptionButtons[CLOSEBUTTON].right,
               pwndData->rcCaptionButtons[CLOSEBUTTON].bottom,
               pwndData->rcCaptionButtons[MAXBUTTON].left,
               pwndData->rcCaptionButtons[MAXBUTTON].top,
               pwndData->rcCaptionButtons[MAXBUTTON].right,
               pwndData->rcCaptionButtons[MAXBUTTON].bottom,
               pwndData->rcCaptionButtons[MINBUTTON].left,
               pwndData->rcCaptionButtons[MINBUTTON].top,
               pwndData->rcCaptionButtons[MINBUTTON].right,
               pwndData->rcCaptionButtons[MINBUTTON].bottom);
}

void ThemeCalculateCaptionButtonsPos(HWND hWnd, HTHEME htheme)
{
    INT btnHeight;
    WINDOWINFO wi = {sizeof(wi)};

    if (!GetWindowInfo(hWnd, &wi))
        return;
    btnHeight = GetSystemMetrics(wi.dwExStyle & WS_EX_TOOLWINDOW ? SM_CYSMCAPTION : SM_CYCAPTION);

    ThemeCalculateCaptionButtonsPosEx(&wi, hWnd, htheme, btnHeight);
}

static COLORREF
ThemeDarkCaptionColor(PDRAW_CONTEXT pcontext)
{
    return pcontext->Active ? RGB(28, 32, 40) : RGB(39, 43, 51);
}

static COLORREF
ThemeLiftColor(COLORREF color, INT lift)
{
    return RGB(min(255, GetRValue(color) + lift),
               min(255, GetGValue(color) + lift),
               min(255, GetBValue(color) + lift));
}

static void
ThemeFillSolidRect(HDC hDC, const RECT *rect, COLORREF color)
{
    HBRUSH brush = CreateSolidBrush(color);

    if (brush)
    {
        FillRect(hDC, rect, brush);
        DeleteObject(brush);
    }
}

static BOOL
ThemeDrawCaptionGlyph(HDC hDC, const RECT *rect, UINT baseId, INT shade)
{
    static const INT frames[] = { 10, 12, 14, 16, 20, 24, 32 };
    INT height = rect->bottom - rect->top;
    INT size = MulDiv(height, 10, CAPTION_BUTTON_HEIGHT_UNITS);
    INT i;
    HICON icon;

    for (i = 0; i < ARRAYSIZE(frames); i++)
    {
        if (frames[i] >= size)
        {
            size = frames[i];
            break;
        }
    }
    if (size > 32)
        size = 32;
    if (size < 12)
        size = 12;

    icon = LoadImageW(hDllInst, MAKEINTRESOURCEW(baseId + shade), IMAGE_ICON, size, size, LR_SHARED);
    if (!icon)
        return FALSE;

    return DrawIconEx(hDC, (rect->left + rect->right - size) / 2, (rect->top + rect->bottom - size) / 2,
                      icon, size, size, 0, NULL, DI_NORMAL);
}

static void
ThemeDrawDarkCaptionButton(PDRAW_CONTEXT pcontext,
                           CAPTIONBUTTON buttonId,
                           INT iStateId,
                           const RECT *rect)
{
    UINT glyphId = 0;
    INT shade = 0;
    COLORREF background = ThemeDarkCaptionColor(pcontext);
    COLORREF foreground;
    HPEN pen, oldPen;
    HBRUSH oldBrush;
    INT centerX, centerY, radius;

    if (iStateId == BUTTON_HOT || iStateId == BUTTON_INACTIVE_HOT)
        background = ThemeLiftColor(background, CAPTION_BUTTON_HOT_LIFT);
    else if (iStateId == BUTTON_PRESSED || iStateId == BUTTON_INACTIVE_PRESSED)
        background = ThemeLiftColor(background, CAPTION_BUTTON_PRESSED_LIFT);

    ThemeFillSolidRect(pcontext->hDC, rect, background);

    if (iStateId == BUTTON_DISABLED || iStateId == BUTTON_INACTIVE_DISABLED)
        foreground = RGB(105, 105, 105);
    else if (!pcontext->Active && iStateId != BUTTON_INACTIVE_HOT &&
             iStateId != BUTTON_INACTIVE_PRESSED)
        foreground = RGB(160, 160, 160);
    else
        foreground = RGB(255, 255, 255);

    if (iStateId == BUTTON_DISABLED || iStateId == BUTTON_INACTIVE_DISABLED)
        shade = 2;
    else if (foreground != RGB(255, 255, 255))
        shade = 1;

    switch (buttonId)
    {
    case CLOSEBUTTON:
        glyphId = IDI_CAPTION_CLOSE;
        break;
    case MAXBUTTON:
        glyphId = (pcontext->wi.dwStyle & WS_MAXIMIZE) ? IDI_CAPTION_RESTORE : IDI_CAPTION_MAX;
        break;
    case MINBUTTON:
        glyphId = (pcontext->wi.dwStyle & WS_MINIMIZE) ? IDI_CAPTION_RESTORE : IDI_CAPTION_MIN;
        break;
    case HELPBUTTON:
        glyphId = IDI_CAPTION_HELP;
        break;
    default:
        break;
    }
    if (glyphId && ThemeDrawCaptionGlyph(pcontext->hDC, rect, glyphId, shade))
        return;

    centerX = (rect->left + rect->right) / 2;
    centerY = (rect->top + rect->bottom) / 2;
    radius = min(rect->right - rect->left, rect->bottom - rect->top) / 5;
    if (radius < 3)
        radius = 3;

    pen = CreatePen(PS_SOLID, 1, foreground);
    if (!pen)
        return;
    oldPen = SelectObject(pcontext->hDC, pen);
    oldBrush = SelectObject(pcontext->hDC, GetStockObject(NULL_BRUSH));

    switch (buttonId)
    {
    case CLOSEBUTTON:
        MoveToEx(pcontext->hDC, centerX - radius, centerY - radius, NULL);
        LineTo(pcontext->hDC, centerX + radius + 1, centerY + radius + 1);
        MoveToEx(pcontext->hDC, centerX + radius, centerY - radius, NULL);
        LineTo(pcontext->hDC, centerX - radius - 1, centerY + radius + 1);
        break;

    case MAXBUTTON:
        if (pcontext->wi.dwStyle & WS_MAXIMIZE)
        {
            Rectangle(pcontext->hDC, centerX - radius + 2, centerY - radius - 1,
                       centerX + radius + 2, centerY + radius - 1);
            Rectangle(pcontext->hDC, centerX - radius - 2, centerY - radius + 2,
                       centerX + radius - 2, centerY + radius + 2);
        }
        else
        {
            Rectangle(pcontext->hDC, centerX - radius, centerY - radius,
                       centerX + radius + 1, centerY + radius + 1);
        }
        break;

    case MINBUTTON:
        MoveToEx(pcontext->hDC, centerX - radius, centerY + radius / 2, NULL);
        LineTo(pcontext->hDC, centerX + radius + 1, centerY + radius / 2);
        break;

    default:
        break;
    }

    SelectObject(pcontext->hDC, oldBrush);
    SelectObject(pcontext->hDC, oldPen);
    DeleteObject(pen);
}

static VOID
ThemeDrawCaptionGroupStart(PDRAW_CONTEXT pcontext, INT iPartId, INT iStateId, const RECT *prc)
{
    INT cx = prc->right - prc->left, cy = prc->bottom - prc->top, edge, i;
    RECT rc = { 0, 0, cx, cy };
    HBITMAP hbmp;
    HGDIOBJ old;
    HDC hdcMem;
    SIZE size;

    if (FAILED(GetThemePartSize(pcontext->theme, NULL, iPartId, 0, NULL, TS_MIN, &size)) || size.cx <= 0)
        goto plain;
    edge = MulDiv(CAPTION_BUTTON_EDGE_UNITS, cx, size.cx);
    if (edge <= 0 || edge * 2 > cx)
        goto plain;

    hdcMem = CreateCompatibleDC(pcontext->hDC);
    hbmp = hdcMem ? CreateCompatibleBitmap(pcontext->hDC, cx, cy) : NULL;
    if (!hbmp)
    {
        if (hdcMem)
            DeleteDC(hdcMem);
        goto plain;
    }
    old = SelectObject(hdcMem, hbmp);
    for (i = 0; i < cx; i++)
        BitBlt(hdcMem, cx - 1 - i, 0, 1, cy, pcontext->hDC, prc->left + i, prc->top, SRCCOPY);
    DrawThemeBackground(pcontext->theme, pcontext->hDC, iPartId, iStateId, prc, NULL);
    DrawThemeBackground(pcontext->theme, hdcMem, iPartId, iStateId, &rc, NULL);
    for (i = 0; i < edge; i++)
        BitBlt(pcontext->hDC, prc->left + i, prc->top, 1, cy, hdcMem, cx - 1 - i, 0, SRCCOPY);
    SelectObject(hdcMem, old);
    DeleteObject(hbmp);
    DeleteDC(hdcMem);
    return;

plain:
    DrawThemeBackground(pcontext->theme, pcontext->hDC, iPartId, iStateId, prc, NULL);
}

static void
ThemeDrawCaptionButton(PDRAW_CONTEXT pcontext,
                       RECT* prcCurrent,
                       CAPTIONBUTTON buttonId,
                       INT iStateId)
{
    INT iPartId;
    HMENU SysMenu;
    UINT MenuState;
    PWND_DATA pwndData = ThemeGetWndData(pcontext->hWnd);
    if (!pwndData)
        return;

    switch(buttonId)
    {
    case CLOSEBUTTON:
        SysMenu = GetSystemMenu(pcontext->hWnd, FALSE);
        MenuState = GetMenuState(SysMenu, SC_CLOSE, MF_BYCOMMAND);
        if (!(pcontext->wi.dwStyle & WS_SYSMENU) || (MenuState & (MF_GRAYED | MF_DISABLED)) || (GetClassLongPtrW(pcontext->hWnd, GCL_STYLE) & CS_NOCLOSE))
        {
            iStateId = (pcontext->Active ? BUTTON_DISABLED : BUTTON_INACTIVE_DISABLED);
        }

        iPartId = pcontext->wi.dwExStyle & WS_EX_TOOLWINDOW ? WP_SMALLCLOSEBUTTON : WP_CLOSEBUTTON;
        break;

    case MAXBUTTON:
        if (!(pcontext->wi.dwStyle & WS_MAXIMIZEBOX))
        {
            if (!(pcontext->wi.dwStyle & WS_MINIMIZEBOX))
                return;
            else
                iStateId = (pcontext->Active ? BUTTON_DISABLED : BUTTON_INACTIVE_DISABLED);
        }

        iPartId = pcontext->wi.dwStyle & WS_MAXIMIZE ? WP_RESTOREBUTTON : WP_MAXBUTTON;
        break;

    case MINBUTTON:
        if (!(pcontext->wi.dwStyle & WS_MINIMIZEBOX))
        {
            if (!(pcontext->wi.dwStyle & WS_MAXIMIZEBOX))
                return;
            else
                iStateId = (pcontext->Active ? BUTTON_DISABLED : BUTTON_INACTIVE_DISABLED);
        }

        iPartId = pcontext->wi.dwStyle & WS_MINIMIZE ? WP_RESTOREBUTTON : WP_MINBUTTON;
        break;

    default:
        //FIXME: Implement Help Button
        return;
    }

    if (prcCurrent)
    {
        const RECT *ButtonRect = &pwndData->rcCaptionButtons[buttonId];

        if (pwndData->CaptionButtonLeft[buttonId])
            prcCurrent->left = max(prcCurrent->left, ButtonRect->right);
        else
            prcCurrent->right = min(prcCurrent->right, ButtonRect->left);
    }

    if (pcontext->DwmFrame && buttonId != HELPBUTTON)
    {
        ULONG DwmState = 0;

        if (iStateId == BUTTON_HOT || iStateId == BUTTON_INACTIVE_HOT)
            DwmState |= DWM_CAPTION_STATE_HOT(buttonId);
        else if (iStateId == BUTTON_PRESSED || iStateId == BUTTON_INACTIVE_PRESSED)
            DwmState |= DWM_CAPTION_STATE_PRESSED(buttonId);
        else if (iStateId == BUTTON_DISABLED || iStateId == BUTTON_INACTIVE_DISABLED)
            DwmState |= DWM_CAPTION_STATE_DISABLED(buttonId);
        if (pcontext->wi.dwStyle & WS_MAXIMIZE)
            DwmState |= DWM_CAPTION_STATE_RESTORE;
        if (pcontext->wi.dwExStyle & WS_EX_TOOLWINDOW)
            DwmState |= DWM_CAPTION_STATE_TOOLWINDOW;
        if (!(pcontext->wi.dwStyle & WS_MAXIMIZEBOX))
            DwmState |= DWM_CAPTION_STATE_DISABLED(DWM_CAPTION_BUTTON_MAXIMIZE);
        if (!(pcontext->wi.dwStyle & WS_MINIMIZEBOX))
            DwmState |= DWM_CAPTION_STATE_DISABLED(DWM_CAPTION_BUTTON_MINIMIZE);
        if (ThemeDwmDrawCaptionButton(pcontext->hDC,
                                      &pwndData->rcCaptionButtons[buttonId],
                                      buttonId, DwmState, pcontext->Active,
                                      pcontext->DarkMode, FALSE, 0))
            return;
#if defined(__REACTOS__) && defined(ENABLE_PNG_SUPPORT)
        {
            HTHEME atlasTheme;
            HBITMAP atlasBitmap;

            if (IsCompositionActive() &&
                !ThemeDwmGetFrameAtlas(&atlasTheme, &atlasBitmap))
                return;
        }
#endif
    }

    if (pcontext->DarkMode)
        ThemeDrawDarkCaptionButton(pcontext, buttonId, iStateId,
                                   &pwndData->rcCaptionButtons[buttonId]);
    else if (iPartId == WP_CLOSEBUTTON && !(pcontext->wi.dwStyle & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX)))
        ThemeDrawCaptionGroupStart(pcontext, iPartId, iStateId, &pwndData->rcCaptionButtons[buttonId]);
    else
        DrawThemeBackground(pcontext->theme, pcontext->hDC, iPartId, iStateId,
                            &pwndData->rcCaptionButtons[buttonId], NULL);
}

static DWORD
ThemeGetButtonState(DWORD htCurrect, DWORD htHot, DWORD htDown, BOOL Active)
{
    if (htHot == htCurrect)
        return (Active ? BUTTON_HOT : BUTTON_INACTIVE_HOT);
    if (htDown == htCurrect)
        return (Active ? BUTTON_PRESSED : BUTTON_INACTIVE_PRESSED);

    return (Active ? BUTTON_NORMAL : BUTTON_INACTIVE);
}

static BOOL
ThemeDwmFrameHasCaptionButtons(HWND hWnd, const WINDOWINFO *wi)
{
    PWND_DATA pwndData;

    if (!g_bThemeHooksActive)
        return FALSE;
    if ((wi->dwStyle & (WS_CAPTION | WS_SYSMENU)) != (WS_CAPTION | WS_SYSMENU))
        return FALSE;
    if (!ThemeUseDwmFrame(hWnd, wi->dwStyle))
        return FALSE;
    pwndData = ThemeGetWndData(hWnd);
    if (!pwndData)
        return FALSE;
    if (IsRectEmpty(&pwndData->rcCaptionButtons[CLOSEBUTTON]))
        ThemeCalculateCaptionButtonsPos(hWnd, NULL);
    return !IsRectEmpty(&pwndData->rcCaptionButtons[CLOSEBUTTON]);
}

static BOOL
ThemeDwmHasCaptionButtons(HWND hWnd, const WINDOWINFO *wi)
{
    PWND_DATA pwndData;

    if ((ULONG_PTR)GetPropW(hWnd, DWM_PROP_BACKDROP_NC_EXTEND) <= 1 || !GetPropW(hWnd, DWM_PROP_FRAME_ALPHA))
        return FALSE;
    pwndData = ThemeGetWndData(hWnd);
    if (!pwndData)
        return FALSE;
    return ThemeDwmFrameHasCaptionButtons(hWnd, wi) &&
           wi->rcClient.top - wi->rcWindow.top < pwndData->rcCaptionButtons[CLOSEBUTTON].bottom;
}

static VOID
ThemeDwmSetCaptionProperty(HWND hWnd, PWND_DATA pwndData, UINT Slot, LPCWSTR Name, ULONG Value)
{
    if (pwndData->DwmCaption[Slot] == Value)
        return;
    pwndData->DwmCaption[Slot] = Value;
    if (Value)
        SetPropW(hWnd, Name, (HANDLE)(ULONG_PTR)Value);
    else
        RemovePropW(hWnd, Name);
}

static VOID
ThemeDwmPublishCaptionButtons(HWND hWnd, const WINDOWINFO *wi, DWORD htHot, DWORD htDown)
{
    static const CAPTIONBUTTON Buttons[DWM_CAPTION_BUTTONS] = { CLOSEBUTTON, MAXBUTTON, MINBUTTON };
    static const DWORD HitTest[DWM_CAPTION_BUTTONS] = { HTCLOSE, HTMAXBUTTON, HTMINBUTTON };
    static const LPCWSTR Names[DWM_CAPTION_BUTTONS] =
    {
        DWM_PROP_CAPTION_CLOSE, DWM_PROP_CAPTION_MAXIMIZE, DWM_PROP_CAPTION_MINIMIZE
    };
    ULONG Spans[DWM_CAPTION_BUTTONS] = { 0 };
    ULONG Row = 0, State = 0;
    PWND_DATA pwndData;
    const RECT *Rect;
    HMENU SysMenu;
    UINT i;

    pwndData = ThemeGetWndData(hWnd);
    if (!pwndData)
        return;

    if (ThemeDwmFrameHasCaptionButtons(hWnd, wi))
    {
        Rect = &pwndData->rcCaptionButtons[CLOSEBUTTON];
        Row = DWM_CAPTION_PACK(Rect->top, Rect->bottom);
        State = DWM_CAPTION_STATE_VALID;
        if (wi->dwStyle & WS_MAXIMIZE)
            State |= DWM_CAPTION_STATE_RESTORE;
        if (wi->dwExStyle & WS_EX_TOOLWINDOW)
            State |= DWM_CAPTION_STATE_TOOLWINDOW;
        for (i = 0; i < DWM_CAPTION_BUTTONS; i++)
        {
            Rect = &pwndData->rcCaptionButtons[Buttons[i]];
            if (IsRectEmpty(Rect))
                continue;
            if (Buttons[i] != CLOSEBUTTON &&
                ((wi->dwExStyle & WS_EX_TOOLWINDOW) || !(wi->dwStyle & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX))))
                continue;
            if (pwndData->CaptionButtonLeft[Buttons[i]])
            {
                Spans[i] = DWM_CAPTION_PACK(Rect->left, Rect->right);
            }
            else
            {
                LONG Width = wi->rcWindow.right - wi->rcWindow.left;

                Spans[i] = DWM_CAPTION_PACK(Width - Rect->right, Width - Rect->left);
                State |= DWM_CAPTION_STATE_RIGHT(i);
            }
            if (htHot == HitTest[i])
                State |= DWM_CAPTION_STATE_HOT(i);
            if (htDown == HitTest[i])
                State |= DWM_CAPTION_STATE_PRESSED(i);
        }
        SysMenu = GetSystemMenu(hWnd, FALSE);
        if ((GetMenuState(SysMenu, SC_CLOSE, MF_BYCOMMAND) & (MF_GRAYED | MF_DISABLED)) ||
            (GetClassLongPtrW(hWnd, GCL_STYLE) & CS_NOCLOSE))
            State |= DWM_CAPTION_STATE_DISABLED(DWM_CAPTION_BUTTON_CLOSE);
        if (!(wi->dwStyle & WS_MAXIMIZEBOX))
            State |= DWM_CAPTION_STATE_DISABLED(DWM_CAPTION_BUTTON_MAXIMIZE);
        if (!(wi->dwStyle & WS_MINIMIZEBOX))
            State |= DWM_CAPTION_STATE_DISABLED(DWM_CAPTION_BUTTON_MINIMIZE);
    }

    for (i = 0; i < DWM_CAPTION_BUTTONS; i++)
        ThemeDwmSetCaptionProperty(hWnd, pwndData, i, Names[i], Spans[i]);
    ThemeDwmSetCaptionProperty(hWnd, pwndData, DWM_CAPTION_BUTTONS, DWM_PROP_CAPTION_ROW, Row);
    ThemeDwmSetCaptionProperty(hWnd, pwndData, DWM_CAPTION_BUTTONS + 1, DWM_PROP_CAPTION_STATE, State);
}

void
ThemeDwmUpdateCaptionButtons(HWND hWnd)
{
    WINDOWINFO wi = { sizeof(wi) };
    PWND_DATA pwndData;

    pwndData = ThemeGetWndData(hWnd);
    if (!pwndData || !GetWindowInfo(hWnd, &wi))
        return;
    ThemeDwmPublishCaptionButtons(hWnd, &wi, HT_ISBUTTON(pwndData->lastHitTest) ? pwndData->lastHitTest : 0, 0);
}

void
ThemeDwmRepaintCaptionButtons(HWND hWnd)
{
    DWORD Style = GetWindowLongW(hWnd, GWL_STYLE);

    if (GetAncestor(hWnd, GA_ROOT) != hWnd || !ThemeUseDwmFrame(hWnd, Style))
        return;
    ThemeDwmUpdateCaptionButtons(hWnd);
}

#if defined(__REACTOS__) && defined(ENABLE_PNG_SUPPORT)
static HTHEME g_dwmAtlasTheme;
static HBITMAP g_dwmAtlasBitmap;

void WINAPI
ThemeDwmReloadFrameAtlas(void)
{
    if (g_dwmAtlasBitmap)
        DeleteObject(g_dwmAtlasBitmap);
    if (g_dwmAtlasTheme)
        CloseThemeData(g_dwmAtlasTheme);
    g_dwmAtlasBitmap = NULL;
    g_dwmAtlasTheme = NULL;
}

static BOOL
ThemeDwmGetFrameAtlas(HTHEME *pTheme, HBITMAP *pBitmap)
{
    void *stream;
    DWORD size;
    HBITMAP bitmap = NULL;

    if (g_dwmAtlasBitmap)
    {
        *pTheme = g_dwmAtlasTheme;
        *pBitmap = g_dwmAtlasBitmap;
        return TRUE;
    }

    *pTheme = UXTHEME_OpenNcThemeData(NULL, L"DWMWindow", 0);
    if (!*pTheme)
    {
        UxDebugLog("ThemeDwmGetFrameAtlas: OpenNcThemeData failed");
        return FALSE;
    }
    if (FAILED(GetThemeStream(*pTheme, 0, 0, TMT_DISKSTREAM, &stream, &size, NULL)) ||
        !MSSTYLES_LoadPngFromStream(stream, size, &bitmap))
    {
        UxDebugLog("ThemeDwmGetFrameAtlas: stream/PNG failed size=%u", size);
        if (bitmap != NULL)
            DeleteObject(bitmap);
        CloseThemeData(*pTheme);
        *pTheme = NULL;
        return FALSE;
    }
    UxDebugLog("ThemeDwmGetFrameAtlas: atlas loaded size=%u", size);

    g_dwmAtlasTheme = *pTheme;
    g_dwmAtlasBitmap = bitmap;
    *pBitmap = bitmap;
    return TRUE;
}

static BOOL
ThemeDwmDrawAtlasRect(HDC hDC, const RECT *dest, HTHEME theme, HBITMAP atlas,
                      int part, int state)
{
    RECT source;
    HDC sourceDc;
    HGDIOBJ previous;
    BOOL drawn;

    if (FAILED(GetThemeRect(theme, part, state, TMT_ATLASRECT, &source)))
    {
        UxDebugLog("ThemeDwmDrawAtlasRect: GetThemeRect failed part=%d state=%d", part, state);
        return FALSE;
    }
    if (source.right <= source.left || source.bottom <= source.top)
    {
        UxDebugLog("ThemeDwmDrawAtlasRect: empty source part=%d state=%d", part, state);
        return FALSE;
    }
    UxDebugLog("ThemeDwmDrawAtlasRect: part=%d state=%d src=%d,%d,%d,%d dest=%d,%d,%d,%d",
               part, state, source.left, source.top, source.right, source.bottom,
               dest->left, dest->top, dest->right, dest->bottom);

    sourceDc = CreateCompatibleDC(hDC);
    if (!sourceDc)
        return FALSE;
    previous = SelectObject(sourceDc, atlas);
    SetStretchBltMode(hDC, COLORONCOLOR);
    {
        BLENDFUNCTION Function;

        Function.BlendOp = AC_SRC_OVER;
        Function.BlendFlags = 0;
        Function.SourceConstantAlpha = 255;
        Function.AlphaFormat = AC_SRC_ALPHA;
        drawn = AlphaBlend(hDC, dest->left, dest->top,
                           dest->right - dest->left, dest->bottom - dest->top,
                           sourceDc, source.left, source.top,
                           source.right - source.left, source.bottom - source.top,
                           Function);
    }
    SelectObject(sourceDc, previous);
    DeleteDC(sourceDc);
    return drawn;
}

static BOOL
ThemeDwmDrawAtlasPiece(HDC hDC, HDC sourceDc, const RECT *dest,
                       const RECT *source, BOOL Blend)
{
    if (dest->right <= dest->left || dest->bottom <= dest->top ||
        source->right <= source->left || source->bottom <= source->top)
        return TRUE;
    if (Blend)
    {
        BLENDFUNCTION Function;

        Function.BlendOp = AC_SRC_OVER;
        Function.BlendFlags = 0;
        Function.SourceConstantAlpha = 255;
        Function.AlphaFormat = AC_SRC_ALPHA;
        return AlphaBlend(hDC, dest->left, dest->top,
                          dest->right - dest->left, dest->bottom - dest->top,
                          sourceDc, source->left, source->top,
                          source->right - source->left, source->bottom - source->top,
                          Function);
    }
    return StretchBlt(hDC, dest->left, dest->top,
                      dest->right - dest->left, dest->bottom - dest->top,
                      sourceDc, source->left, source->top,
                      source->right - source->left, source->bottom - source->top,
                      SRCCOPY);
}

static BOOL ThemeDwmTrimAtlasAlpha(HDC sourceDc, RECT *source);

static BOOL
ThemeDwmAlignAtlasGlyph(HDC sourceDc, HTHEME theme, int glyph, int state,
                        RECT *source)
{
    RECT cell = *source, bounds = *source, referenceCell, referenceBounds;
    LONG width, height, left, top;

    if (!ThemeDwmTrimAtlasAlpha(sourceDc, &bounds))
        return FALSE;
    if (state == 1 ||
        FAILED(GetThemeRect(theme, glyph, 1, TMT_ATLASRECT, &referenceCell)))
    {
        *source = bounds;
        return TRUE;
    }
    referenceBounds = referenceCell;
    if (!ThemeDwmTrimAtlasAlpha(sourceDc, &referenceBounds))
    {
        *source = bounds;
        return TRUE;
    }

    width = referenceBounds.right - referenceBounds.left;
    height = referenceBounds.bottom - referenceBounds.top;
    left = bounds.left + (bounds.right - bounds.left - width) / 2;
    top = bounds.top + (bounds.bottom - bounds.top - height) / 2;
    if (left < cell.left) left = cell.left;
    if (top < cell.top) top = cell.top;
    if (left + width > cell.right) left = cell.right - width;
    if (top + height > cell.bottom) top = cell.bottom - height;
    if (left < cell.left || top < cell.top || width <= 0 || height <= 0)
    {
        *source = bounds;
        return TRUE;
    }

    source->left = left;
    source->top = top;
    source->right = left + width;
    source->bottom = top + height;
    return TRUE;
}

static BOOL
ThemeDwmTrimAtlasAlpha(HDC sourceDc, RECT *source)
{
    BITMAP BitmapData;
    BITMAPINFO Info;
    HGDIOBJ Bitmap;
    ULONG *Bits;
    LONG Width, Height, X, Y, Row;
    LONG Left = source->right, Top = source->bottom;
    LONG Right = source->left, Bottom = source->top;

    Bitmap = GetCurrentObject(sourceDc, OBJ_BITMAP);
    if (!Bitmap || GetObjectW(Bitmap, sizeof(BitmapData), &BitmapData) != sizeof(BitmapData))
        return FALSE;
    Width = BitmapData.bmWidth;
    Height = BitmapData.bmHeight;
    if (Height < 0)
        Height = -Height;
    if (Width <= 0 || Height <= 0 || source->left < 0 || source->top < 0 ||
        source->right > Width || source->bottom > Height)
        return FALSE;

    ZeroMemory(&Info, sizeof(Info));
    Info.bmiHeader.biSize = sizeof(Info.bmiHeader);
    Info.bmiHeader.biWidth = Width;
    Info.bmiHeader.biHeight = Height;
    Info.bmiHeader.biPlanes = 1;
    Info.bmiHeader.biBitCount = 32;
    Info.bmiHeader.biCompression = BI_RGB;
    Bits = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)Width * Height * sizeof(ULONG));
    if (!Bits)
        return FALSE;
    if (!GetDIBits(sourceDc, Bitmap, 0, Height, Bits, &Info, DIB_RGB_COLORS))
    {
        HeapFree(GetProcessHeap(), 0, Bits);
        return FALSE;
    }

    for (Y = source->top; Y < source->bottom; ++Y)
    {
        Row = Height - 1 - Y;
        for (X = source->left; X < source->right; ++X)
        {
            if ((Bits[(SIZE_T)Row * Width + X] & 0xFF000000u) == 0)
                continue;
            if (X < Left) Left = X;
            if (X >= Right) Right = X + 1;
            if (Y < Top) Top = Y;
            if (Y >= Bottom) Bottom = Y + 1;
        }
    }
    HeapFree(GetProcessHeap(), 0, Bits);

    if (Right <= Left || Bottom <= Top)
        return FALSE;
    source->left = Left;
    source->top = Top;
    source->right = Right;
    source->bottom = Bottom;
    return TRUE;
}

static BOOL
ThemeDwmDrawAtlasNineGrid(HDC hDC, const RECT *dest, HTHEME theme, HBITMAP atlas,
                          int part, int state, BOOL Blend, BOOL Trim)
{
    MARGINS margins = {0};
    RECT source, pieceSource, pieceDest;
    HDC sourceDc;
    HGDIOBJ previous;
    INT left, right, top, bottom;
    INT sourceWidth, sourceHeight;
    BOOL drawn = TRUE;

    if (FAILED(GetThemeRect(theme, part, state, TMT_ATLASRECT, &source)) ||
        source.right <= source.left || source.bottom <= source.top)
        return FALSE;
    UxDebugLog("ThemeDwmDrawAtlasNineGrid: part=%d state=%d src=%d,%d,%d,%d dest=%d,%d,%d,%d",
               part, state, source.left, source.top, source.right, source.bottom,
               dest->left, dest->top, dest->right, dest->bottom);

    sourceDc = CreateCompatibleDC(hDC);
    if (!sourceDc)
        return FALSE;
    previous = SelectObject(sourceDc, atlas);
    if (Trim && ThemeDwmTrimAtlasAlpha(sourceDc, &source))
    {
        UxDebugLog("ThemeDwmDrawAtlasNineGrid: part=%d state=%d trimmed=%d,%d,%d,%d",
                   part, state, source.left, source.top, source.right, source.bottom);
    }
    GetThemeMargins(theme, hDC, part, state, TMT_SIZINGMARGINS, NULL, &margins);

    sourceWidth = source.right - source.left;
    sourceHeight = source.bottom - source.top;
    left = min(max(margins.cxLeftWidth, 0), sourceWidth / 2);
    right = min(max(margins.cxRightWidth, 0), sourceWidth / 2);
    top = min(max(margins.cyTopHeight, 0), sourceHeight / 2);
    bottom = min(max(margins.cyBottomHeight, 0), sourceHeight / 2);

    left = min(left, dest->right - dest->left);
    right = min(right, (dest->right - dest->left) - left);
    top = min(top, dest->bottom - dest->top);
    bottom = min(bottom, (dest->bottom - dest->top) - top);

    SetStretchBltMode(hDC, COLORONCOLOR);

#define DRAW_PIECE(sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1) \
    do { \
        SetRect(&pieceSource, (sx0), (sy0), (sx1), (sy1)); \
        SetRect(&pieceDest, (dx0), (dy0), (dx1), (dy1)); \
        if (!ThemeDwmDrawAtlasPiece(hDC, sourceDc, &pieceDest, &pieceSource, Blend)) \
            drawn = FALSE; \
    } while (0)

    DRAW_PIECE(source.left, source.top, source.left + left,
               source.top + top, dest->left, dest->top,
               dest->left + left, dest->top + top);
    DRAW_PIECE(source.left + left, source.top, source.right - right,
               source.top + top, dest->left + left, dest->top,
               dest->right - right, dest->top + top);
    DRAW_PIECE(source.right - right, source.top, source.right,
               source.top + top, dest->right - right, dest->top,
               dest->right, dest->top + top);

    DRAW_PIECE(source.left, source.top + top, source.left + left,
               source.bottom - bottom, dest->left, dest->top + top,
               dest->left + left, dest->bottom - bottom);
    DRAW_PIECE(source.left + left, source.top + top, source.right - right,
               source.bottom - bottom, dest->left + left, dest->top + top,
               dest->right - right, dest->bottom - bottom);
    DRAW_PIECE(source.right - right, source.top + top, source.right,
               source.bottom - bottom, dest->right - right, dest->top + top,
               dest->right, dest->bottom - bottom);

    DRAW_PIECE(source.left, source.bottom - bottom, source.left + left,
               source.bottom, dest->left, dest->bottom - bottom,
               dest->left + left, dest->bottom);
    DRAW_PIECE(source.left + left, source.bottom - bottom, source.right - right,
               source.bottom, dest->left + left, dest->bottom - bottom,
               dest->right - right, dest->bottom);
    DRAW_PIECE(source.right - right, source.bottom - bottom, source.right,
               source.bottom, dest->right - right, dest->bottom - bottom,
               dest->right, dest->bottom);

#undef DRAW_PIECE

    SelectObject(sourceDc, previous);
    DeleteDC(sourceDc);
    return drawn;
}

static BOOL
ThemeDwmDrawAtlasGlyph(HDC hDC, const RECT *prc, HTHEME theme, HBITMAP atlas,
                       int glyph, int state, BOOL Blend, INT OffsetY)
{
    RECT source, dest;
    INT width, height;
    HDC sourceDc;
    HGDIOBJ previous;
    BOOL drawn;

    if (FAILED(GetThemeRect(theme, glyph, state, TMT_ATLASRECT, &source)))
        return FALSE;
    sourceDc = CreateCompatibleDC(hDC);
    if (!sourceDc)
        return FALSE;
    previous = SelectObject(sourceDc, atlas);
    if (ThemeDwmAlignAtlasGlyph(sourceDc, theme, glyph, state, &source))
    {
        UxDebugLog("ThemeDwmDrawAtlasGlyph: part=%d state=%d aligned=%d,%d,%d,%d",
                   glyph, state, source.left, source.top, source.right, source.bottom);
    }
    width = source.right - source.left;
    height = source.bottom - source.top;
    if (width <= 0 || height <= 0)
    {
        SelectObject(sourceDc, previous);
        DeleteDC(sourceDc);
        return FALSE;
    }

    if (width > prc->right - prc->left || height > prc->bottom - prc->top)
    {
        INT scale = min((prc->right - prc->left) * 100 / width,
                        (prc->bottom - prc->top) * 100 / height);
        width = max(1, width * scale / 100);
        height = max(1, height * scale / 100);
    }

    dest.left = prc->left + ((prc->right - prc->left) - width) / 2;
    dest.top = prc->top + ((prc->bottom - prc->top) - height) / 2 + OffsetY;
    if (dest.top < prc->top)
        dest.top = prc->top;
    if (dest.top + height > prc->bottom)
        dest.top = prc->bottom - height;
    dest.right = dest.left + width;
    dest.bottom = dest.top + height;
    UxDebugLog("ThemeDwmDrawAtlasGlyph: part=%d state=%d src=%d,%d,%d,%d dest=%d,%d,%d,%d",
               glyph, state, source.left, source.top, source.right, source.bottom,
               dest.left, dest.top, dest.right, dest.bottom);

    SetStretchBltMode(hDC, COLORONCOLOR);
    if (Blend)
    {
        BLENDFUNCTION Function;

        Function.BlendOp = AC_SRC_OVER;
        Function.BlendFlags = 0;
        Function.SourceConstantAlpha = 255;
        Function.AlphaFormat = AC_SRC_ALPHA;
        drawn = AlphaBlend(hDC, dest.left, dest.top, width, height,
                           sourceDc, source.left, source.top,
                           source.right - source.left, source.bottom - source.top,
                           Function);
    }
    else
    {
        drawn = StretchBlt(hDC, dest.left, dest.top, width, height,
                           sourceDc, source.left, source.top,
                           source.right - source.left, source.bottom - source.top,
                           SRCCOPY);
    }
    SelectObject(sourceDc, previous);
    DeleteDC(sourceDc);
    return drawn;
}

static void
ThemeDwmReleaseTintedGlyph(HDC sourceDc, HGDIOBJ previousSource,
                           HDC destDc, HGDIOBJ previousDest, HBITMAP Bitmap)
{
    if (sourceDc)
    {
        if (previousSource != NULL)
            SelectObject(sourceDc, previousSource);
        DeleteDC(sourceDc);
    }
    if (destDc)
    {
        if (previousDest != NULL)
            SelectObject(destDc, previousDest);
        DeleteDC(destDc);
    }
    if (Bitmap)
        DeleteObject(Bitmap);
}

static BOOL
ThemeDwmDrawTintedGlyph(HDC hDC, const RECT *prc, HTHEME theme, HBITMAP atlas,
                        int glyph, int state, COLORREF Color, INT OffsetY)
{
    RECT source, dest;
    BITMAPINFO Info;
    HBITMAP Bitmap = NULL;
    HDC sourceDc = NULL, destDc = NULL;
    HGDIOBJ previousSource = NULL, previousDest = NULL;
    ULONG *Bits = NULL;
    INT width, height, index, count;
    BLENDFUNCTION Function;
    BOOL drawn = FALSE;

    if (FAILED(GetThemeRect(theme, glyph, state, TMT_ATLASRECT, &source)))
        return FALSE;
    sourceDc = CreateCompatibleDC(hDC);
    if (!sourceDc)
        return FALSE;
    previousSource = SelectObject(sourceDc, atlas);
    if (ThemeDwmAlignAtlasGlyph(sourceDc, theme, glyph, state, &source))
    {
        UxDebugLog("ThemeDwmDrawTintedGlyph: part=%d state=%d aligned=%d,%d,%d,%d",
                   glyph, state, source.left, source.top, source.right, source.bottom);
    }
    width = source.right - source.left;
    height = source.bottom - source.top;
    if (width <= 0 || height <= 0 ||
        width > prc->right - prc->left || height > prc->bottom - prc->top)
    {
        ThemeDwmReleaseTintedGlyph(sourceDc, previousSource, NULL, NULL, NULL);
        return FALSE;
    }

    dest.left = prc->left + ((prc->right - prc->left) - width) / 2;
    dest.top = prc->top + ((prc->bottom - prc->top) - height) / 2 + OffsetY;
    if (dest.top < prc->top)
        dest.top = prc->top;
    if (dest.top + height > prc->bottom)
        dest.top = prc->bottom - height;
    dest.right = dest.left + width;
    dest.bottom = dest.top + height;

    ZeroMemory(&Info, sizeof(Info));
    Info.bmiHeader.biSize = sizeof(Info.bmiHeader);
    Info.bmiHeader.biWidth = width;
    Info.bmiHeader.biHeight = -height;
    Info.bmiHeader.biPlanes = 1;
    Info.bmiHeader.biBitCount = 32;
    Info.bmiHeader.biCompression = BI_RGB;
    Bitmap = CreateDIBSection(hDC, &Info, DIB_RGB_COLORS, (PVOID *)&Bits, NULL, 0);
    if (!Bitmap || !Bits)
    {
        ThemeDwmReleaseTintedGlyph(sourceDc, previousSource, NULL, NULL, Bitmap);
        return FALSE;
    }
    ZeroMemory(Bits, (SIZE_T)width * height * sizeof(ULONG));

    destDc = CreateCompatibleDC(hDC);
    if (!destDc)
    {
        ThemeDwmReleaseTintedGlyph(sourceDc, previousSource, NULL, NULL, Bitmap);
        return FALSE;
    }
    previousDest = SelectObject(destDc, Bitmap);
    Function.BlendOp = AC_SRC_OVER;
    Function.BlendFlags = 0;
    Function.SourceConstantAlpha = 255;
    Function.AlphaFormat = AC_SRC_ALPHA;
    drawn = AlphaBlend(destDc, 0, 0, width, height,
                       sourceDc, source.left, source.top, width, height,
                       Function);
    GdiFlush();
    if (!drawn)
    {
        ThemeDwmReleaseTintedGlyph(sourceDc, previousSource, destDc, previousDest, Bitmap);
        return FALSE;
    }

    count = width * height;
    for (index = 0; index < count; ++index)
    {
        ULONG Alpha = Bits[index] >> 24;
        ULONG Red, Green, Blue;

        if (Alpha == 0)
            continue;
        Red = ((ULONG)GetRValue(Color) * Alpha + 127) / 255;
        Green = ((ULONG)GetGValue(Color) * Alpha + 127) / 255;
        Blue = ((ULONG)GetBValue(Color) * Alpha + 127) / 255;
        Bits[index] = (Alpha << 24) | (Red << 16) | (Green << 8) | Blue;
    }
    GdiFlush();

    drawn = AlphaBlend(hDC, dest.left, dest.top, width, height,
                       destDc, 0, 0, width, height, Function);
    ThemeDwmReleaseTintedGlyph(sourceDc, previousSource, destDc, previousDest, Bitmap);
    return drawn;
}

static BOOL
ThemeDwmSetRectPixels(HDC hDC, const RECT *prc, COLORREF Color, DWORD Alpha,
                      UINT Mode)
{
    DIBSECTION Section;
    BITMAPINFO Info;
    HGDIOBJ Bitmap;
    ULONG *Bits;
    ULONG Value;
    LONG Width, Height, X, Y, Row;

    Bitmap = GetCurrentObject(hDC, OBJ_BITMAP);
    if (!Bitmap || GetObjectW(Bitmap, sizeof(Section), &Section) != sizeof(Section))
        return FALSE;
    Width = Section.dsBm.bmWidth;
    Height = Section.dsBmih.biHeight;
    if (Height < 0)
        Height = -Height;
    if (Width <= 0 || Height <= 0)
        return FALSE;

    ZeroMemory(&Info, sizeof(Info));
    Info.bmiHeader.biSize = sizeof(Info.bmiHeader);
    Info.bmiHeader.biWidth = Width;
    Info.bmiHeader.biHeight = Height;
    Info.bmiHeader.biPlanes = 1;
    Info.bmiHeader.biBitCount = 32;
    Info.bmiHeader.biCompression = BI_RGB;
    Bits = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)Width * Height * sizeof(ULONG));
    if (!Bits)
        return FALSE;
    if (!GetDIBits(hDC, Bitmap, 0, Height, Bits, &Info, DIB_RGB_COLORS))
    {
        HeapFree(GetProcessHeap(), 0, Bits);
        return FALSE;
    }

    Value = Alpha << 24;
    if (Mode != 0)
        Value |= ((((ULONG)GetRValue(Color) * Alpha + 127) / 255) << 16) |
                 ((((ULONG)GetGValue(Color) * Alpha + 127) / 255) << 8) |
                  ((ULONG)GetBValue(Color) * Alpha + 127) / 255;

    for (Y = prc->top; Y < prc->bottom && Y < Height; ++Y)
    {
        Row = Height - 1 - Y;
        if (Row < 0 || Row >= Height)
            continue;
        for (X = prc->left; X < prc->right && X < Width; ++X)
        {
            ULONG Pixel;

            if (X < 0 || Row < 0)
                continue;
            Pixel = Bits[(SIZE_T)Row * Width + X];
            if (Mode == 2 && (Pixel & 0xFF000000u) != 0)
                continue;
            Bits[(SIZE_T)Row * Width + X] =
                Mode != 0 ? Value : ((Pixel & 0x00FFFFFFu) | Value);
        }
    }

    SetDIBits(hDC, Bitmap, 0, Height, Bits, &Info, DIB_RGB_COLORS);
    HeapFree(GetProcessHeap(), 0, Bits);
    return TRUE;
}

static BOOL
ThemeDwmFillRectAlpha(HDC hDC, const RECT *prc, COLORREF Color, DWORD Alpha)
{
    return ThemeDwmSetRectPixels(hDC, prc, Color, Alpha, 1);
}

static BOOL
ThemeDwmFillUncoveredRect(HDC hDC, const RECT *prc, COLORREF Color, DWORD Alpha)
{
    return ThemeDwmSetRectPixels(hDC, prc, Color, Alpha, 2);
}

static BOOL
ThemeDwmClearRect(HDC hDC, const RECT *prc)
{
    return ThemeDwmSetRectPixels(hDC, prc, 0, 0, 1);
}

static BOOL
ThemeDwmDrawAtlasButton(HDC hDC, const RECT *prc, UINT Button, ULONG State,
                        BOOL Active, BOOL Dark, BOOL HasFill, COLORREF Fill,
                        HTHEME theme, HBITMAP atlas)
{
    static const int Backgrounds[2][DWM_CAPTION_BUTTONS] =
    {
        { 7, 5, 3 },
        { 8, 6, 4 }
    };
    static const int Glyphs[DWM_CAPTION_BUTTONS] = { 11, 19, 23 };
    int part, glyph, state, glyphState;
    INT glyphOffsetY;
    COLORREF color;
    DWORD Alpha;
    DWORD LightTheme = 0;
    BOOL useDarkGlyph;

    if (Button >= DWM_CAPTION_BUTTONS)
        return FALSE;
    if (State & DWM_CAPTION_STATE_DISABLED(Button))
        state = 4;
    else if (State & DWM_CAPTION_STATE_PRESSED(Button))
        state = 3;
    else if (State & DWM_CAPTION_STATE_HOT(Button))
        state = 2;
    else
        state = 1;
    glyphOffsetY = Button == DWM_CAPTION_BUTTON_CLOSE ? (state == 3 ? -1 : 1) : 0;

    part = Backgrounds[Active ? 0 : 1][Button];
    if (Button == DWM_CAPTION_BUTTON_CLOSE &&
        (State & DWM_CAPTION_STATE_TOOLWINDOW))
    {
        part = Active ? 36 : 37;
        glyph = 38;
    }
    else
    {
        if (Button == DWM_CAPTION_BUTTON_CLOSE &&
            (State & DWM_CAPTION_STATE_DISABLED(DWM_CAPTION_BUTTON_MAXIMIZE)) &&
            (State & DWM_CAPTION_STATE_DISABLED(DWM_CAPTION_BUTTON_MINIMIZE)))
            part = Active ? 9 : 10;
        glyph = Glyphs[Button];
    }
    if (Button == DWM_CAPTION_BUTTON_MAXIMIZE &&
        (State & DWM_CAPTION_STATE_RESTORE))
        glyph = 27;

    color = HasFill ? Fill : GetSysColor(Active ? COLOR_ACTIVECAPTION : COLOR_INACTIVECAPTION);
    if (!HasFill)
        ThemeDwmFrameColor(Active, &color);
    Alpha = ThemeDwmFrameAlpha(Active);
    ThemeDwmFillRectAlpha(hDC, prc, color, Alpha);
    ThemeDwmDrawAtlasNineGrid(hDC, prc, theme, atlas, part, state, TRUE, TRUE);
    useDarkGlyph = ThemeDwmUseDarkGlyph(Active);
    if (Button == DWM_CAPTION_BUTTON_CLOSE && state != 1 &&
        ThemeDwmUsePersonalizedCaption(&LightTheme) && LightTheme)
        useDarkGlyph = FALSE;
    glyphState = !useDarkGlyph && state != 4 ? (state == 3 ? 3 : 2) : state;

    UxDebugLog("ThemeDwmDrawAtlasButton: Button=%u State=0x%x Active=%d Dark=%d hasFill=%d part=%d glyph=%d state=%d rect=%d,%d,%d,%d fill=0x%06lx alpha=%u darkGlyph=%d",
               Button, State, Active, Dark, HasFill, part, glyph, state,
               prc->left, prc->top, prc->right, prc->bottom,
               (unsigned long)color, Alpha, useDarkGlyph);

    if (state == 4)
        color = RGB(105, 105, 105);
    else if (!Active && state == 1)
        color = useDarkGlyph ? RGB(120, 120, 120) : RGB(160, 160, 160);
    else
        color = useDarkGlyph ? RGB(33, 33, 33) : RGB(255, 255, 255);
    if (ThemeDwmDrawTintedGlyph(hDC, prc, theme, atlas, glyph, state, color,
                                glyphOffsetY))
        return TRUE;
    return ThemeDwmDrawAtlasGlyph(hDC, prc, theme, atlas, glyph, glyphState, TRUE,
                                  glyphOffsetY);
}

BOOL WINAPI
ThemeDwmDrawFrameBackground(HDC hDC, const RECT *prc, BOOL Active, ULONG Flags)
{
    HTHEME theme;
    HBITMAP atlas;
    COLORREF color;
    RECT band, frame;
    BOOL drawn = TRUE, frameFilled;
    BOOL captionDrawn, topDrawn = FALSE, bottomDrawn = FALSE;
    BOOL leftDrawn = FALSE, rightDrawn = FALSE;
    BOOL drawBorders = !(Flags & (DWM_WINDOW_NO_MODERN_BORDER |
                                 DWM_WINDOW_NO_BORDER_COLOR));
    DWORD Alpha;
    INT frameState = Active ? 1 : 2;
    INT captionState = 1;
    int captionHeight = 30, border = 8;
    DIBSECTION Section;
    HGDIOBJ Bitmap;
    BOOL isDib;

    if (!hDC || !prc || prc->right <= prc->left || prc->bottom <= prc->top)
        return FALSE;
    if (!IsCompositionActive())
        return FALSE;
    if (!ThemeDwmGetFrameAtlas(&theme, &atlas))
    {
        UxDebugLog("ThemeDwmDrawFrameBackground: no atlas");
        return FALSE;
    }
    Bitmap = GetCurrentObject(hDC, OBJ_BITMAP);
    isDib = Bitmap && GetObjectW(Bitmap, sizeof(Section), &Section) == sizeof(Section);
    GetThemeInt(theme, 0, 0, TMT_CAPTIONBARHEIGHT, &captionHeight);
    GetThemeInt(theme, 0, 0, TMT_SIZINGBORDERWIDTH, &border);
    if (captionHeight < 1) captionHeight = 30;
    if (border < 1) border = 8;
    if (captionHeight > (prc->bottom - prc->top)) captionHeight = prc->bottom - prc->top;
    if (border > (prc->right - prc->left) / 2) border = (prc->right - prc->left) / 2;
    if (border > (prc->bottom - prc->top) / 2) border = (prc->bottom - prc->top) / 2;

    color = GetSysColor(Active ? COLOR_ACTIVECAPTION : COLOR_INACTIVECAPTION);
    ThemeDwmFrameColor(Active, &color);
    Alpha = ThemeDwmFrameAlpha(Active);

    frame = *prc;
    if (frame.right <= frame.left || frame.bottom <= frame.top)
        return FALSE;
    if (captionHeight > frame.bottom - frame.top) captionHeight = frame.bottom - frame.top;

    UxDebugLog("ThemeDwmDrawFrameBackground: Active=%d isDib=%d rect=%d,%d,%d,%d frame=%d,%d,%d,%d captionHeight=%d border=%d fill=0x%06lx alpha=%u captionPart=%d frameState=%d flags=0x%08lx",
               Active, isDib, prc->left, prc->top, prc->right, prc->bottom,
               frame.left, frame.top, frame.right, frame.bottom,
               captionHeight, border, (unsigned long)color, Alpha,
               Active ? 3 : 4, frameState, Flags);

    band = frame;
    band.bottom = band.top + captionHeight;
    if (!isDib)
        ThemeFillSolidRect(hDC, &band, color);
    captionDrawn = ThemeDwmDrawAtlasNineGrid(hDC, &band, theme, atlas,
                                             Active ? 3 : 4, captionState, TRUE,
                                              FALSE);
    if (!captionDrawn)
        drawn = FALSE;
    UxDebugLog("ThemeDwmDrawFrameBackground: drawn=%d/%d", captionDrawn, drawn);
    frameFilled = ThemeDwmFillUncoveredRect(hDC, &frame, color, Alpha);

    if (drawBorders)
    {
        band = *prc;
        band.bottom = band.top + border;
        if (!isDib)
        {
            ThemeFillSolidRect(hDC, &band, color);
            topDrawn = TRUE;
        }
        else
            topDrawn = ThemeDwmDrawAtlasRect(hDC, &band, theme, atlas, 46, frameState);
        if (!topDrawn)
            drawn = FALSE;

        band = *prc;
        band.top = band.bottom - border;
        if (!isDib)
        {
            ThemeFillSolidRect(hDC, &band, color);
            bottomDrawn = TRUE;
        }
        else
            bottomDrawn = ThemeDwmDrawAtlasRect(hDC, &band, theme, atlas, 1, frameState);
        if (!bottomDrawn)
            drawn = FALSE;

        band = *prc;
        band.right = band.left + border;
        if (!isDib)
        {
            ThemeFillSolidRect(hDC, &band, color);
            leftDrawn = TRUE;
        }
        else
            leftDrawn = ThemeDwmDrawAtlasRect(hDC, &band, theme, atlas, 31, frameState);
        if (!leftDrawn)
            drawn = FALSE;

        band = *prc;
        band.left = band.right - border;
        if (!isDib)
        {
            ThemeFillSolidRect(hDC, &band, color);
            rightDrawn = TRUE;
        }
        else
            rightDrawn = ThemeDwmDrawAtlasRect(hDC, &band, theme, atlas, 33, frameState);
        if (!rightDrawn)
            drawn = FALSE;
    }
    UxDebugLog("ThemeDwmDrawFrameBackground: ModernBorders=%d prefill=%d color=0x%06lx borders top=%d bottom=%d left=%d right=%d drawn=%d filled=%d",
               drawBorders, !isDib, (unsigned long)color, topDrawn, bottomDrawn, leftDrawn, rightDrawn, drawn, frameFilled);
    return frameFilled;
}
#else
void WINAPI
ThemeDwmReloadFrameAtlas(void)
{
}

BOOL WINAPI
ThemeDwmDrawFrameBackground(HDC hDC, const RECT *prc, BOOL Active, ULONG Flags)
{
    UNREFERENCED_PARAMETER(hDC);
    UNREFERENCED_PARAMETER(prc);
    UNREFERENCED_PARAMETER(Active);
    UNREFERENCED_PARAMETER(Flags);
    return FALSE;
}
#endif

BOOL WINAPI
ThemeDwmDrawCaptionButton(HDC hDC, const RECT *prc, UINT Button, ULONG State, BOOL Active, BOOL Dark,
                          BOOL HasFill, COLORREF Fill)
{
    static const CAPTIONBUTTON Buttons[DWM_CAPTION_BUTTONS] = { CLOSEBUTTON, MAXBUTTON, MINBUTTON };
    DRAW_CONTEXT context;
    HTHEME hTheme;
    INT iPart, iState;

    if (!hDC || !prc || Button >= DWM_CAPTION_BUTTONS)
        return FALSE;

    if (State & DWM_CAPTION_STATE_DISABLED(Button))
        iState = Active ? BUTTON_DISABLED : BUTTON_INACTIVE_DISABLED;
    else if (State & DWM_CAPTION_STATE_PRESSED(Button))
        iState = Active ? BUTTON_PRESSED : BUTTON_INACTIVE_PRESSED;
    else if (State & DWM_CAPTION_STATE_HOT(Button))
        iState = Active ? BUTTON_HOT : BUTTON_INACTIVE_HOT;
    else
        iState = Active ? BUTTON_NORMAL : BUTTON_INACTIVE;

#if defined(__REACTOS__) && defined(ENABLE_PNG_SUPPORT)
    {
        HTHEME atlasTheme;
        HBITMAP atlasBitmap;

        if (IsCompositionActive())
        {
            if (!ThemeDwmGetFrameAtlas(&atlasTheme, &atlasBitmap))
                return FALSE;
            if (ThemeDwmDrawAtlasButton(hDC, prc, Button, State, Active, Dark,
                                        HasFill, Fill, atlasTheme, atlasBitmap))
                return TRUE;
        }
    }
#endif

    if (Dark)
    {
        ZeroMemory(&context, sizeof(context));
        context.hDC = hDC;
        context.Active = Active;
        context.DarkMode = TRUE;
        context.wi.dwStyle = WS_CAPTION | WS_SYSMENU | ((State & DWM_CAPTION_STATE_RESTORE) ? WS_MAXIMIZE : 0);
        context.wi.dwExStyle = (State & DWM_CAPTION_STATE_TOOLWINDOW) ? WS_EX_TOOLWINDOW : 0;
        ThemeDrawDarkCaptionButton(&context, Buttons[Button], iState, prc);
        return TRUE;
    }

    switch (Buttons[Button])
    {
    case CLOSEBUTTON:
        iPart = (State & DWM_CAPTION_STATE_TOOLWINDOW) ? WP_SMALLCLOSEBUTTON : WP_CLOSEBUTTON;
        break;
    case MAXBUTTON:
        iPart = (State & DWM_CAPTION_STATE_RESTORE) ? WP_RESTOREBUTTON : WP_MAXBUTTON;
        break;
    default:
        iPart = WP_MINBUTTON;
        break;
    }

    hTheme = UXTHEME_OpenNcThemeData(NULL, L"WINDOW", OTD_NONCLIENT);
    if (!hTheme)
        return FALSE;
    if (iPart == WP_CLOSEBUTTON &&
        (State & DWM_CAPTION_STATE_DISABLED(DWM_CAPTION_BUTTON_MAXIMIZE)) &&
        (State & DWM_CAPTION_STATE_DISABLED(DWM_CAPTION_BUTTON_MINIMIZE)))
    {
        ZeroMemory(&context, sizeof(context));
        context.hDC = hDC;
        context.theme = hTheme;
        ThemeDrawCaptionGroupStart(&context, iPart, iState, prc);
    }
    else
    {
        DrawThemeBackground(hTheme, hDC, iPart, iState, prc, NULL);
    }
    CloseThemeData(hTheme);
    return TRUE;
}

BOOL WINAPI
ThemeDwmDefWindowProc(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam, LRESULT *plResult)
{
    TRACKMOUSEEVENT tme;
    PWND_DATA pwndData;
    WINDOWINFO wi;
    POINT Point;
    LRESULT Button;

    if (!plResult || (Msg != WM_NCHITTEST && Msg != WM_NCMOUSEMOVE && Msg != WM_NCMOUSELEAVE))
        return FALSE;
    wi.cbSize = sizeof(wi);
    if (!GetWindowInfo(hWnd, &wi) || !ThemeDwmFrameHasCaptionButtons(hWnd, &wi))
        return FALSE;

    if (Msg == WM_NCHITTEST)
    {
        Point.x = GET_X_LPARAM(lParam);
        Point.y = GET_Y_LPARAM(lParam);
        Button = ThemeHitTestCaptionButtons(hWnd, &wi, Point);
        if (Button == HTNOWHERE)
            return FALSE;
        *plResult = Button;
        return TRUE;
    }

    pwndData = ThemeGetWndData(hWnd);
    Button = (Msg == WM_NCMOUSEMOVE && HT_ISBUTTON(wParam)) ? (LRESULT)wParam : HTNOWHERE;
    if (!pwndData || (DWORD)Button == pwndData->lastHitTest)
        return FALSE;

    if (Button != HTNOWHERE)
    {
        tme.cbSize = sizeof(tme);
        tme.dwFlags = TME_LEAVE | TME_NONCLIENT;
        tme.hwndTrack = hWnd;
        tme.dwHoverTime = 0;
        TrackMouseEvent(&tme);
    }

    if (HT_ISBUTTON(Button) || HT_ISBUTTON(pwndData->lastHitTest))
        ThemeDwmPublishCaptionButtons(hWnd, &wi, (DWORD)Button, 0);
    pwndData->lastHitTest = (DWORD)Button;
    return FALSE;
}

static void
ThemeDrawCaption(PDRAW_CONTEXT pcontext, RECT* prcCurrent, DWORD htHot, DWORD htDown);

/* Used only from mouse event handlers */
static void
ThemeDrawCaptionButtons(PDRAW_CONTEXT pcontext, DWORD htHot, DWORD htDown)
{
    RECT rcCurrent = pcontext->wi.rcWindow;

    if (ThemeDwmHasCaptionButtons(pcontext->hWnd, &pcontext->wi))
    {
        ThemeDwmPublishCaptionButtons(pcontext->hWnd, &pcontext->wi, htHot, htDown);
        return;
    }

    OffsetRect(&rcCurrent, -pcontext->wi.rcWindow.left, -pcontext->wi.rcWindow.top);
    ThemeStartBufferedPaint(pcontext, rcCurrent.right, pcontext->CaptionHeight);
    ThemeDrawCaption(pcontext, &rcCurrent, htHot, htDown);
    ThemeEndBufferedPaint(pcontext, 0, 0, rcCurrent.right, pcontext->CaptionHeight);
}

static void
ThemeFillFrameColor(PDRAW_CONTEXT pcontext, const RECT *rect, int iPart, int iState,
                    BOOL Border)
{
    COLORREF Color = GetSysColor(pcontext->Active ? COLOR_ACTIVECAPTION :
                                                    COLOR_INACTIVECAPTION);
    BOOL Composition = IsCompositionActive();
    BOOL ModernBorders = ThemeDwmModernBordersEnabled(pcontext->hWnd);
    BOOL MdiChild = (pcontext->wi.dwExStyle & WS_EX_MDICHILD) != 0;
    BOOL BasicTheme = ThemeIsBasicRendering(pcontext->hWnd);
    HWND Root = GetAncestor(pcontext->hWnd, GA_ROOT);
    BOOL LegacyTheme = GetPropW(Root, DWM_PROP_LEGACY_RENDERING) != NULL ||
                       GetPropW(Root, DWM_PROP_FORCED_LEGACY_RENDERING) != NULL;
    BOOL NoBorderColor = (ULONG_PTR)GetPropW(pcontext->hWnd,
                                             DWM_PROP_BORDER_COLOR) == DWM_BORDER_COLOR_NONE;
    BOOL HasDwmColor;
    DWORD Alpha;

    UxDebugLog("ThemeFillFrameColor: enter hwnd=%p border=%d part=%d state=%d active=%d composition=%d modern=%d noBorderColor=%d sys=0x%06lx rect=%d,%d,%d,%d",
               pcontext->hWnd, Border, iPart, iState, pcontext->Active,
               Composition, ModernBorders, NoBorderColor, (unsigned long)Color,
               rect->left, rect->top, rect->right, rect->bottom);

    if (Border)
        ThemeDwmClearRect(pcontext->hDC, rect);
    if (Border && NoBorderColor)
    {
        UxDebugLog("ThemeFillFrameColor: hwnd=%p border=%d part=%d skipped=noBorderColor",
                   pcontext->hWnd, Border, iPart);
        return;
    }
    if (Border && Composition && !ModernBorders && !MdiChild && !BasicTheme && !LegacyTheme)
    {
        UxDebugLog("ThemeFillFrameColor: hwnd=%p border=%d part=%d skipped=noModernBorders",
                   pcontext->hWnd, Border, iPart);
        return;
    }

    HasDwmColor = Composition && !MdiChild && !BasicTheme && !LegacyTheme &&
                  (!Border || ModernBorders) &&
                  ThemeDwmFrameColor(pcontext->Active, &Color);
    if (HasDwmColor)
    {
        Alpha = ThemeDwmFrameAlpha(pcontext->Active);
        UxDebugLog("ThemeFillFrameColor: hwnd=%p border=%d part=%d source=dwm color=0x%06lx alpha=%u",
                   pcontext->hWnd, Border, iPart, (unsigned long)Color, Alpha);
        if (Alpha < 255 && ThemeDwmFillRectAlpha(pcontext->hDC, rect, Color, Alpha))
        {
            UxDebugLog("ThemeFillFrameColor: hwnd=%p border=%d part=%d drawn=alpha-blend",
                       pcontext->hWnd, Border, iPart);
            return;
        }
        UxDebugLog("ThemeFillFrameColor: hwnd=%p border=%d part=%d drawn=solid",
                   pcontext->hWnd, Border, iPart);
        ThemeFillSolidRect(pcontext->hDC, rect, Color);
        return;
    }
    if (Composition && !MdiChild && !BasicTheme && !LegacyTheme &&
        (!Border || ModernBorders) && pcontext->DarkMode)
    {
        Color = ThemeDarkCaptionColor(pcontext);
        UxDebugLog("ThemeFillFrameColor: hwnd=%p border=%d part=%d source=dark color=0x%06lx",
                   pcontext->hWnd, Border, iPart, (unsigned long)Color);
        ThemeFillSolidRect(pcontext->hDC, rect, Color);
        return;
    }

    UxDebugLog("ThemeFillFrameColor: hwnd=%p border=%d part=%d source=theme",
               pcontext->hWnd, Border, iPart);
    DrawThemeBackground(pcontext->theme, pcontext->hDC, iPart, iState, rect, NULL);
}

/* Used from WM_NCPAINT and WM_NCACTIVATE handlers */
static void
ThemeDrawCaption(PDRAW_CONTEXT pcontext, RECT* prcCurrent, DWORD htHot, DWORD htDown)
{
    RECT rcPart, rcContent;
    int iPart, iState;
    HICON hIcon;
    DWORD DisableModernBorders = 1;

    // See also win32ss/user/ntuser/nonclient.c!UserDrawCaptionBar
    // and win32ss/user/ntuser/nonclient.c!UserDrawCaption
    if ((pcontext->wi.dwStyle & WS_SYSMENU) && !(pcontext->wi.dwExStyle & WS_EX_TOOLWINDOW))
        hIcon = UserGetWindowIcon(pcontext);
    else
        hIcon = NULL;

    /* Get the caption part and state id */
    if (pcontext->wi.dwStyle & WS_MINIMIZE)
        iPart = WP_MINCAPTION;
    else if (pcontext->wi.dwExStyle & WS_EX_TOOLWINDOW)
        iPart = WP_SMALLCAPTION;
    else if (pcontext->wi.dwStyle & WS_MAXIMIZE)
        iPart = WP_MAXCAPTION;
    else
        iPart = WP_CAPTION;

    iState = pcontext->Active ? FS_ACTIVE : FS_INACTIVE;

    /* Draw the caption background */
    rcPart = *prcCurrent;
    rcPart.bottom = rcPart.top + pcontext->CaptionHeight;
    prcCurrent->top = rcPart.bottom;
    if (!pcontext->DwmFrame || !GetPropW(pcontext->hWnd, DWM_PROP_THEMED_FRAME))
        ThemeFillFrameColor(pcontext, &rcPart, iPart, iState, FALSE);

    rcContent = rcPart;
    rcContent.top += ThemeGetMaximizedTopOverhang(&pcontext->wi);

    /* Add a padding around the objects of the caption */
    InflateRect(&rcPart, -(int)pcontext->wi.cyWindowBorders-BUTTON_GAP_SIZE,
                         -(int)pcontext->wi.cyWindowBorders-BUTTON_GAP_SIZE);

    /* Draw the caption buttons */
    if (pcontext->wi.dwStyle & WS_SYSMENU)
    {
        ThemeDrawCaptionButton(pcontext, &rcPart, CLOSEBUTTON,
                               ThemeGetButtonState(HTCLOSE, htHot, htDown, pcontext->Active));
        ThemeDrawCaptionButton(pcontext, &rcPart, MAXBUTTON,
                               ThemeGetButtonState(HTMAXBUTTON, htHot, htDown, pcontext->Active));
        ThemeDrawCaptionButton(pcontext, &rcPart, MINBUTTON,
                               ThemeGetButtonState(HTMINBUTTON, htHot, htDown, pcontext->Active));
        ThemeDrawCaptionButton(pcontext, &rcPart, HELPBUTTON,
                               ThemeGetButtonState(HTHELP, htHot, htDown, pcontext->Active));
    }

    rcContent.left = rcPart.left;
    rcContent.right = rcPart.right;
    if (!ThemeDwmReadDword(L"DisableModernBorders", &DisableModernBorders) ||
        DisableModernBorders == 0)
        rcContent.left += 4;

    /* Draw the icon */
    if (hIcon)
    {
        int IconHeight = GetSystemMetrics(SM_CYSMICON);
        int IconWidth = GetSystemMetrics(SM_CXSMICON);
        int IconTop = rcContent.top + (rcContent.bottom - rcContent.top - IconHeight) / 2;
        DrawIconEx(pcontext->hDC, rcContent.left, IconTop, hIcon, IconWidth, IconHeight, 0, NULL, DI_NORMAL);
        rcContent.left += IconWidth + 4;
    }

    rcContent.right -= 4;

    /* Draw the caption */
    ThemeDrawCaptionText(pcontext, &rcContent, iPart, iState);
}

static void
ThemeDrawBorders(PDRAW_CONTEXT pcontext, RECT* prcCurrent)
{
    RECT rcPart;
    int iState = pcontext->Active ? FS_ACTIVE : FS_INACTIVE;
    BOOL Themed = GetPropW(pcontext->hWnd, DWM_PROP_THEMED_FRAME) != NULL;
    BOOL NoBorderColor = (ULONG_PTR)GetPropW(pcontext->hWnd,
                                             DWM_PROP_BORDER_COLOR) == DWM_BORDER_COLOR_NONE;

    UxDebugLog("ThemeDrawBorders: hwnd=%p dwmFrame=%d themed=%d active=%d composition=%d modern=%d noBorderColor=%d borders=%ld/%ld rect=%d,%d,%d,%d",
               pcontext->hWnd, pcontext->DwmFrame, Themed, pcontext->Active,
               IsCompositionActive(), ThemeDwmModernBordersEnabled(pcontext->hWnd), NoBorderColor,
               (long)pcontext->wi.cxWindowBorders, (long)pcontext->wi.cyWindowBorders,
               prcCurrent->left, prcCurrent->top, prcCurrent->right, prcCurrent->bottom);

    if (pcontext->DwmFrame && Themed)
    {
        UxDebugLog("ThemeDrawBorders: hwnd=%p skipped=themedFrame", pcontext->hWnd);
        return;
    }

    /* Draw the bottom border */
    rcPart = *prcCurrent;
    rcPart.top = rcPart.bottom - pcontext->wi.cyWindowBorders;
    prcCurrent->bottom = rcPart.top;
    ThemeFillFrameColor(pcontext, &rcPart, WP_FRAMEBOTTOM, iState, TRUE);

    /* Draw the left border */
    rcPart = *prcCurrent;
    rcPart.right = rcPart.left + pcontext->wi.cxWindowBorders ;
    prcCurrent->left = rcPart.right;
    ThemeFillFrameColor(pcontext, &rcPart, WP_FRAMELEFT, iState, TRUE);

    /* Draw the right border */
    rcPart = *prcCurrent;
    rcPart.left = rcPart.right - pcontext->wi.cxWindowBorders;
    prcCurrent->right = rcPart.left;
    ThemeFillFrameColor(pcontext, &rcPart, WP_FRAMERIGHT, iState, TRUE);
}

static void
DrawClassicFrame(PDRAW_CONTEXT context, RECT* prcCurrent)
{
    /* Draw outer edge */
    if (UserHasWindowEdge(context->wi.dwStyle, context->wi.dwExStyle))
    {
        DrawEdge(context->hDC, prcCurrent, EDGE_RAISED, BF_RECT | BF_ADJUST);
    }
    else if (context->wi.dwExStyle & WS_EX_STATICEDGE)
    {
        DrawEdge(context->hDC, prcCurrent, BDR_SUNKENINNER, BF_RECT | BF_ADJUST | BF_FLAT);
    }

    /* Firstly the "thick" frame */
    if (((context->wi.dwStyle & WS_THICKFRAME) ||
         ((context->wi.dwStyle & WS_CAPTION) == WS_CAPTION && GetSystemMetrics(SM_CXPADDEDBORDER))) &&
        !(context->wi.dwStyle & WS_MINIMIZE))
    {
        INT Width =
            (GetSystemMetrics(SM_CXFRAME) - GetSystemMetrics(SM_CXDLGFRAME)) *
            GetSystemMetrics(SM_CXBORDER) + GetSystemMetrics(SM_CXPADDEDBORDER);
        INT Height =
            (GetSystemMetrics(SM_CYFRAME) - GetSystemMetrics(SM_CYDLGFRAME)) *
            GetSystemMetrics(SM_CYBORDER) + GetSystemMetrics(SM_CXPADDEDBORDER);

        SelectObject(context->hDC, GetSysColorBrush(
                     context->Active ? COLOR_ACTIVEBORDER : COLOR_INACTIVEBORDER));

        /* Draw frame */
        PatBlt(context->hDC, prcCurrent->left, prcCurrent->top,
               prcCurrent->right - prcCurrent->left, Height, PATCOPY);
        PatBlt(context->hDC, prcCurrent->left, prcCurrent->top,
               Width, prcCurrent->bottom - prcCurrent->top, PATCOPY);
        PatBlt(context->hDC, prcCurrent->left, prcCurrent->bottom - 1,
               prcCurrent->right - prcCurrent->left, -Height, PATCOPY);
        PatBlt(context->hDC, prcCurrent->right - 1, prcCurrent->top,
               -Width, prcCurrent->bottom - prcCurrent->top, PATCOPY);

        InflateRect(prcCurrent, -Width, -Height);
    }

    /* Now the other bit of the frame */
    if (context->wi.dwStyle & (WS_DLGFRAME | WS_BORDER) || (context->wi.dwExStyle & WS_EX_DLGMODALFRAME))
    {
        INT Width = GetSystemMetrics(SM_CXBORDER);
        INT Height = GetSystemMetrics(SM_CYBORDER);

        SelectObject(context->hDC, GetSysColorBrush(
            (context->wi.dwExStyle & (WS_EX_DLGMODALFRAME | WS_EX_CLIENTEDGE)) ? COLOR_3DFACE :
            (context->wi.dwExStyle & WS_EX_STATICEDGE) ? COLOR_WINDOWFRAME :
            (context->wi.dwStyle & (WS_DLGFRAME | WS_THICKFRAME)) ? COLOR_3DFACE :
            COLOR_WINDOWFRAME));

        /* Draw frame */
        PatBlt(context->hDC, prcCurrent->left, prcCurrent->top,
               prcCurrent->right - prcCurrent->left, Height, PATCOPY);
        PatBlt(context->hDC, prcCurrent->left, prcCurrent->top,
               Width, prcCurrent->bottom - prcCurrent->top, PATCOPY);
        PatBlt(context->hDC, prcCurrent->left, prcCurrent->bottom - 1,
               prcCurrent->right - prcCurrent->left, -Height, PATCOPY);
        PatBlt(context->hDC, prcCurrent->right - 1, prcCurrent->top,
              -Width, prcCurrent->bottom - prcCurrent->top, PATCOPY);

        InflateRect(prcCurrent, -Width, -Height);
    }
}

static void ThemeDrawMenuBar(PDRAW_CONTEXT pcontext, RECT* prcCurrent)
{
    /* Let the window manager paint the menu */
    prcCurrent->top += PaintMenuBar(pcontext->hWnd,
                                    pcontext->hDC,
                                    pcontext->wi.cxWindowBorders,
                                    pcontext->wi.cxWindowBorders,
                                    prcCurrent->top,
                                    pcontext->Active);
}

static void ThemeRecordScrollBarPainted(PDRAW_CONTEXT pcontext, INT nBar, LONG idObject, DWORD dwStyle)
{
    PWND_DATA pwndData = ThemeGetWndData(pcontext->hWnd);
    SCROLLBARINFO sbi;
    RECT rc;

    if (!pwndData)
        return;

    pwndData->ScrollBarPainted[nBar] = FALSE;
    if (!(pcontext->wi.dwStyle & dwStyle))
        return;

    sbi.cbSize = sizeof(sbi);
    if (!GetScrollBarInfo(pcontext->hWnd, idObject, &sbi))
        return;

    rc = sbi.rcScrollBar;
    OffsetRect(&rc, -pcontext->wi.rcWindow.left, -pcontext->wi.rcWindow.top);
    pwndData->ScrollBarPainted[nBar] = RectVisible(pcontext->hDC, &rc);
}

static void ThemeDrawGripGlyph(HDC hdc, const RECT *rc)
{
    HPEN Pen, Previous;
    LONG Size, Step;

    Size = rc->right - rc->left;
    if (rc->bottom - rc->top < Size)
        Size = rc->bottom - rc->top;
    Pen = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_BTNSHADOW));
    Previous = SelectObject(hdc, Pen);
    for (Step = 3; Step + 2 < Size; Step += 4)
    {
        MoveToEx(hdc, rc->right - Step, rc->bottom - 2, NULL);
        LineTo(hdc, rc->right - 2, rc->bottom - Step);
    }
    SelectObject(hdc, Previous);
    DeleteObject(Pen);
}

static void ThemeDrawScrollBarsGrip(PDRAW_CONTEXT pcontext, RECT* prcCurrent)
{
    RECT rcPart;
    HWND hwndParent;
    RECT ParentClientRect;
    DWORD ParentStyle;

    rcPart.top = pcontext->wi.rcClient.bottom - pcontext->wi.rcWindow.top;
    rcPart.bottom = rcPart.top + GetSystemMetrics(SM_CYHSCROLL);
    if (pcontext->wi.dwExStyle & WS_EX_LEFTSCROLLBAR)
    {
       rcPart.right = pcontext->wi.rcClient.left - pcontext->wi.rcWindow.left;
       rcPart.left = rcPart.right - GetSystemMetrics(SM_CXVSCROLL);
    }
    else
    {
       rcPart.left = pcontext->wi.rcClient.right - pcontext->wi.rcWindow.left;
       rcPart.right = rcPart.left + GetSystemMetrics(SM_CXVSCROLL);
    }

    FillRect(pcontext->hDC, &rcPart, GetSysColorBrush(COLOR_BTNFACE));

    hwndParent = GetParent(pcontext->hWnd);
    GetClientRect(hwndParent, &ParentClientRect);
    ParentStyle = GetWindowLongW(hwndParent, GWL_STYLE);

    UxDebugLog("GRIPDIAG hwnd=%p rect=%ld,%ld,%ldx%ld client=%ld,%ld,%ldx%ld hasGrip=%d scroll=%u/%u",
               pcontext->hWnd, rcPart.left, rcPart.top,
               rcPart.right - rcPart.left, rcPart.bottom - rcPart.top,
               pcontext->wi.rcClient.left, pcontext->wi.rcClient.top,
               pcontext->wi.rcClient.right, pcontext->wi.rcClient.bottom,
               HASSIZEGRIP(pcontext->wi.dwStyle, pcontext->wi.dwExStyle, ParentStyle,
                           pcontext->wi.rcWindow, ParentClientRect),
               pcontext->wi.dwStyle & WS_HSCROLL, pcontext->wi.dwStyle & WS_VSCROLL);
    if (HASSIZEGRIP(pcontext->wi.dwStyle, pcontext->wi.dwExStyle, ParentStyle, pcontext->wi.rcWindow, ParentClientRect))
        ThemeDrawGripGlyph(pcontext->hDC, &rcPart);
}

static void
ThemePaintWindow(PDRAW_CONTEXT pcontext, RECT* prcCurrent, BOOL bDoDoubleBuffering)
{
    if (!(pcontext->wi.dwStyle & WS_VISIBLE))
        return;

    if (pcontext->DwmFrame)
        ThemeDwmDrawFrameBackground(pcontext->hDC, prcCurrent,
                                    pcontext->Active,
                                    ThemeDwmFrameFlags(pcontext->hWnd));

    if ((pcontext->wi.dwStyle & WS_CAPTION)==WS_CAPTION)
    {
        if (bDoDoubleBuffering)
            ThemeStartBufferedPaint(pcontext, prcCurrent->right, pcontext->CaptionHeight);
        ThemeDrawCaption(pcontext, prcCurrent, 0, 0);
        if (bDoDoubleBuffering)
            ThemeEndBufferedPaint(pcontext, 0, 0, prcCurrent->right, pcontext->CaptionHeight);
        ThemeDrawBorders(pcontext, prcCurrent);
    }
    else if (!IsCompositionActive() || ThemeDwmModernBordersEnabled(pcontext->hWnd))
    {
        DrawClassicFrame(pcontext, prcCurrent);
    }

    if (pcontext->wi.dwStyle & WS_MINIMIZE)
        return;

    if (HAS_MENU(pcontext->hWnd, pcontext->wi.dwStyle))
        ThemeDrawMenuBar(pcontext, prcCurrent);

    ThemeRecordScrollBarPainted(pcontext, SB_HORZ, OBJID_HSCROLL, WS_HSCROLL);
    ThemeRecordScrollBarPainted(pcontext, SB_VERT, OBJID_VSCROLL, WS_VSCROLL);

    if ((pcontext->wi.dwStyle & WS_HSCROLL) && IsScrollBarVisible(pcontext->hWnd, OBJID_HSCROLL))
        ThemeDrawScrollBar(pcontext, SB_HORZ , NULL);

    if ((pcontext->wi.dwStyle & WS_VSCROLL) && IsScrollBarVisible(pcontext->hWnd, OBJID_VSCROLL))
        ThemeDrawScrollBar(pcontext, SB_VERT, NULL);

    if ((pcontext->wi.dwStyle & (WS_HSCROLL|WS_VSCROLL)) == (WS_HSCROLL|WS_VSCROLL) &&
        IsScrollBarVisible(pcontext->hWnd, OBJID_HSCROLL) &&
        IsScrollBarVisible(pcontext->hWnd, OBJID_VSCROLL))
    {
        ThemeDrawScrollBarsGrip(pcontext, prcCurrent);
    }
}

/*
 * Message handlers
 */

static LRESULT
ThemeHandleNCPaint(HWND hWnd, HRGN hRgn, const BOOL *pActive)
{
    DRAW_CONTEXT context;
    RECT rcCurrent;

    ThemeInitDrawContext(&context, hWnd, hRgn);
    if (pActive)
        context.Active = *pActive;

    ThemeCalculateCaptionButtonsPosEx(&context.wi, hWnd, context.theme,
                                      context.CaptionHeight - context.wi.cyWindowBorders);

    rcCurrent = context.wi.rcWindow;
    OffsetRect( &rcCurrent, -context.wi.rcWindow.left, -context.wi.rcWindow.top);

    ThemePaintWindow(&context, &rcCurrent, TRUE);
    ThemeCleanupDrawContext(&context);

    return 0;
}

static LRESULT
ThemeHandleNcMouseMove(HWND hWnd, DWORD ht, POINT* pt)
{
    DRAW_CONTEXT context;
    TRACKMOUSEEVENT tme;
    DWORD style;
    PWND_DATA pwndData;

    /* First of all check if we have something to do here */
    style = GetWindowLongW(hWnd, GWL_STYLE);
    if ((style & (WS_CAPTION|WS_HSCROLL|WS_VSCROLL))==0)
        return 0;

    /* Get theme data for this window */
    pwndData = ThemeGetWndData(hWnd);
    if (pwndData == NULL)
        return 0;

    /* Begin tracking in the non client area if we are not tracking yet */
    tme.cbSize = sizeof(TRACKMOUSEEVENT);
    tme.dwFlags = TME_QUERY;
    tme.hwndTrack  = hWnd;
    TrackMouseEvent(&tme);
    if (tme.dwFlags != (TME_LEAVE | TME_NONCLIENT))
    {
        tme.hwndTrack  = hWnd;
        tme.dwFlags = TME_LEAVE | TME_NONCLIENT;
        TrackMouseEvent(&tme);
    }

    ThemeInitDrawContext(&context, hWnd, 0);
    if (context.wi.dwStyle & WS_SYSMENU)
    {
        if (HT_ISBUTTON(ht) || HT_ISBUTTON(pwndData->lastHitTest))
            ThemeDrawCaptionButtons(&context, ht, 0);
    }

   if ((context.wi.dwStyle & WS_HSCROLL) && pwndData->ScrollBarPainted[SB_HORZ])
   {
       if (ht == HTHSCROLL || pwndData->lastHitTest == HTHSCROLL)
           ThemeDrawScrollBar(&context, SB_HORZ , ht == HTHSCROLL ? pt : NULL);
   }

    if ((context.wi.dwStyle & WS_VSCROLL) && pwndData->ScrollBarPainted[SB_VERT])
    {
        if (ht == HTVSCROLL || pwndData->lastHitTest == HTVSCROLL)
            ThemeDrawScrollBar(&context, SB_VERT, ht == HTVSCROLL ? pt : NULL);
    }
    ThemeCleanupDrawContext(&context);

    pwndData->lastHitTest = ht;

    return 0;
}

static LRESULT
ThemeHandleNcMouseLeave(HWND hWnd)
{
    DRAW_CONTEXT context;
    DWORD style;
    PWND_DATA pwndData;

    /* First of all check if we have something to do here */
    style = GetWindowLongW(hWnd, GWL_STYLE);
    if ((style & (WS_CAPTION|WS_HSCROLL|WS_VSCROLL))==0)
        return 0;

    /* Get theme data for this window */
    pwndData = ThemeGetWndData(hWnd);
    if (pwndData == NULL)
        return 0;

    ThemeInitDrawContext(&context, hWnd, 0);
    if (context.wi.dwStyle & WS_SYSMENU && HT_ISBUTTON(pwndData->lastHitTest))
        ThemeDrawCaptionButtons(&context, 0, 0);

   if (context.wi.dwStyle & WS_HSCROLL && pwndData->lastHitTest == HTHSCROLL && pwndData->ScrollBarPainted[SB_HORZ])
        ThemeDrawScrollBar(&context, SB_HORZ,  NULL);

    if (context.wi.dwStyle & WS_VSCROLL && pwndData->lastHitTest == HTVSCROLL && pwndData->ScrollBarPainted[SB_VERT])
        ThemeDrawScrollBar(&context, SB_VERT, NULL);

    ThemeCleanupDrawContext(&context);

    pwndData->lastHitTest = HTNOWHERE;

    return 0;
}

static VOID
ThemeHandleButton(HWND hWnd, WPARAM wParam)
{
    MSG Msg;
    BOOL Pressed = TRUE;
    WPARAM SCMsg, ht;
    ULONG Style;
    DRAW_CONTEXT context;
    PWND_DATA pwndData;

    Style = GetWindowLongW(hWnd, GWL_STYLE);
    if (!((Style & WS_CAPTION) && (Style & WS_SYSMENU)))
        return ;

    switch (wParam)
    {
        case HTCLOSE:
            SCMsg = SC_CLOSE;
            break;
        case HTMINBUTTON:
            if (!(Style & WS_MINIMIZEBOX))
                return;
            SCMsg = ((Style & WS_MINIMIZE) ? SC_RESTORE : SC_MINIMIZE);
            break;
        case HTMAXBUTTON:
            if (!(Style & WS_MAXIMIZEBOX))
                return;
            SCMsg = ((Style & WS_MAXIMIZE) ? SC_RESTORE : SC_MAXIMIZE);
            break;
        default :
            return;
    }

    /* Get theme data for this window */
    pwndData = ThemeGetWndData(hWnd);
    if (pwndData == NULL)
        return;

    ThemeInitDrawContext(&context, hWnd, 0);
    ThemeDrawCaptionButtons(&context, 0,  wParam);
    pwndData->lastHitTest = wParam;

    SetCapture(hWnd);

    ht = wParam;

    for (;;)
    {
        if (GetMessageW(&Msg, 0, WM_MOUSEFIRST, WM_MOUSELAST) <= 0)
            break;

        if (Msg.message == WM_LBUTTONUP)
            break;

        if (Msg.message != WM_MOUSEMOVE)
            continue;

        ht = SendMessage(hWnd, WM_NCHITTEST, 0, MAKELPARAM(Msg.pt.x, Msg.pt.y));
        Pressed = (ht == wParam);

        /* Only draw the buttons if the hit test changed */
        if (ht != pwndData->lastHitTest &&
            (HT_ISBUTTON(ht) || HT_ISBUTTON(pwndData->lastHitTest)))
        {
            ThemeDrawCaptionButtons(&context, 0, Pressed ? wParam: 0);
            pwndData->lastHitTest = ht;
        }
    }

    ThemeDrawCaptionButtons(&context, ht, 0);
    ThemeCleanupDrawContext(&context);

    ReleaseCapture();

    if (Pressed)
        SendMessageW(hWnd, WM_SYSCOMMAND, SCMsg, 0);
}

static LRESULT
DefWndNCHitTest(HWND hWnd, POINT Point)
{
    RECT WindowRect;
    POINT ClientPoint;
    WINDOWINFO wi;

    wi.cbSize = sizeof(wi);
    GetWindowInfo(hWnd, &wi);

    if (!PtInRect(&wi.rcWindow, Point))
    {
        return HTNOWHERE;
    }
    WindowRect = wi.rcWindow;

    if (UserHasWindowEdge(wi.dwStyle, wi.dwExStyle))
    {
        LONG XSize, YSize;

        InflateRect(&WindowRect, -(int)wi.cxWindowBorders, -(int)wi.cyWindowBorders);
        XSize = GetSystemMetrics(SM_CXSIZE) * GetSystemMetrics(SM_CXBORDER);
        YSize = GetSystemMetrics(SM_CYSIZE) * GetSystemMetrics(SM_CYBORDER);
        if (!PtInRect(&WindowRect, Point))
        {
            BOOL ThickFrame;
            LRESULT Button;

            if (ThemeHasCompositedFrame() &&
                (Button = ThemeHitTestCaptionButtons(hWnd, &wi, Point)) != HTNOWHERE)
                return Button;
            ThickFrame = (wi.dwStyle & WS_THICKFRAME);
            if (Point.y < WindowRect.top)
            {
                if (wi.dwStyle & WS_MINIMIZE)
                    return HTCAPTION;
                if (!ThickFrame)
                    return HTBORDER;
                if (Point.x < (WindowRect.left + XSize))
                    return HTTOPLEFT;
                if (Point.x >= (WindowRect.right - XSize))
                    return HTTOPRIGHT;
                return HTTOP;
            }
            if (Point.y >= WindowRect.bottom)
            {
                if (wi.dwStyle & WS_MINIMIZE)
                    return HTCAPTION;
                if (!ThickFrame)
                    return HTBORDER;
                if (Point.x < (WindowRect.left + XSize))
                    return HTBOTTOMLEFT;
                if (Point.x >= (WindowRect.right - XSize))
                    return HTBOTTOMRIGHT;
                return HTBOTTOM;
            }
            if (Point.x < WindowRect.left)
            {
                if (wi.dwStyle & WS_MINIMIZE)
                    return HTCAPTION;
                if (!ThickFrame)
                    return HTBORDER;
                if (Point.y < (WindowRect.top + YSize))
                    return HTTOPLEFT;
                if (Point.y >= (WindowRect.bottom - YSize))
                    return HTBOTTOMLEFT;
                return HTLEFT;
            }
            if (Point.x >= WindowRect.right)
            {
                if (wi.dwStyle & WS_MINIMIZE)
                    return HTCAPTION;
                if (!ThickFrame)
                    return HTBORDER;
                if (Point.y < (WindowRect.top + YSize))
                    return HTTOPRIGHT;
                if (Point.y >= (WindowRect.bottom - YSize))
                    return HTBOTTOMRIGHT;
                return HTRIGHT;
            }
        }
    }
    else
    {
        if (wi.dwExStyle & WS_EX_STATICEDGE)
            InflateRect(&WindowRect, -GetSystemMetrics(SM_CXBORDER),
                                     -GetSystemMetrics(SM_CYBORDER));
        if (!PtInRect(&WindowRect, Point))
            return HTBORDER;
    }

    if ((wi.dwStyle & WS_CAPTION) == WS_CAPTION)
    {
        if (wi.dwExStyle & WS_EX_TOOLWINDOW)
            WindowRect.top += GetSystemMetrics(SM_CYSMCAPTION);
        else
            WindowRect.top += GetSystemMetrics(SM_CYCAPTION);

        if (!PtInRect(&WindowRect, Point))
        {
            if (wi.dwStyle & WS_SYSMENU)
            {
                PWND_DATA pwndData = ThemeGetWndData(hWnd);

                if (!(wi.dwExStyle & WS_EX_TOOLWINDOW))
                {
                    // if (!(wi.dwExStyle & WS_EX_DLGMODALFRAME))
                    // FIXME: The real test should check whether there is
                    // an icon for the system window, and if so, do the
                    // rect.left increase.
                    // See win32ss/user/user32/windows/nonclient.c!DefWndNCHitTest
                    // and win32ss/user/ntuser/nonclient.c!GetNCHitEx which does
                    // the test better.
                        WindowRect.left += GetSystemMetrics(SM_CXSMICON);
                }

                if (pwndData)
                {
                    POINT pt = {Point.x - wi.rcWindow.left, Point.y - wi.rcWindow.top};
                    if (PtInRect(&pwndData->rcCaptionButtons[CLOSEBUTTON], pt))
                        return HTCLOSE;
                    if (PtInRect(&pwndData->rcCaptionButtons[MAXBUTTON], pt))
                        return HTMAXBUTTON;
                    if (PtInRect(&pwndData->rcCaptionButtons[MINBUTTON], pt))
                        return HTMINBUTTON;
                }
            }
            if (Point.x < WindowRect.left)
                return HTSYSMENU;
            return HTCAPTION;
        }
    }

    if (!(wi.dwStyle & WS_MINIMIZE))
    {
        HMENU menu;

        ClientPoint = Point;
        ScreenToClient(hWnd, &ClientPoint);
        GetClientRect(hWnd, &wi.rcClient);

        if (PtInRect(&wi.rcClient, ClientPoint))
        {
            return HTCLIENT;
        }

        if ((menu = GetMenu(hWnd)) && !(wi.dwStyle & WS_CHILD))
        {
            if (Point.x > 0 && Point.x < WindowRect.right && ClientPoint.y < 0)
                return HTMENU;
        }

        if (wi.dwExStyle & WS_EX_CLIENTEDGE)
        {
            InflateRect(&WindowRect, -2 * GetSystemMetrics(SM_CXBORDER),
                        -2 * GetSystemMetrics(SM_CYBORDER));
        }

        if ((wi.dwStyle & WS_VSCROLL) && (wi.dwStyle & WS_HSCROLL) &&
            (WindowRect.bottom - WindowRect.top) > GetSystemMetrics(SM_CYHSCROLL))
        {
            RECT ParentRect, TempRect = WindowRect, TempRect2 = WindowRect;
            HWND Parent = GetParent(hWnd);

            TempRect.bottom -= GetSystemMetrics(SM_CYHSCROLL);
            if ((wi.dwExStyle & WS_EX_LEFTSCROLLBAR) != 0)
                TempRect.right = TempRect.left + GetSystemMetrics(SM_CXVSCROLL);
            else
                TempRect.left = TempRect.right - GetSystemMetrics(SM_CXVSCROLL);
            if (PtInRect(&TempRect, Point))
                return HTVSCROLL;

            TempRect2.top = TempRect2.bottom - GetSystemMetrics(SM_CYHSCROLL);
            if ((wi.dwExStyle & WS_EX_LEFTSCROLLBAR) != 0)
                TempRect2.left += GetSystemMetrics(SM_CXVSCROLL);
            else
                TempRect2.right -= GetSystemMetrics(SM_CXVSCROLL);
            if (PtInRect(&TempRect2, Point))
                return HTHSCROLL;

            TempRect.top = TempRect2.top;
            TempRect.bottom = TempRect2.bottom;
            if (Parent)
                GetClientRect(Parent, &ParentRect);
            if (PtInRect(&TempRect, Point) && HASSIZEGRIP(wi.dwStyle, wi.dwExStyle,
                      GetWindowLongW(Parent, GWL_STYLE), wi.rcWindow, ParentRect))
            {
                if ((wi.dwExStyle & WS_EX_LEFTSCROLLBAR) != 0)
                    return HTBOTTOMLEFT;
                else
                    return HTBOTTOMRIGHT;
            }
        }
        else
        {
            if (wi.dwStyle & WS_VSCROLL)
            {
                RECT TempRect = WindowRect;

                if ((wi.dwExStyle & WS_EX_LEFTSCROLLBAR) != 0)
                    TempRect.right = TempRect.left + GetSystemMetrics(SM_CXVSCROLL);
                else
                    TempRect.left = TempRect.right - GetSystemMetrics(SM_CXVSCROLL);
                if (PtInRect(&TempRect, Point))
                    return HTVSCROLL;
            }
            else if (wi.dwStyle & WS_HSCROLL)
            {
                RECT TempRect = WindowRect;
                TempRect.top = TempRect.bottom - GetSystemMetrics(SM_CYHSCROLL);
                if (PtInRect(&TempRect, Point))
                    return HTHSCROLL;
            }
        }
    }

    return HTNOWHERE;
}

LRESULT CALLBACK
ThemeWndProc(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam, WNDPROC DefWndProc)
{
    switch(Msg)
    {
    case WM_NCPAINT:
    {
        DWORD dwLastError = GetLastError();
        LRESULT Result = ThemeHandleNCPaint(hWnd, (HRGN)wParam, NULL);
        ThemeDwmRepaintCaptionButtons(hWnd);
        SetLastError(dwLastError);
        return Result;
    }
    //
    // WM_NCUAHDRAWCAPTION : wParam are DC_* flags.
    //
    case WM_NCUAHDRAWCAPTION:
    //
    // WM_NCUAHDRAWFRAME : wParam is HDC, lParam are DC_ACTIVE and or DC_REDRAWHUNGWND.
    //
    case WM_NCUAHDRAWFRAME:
    case WM_NCACTIVATE:

        if ((GetWindowLongW(hWnd, GWL_STYLE) & WS_CAPTION) != WS_CAPTION)
            return TRUE;

    {
        DWORD dwLastError = GetLastError();
        BOOL Active = (wParam & DC_ACTIVE) != 0;
        ThemeHandleNCPaint(hWnd, (HRGN)1, Msg == WM_NCACTIVATE ? &Active : NULL);
        ThemeDwmRepaintCaptionButtons(hWnd);
        SetLastError(dwLastError);
        return TRUE;
    }
    case WM_NCMOUSEMOVE:
    {
        POINT Point;
        Point.x = GET_X_LPARAM(lParam);
        Point.y = GET_Y_LPARAM(lParam);
        return ThemeHandleNcMouseMove(hWnd, wParam, &Point);
    }
    case WM_NCMOUSELEAVE:
        return ThemeHandleNcMouseLeave(hWnd);
    case WM_NCLBUTTONDOWN:
        switch (wParam)
        {
            case HTMINBUTTON:
            case HTMAXBUTTON:
            case HTCLOSE:
            {
                ThemeHandleButton(hWnd, wParam);
                return 0;
            }
            default:
                return DefWndProc(hWnd, Msg, wParam, lParam);
        }
    case WM_NCHITTEST:
    {
        POINT Point;
        Point.x = GET_X_LPARAM(lParam);
        Point.y = GET_Y_LPARAM(lParam);
        return DefWndNCHitTest(hWnd, Point);
    }
    case WM_GETTITLEBARINFOEX:
    {
        static const INT Child[] = { 5, 3, 2 };
        PTITLEBARINFOEX Info = (PTITLEBARINFOEX)lParam;
        LRESULT Result = DefWndProc(hWnd, Msg, wParam, lParam);
        PWND_DATA pwndData;
        RECT rcWindow;
        INT i;

        if (!Result || !Info || (GetWindowLongW(hWnd, GWL_STYLE) & WS_CAPTION) != WS_CAPTION)
            return Result;
        pwndData = ThemeGetWndData(hWnd);
        if (!pwndData || !GetWindowRect(hWnd, &rcWindow))
            return Result;
        if (IsRectEmpty(&pwndData->rcCaptionButtons[CLOSEBUTTON]))
            ThemeCalculateCaptionButtonsPos(hWnd, NULL);
        for (i = CLOSEBUTTON; i <= MINBUTTON; i++)
        {
            if (IsRectEmpty(&Info->rgrect[Child[i - CLOSEBUTTON]]) ||
                IsRectEmpty(&pwndData->rcCaptionButtons[i]))
                continue;
            Info->rgrect[Child[i - CLOSEBUTTON]] = pwndData->rcCaptionButtons[i];
            OffsetRect(&Info->rgrect[Child[i - CLOSEBUTTON]], rcWindow.left, rcWindow.top);
        }
        return Result;
    }
    case WM_SYSCOMMAND:
    {
        if ((wParam & 0xfff0) == SC_VSCROLL ||
            (wParam & 0xfff0) == SC_HSCROLL)
        {
            POINT Pt;
            Pt.x = (short)LOWORD(lParam);
            Pt.y = (short)HIWORD(lParam);
            NC_TrackScrollBar(hWnd, wParam, Pt);
            return 0;
        }
        else
        {
            return DefWndProc(hWnd, Msg, wParam, lParam);
        }
    }
    default:
        return DefWndProc(hWnd, Msg, wParam, lParam);
    }
}

static HDC
NCPreviewCapture(HDC hDC, const RECT *prc, ULONG **Bits)
{
    BITMAPINFO bmi;
    HBITMAP hbmp;
    HDC hdcCapture;

    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = prc->right - prc->left;
    bmi.bmiHeader.biHeight = -(prc->bottom - prc->top);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    if (bmi.bmiHeader.biWidth <= 0 || bmi.bmiHeader.biHeight >= 0)
        return NULL;

    hdcCapture = CreateCompatibleDC(hDC);
    if (!hdcCapture)
        return NULL;
    hbmp = CreateDIBSection(hDC, &bmi, DIB_RGB_COLORS, (PVOID *)Bits, NULL, 0);
    if (!hbmp)
    {
        DeleteDC(hdcCapture);
        return NULL;
    }
    SelectObject(hdcCapture, hbmp);
    BitBlt(hdcCapture, 0, 0, prc->right - prc->left, prc->bottom - prc->top, hDC, prc->left, prc->top, SRCCOPY);
    GdiFlush();
    return hdcCapture;
}

static VOID
NCPreviewRelease(HDC hdcCapture)
{
    HBITMAP hbmp;

    if (!hdcCapture)
        return;
    hbmp = (HBITMAP)GetCurrentObject(hdcCapture, OBJ_BITMAP);
    DeleteDC(hdcCapture);
    DeleteObject(hbmp);
}

static ULONG
NCPreviewCornerAlpha(LONG x, LONG y, LONG cx, LONG cy, LONG r)
{
    double dx, dy, Cover;

    dx = x < r ? (double)r - ((double)x + 0.5) : ((double)x + 0.5) - (double)(cx - r);
    dy = y < r ? (double)r - ((double)y + 0.5) : ((double)y + 0.5) - (double)(cy - r);
    Cover = (double)r - sqrt(dx * dx + dy * dy) + 0.5;
    if (Cover <= 0.0)
        return 0;
    if (Cover >= 1.0)
        return 255;
    return (ULONG)(Cover * 255.0);
}

static ULONG
NCPreviewCornerEdge(const ULONG *Bits, LONG cx, LONG cy, const RECT *prcClient, LONG r, LONG x, LONG y)
{
    BOOL Left = x < r, Top = y < r;
    LONG Width = Left ? prcClient->left : cx - prcClient->right, Lines, Index, Column, Next;
    ULONG Source = Bits[y * cx + x], Outer, Inner, Fill, Result = 0, Shift;
    double dx, dy, Depth, Fraction;
    const ULONG *Line;

    if (Width > r)
        Width = r;
    if (Width <= 0)
        return Source;
    dx = Left ? (double)r - ((double)x + 0.5) : ((double)x + 0.5) - (double)(cx - r);
    dy = Top ? (double)r - ((double)y + 0.5) : ((double)y + 0.5) - (double)(cy - r);
    Depth = (double)r - sqrt(dx * dx + dy * dy);
    if (Depth >= (double)Width + 0.5)
        return Source;
    Line = Bits + (Top ? r : cy - 1 - r) * cx;
    Fill = Line[Left ? Width - 1 : cx - Width] & 0x00FFFFFFu;
    for (Lines = Width; Lines > 0; --Lines)
    {
        if ((Line[Left ? Lines - 1 : cx - Lines] & 0x00FFFFFFu) != Fill)
            break;
    }
    if (Lines == 0 || Depth >= (double)Lines + 0.5)
        return Source;
    Depth -= 0.5;
    if (Depth < 0.0)
        Depth = 0.0;
    Index = (LONG)Depth;
    Fraction = Depth - (double)Index;
    Column = Left ? Index : cx - 1 - Index;
    Next = Left ? Index + 1 : cx - 2 - Index;
    Outer = Line[Column];
    Inner = Index + 1 < Lines ? Line[Next] : Source;
    for (Shift = 0; Shift < 32; Shift += 8)
    {
        double Channel = (double)((Outer >> Shift) & 0xFFu) * (1.0 - Fraction) +
                         (double)((Inner >> Shift) & 0xFFu) * Fraction;

        Result |= (ULONG)(Channel + 0.5) << Shift;
    }
    return Result;
}

static VOID
NCPreviewRoundCorners(HDC hDC, const RECT *prcWindow, const RECT *prcClient, HDC hdcUnder, ULONG *Under)
{
    LONG cx = prcWindow->right - prcWindow->left, cy = prcWindow->bottom - prcWindow->top;
    LONG r = (LONG)(DWM_CORNER_RADIUS_96 * GetDpiForSystem() / 96), x, y, Corner;
    ULONG *Bits, Cover, s, d, Shift, Out;
    HDC hdcWindow;

    if (r * 2 > cx)
        r = cx / 2;
    if (r * 2 > cy)
        r = cy / 2;
    if (r <= 0)
        return;

    hdcWindow = NCPreviewCapture(hDC, prcWindow, &Bits);
    if (!hdcWindow)
        return;

    for (Corner = 0; Corner < 4; Corner++)
    {
        LONG x0 = (Corner & 1) ? cx - r : 0, y0 = (Corner & 2) ? cy - r : 0;

        for (y = y0; y < y0 + r; y++)
        {
            for (x = x0; x < x0 + r; x++)
            {
                Cover = NCPreviewCornerAlpha(x, y, cx, cy, r);
                if (Cover == 0)
                    continue;
                s = NCPreviewCornerEdge(Bits, cx, cy, prcClient, r, x, y);
                d = Under[y * cx + x];
                Out = 0;
                for (Shift = 0; Shift < 24; Shift += 8)
                {
                    Out |= ((((s >> Shift) & 0xFFu) * Cover +
                             ((d >> Shift) & 0xFFu) * (255u - Cover)) / 255u) << Shift;
                }
                Under[y * cx + x] = Out;
            }
        }
        BitBlt(hDC, prcWindow->left + x0, prcWindow->top + y0, r, r, hdcUnder, x0, y0, SRCCOPY);
    }

    NCPreviewRelease(hdcWindow);
}

static
void
DrawWindowForNCPreview(
    _In_ HDC hDC,
    _In_ PDRAW_CONTEXT pcontext,
    _In_ INT left,
    _In_ INT top,
    _In_ INT right,
    _In_ INT bottom,
    _In_ INT clientAreaColor,
    _Out_opt_ LPRECT prcClient)
{
    if (!hDC)
        return;

    if (!pcontext)
        return;

    DWORD dwStyle = pcontext->wi.dwStyle;
    DWORD dwExStyle = pcontext->wi.dwExStyle;
    pcontext->CaptionHeight = pcontext->wi.cyWindowBorders + GetThemeSysSize(pcontext->theme, dwExStyle & WS_EX_TOOLWINDOW ? SM_CYSMSIZE : SM_CYSIZE);
    /* FIXME: still need to use ncmetrics from parameters for window border width */

    RECT rcWindowPrev = { pcontext->wi.rcWindow.left, pcontext->wi.rcWindow.top, pcontext->wi.rcWindow.right, pcontext->wi.rcWindow.bottom };
    RECT rcClientPrev = { pcontext->wi.rcClient.left, pcontext->wi.rcClient.top, pcontext->wi.rcClient.right, pcontext->wi.rcClient.bottom };
    RECT rcPreviewWindow = { left, top, right, bottom };
    ULONG *Under = NULL;
    HDC hdcUnder = IsCompositionActive() ? NCPreviewCapture(hDC, &rcPreviewWindow, &Under) : NULL;
    SetWindowPos(pcontext->hWnd, NULL, left, top, right - left, bottom - top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_DRAWFRAME | SWP_NOCOPYBITS);
    RECT rcWindowNew = { left, top, right, bottom };
    pcontext->wi.rcWindow = rcWindowNew;

    BOOL hasVScrollBar = dwStyle & WS_VSCROLL;
    if (hasVScrollBar)
    {
        SCROLLINFO dummyScrollInfo;
        EnableScrollBar(pcontext->hWnd, SB_VERT, ESB_ENABLE_BOTH);

        dummyScrollInfo.cbSize = sizeof(dummyScrollInfo);
        dummyScrollInfo.fMask = SIF_DISABLENOSCROLL | SIF_POS | SIF_RANGE;
        dummyScrollInfo.nMin = 0;
        dummyScrollInfo.nMax = rcWindowNew.bottom - rcWindowNew.top;
        dummyScrollInfo.nPos = 0;
        SetScrollInfo(pcontext->hWnd, SB_VERT, &dummyScrollInfo, TRUE);
    }

    SetViewportOrgEx(hDC, rcWindowNew.left, rcWindowNew.top, NULL);

    INT offsetX = -rcWindowNew.left;
    INT offsetY = -rcWindowNew.top;
    OffsetRect(&rcWindowNew, offsetX, offsetY);
    ThemeCalculateCaptionButtonsPosEx(&pcontext->wi, pcontext->hWnd, pcontext->theme, pcontext->CaptionHeight - pcontext->wi.cyWindowBorders);

    INT leftBorderInset = pcontext->wi.cxWindowBorders;
    INT titleBarInset = pcontext->CaptionHeight; // + pcontext->wi.cyWindowBorders;
    INT rightBorderInset = pcontext->wi.cxWindowBorders;
    INT bottomBorderInset = pcontext->wi.cyWindowBorders;

    RECT rcClientNew;
    if (GetWindowRect(pcontext->hWnd, &rcClientNew))
    {
        rcClientNew.left += leftBorderInset;
        rcClientNew.top += titleBarInset;
        rcClientNew.right -= rightBorderInset;
        rcClientNew.bottom -= bottomBorderInset;
    }
    pcontext->wi.rcClient = rcClientNew;

    pcontext->wi.dwStyle &= ~(WS_HSCROLL | WS_VSCROLL);
    ThemePaintWindow(pcontext, &rcWindowNew, FALSE);
    pcontext->wi.dwStyle = dwStyle;

    if (hasVScrollBar && IsScrollBarVisible(pcontext->hWnd, OBJID_VSCROLL))
    {
        SCROLLBARINFO sbi;
        sbi.cbSize = sizeof(sbi);
        GetScrollBarInfo(pcontext->hWnd, OBJID_VSCROLL, &sbi);
        INT scWidth = sbi.rcScrollBar.right - sbi.rcScrollBar.left;

        sbi.rcScrollBar.right = rcClientNew.right;
        rcClientNew.right -= scWidth;
        sbi.rcScrollBar.left = rcClientNew.right;

        sbi.rcScrollBar.top = rcClientNew.top;
        sbi.rcScrollBar.bottom = rcClientNew.bottom;

        ThemeDrawScrollBarEx(pcontext, SB_VERT, &sbi, NULL);
    }
    pcontext->wi.rcClient = rcClientNew;

    OffsetRect(&rcClientNew, -pcontext->wi.rcWindow.left, -pcontext->wi.rcWindow.top);

    HBRUSH hbrWindow = GetThemeSysColorBrush(pcontext->theme, clientAreaColor);
    FillRect(hDC, &rcClientNew, hbrWindow);
    DeleteObject(hbrWindow);

    pcontext->wi.rcWindow = rcWindowPrev;
    pcontext->wi.rcClient = rcClientPrev;

    SetViewportOrgEx(hDC, 0, 0, NULL);
    if (hdcUnder)
    {
        NCPreviewRoundCorners(hDC, &rcPreviewWindow, &rcClientNew, hdcUnder, Under);
        NCPreviewRelease(hdcUnder);
    }
    if (prcClient != NULL)
    {
        prcClient->left = rcClientNew.left;
        prcClient->top = rcClientNew.top;
        prcClient->right = rcClientNew.right;
        prcClient->bottom = rcClientNew.bottom;
        OffsetRect(prcClient, -offsetX, -offsetY);
    }
}

VOID
SetWindowResourceText(
    _In_ HWND hwnd,
    _In_ UINT uID)
{
    LPWSTR lpszDestBuf = NULL, lpszResourceString = NULL;
    size_t iStrSize = 0;

    /* When passing a zero-length buffer size, LoadString() returns
     * a read-only pointer buffer to the program's resource string. */
    iStrSize = LoadStringW(hDllInst, uID, (LPWSTR)&lpszResourceString, 0);

    if (lpszResourceString && ((lpszDestBuf = HeapAlloc(GetProcessHeap(), 0, (iStrSize + 1) * sizeof(WCHAR))) != NULL))
    {
        wcsncpy(lpszDestBuf, lpszResourceString, iStrSize);
        lpszDestBuf[iStrSize] = UNICODE_NULL; // NULL-terminate the string

        SetWindowTextW(hwnd, lpszDestBuf);
        HeapFree(GetProcessHeap(), 0, lpszDestBuf);
    }
}

HRESULT WINAPI DrawNCPreview(HDC hDC,
                             DWORD DNCP_Flag,
                             LPRECT prcPreview,
                             LPCWSTR pszThemeFileName,
                             LPCWSTR pszColorName,
                             LPCWSTR pszSizeName,
                             PNONCLIENTMETRICSW pncMetrics,
                             COLORREF* lpaRgbValues)
{
    WNDCLASSEXW DummyPreviewWindowClass;
    HWND hwndDummy = NULL;
    HRESULT hres;
    HTHEMEFILE hThemeFile = NULL;
    DRAW_CONTEXT context;
    LPWSTR szText;
    int len;
    HFONT textFont = NULL;
    HGDIOBJ oldFont = NULL;
    HTHEME hBtnTheme = NULL;

    ZeroMemory(&context, sizeof(context));

    /* Create a dummy window that will be used to trick the paint funtions */
    memset(&DummyPreviewWindowClass, 0, sizeof(DummyPreviewWindowClass));
    DummyPreviewWindowClass.cbSize = sizeof(DummyPreviewWindowClass);
    DummyPreviewWindowClass.lpszClassName = L"DummyPreviewWindowClass";
    DummyPreviewWindowClass.hbrBackground = (HBRUSH)(COLOR_WINDOW+1);
    DummyPreviewWindowClass.hInstance = hDllInst;
    DummyPreviewWindowClass.lpfnWndProc = DefWindowProcW;
    if (!RegisterClassExW(&DummyPreviewWindowClass))
    {
        ERR("NCPREVIEW: RegisterClassExW failed %lu\n", GetLastError());
        return E_FAIL;
    }

    hwndDummy = CreateWindowExW(WS_EX_DLGMODALFRAME, L"DummyPreviewWindowClass", NULL, WS_OVERLAPPEDWINDOW | WS_VSCROLL, 30, 30, 300, 150, 0, 0, hDllInst, NULL);
    if (!hwndDummy)
    {
        ERR("NCPREVIEW: CreateWindowExW failed %lu\n", GetLastError());
        hres = E_FAIL;
        goto cleanup;
    }

    hres = OpenThemeFile(pszThemeFileName, pszColorName, pszSizeName, &hThemeFile,0);
    if (FAILED(hres))
    {
        ERR("NCPREVIEW: OpenThemeFile %s %s %s failed %#lx\n", debugstr_w(pszThemeFileName), debugstr_w(pszColorName), debugstr_w(pszSizeName), hres);
        goto cleanup;
    }

    /* Initialize the special draw context for the preview */
    context.hDC = hDC;
    context.hWnd = hwndDummy;
    context.theme = OpenThemeDataFromFile(hThemeFile, hwndDummy, L"WINDOW", 0);
    if (!context.theme)
    {
        ERR("NCPREVIEW: OpenThemeDataFromFile WINDOW failed\n");
        hres = E_FAIL;
        goto cleanup;
    }
    context.scrolltheme = OpenThemeDataFromFile(hThemeFile, hwndDummy, L"SCROLLBAR", 0);
    if (!context.scrolltheme)
    {
        ERR("NCPREVIEW: OpenThemeDataFromFile SCROLLBAR failed\n");
        hres = E_FAIL;
        goto cleanup;
    }
    context.wi.cbSize = sizeof(context.wi);
    if (!GetWindowInfo(hwndDummy, &context.wi))
    {
        ERR("NCPREVIEW: GetWindowInfo failed %lu\n", GetLastError());
        hres = E_FAIL;
        goto cleanup;
    }
    context.wi.dwStyle |= WS_VISIBLE;

    context.hRgn = CreateRectRgnIndirect(&context.wi.rcWindow);
    RECT rcAdjPreview = { prcPreview->left, prcPreview->top, prcPreview->right, prcPreview->bottom };
    INT previewWidth = rcAdjPreview.right - rcAdjPreview.left;
    INT previewHeight = rcAdjPreview.bottom - rcAdjPreview.top;

    /* Draw inactive preview window */
    context.Active = FALSE;
    SetWindowResourceText(hwndDummy, IDS_INACTIVEWIN);
    DrawWindowForNCPreview(hDC, &context, rcAdjPreview.left, rcAdjPreview.top, rcAdjPreview.right - 17, rcAdjPreview.bottom - 20, COLOR_WINDOW, NULL);

    /* Draw active preview window */
    context.Active = TRUE;
    SetWindowResourceText(hwndDummy, IDS_ACTIVEWIN);

    DWORD textDrawFlags = DT_NOPREFIX | DT_SINGLELINE | DT_WORDBREAK;
    RECT rcWindowClient;
    DrawWindowForNCPreview(hDC, &context, rcAdjPreview.left + 10, rcAdjPreview.top + 22, rcAdjPreview.right, rcAdjPreview.bottom, COLOR_WINDOW, &rcWindowClient);
    LOGFONTW lfText;
    if (SUCCEEDED(GetThemeSysFont(context.theme, TMT_MSGBOXFONT, &lfText)))
        textFont = CreateFontIndirectW(&lfText);

    if (textFont)
        oldFont = SelectFont(hDC, textFont);

    hBtnTheme = OpenThemeDataFromFile(hThemeFile, hwndDummy, L"BUTTON", OTD_NONCLIENT);
    len = LoadStringW(hDllInst, IDS_WINTEXT, (LPWSTR)&szText, 0);
    if (len > 0)
    {
        DTTOPTS dttOpts = { sizeof(dttOpts) };
        dttOpts.dwFlags = DTT_TEXTCOLOR;
        dttOpts.crText = GetThemeSysColor(context.theme, COLOR_WINDOWTEXT);

        DrawThemeTextEx(hBtnTheme, hDC, BP_PUSHBUTTON, PBS_DEFAULTED, szText, len, DT_LEFT | DT_TOP | textDrawFlags, &rcWindowClient, &dttOpts);
    }

    /* Draw preview dialog window */
    SetWindowResourceText(hwndDummy, IDS_MESSAGEBOX);
    DWORD dwStyleNew = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_DLGFRAME;
    SetWindowLongPtr(hwndDummy, GWL_STYLE, dwStyleNew);

    if (!GetWindowInfo(hwndDummy, &context.wi))
    {
        ERR("NCPREVIEW: GetWindowInfo msgbox failed %lu\n", GetLastError());
        hres = E_FAIL;
        goto cleanup;
    }

    context.wi.dwStyle = WS_VISIBLE | dwStyleNew;

    INT msgBoxHCenter = rcAdjPreview.left + (previewWidth / 2);
    INT msgBoxVCenter = rcAdjPreview.top + (previewHeight / 2);

    DrawWindowForNCPreview(hDC, &context, msgBoxHCenter - NC_PREVIEW_MSGBOX_HALF_WIDTH, msgBoxVCenter + NC_PREVIEW_MSGBOX_OFFSET_X, msgBoxHCenter + NC_PREVIEW_MSGBOX_HALF_WIDTH, msgBoxVCenter + NC_PREVIEW_MSGBOX_OFFSET_Y, COLOR_BTNFACE, &rcWindowClient);

    /* Draw preview dialog button */
    if (hBtnTheme)
    {
        INT btnCenterH = rcWindowClient.left + ((rcWindowClient.right - rcWindowClient.left) / 2);
        INT btnCenterV = rcWindowClient.top + ((rcWindowClient.bottom - rcWindowClient.top) / 2);
        RECT rcBtn = {btnCenterH - 40, btnCenterV - 15, btnCenterH + 40, btnCenterV + 15};
        int btnPart = BP_PUSHBUTTON;
        int btnState = PBS_DEFAULTED;
        DrawThemeBackground(hBtnTheme, hDC, btnPart, btnState, &rcBtn, NULL);
        MARGINS btnContentMargins;
        if (GetThemeMargins(hBtnTheme, hDC, btnPart, btnState, TMT_CONTENTMARGINS, NULL, &btnContentMargins) == S_OK)
        {
            rcBtn.left += btnContentMargins.cxLeftWidth;
            rcBtn.top += btnContentMargins.cyTopHeight;
            rcBtn.right -= btnContentMargins.cxRightWidth;
            rcBtn.bottom -= btnContentMargins.cyBottomHeight;
        }

        LOGFONTW lfBtn;
        if ((GetThemeFont(hBtnTheme, hDC, btnPart, btnState, TMT_FONT, &lfBtn) != S_OK) && textFont)
            SelectFont(hDC, textFont);

        len = LoadStringW(hDllInst, IDS_OK, (LPWSTR)&szText, 0);
        if (len > 0)
            DrawThemeText(hBtnTheme, hDC, btnPart, btnState, szText, len, DT_CENTER | DT_VCENTER | textDrawFlags, 0, &rcBtn);
    }

    hres = S_OK;

cleanup:
    if (hBtnTheme)
        CloseThemeData(hBtnTheme);
    if (oldFont)
        SelectFont(hDC, oldFont);
    if (textFont)
        DeleteObject(textFont);
    if (context.theme)
        CloseThemeData(context.theme);
    if (context.scrolltheme)
        CloseThemeData(context.scrolltheme);
    if (context.hRgn)
        DeleteObject(context.hRgn);
    if (hThemeFile)
        CloseThemeFile(hThemeFile);
    if (hwndDummy)
        DestroyWindow(hwndDummy);
    UnregisterClassW(L"DummyPreviewWindowClass", hDllInst);

    return hres;
}
