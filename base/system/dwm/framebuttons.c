/*
 * PROJECT:     LiberNT Desktop Window Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Caption buttons drawn in extended window frames
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>
#include <reactos/dwmframe.h>

#include "framebuttons.h"
#include "settings.h"
#include "themeanim.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define DWM_DEBUG_INTERVAL_MS 1000
#define DWM_DEBUG_MAX_LINES 32

static DWORD g_dwmDebugLastTick;
static DWORD g_dwmDebugSuppressed;
static DWORD g_dwmDebugWindowTick;
static DWORD g_dwmDebugWindowLines;
static char g_dwmDebugLastMessage[1024];

static HANDLE
DwmDebugOpenLog(void)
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
DwmDebugWrite(const char *Message, DWORD Length)
{
    DWORD Written;
    HANDLE File;

    File = DwmDebugOpenLog();
    if (File == INVALID_HANDLE_VALUE)
        return;
    WriteFile(File, Message, Length, &Written, NULL);
    CloseHandle(File);
}

static void
DwmDebugLog(const char *Format, ...)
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
    if (strcmp(Buffer, g_dwmDebugLastMessage) == 0 &&
        Now - g_dwmDebugLastTick < DWM_DEBUG_INTERVAL_MS)
    {
        g_dwmDebugSuppressed++;
        return;
    }
    if (Now - g_dwmDebugWindowTick >= DWM_DEBUG_INTERVAL_MS)
    {
        g_dwmDebugWindowTick = Now;
        g_dwmDebugWindowLines = 0;
    }
    if (g_dwmDebugWindowLines >= DWM_DEBUG_MAX_LINES)
    {
        g_dwmDebugSuppressed++;
        return;
    }
    g_dwmDebugWindowLines++;
    if (g_dwmDebugSuppressed != 0)
    {
        SummaryLength = _snprintf(Summary, sizeof(Summary) - 3,
                                  "dwm: suppressed %u repeated debug lines",
                                  g_dwmDebugSuppressed);
        if (SummaryLength > 0)
        {
            Summary[SummaryLength++] = '\r';
            Summary[SummaryLength++] = '\n';
            Summary[SummaryLength] = '\0';
            DwmDebugWrite(Summary, (DWORD)SummaryLength);
        }
        g_dwmDebugSuppressed = 0;
    }

    for (Index = 0; Index < (UINT)Length && Index < sizeof(g_dwmDebugLastMessage) - 1; ++Index)
        g_dwmDebugLastMessage[Index] = Buffer[Index];
    g_dwmDebugLastMessage[Index] = '\0';
    g_dwmDebugLastTick = Now;

    Buffer[Length++] = '\r';
    Buffer[Length++] = '\n';
    Buffer[Length] = '\0';
    DwmDebugWrite(Buffer, (DWORD)Length);
}

#define DWM_FRAME_BUTTON_CACHE 24
#define DWM_FRAME_BUTTON_MAX   256
#define DWM_FRAME_BACKGROUND_CACHE 4
#define DWM_FRAME_BACKGROUND_MAX   4096

typedef BOOL (WINAPI *PFN_DRAW_CAPTION_BUTTON)(HDC, const RECT *, UINT, ULONG, BOOL, BOOL, BOOL, COLORREF);
typedef BOOL (WINAPI *PFN_DRAW_FRAME_BACKGROUND)(HDC, const RECT *, BOOL, ULONG);
typedef BOOL (WINAPI *PFN_FRAME_COLOR)(BOOL, COLORREF *);

typedef struct _DWM_FRAME_BUTTON
{
    ULONG Button;
    ULONG State;
    ULONG Width;
    ULONG Height;
    ULONG Background;
    ULONG Flags;
    ULONG Generation;
    ULONG Stamp;
    ULONG *Pixels;
} DWM_FRAME_BUTTON;

typedef struct _DWM_FRAME_BACKGROUND
{
    ULONG Width;
    ULONG Height;
    ULONG Background;
    ULONG Flags;
    ULONG Generation;
    ULONG Stamp;
    ULONG *Pixels;
} DWM_FRAME_BACKGROUND;

static DWM_FRAME_BUTTON g_frameButtons[DWM_FRAME_BUTTON_CACHE];
static DWM_FRAME_BACKGROUND g_frameBackgrounds[DWM_FRAME_BACKGROUND_CACHE];
static volatile LONG g_themeFrameReloadPending;
static ULONG g_themeGeneration;
static ULONG g_frameButtonStamp;
static ULONG g_frameBackgroundStamp;
static PFN_DRAW_CAPTION_BUTTON g_drawCaptionButton;
static PFN_DRAW_FRAME_BACKGROUND g_drawFrameBackground;
static PFN_FRAME_COLOR g_frameColor;
static BOOL g_drawCaptionButtonLoaded;
static BOOL g_drawFrameBackgroundLoaded;
static BOOL g_frameColorLoaded;

static ULONG
DwmFrameRgb(COLORREF Color)
{
    return ((Color & 0xFFu) << 16) | (Color & 0xFF00u) | ((Color >> 16) & 0xFFu);
}

static COLORREF
DwmFrameColorRef(ULONG Key)
{
    return RGB((Key >> 16) & 0xFFu, (Key >> 8) & 0xFFu, Key & 0xFFu);
}

static PFN_FRAME_COLOR
DwmFrameGetColor(void)
{
    HMODULE Module;

    if (g_frameColorLoaded)
        return g_frameColor;
    g_frameColorLoaded = TRUE;
    Module = LoadLibraryW(L"uxtheme.dll");
    if (Module != NULL)
        g_frameColor = (PFN_FRAME_COLOR)GetProcAddress(Module, "ThemeDwmFrameColor");
    return g_frameColor;
}

static void
DwmFrameApplyAlpha(ULONG *Bits, ULONG Count, ULONG Background)
{
    BOOL HasAlpha = FALSE;
    ULONG Index;

    for (Index = 0; Index < Count; ++Index)
    {
        if ((Bits[Index] >> 24) != 0)
        {
            HasAlpha = TRUE;
            break;
        }
    }
    if (!HasAlpha)
        return;

    for (Index = 0; Index < Count; ++Index)
    {
        if ((Bits[Index] >> 24) == 0)
            Bits[Index] = Background & 0x00FFFFFFu;
    }
}

static void
DwmFrameUnpremultiply(ULONG *Bits, ULONG Count)
{
    ULONG Index;

    for (Index = 0; Index < Count; ++Index)
    {
        ULONG Alpha = Bits[Index] >> 24;
        ULONG Red, Green, Blue;

        if (Alpha == 0)
        {
            Bits[Index] = 0;
            continue;
        }
        if (Alpha == 255)
        {
            Bits[Index] |= 0xFF000000u;
            continue;
        }
        Red = (((Bits[Index] >> 16) & 0xFFu) * 255u + Alpha / 2u) / Alpha;
        Green = (((Bits[Index] >> 8) & 0xFFu) * 255u + Alpha / 2u) / Alpha;
        Blue = ((Bits[Index] & 0xFFu) * 255u + Alpha / 2u) / Alpha;
        if (Red > 255u) Red = 255u;
        if (Green > 255u) Green = 255u;
        if (Blue > 255u) Blue = 255u;
        Bits[Index] = (Alpha << 24) | (Red << 16) | (Green << 8) | Blue;
    }
}

ULONG
DwmFrameKey(const DWM_WIN *Window)
{
    BOOL Active = (Window->LayerFlags & DWM_WINDOW_ACTIVE) != 0;
    PFN_FRAME_COLOR GetColor = DwmFrameGetColor();
    COLORREF Color;
    ULONG Key;
    const char *Source = "syscolor";

    if (GetColor != NULL && GetColor(Active, &Color))
    {
        Key = DwmFrameRgb(Color);
        Source = "uxtheme";
    }
    else if (Window->BackdropType >= DWM_BACKDROP_MAIN &&
             Window->BackdropType <= DWM_BACKDROP_TABBED &&
             Window->BackdropRegion != 0)
    {
        Key = DwmFrameRgb(Active && !Window->ContentBackdrop ? Window->BackdropColor :
                                                              Window->BackdropColorization);
        Source = "backdrop";
    }
    else
    {
        Key = DwmFrameRgb(GetSysColor(Active ? COLOR_ACTIVECAPTION : COLOR_INACTIVECAPTION));
    }
    DwmDebugLog("DwmFrameKey: surf=%u active=%d source=%s key=0x%08lx",
                Window->SurfaceId, Active, Source, Key);
    return Key;
}

static ULONG
DwmFrameButtonState(const DWM_WIN *Window, ULONG Button)
{
    return Window->CaptionState &
           (DWM_CAPTION_STATE_HOT(Button) | DWM_CAPTION_STATE_PRESSED(Button) |
            DWM_CAPTION_STATE_DISABLED(Button) | DWM_CAPTION_STATE_RESTORE |
            DWM_CAPTION_STATE_TOOLWINDOW);
}

static BOOL
DwmFrameRenderButton(DWM_FRAME_BUTTON *Entry)
{
    BITMAPINFO Info;
    HBITMAP Bitmap, Previous;
    ULONG *Bits = NULL;
    RECT Rect;
    HDC Dc;
    ULONG Count, Index;
    BOOL Drawn;

    if (!g_drawCaptionButtonLoaded)
    {
        HMODULE Module = LoadLibraryW(L"uxtheme.dll");

        g_drawCaptionButtonLoaded = TRUE;
        if (Module != NULL)
            g_drawCaptionButton = (PFN_DRAW_CAPTION_BUTTON)GetProcAddress(Module, "ThemeDwmDrawCaptionButton");
    }
    if (g_drawCaptionButton == NULL)
        return FALSE;

    ZeroMemory(&Info, sizeof(Info));
    Info.bmiHeader.biSize = sizeof(Info.bmiHeader);
    Info.bmiHeader.biWidth = (LONG)Entry->Width;
    Info.bmiHeader.biHeight = -(LONG)Entry->Height;
    Info.bmiHeader.biPlanes = 1;
    Info.bmiHeader.biBitCount = 32;
    Info.bmiHeader.biCompression = BI_RGB;
    Dc = CreateCompatibleDC(NULL);
    if (Dc == NULL)
        return FALSE;
    Bitmap = CreateDIBSection(Dc, &Info, DIB_RGB_COLORS, (PVOID *)&Bits, NULL, 0);
    if (Bitmap == NULL || Bits == NULL)
    {
        if (Bitmap != NULL)
            DeleteObject(Bitmap);
        DeleteDC(Dc);
        return FALSE;
    }

    Count = Entry->Width * Entry->Height;
    for (Index = 0; Index < Count; ++Index)
        Bits[Index] = Entry->Background;
    Previous = SelectObject(Dc, Bitmap);
    SetRect(&Rect, 0, 0, (LONG)Entry->Width, (LONG)Entry->Height);
    Drawn = g_drawCaptionButton(Dc, &Rect, Entry->Button, Entry->State,
                                (Entry->Flags & DWM_WINDOW_ACTIVE) != 0,
                                (Entry->Flags & DWM_WINDOW_DARK) != 0,
                                TRUE, DwmFrameColorRef(Entry->Background));
    GdiFlush();
    if (Drawn)
    {
        DwmFrameUnpremultiply(Bits, Count);
        Entry->Pixels = HeapAlloc(GetProcessHeap(), 0, Count * sizeof(ULONG));
        if (Entry->Pixels != NULL)
        {
            for (Index = 0; Index < Count; ++Index)
                Entry->Pixels[Index] = Bits[Index];
            DwmDebugLog("DwmFrameButtonImage: button=%u state=0x%08lx key=0x%08lx flags=0x%08lx size=%ux%u p0=0x%08lx center=0x%08lx",
                        Entry->Button, Entry->State, Entry->Background,
                        Entry->Flags, Entry->Width, Entry->Height,
                        Entry->Pixels[0],
                        Entry->Pixels[(SIZE_T)(Entry->Height / 2) * Entry->Width +
                                      Entry->Width / 2]);
        }
    }
    SelectObject(Dc, Previous);
    DeleteObject(Bitmap);
    DeleteDC(Dc);
    return Entry->Pixels != NULL;
}

static PFN_DRAW_FRAME_BACKGROUND
DwmFrameGetDrawBackground(void)
{
    HMODULE Module;

    if (g_drawFrameBackgroundLoaded)
        return g_drawFrameBackground;
    g_drawFrameBackgroundLoaded = TRUE;
    Module = LoadLibraryW(L"uxtheme.dll");
    if (Module != NULL)
        g_drawFrameBackground = (PFN_DRAW_FRAME_BACKGROUND)
            GetProcAddress(Module, "ThemeDwmDrawFrameBackground");
    return g_drawFrameBackground;
}

static BOOL
DwmFrameRenderBackground(DWM_FRAME_BACKGROUND *Entry)
{
    BITMAPINFO Info;
    HBITMAP Bitmap, Previous;
    ULONG *Bits = NULL;
    RECT Rect;
    HDC Dc;
    ULONG Count, Index;
    BOOL Drawn;
    PFN_DRAW_FRAME_BACKGROUND Draw = DwmFrameGetDrawBackground();

    if (Draw == NULL)
        return FALSE;

    ZeroMemory(&Info, sizeof(Info));
    Info.bmiHeader.biSize = sizeof(Info.bmiHeader);
    Info.bmiHeader.biWidth = (LONG)Entry->Width;
    Info.bmiHeader.biHeight = -(LONG)Entry->Height;
    Info.bmiHeader.biPlanes = 1;
    Info.bmiHeader.biBitCount = 32;
    Info.bmiHeader.biCompression = BI_RGB;
    Dc = CreateCompatibleDC(NULL);
    if (Dc == NULL)
        return FALSE;
    Bitmap = CreateDIBSection(Dc, &Info, DIB_RGB_COLORS, (PVOID *)&Bits, NULL, 0);
    if (Bitmap == NULL || Bits == NULL)
    {
        if (Bitmap != NULL)
            DeleteObject(Bitmap);
        DeleteDC(Dc);
        return FALSE;
    }

    Count = Entry->Width * Entry->Height;
    for (Index = 0; Index < Count; ++Index)
        Bits[Index] = Entry->Background;
    Previous = SelectObject(Dc, Bitmap);
    SetRect(&Rect, 0, 0, (LONG)Entry->Width, (LONG)Entry->Height);
    Drawn = Draw(Dc, &Rect, (Entry->Flags & DWM_WINDOW_ACTIVE) != 0, Entry->Flags);
    GdiFlush();
    if (Drawn)
    {
        for (Index = 0; Index < Count; ++Index)
        {
            if ((Bits[Index] & 0xFF000000u) != 0)
                Bits[Index] = (Bits[Index] & 0xFF000000u) |
                              (Entry->Background & 0x00FFFFFFu);
        }
        DwmFrameApplyAlpha(Bits, Count, Entry->Background);
        DwmDebugLog("DwmFrameBackgroundEdges: key=0x%08lx size=%ux%u flags=0x%08lx top=0x%08lx bottom=0x%08lx left=0x%08lx right=0x%08lx center=0x%08lx",
                    Entry->Background, Entry->Width, Entry->Height, Entry->Flags,
                    Bits[Entry->Width / 2],
                    Bits[(SIZE_T)(Entry->Height - 1) * Entry->Width + Entry->Width / 2],
                    Bits[(SIZE_T)(Entry->Height / 2) * Entry->Width],
                    Bits[(SIZE_T)(Entry->Height / 2) * Entry->Width + Entry->Width - 1],
                    Bits[(SIZE_T)(Entry->Height / 2) * Entry->Width + Entry->Width / 2]);
        Entry->Pixels = HeapAlloc(GetProcessHeap(), 0, Count * sizeof(ULONG));
        if (Entry->Pixels != NULL)
        {
            for (Index = 0; Index < Count; ++Index)
                Entry->Pixels[Index] = Bits[Index];
            DwmDebugLog("DwmFrameBackgroundImage: key=0x%08lx size=%ux%u flags=0x%08lx p0=0x%08lx center=0x%08lx",
                        Entry->Background, Entry->Width, Entry->Height,
                        Entry->Flags, Entry->Pixels[0],
                        Entry->Pixels[(SIZE_T)(Entry->Height / 2) * Entry->Width +
                                      Entry->Width / 2]);
        }
    }
    SelectObject(Dc, Previous);
    DeleteObject(Bitmap);
    DeleteDC(Dc);
    return Entry->Pixels != NULL;
}

const ULONG *
DwmFrameBackgroundImage(const DWM_WIN *Window, ULONG Background)
{
    DWM_FRAME_BACKGROUND *Entry, *Oldest = &g_frameBackgrounds[0];
    ULONG Index, Width, Height, Flags, Generation;

    if (Window->cx <= 0 || Window->cy <= 0 ||
        (ULONG)Window->cx > DWM_FRAME_BACKGROUND_MAX ||
        (ULONG)Window->cy > DWM_FRAME_BACKGROUND_MAX)
        return NULL;
    Width = (ULONG)Window->cx;
    Height = (ULONG)Window->cy;
    Flags = Window->LayerFlags & (DWM_WINDOW_ACTIVE | DWM_WINDOW_DARK |
                                  DWM_WINDOW_NO_MODERN_BORDER |
                                  DWM_WINDOW_NO_BORDER_COLOR);
    Generation = g_themeGeneration;

    for (Index = 0; Index < DWM_FRAME_BACKGROUND_CACHE; ++Index)
    {
        Entry = &g_frameBackgrounds[Index];
        if (Entry->Pixels != NULL && Entry->Width == Width && Entry->Height == Height &&
            Entry->Background == Background && Entry->Flags == Flags &&
            Entry->Generation == Generation)
        {
            Entry->Stamp = ++g_frameBackgroundStamp;
            return Entry->Pixels;
        }
        if (Entry->Pixels == NULL || Entry->Stamp < Oldest->Stamp)
            Oldest = Entry;
    }

    if (Oldest->Pixels != NULL)
        HeapFree(GetProcessHeap(), 0, Oldest->Pixels);
    ZeroMemory(Oldest, sizeof(*Oldest));
    Oldest->Width = Width;
    Oldest->Height = Height;
    Oldest->Background = Background;
    Oldest->Flags = Flags;
    Oldest->Generation = Generation;
    Oldest->Stamp = ++g_frameBackgroundStamp;
    if (!DwmFrameRenderBackground(Oldest))
    {
        DwmDebugLog("DwmFrameBackgroundImage: render failed %ux%u", Width, Height);
        ZeroMemory(Oldest, sizeof(*Oldest));
        return NULL;
    }
    return Oldest->Pixels;
}

const ULONG *
DwmFrameButtonImage(const DWM_WIN *Window, ULONG Button, ULONG Background)
{
    DWM_FRAME_BUTTON *Entry, *Oldest = &g_frameButtons[0];
    const RECTL *Rect;
    ULONG Width, Height, State, Flags, Index, Generation;

    if (Button >= DWM_CAPTION_BUTTONS)
        return NULL;
    Rect = &Window->CaptionButtons[Button];
    if (Rect->right <= Rect->left || Rect->bottom <= Rect->top)
        return NULL;
    Width = (ULONG)(Rect->right - Rect->left);
    Height = (ULONG)(Rect->bottom - Rect->top);
    if (Width > DWM_FRAME_BUTTON_MAX || Height > DWM_FRAME_BUTTON_MAX)
        return NULL;
    State = DwmFrameButtonState(Window, Button);
    Flags = Window->LayerFlags & (DWM_WINDOW_ACTIVE | DWM_WINDOW_DARK |
                                  DWM_WINDOW_NO_MODERN_BORDER |
                                  DWM_WINDOW_NO_BORDER_COLOR);
    Generation = g_themeGeneration;

    for (Index = 0; Index < DWM_FRAME_BUTTON_CACHE; ++Index)
    {
        Entry = &g_frameButtons[Index];
        if (Entry->Pixels != NULL && Entry->Button == Button && Entry->State == State &&
            Entry->Width == Width && Entry->Height == Height &&
            Entry->Background == Background && Entry->Flags == Flags &&
        Entry->Generation == Generation)
        {
            Entry->Stamp = ++g_frameButtonStamp;
            return Entry->Pixels;
        }
        if (Entry->Pixels == NULL || Entry->Stamp < Oldest->Stamp)
            Oldest = Entry;
    }

    if (Oldest->Pixels != NULL)
        HeapFree(GetProcessHeap(), 0, Oldest->Pixels);
    ZeroMemory(Oldest, sizeof(*Oldest));
    Oldest->Button = Button;
    Oldest->State = State;
    Oldest->Width = Width;
    Oldest->Height = Height;
    Oldest->Background = Background;
    Oldest->Flags = Flags;
    Oldest->Generation = Generation;
    Oldest->Stamp = ++g_frameButtonStamp;
    if (!DwmFrameRenderButton(Oldest))
    {
        DwmDebugLog("DwmFrameButtonImage: render failed button=%u state=0x%lx %ux%u",
                    Button, State, Width, Height);
        ZeroMemory(Oldest, sizeof(*Oldest));
        return NULL;
    }
    return Oldest->Pixels;
}

VOID
DwmFrameInterior(const DWM_WIN *Window, RECTL *Interior)
{
    LONG Right = Window->ClientX + Window->ClientWidth;
    LONG Bottom = Window->ClientY + Window->ClientHeight;

    Interior->left = min(Window->ClientX + (LONG)Window->BackdropNcExtendLeft, Right);
    Interior->top = min(Window->ClientY + (LONG)Window->BackdropNcExtend, Bottom);
    Interior->right = max(Right - (LONG)Window->BackdropNcExtendRight, Interior->left);
    Interior->bottom = max(Bottom - (LONG)Window->BackdropNcExtendBottom, Interior->top);
}

ULONG
DwmFrameButtonSignature(const DWM_WIN *Window, ULONG Background)
{
    ULONG Hash = 2166136261u, Button;

    for (Button = 0; Button < DWM_CAPTION_BUTTONS; ++Button)
    {
        Hash = (Hash ^ (ULONG)Window->CaptionButtons[Button].left) * 16777619u;
        Hash = (Hash ^ (ULONG)Window->CaptionButtons[Button].top) * 16777619u;
        Hash = (Hash ^ (ULONG)Window->CaptionButtons[Button].right) * 16777619u;
        Hash = (Hash ^ (ULONG)Window->CaptionButtons[Button].bottom) * 16777619u;
    }
    Hash = (Hash ^ Window->CaptionState) * 16777619u;
    Hash = (Hash ^ (Window->LayerFlags & (DWM_WINDOW_ACTIVE | DWM_WINDOW_DARK |
                                         DWM_WINDOW_NO_MODERN_BORDER |
                                         DWM_WINDOW_NO_BORDER_COLOR))) * 16777619u;
    Hash = (Hash ^ g_themeGeneration) * 16777619u;
    return (Hash ^ Background) * 16777619u;
}

BOOL
DwmFrameButtonBounds(const DWM_WIN *Window, RECTL *Bounds)
{
    ULONG Button;

    SetRectEmpty((RECT *)Bounds);
    if (!(Window->CaptionState & DWM_CAPTION_STATE_VALID))
        return FALSE;
    for (Button = 0; Button < DWM_CAPTION_BUTTONS; ++Button)
    {
        if (Window->CaptionButtons[Button].right > Window->CaptionButtons[Button].left &&
            Window->CaptionButtons[Button].bottom > Window->CaptionButtons[Button].top)
            UnionRect((RECT *)Bounds, (RECT *)Bounds, (const RECT *)&Window->CaptionButtons[Button]);
    }
    return !IsRectEmpty((RECT *)Bounds);
}

VOID
DwmReloadThemedFrames(VOID)
{
    ULONG Index;

    ++g_themeGeneration;
    for (Index = 0; Index < DWM_FRAME_BUTTON_CACHE; ++Index)
    {
        if (g_frameButtons[Index].Pixels != NULL)
            HeapFree(GetProcessHeap(), 0, g_frameButtons[Index].Pixels);
        ZeroMemory(&g_frameButtons[Index], sizeof(g_frameButtons[Index]));
    }
    for (Index = 0; Index < DWM_FRAME_BACKGROUND_CACHE; ++Index)
    {
        if (g_frameBackgrounds[Index].Pixels != NULL)
            HeapFree(GetProcessHeap(), 0, g_frameBackgrounds[Index].Pixels);
        ZeroMemory(&g_frameBackgrounds[Index], sizeof(g_frameBackgrounds[Index]));
    }
}

VOID
DwmRequestThemeFrameReload(VOID)
{
    InterlockedExchange(&g_themeFrameReloadPending, 1);
}

BOOL
DwmApplyThemeFrameReload(VOID)
{
    HMODULE Theme;
    void (WINAPI *Reload)(void);

    if (!InterlockedExchange(&g_themeFrameReloadPending, 0))
        return FALSE;
    Theme = LoadLibraryW(L"uxtheme.dll");
    if (Theme != NULL)
    {
        Reload = (void (WINAPI *)(void))GetProcAddress(Theme, "ThemeDwmReloadFrameAtlas");
        if (Reload != NULL)
            Reload();
        else
            DwmDebugLog("DWM: ThemeDwmReloadFrameAtlas missing lastError=%lu", GetLastError());
        FreeLibrary(Theme);
    }
    else
    {
        DwmDebugLog("DWM: uxtheme.dll load failed lastError=%lu", GetLastError());
    }
    DwmReloadThemedFrames();
    DwmApplyThemeAnimation();
    DwmDebugLog("DWM: themed frames reloaded generation=%u", g_themeGeneration);
    return TRUE;
}

ULONG *
DwmFrameButtonAtlas(const DWM_WIN *Window, ULONG Background, RECTL *Bounds)
{
    ULONG Width, Height, Button, Index, Count;
    ULONG *Pixels;
    LONG Row;

    if (!DwmFrameButtonBounds(Window, Bounds))
        return NULL;
    Width = (ULONG)(Bounds->right - Bounds->left);
    Height = (ULONG)(Bounds->bottom - Bounds->top);
    if (Width > DWM_FRAME_BUTTON_MAX * DWM_CAPTION_BUTTONS || Height > DWM_FRAME_BUTTON_MAX)
        return NULL;

    Count = Width * Height;
    Pixels = HeapAlloc(GetProcessHeap(), 0, Count * sizeof(ULONG));
    if (Pixels == NULL)
        return NULL;
    for (Index = 0; Index < Count; ++Index)
        Pixels[Index] = Background | 0xFF000000u;
    for (Button = 0; Button < DWM_CAPTION_BUTTONS; ++Button)
    {
        const RECTL *Rect = &Window->CaptionButtons[Button];
        const ULONG *Image = DwmFrameButtonImage(Window, Button, Background);
        ULONG ButtonWidth;

        if (Image == NULL)
            continue;
        ButtonWidth = (ULONG)(Rect->right - Rect->left);
        for (Row = Rect->top; Row < Rect->bottom; ++Row)
        {
            ULONG *Dest = Pixels + (SIZE_T)(Row - Bounds->top) * Width + (ULONG)(Rect->left - Bounds->left);
            const ULONG *Source = Image + (SIZE_T)(Row - Rect->top) * ButtonWidth;

            for (Index = 0; Index < ButtonWidth; ++Index)
                Dest[Index] = Source[Index] | 0xFF000000u;
        }
    }
    return Pixels;
}
