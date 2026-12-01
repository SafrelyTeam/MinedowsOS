/*
 * PROJECT:     LiberNT Desktop Window Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     User-mode compositor: pulls frame metadata from win32k, maps
 *              the per-window section surfaces read-only and composes them
 *              into the primary. See sdk/include/reactos/dwmframe.h.
 */

#include <ntstatus.h>
#define WIN32_NO_STATUS
#include <windows.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <reactos/dwmcore.h>
#include <reactos/dwmframe.h>
#include <reactos/ntdcomp.h>

#include "dxsurface.h"
#include "dwm3d.h"
#include "dwmclose.h"
#include "framebuttons.h"
#include "themeanim.h"
#include "gpucomp.h"
#include "material.h"
#include "presenttrace.h"
#include "settings.h"

DWORD_PTR NTAPI NtUserCallOneParam(DWORD_PTR Param, DWORD Routine);

static HANDLE
DwmOpenDebugLog(void)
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
DwmLog(const char *s)
{
    if (!DwmDebugLoggingEnabled())
        return;

    char Buffer[1024];
    DWORD Written;
    HANDLE File;
    size_t Length;

    DwmDebugOutputA(s);
    Length = strlen(s);
    while (Length != 0 && (s[Length - 1] == '\r' || s[Length - 1] == '\n'))
        --Length;
    if (Length > sizeof(Buffer) - 3)
        Length = sizeof(Buffer) - 3;
    memcpy(Buffer, s, Length);
    Buffer[Length++] = '\r';
    Buffer[Length++] = '\n';
    Buffer[Length] = '\0';

    File = DwmOpenDebugLog();
    if (File == INVALID_HANDLE_VALUE)
        return;
    WriteFile(File, Buffer, (DWORD)Length, &Written, NULL);
    CloseHandle(File);
}

static void
DwmLogFmt(const char *Format, ...)
{
    if (!DwmDebugLoggingEnabled())
        return;

    va_list Arguments;
    char Buffer[1024];
    int Length;

    va_start(Arguments, Format);
    Length = _vsnprintf(Buffer, sizeof(Buffer) - 1, Format, Arguments);
    va_end(Arguments);
    if (Length < 0)
        Length = (int)sizeof(Buffer) - 1;
    Buffer[Length] = '\0';
    DwmLog(Buffer);
}

void
DwmCloseLog(const char *Format, ...)
{
    if (!DwmDebugLoggingEnabled())
        return;

    va_list Arguments;
    char Buffer[1024];
    int Length;

    va_start(Arguments, Format);
    Length = _vsnprintf(Buffer, sizeof(Buffer) - 1, Format, Arguments);
    va_end(Arguments);
    if (Length < 0)
        Length = (int)sizeof(Buffer) - 1;
    Buffer[Length] = '\0';
    DwmLog(Buffer);
}

static DWORD g_dwmDebugTick;
static DWORD g_dwmDebugSuppressed;
static char g_dwmDebugLastMessage[1024];

static void
DwmLogFmtThrottled(const char *Format, ...)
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
        Now - g_dwmDebugTick < 1000)
    {
        g_dwmDebugSuppressed++;
        return;
    }
    if (g_dwmDebugSuppressed != 0)
    {
        SummaryLength = _snprintf(Summary, sizeof(Summary) - 3,
                                  "DWM compose: suppressed %u repeated debug lines",
                                  g_dwmDebugSuppressed);
        if (SummaryLength > 0)
        {
            Summary[SummaryLength++] = '\r';
            Summary[SummaryLength++] = '\n';
            Summary[SummaryLength] = '\0';
            DwmLog(Summary);
        }
        g_dwmDebugSuppressed = 0;
    }

    for (Index = 0; Index < (UINT)Length &&
                    Index < sizeof(g_dwmDebugLastMessage) - 1; ++Index)
        g_dwmDebugLastMessage[Index] = Buffer[Index];
    g_dwmDebugLastMessage[Index] = '\0';
    g_dwmDebugTick = Now;

    Buffer[Length++] = '\r';
    Buffer[Length++] = '\n';
    Buffer[Length] = '\0';
    DwmLog(Buffer);
}

static BOOL g_frameStats;
static ULONGLONG g_statBlurDownTicks, g_statBlurFilterTicks, g_statBlurUpTicks;
static void DwmStatCounter(LARGE_INTEGER *Counter);

static LONG g_originX, g_originY;
static LONG g_W, g_H;

typedef struct _DWM_SURFACE
{
    ULONG  Id;
    ULONG  Generation;
    HANDLE hSection;
    BYTE  *View;
    ULONG  LastSeenFrame;
    BOOL   Used;
} DWM_SURFACE;
#define DWM_VIEW_CACHE_SIZE (DWM_MAX_WINDOWS * 2)
static DWM_SURFACE g_views[DWM_VIEW_CACHE_SIZE];
static ULONG g_frameSeq;

static void
DwmDropView(DWM_SURFACE *v)
{
    if (v->View)     UnmapViewOfFile(v->View);
    if (v->hSection) CloseHandle(v->hSection);
    RtlZeroMemory(v, sizeof(*v));
}

const BYTE *
DwmGetSurfaceView(const DWM_WIN *w)
{
    DWM_SURFACE *slot = NULL;
    DWM_SURFACE *sameIdOldest = NULL;
    DWM_OPEN_SURFACE req;
    ULONG i;

    if (w->BaseGlobalShare != 0)
        return DwmDxGetRedirectionSnapshot(w);

    for (i = 0; i < DWM_VIEW_CACHE_SIZE; i++)
    {
        if (g_views[i].Used && g_views[i].Id == w->SurfaceId &&
            g_views[i].Generation == w->Generation)
        {
            slot = &g_views[i];
            break;
        }
        if (!g_views[i].Used && slot == NULL)
            slot = &g_views[i];
        else if (g_views[i].Used && g_views[i].Id == w->SurfaceId &&
                 (sameIdOldest == NULL ||
                  g_views[i].LastSeenFrame < sameIdOldest->LastSeenFrame))
            sameIdOldest = &g_views[i];
    }
    if (slot != NULL && slot->Used)
    {
        slot->LastSeenFrame = g_frameSeq;
        return slot->View;
    }

    if (slot == NULL)
        slot = sameIdOldest;
    if (slot == NULL)
        return NULL;
    if (slot->Used)
        DwmDropView(slot);

    req.SurfaceId = w->SurfaceId;
    req.Generation = w->Generation;
    req.hSection = NULL;
    if ((LONG)NtUserCallOneParam((DWORD_PTR)&req, DWM_ROUTINE_OPENSURFACE) < 0 ||
        req.hSection == NULL)
        return NULL;

    slot->View = (BYTE *)MapViewOfFile(req.hSection, FILE_MAP_READ, 0, 0, 0);
    if (slot->View == NULL)
    {
        CloseHandle(req.hSection);
        return NULL;
    }
    slot->hSection = req.hSection;
    slot->Id = w->SurfaceId;
    slot->Generation = w->Generation;
    slot->LastSeenFrame = g_frameSeq;
    slot->Used = TRUE;
    return slot->View;
}

static void
DwmSweepViews(void)
{
    ULONG i;
    for (i = 0; i < DWM_VIEW_CACHE_SIZE; i++)
    {
        if (g_views[i].Used && (g_frameSeq - g_views[i].LastSeenFrame) > 256)
            DwmDropView(&g_views[i]);
    }
}

#define DWM_SHADOW_WIDE_EXTENT_96       24
#define DWM_SHADOW_TOP_MARGIN_96        12
#define DWM_SHADOW_BOTTOM_MARGIN_96     32
#define DWM_SHADOW_ACTIVE_OFFSET_NUMERATOR_96   32
#define DWM_SHADOW_INACTIVE_OFFSET_NUMERATOR_96 18
#define DWM_SHADOW_OFFSET_DENOMINATOR_96        3
#define DWM_SHADOW_ACTIVE_WIDE_OPACITY  280
#define DWM_SHADOW_ACTIVE_TIGHT_OPACITY 220
#define DWM_SHADOW_INACTIVE_WIDE_OPACITY 190
#define DWM_SHADOW_INACTIVE_TIGHT_OPACITY 150
#define DWM_SHADOW_DARK_ACTIVE_WIDE_OPACITY 560
#define DWM_SHADOW_DARK_ACTIVE_TIGHT_OPACITY 550
#define DWM_SHADOW_DARK_INACTIVE_OPACITY 370
#define DWM_SHADOW_WEIGHT_SCALE         1048576.0

typedef struct _DWM_SHADOW_KERNEL
{
    LONG Support;
    ULONGLONG Total;
    ULONGLONG *Prefix;
} DWM_SHADOW_KERNEL;

static LONG g_shadowDpi;
static LONG g_shadowMarginLeft;
static LONG g_shadowMarginTop;
static LONG g_shadowMarginRight;
static LONG g_shadowMarginBottom;
static LONG g_shadowActiveOffset;
static LONG g_shadowInactiveOffset;
static DWM_SHADOW_KERNEL g_shadowWide;
static DWM_SHADOW_KERNEL g_shadowActiveTight;
static DWM_SHADOW_KERNEL g_shadowInactiveTight;
static ULONG *g_shadowCoverWide;
static ULONG *g_shadowCoverTight;
static LONG g_shadowCoverWidth;
static ULONG g_prevAnimFlags[DWM_MAX_WINDOWS];
static LONG g_prevX[DWM_MAX_WINDOWS], g_prevY[DWM_MAX_WINDOWS];
static LONG g_prevCx[DWM_MAX_WINDOWS], g_prevCy[DWM_MAX_WINDOWS];
static ULONG g_prevDiagId[DWM_MAX_WINDOWS];
static ULONG g_prevScrollDiagId[DWM_MAX_WINDOWS];
static ULONG g_prevScrollFlags[DWM_MAX_WINDOWS];
static LONG g_prevScrollClientX[DWM_MAX_WINDOWS], g_prevScrollClientY[DWM_MAX_WINDOWS];
static LONG g_prevScrollClientCx[DWM_MAX_WINDOWS], g_prevScrollClientCy[DWM_MAX_WINDOWS];
static ULONG g_prevScrollbarWidth[DWM_MAX_WINDOWS], g_prevScrollbarHeight[DWM_MAX_WINDOWS];
static ULONGLONG g_prevScrollBaseUpdateId[DWM_MAX_WINDOWS];
static ULONG g_gripDiagSeq = 0;
static ULONG g_scrollAreaDiagSeq = 0;
static ULONG g_scrollPixelDiagSeq = 0;

static BOOL
DwmEnsureShadowCoverage(LONG Width)
{
    ULONG *Wide, *Tight;
    SIZE_T Bytes;

    if (Width <= 0 || (SIZE_T)Width > (SIZE_T)-1 / sizeof(ULONG))
        return FALSE;
    if (g_shadowCoverWide != NULL && g_shadowCoverTight != NULL &&
        g_shadowCoverWidth == Width)
        return TRUE;

    Bytes = (SIZE_T)Width * sizeof(ULONG);
    Wide = VirtualAlloc(NULL, Bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (Wide == NULL)
        return FALSE;
    Tight = VirtualAlloc(NULL, Bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (Tight == NULL)
    {
        VirtualFree(Wide, 0, MEM_RELEASE);
        return FALSE;
    }

    if (g_shadowCoverWide != NULL)
        VirtualFree(g_shadowCoverWide, 0, MEM_RELEASE);
    if (g_shadowCoverTight != NULL)
        VirtualFree(g_shadowCoverTight, 0, MEM_RELEASE);
    g_shadowCoverWide = Wide;
    g_shadowCoverTight = Tight;
    g_shadowCoverWidth = Width;
    return TRUE;
}

static void
DwmShadowFreeKernel(DWM_SHADOW_KERNEL *Kernel)
{
    if (Kernel->Prefix != NULL)
        VirtualFree(Kernel->Prefix, 0, MEM_RELEASE);
    RtlZeroMemory(Kernel, sizeof(*Kernel));
}

static BOOL
DwmShadowBuildKernel(DWM_SHADOW_KERNEL *Kernel, LONG Support, double Sigma)
{
    SIZE_T Count, Bytes;
    LONG Distance;

    RtlZeroMemory(Kernel, sizeof(*Kernel));
    if (Support <= 0 || Support > 4096 || Sigma <= 0.0)
        return FALSE;

    Count = (SIZE_T)Support * 2 + 1;
    if (Count > (((SIZE_T)-1) / sizeof(*Kernel->Prefix)) - 1)
        return FALSE;
    Bytes = (Count + 1) * sizeof(*Kernel->Prefix);
    Kernel->Prefix = (ULONGLONG *)VirtualAlloc(NULL, Bytes,
                                               MEM_COMMIT | MEM_RESERVE,
                                               PAGE_READWRITE);
    if (Kernel->Prefix == NULL)
        return FALSE;

    Kernel->Support = Support;
    Kernel->Prefix[0] = 0;
    for (Distance = -Support; Distance <= Support; ++Distance)
    {
        double Position = (double)Distance / Sigma;
        ULONGLONG Weight = (ULONGLONG)(exp(-0.5 * Position * Position) *
                                          DWM_SHADOW_WEIGHT_SCALE + 0.5);
        SIZE_T Index = (SIZE_T)(Distance + Support);

        Kernel->Prefix[Index + 1] = Kernel->Prefix[Index] + Weight;
    }
    Kernel->Total = Kernel->Prefix[Count];
    if (Kernel->Total == 0)
    {
        DwmShadowFreeKernel(Kernel);
        return FALSE;
    }
    return TRUE;
}

static BOOL
DwmShadowInit(HDC hdcScreen)
{
    LONG dpi = GetDeviceCaps(hdcScreen, LOGPIXELSX);
    LONG wideExtent, support;
    double wideSigma, activeTightSigma, inactiveTightSigma;
    DWM_SHADOW_KERNEL Wide, ActiveTight, InactiveTight;

    if (dpi <= 0)
        dpi = 96;
    if (g_shadowWide.Prefix != NULL &&
        g_shadowActiveTight.Prefix != NULL &&
        g_shadowInactiveTight.Prefix != NULL &&
        g_shadowDpi == dpi)
        return TRUE;

    wideExtent = MulDiv(DWM_SHADOW_WIDE_EXTENT_96, dpi, 96);
    support = MulDiv(DWM_SHADOW_BOTTOM_MARGIN_96, dpi, 96);
    if (wideExtent < 3)
        wideExtent = 3;
    if (support < wideExtent)
        support = wideExtent;

    wideSigma = (double)wideExtent / 3.0;
    activeTightSigma = (double)wideExtent * 2.0 / 9.0;
    inactiveTightSigma = (double)wideExtent / 9.0;
    if (!DwmShadowBuildKernel(&Wide, support, wideSigma))
        return FALSE;
    if (!DwmShadowBuildKernel(&ActiveTight, support, activeTightSigma))
    {
        DwmShadowFreeKernel(&Wide);
        return FALSE;
    }
    if (!DwmShadowBuildKernel(&InactiveTight, support, inactiveTightSigma))
    {
        DwmShadowFreeKernel(&Wide);
        DwmShadowFreeKernel(&ActiveTight);
        return FALSE;
    }

    DwmShadowFreeKernel(&g_shadowWide);
    DwmShadowFreeKernel(&g_shadowActiveTight);
    DwmShadowFreeKernel(&g_shadowInactiveTight);
    g_shadowWide = Wide;
    g_shadowActiveTight = ActiveTight;
    g_shadowInactiveTight = InactiveTight;
    g_shadowDpi = dpi;
    g_shadowMarginLeft = wideExtent;
    g_shadowMarginTop = MulDiv(DWM_SHADOW_TOP_MARGIN_96, dpi, 96);
    g_shadowMarginRight = wideExtent;
    g_shadowMarginBottom = support;
    g_shadowActiveOffset = MulDiv(
        DWM_SHADOW_ACTIVE_OFFSET_NUMERATOR_96, dpi,
        96 * DWM_SHADOW_OFFSET_DENOMINATOR_96);
    g_shadowInactiveOffset = MulDiv(
        DWM_SHADOW_INACTIVE_OFFSET_NUMERATOR_96, dpi,
        96 * DWM_SHADOW_OFFSET_DENOMINATOR_96);
    return TRUE;
}

static ULONG
DwmShadowCoverage(const DWM_SHADOW_KERNEL *Kernel,
                  LONGLONG Position, LONG Length)
{
    LONGLONG Low, High;
    SIZE_T LowIndex, HighIndex;
    ULONGLONG Sum;

    Low = Position - (LONGLONG)Length + 1;
    High = Position;
    if (Low < -Kernel->Support)
        Low = -Kernel->Support;
    if (High > Kernel->Support)
        High = Kernel->Support;
    if (Low > High)
        return 0;

    LowIndex = (SIZE_T)(Low + Kernel->Support);
    HighIndex = (SIZE_T)(High + Kernel->Support + 1);
    Sum = Kernel->Prefix[HighIndex] - Kernel->Prefix[LowIndex];
    return (ULONG)((Sum * 65535u + Kernel->Total / 2) / Kernel->Total);
}

static ULONG *g_blurSource;
static ULONG *g_blurTemp;
static ULONG *g_blurPass;
static SIZE_T g_blurPixelCount;
static ULONG *g_blurLine;
static SIZE_T g_blurLineCount;
static BYTE g_noiseTile[64 * 64];
static BOOL g_noiseReady;

#define DWM_BLUR_RADIUS_96          10
#define DWM_BLUR_RADIUS_MAX         48
#define DWM_BLUR_PASSES             3

static BOOL
DwmEnsureBlurBuffers(LONG Width, LONG Height)
{
    ULONG *Source, *Temp, *Pass, *Line;
    SIZE_T PixelCount, Bytes, LineCount;

    if (Width <= 0 || Height <= 0 ||
        (SIZE_T)Width > (SIZE_T)-1 / (SIZE_T)Height)
        return FALSE;
    /* All three convolution surfaces are half-resolution. */
    PixelCount = (((SIZE_T)Width + 1) / 2) * (((SIZE_T)Height + 1) / 2);
    if (PixelCount > (SIZE_T)-1 / sizeof(ULONG))
        return FALSE;
    LineCount = (SIZE_T)(Width > Height ? Width : Height) +
                2 * DWM_BLUR_RADIUS_MAX + 8;
    if (LineCount > (SIZE_T)-1 / (3 * sizeof(ULONG)))
        return FALSE;
    if (g_blurSource != NULL && g_blurTemp != NULL && g_blurPass != NULL &&
        g_blurLine != NULL && g_blurPixelCount == PixelCount &&
        g_blurLineCount == LineCount)
        return TRUE;

    Bytes = PixelCount * sizeof(ULONG);
    Source = VirtualAlloc(NULL, Bytes, MEM_COMMIT | MEM_RESERVE,
                          PAGE_READWRITE);
    Temp = VirtualAlloc(NULL, Bytes, MEM_COMMIT | MEM_RESERVE,
                        PAGE_READWRITE);
    Pass = VirtualAlloc(NULL, Bytes, MEM_COMMIT | MEM_RESERVE,
                        PAGE_READWRITE);
    /* The horizontal pass uses pixels; the vertical pass reuses this
     * scratch for three 32-bit channel sums per column. */
    Line = VirtualAlloc(NULL, LineCount * 3 * sizeof(ULONG),
                        MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (Source == NULL || Temp == NULL || Pass == NULL || Line == NULL)
    {
        if (Source) VirtualFree(Source, 0, MEM_RELEASE);
        if (Temp) VirtualFree(Temp, 0, MEM_RELEASE);
        if (Pass) VirtualFree(Pass, 0, MEM_RELEASE);
        if (Line) VirtualFree(Line, 0, MEM_RELEASE);
        return FALSE;
    }

    if (g_blurSource != NULL)
        VirtualFree(g_blurSource, 0, MEM_RELEASE);
    if (g_blurTemp != NULL)
        VirtualFree(g_blurTemp, 0, MEM_RELEASE);
    if (g_blurPass != NULL)
        VirtualFree(g_blurPass, 0, MEM_RELEASE);
    if (g_blurLine != NULL)
        VirtualFree(g_blurLine, 0, MEM_RELEASE);
    g_blurSource = Source;
    g_blurTemp = Temp;
    g_blurPass = Pass;
    g_blurLine = Line;
    g_blurPixelCount = PixelCount;
    g_blurLineCount = LineCount;
    return TRUE;
}

static void
DwmEnsureNoise(void)
{
    LONG x, y;

    if (g_noiseReady)
        return;
    for (y = 0; y < 64; ++y)
    {
        for (x = 0; x < 64; ++x)
        {
            ULONG Hash = (ULONG)x * 0x9E3779B1u ^ (ULONG)y * 0x85EBCA77u;

            Hash ^= Hash >> 15;
            Hash *= 0x2C1B3C6Du;
            Hash ^= Hash >> 12;
            g_noiseTile[y * 64 + x] =
                (BYTE)(Hash % (2u * DWM_MATERIAL_NOISE + 1u));
        }
    }
    g_noiseReady = TRUE;
}

static LONG
DwmClampCoordinate(LONG Value, LONG Limit)
{
    if (Value < 0)
        return 0;
    if (Value >= Limit)
        return Limit - 1;
    return Value;
}

static ULONGLONG
DwmPackPixel(ULONG Pixel)
{
    return ((ULONGLONG)((Pixel >> 16) & 0xffu) << 40) |
           ((ULONGLONG)((Pixel >> 8) & 0xffu) << 20) |
           (ULONGLONG)(Pixel & 0xffu);
}

static ULONG
DwmUnpackAverage(ULONGLONG Sum, ULONGLONG Reciprocal)
{
    ULONG Red = (ULONG)((((Sum >> 40) & 0xfffffu) * Reciprocal) >> 24);
    ULONG Green = (ULONG)((((Sum >> 20) & 0xfffffu) * Reciprocal) >> 24);
    ULONG Blue = (ULONG)(((Sum & 0xfffffu) * Reciprocal) >> 24);

    return 0xff000000u | (Red << 16) | (Green << 8) | Blue;
}

static ULONG
DwmMaterialFinish(ULONG Pixel, LONG x, LONG y)
{
    LONG Red = (LONG)((Pixel >> 16) & 0xffu);
    LONG Green = (LONG)((Pixel >> 8) & 0xffu);
    LONG Blue = (LONG)(Pixel & 0xffu);
    LONG Luma = (Red * 77 + Green * 151 + Blue * 28) >> 8;
    LONG Noise = (LONG)g_noiseTile[((y & 63) << 6) | (x & 63)] -
                 DWM_MATERIAL_NOISE;

    Red = Luma + (Red - Luma) * (100 + DWM_MATERIAL_SATURATION) / 100 + Noise;
    Green = Luma + (Green - Luma) * (100 + DWM_MATERIAL_SATURATION) / 100 + Noise;
    Blue = Luma + (Blue - Luma) * (100 + DWM_MATERIAL_SATURATION) / 100 + Noise;
    if (Red < 0) Red = 0; else if (Red > 255) Red = 255;
    if (Green < 0) Green = 0; else if (Green > 255) Green = 255;
    if (Blue < 0) Blue = 0; else if (Blue > 255) Blue = 255;
    return 0xff000000u | ((ULONG)Red << 16) | ((ULONG)Green << 8) | (ULONG)Blue;
}

static void
DwmDownsampleHalf(const ULONG *Composition, LONG Width, LONG Height,
                  ULONG * __restrict Half, LONG HalfWidth,
                  LONG Left, LONG Top, LONG Right, LONG Bottom)
{
    LONG hx, hy;
    LONG InteriorRight = Right < Width / 2 ? Right : Width / 2;

    for (hy = Top; hy < Bottom; ++hy)
    {
        LONG y0 = hy * 2, y1 = (y0 + 1 < Height) ? y0 + 1 : y0;
        const ULONG *Row0 = Composition + (SIZE_T)y0 * Width;
        const ULONG *Row1 = Composition + (SIZE_T)y1 * Width;
        ULONG *Out = Half + (SIZE_T)hy * HalfWidth;

        for (hx = Left; hx < InteriorRight; ++hx)
        {
            LONG x0 = hx * 2, x1 = x0 + 1;
            ULONG p0 = Row0[x0], p1 = Row0[x1], p2 = Row1[x0], p3 = Row1[x1];
            ULONG rb = (p0 & 0xff00ffu) + (p1 & 0xff00ffu) +
                       (p2 & 0xff00ffu) + (p3 & 0xff00ffu);
            ULONG g = (p0 & 0xff00u) + (p1 & 0xff00u) +
                      (p2 & 0xff00u) + (p3 & 0xff00u);

            Out[hx] = 0xff000000u | ((rb >> 2) & 0xff00ffu) | ((g >> 2) & 0xff00u);
        }
        /* Only an odd-width last column needs a replicated neighbour.
         * Keeping it outside the interior loop permits paired vector loads. */
        if (hx < Right)
        {
            ULONG p0 = Row0[hx * 2], p1 = Row1[hx * 2];
            ULONG rb = (p0 & 0xff00ffu) + (p1 & 0xff00ffu);
            ULONG g = (p0 & 0xff00u) + (p1 & 0xff00u);
            Out[hx] = 0xff000000u | ((rb >> 1) & 0xff00ffu) | ((g >> 1) & 0xff00u);
        }
    }
}

static void
DwmBoxBlurPass(const ULONG *Source, ULONG *Dest, LONG Width, LONG Height,
               LONG Left, LONG Top, LONG Right, LONG Bottom, LONG Radius)
{
    const ULONG Divisor = (ULONG)Radius * 2u + 1u;
    const ULONGLONG Reciprocal = (0x1000000ull + Divisor - 1u) / Divisor;
    ULONG *Line = g_blurLine;
    LONG SampleTop, SampleBottom, x, y, i, Span;

    if (Right <= Left || Bottom <= Top || Radius <= 0)
        return;
    SampleTop = Top - Radius;
    if (SampleTop < 0)
        SampleTop = 0;
    SampleBottom = Bottom + Radius;
    if (SampleBottom > Height)
        SampleBottom = Height;

    Span = Right - Left + 2 * Radius + 1;
    for (y = SampleTop; y < SampleBottom; ++y)
    {
        const ULONG *Row = Source + (SIZE_T)y * Width;
        ULONG *Out = g_blurTemp + (SIZE_T)y * Width;
        ULONGLONG Sum = 0;

        for (i = 0; i < Span; ++i)
            Line[i] = Row[DwmClampCoordinate(Left - Radius + i, Width)];
        for (i = 0; i <= 2 * Radius; ++i)
            Sum += DwmPackPixel(Line[i]);
        for (x = Left; x < Right; ++x)
        {
            Out[x] = DwmUnpackAverage(Sum, Reciprocal);
            Sum += DwmPackPixel(Line[x - Left + 2 * Radius + 1]);
            Sum -= DwmPackPixel(Line[x - Left]);
        }
    }

    /* Separate channel sums keep the vertical pass contiguous and permit
     * four 32-bit channels to be averaged together by the compiler. Each
     * sum is at most Divisor*255; multiplying by ceil(2^24/Divisor) fits in
     * 32 bits for every supported radius and preserves the original floor. */
    {
        ULONG * __restrict Red = Line;
        ULONG * __restrict Green = Line + (Right - Left);
        ULONG * __restrict Blue = Line + 2 * (Right - Left);
        ULONG Factor = (ULONG)Reciprocal;

        for (x = Left; x < Right; ++x)
            Red[x - Left] = Green[x - Left] = Blue[x - Left] = 0;
        for (i = -Radius; i <= Radius; ++i)
        {
            const ULONG *Row = g_blurTemp +
                (SIZE_T)DwmClampCoordinate(Top + i, Height) * Width;
            for (x = Left; x < Right; ++x)
            {
                ULONG Pixel = Row[x];
                Red[x - Left] += (Pixel >> 16) & 255;
                Green[x - Left] += (Pixel >> 8) & 255;
                Blue[x - Left] += Pixel & 255;
            }
        }
        for (y = Top; y < Bottom; ++y)
        {
            ULONG * __restrict Out = Dest + (SIZE_T)y * Width;
            const ULONG *Entering = g_blurTemp +
                (SIZE_T)DwmClampCoordinate(y + Radius + 1, Height) * Width;
            const ULONG *Leaving = g_blurTemp +
                (SIZE_T)DwmClampCoordinate(y - Radius, Height) * Width;

            for (x = Left; x < Right; ++x)
            {
                Out[x] = 0xff000000u |
                         ((Red[x - Left] * Factor) >> 24 << 16) |
                         ((Green[x - Left] * Factor) >> 24 << 8) |
                         ((Blue[x - Left] * Factor) >> 24);
            }
            if (y + 1 < Bottom)
            {
                for (x = Left; x < Right; ++x)
                {
                    ULONG In = Entering[x], Old = Leaving[x];
                    Red[x - Left] += ((In >> 16) & 255) - ((Old >> 16) & 255);
                    Green[x - Left] += ((In >> 8) & 255) - ((Old >> 8) & 255);
                    Blue[x - Left] += (In & 255) - (Old & 255);
                }
            }
        }
    }
}


/* A channel-minus-luma difference is in [-255,255]. In that domain this
 * 16-bit reciprocal gives exactly the scalar /100, including truncation
 * toward zero, while keeping the multiply in 32-bit SIMD lanes. */
static LONG
DwmSaturateDelta(LONG Delta)
{
    const ULONG Factor = (65536u * (100u + DWM_MATERIAL_SATURATION) + 99u) / 100u;
    ULONG Magnitude = Delta < 0 ? (ULONG)-Delta : (ULONG)Delta;
    LONG Value = (LONG)((Magnitude * Factor) >> 16);
    return Delta < 0 ? -Value : Value;
}

static void
DwmMaterialFinishRow(ULONG * __restrict Row, LONG Left, LONG Right, LONG y)
{
    while (Left < Right)
    {
        LONG Count = 64 - (Left & 63), i;
        const BYTE * __restrict Noise = g_noiseTile + ((y & 63) << 6) + (Left & 63);
        ULONG * __restrict Out = Row + Left;
        if (Count > Right - Left) Count = Right - Left;
        /* Contiguous noise loads let the compiler process several pixels
         * together, without a wraparound lookup in each SIMD lane. */
        for (i = 0; i < Count; ++i)
        {
            ULONG Pixel = Out[i];
            LONG Red = (Pixel >> 16) & 255, Green = (Pixel >> 8) & 255;
            LONG Blue = Pixel & 255;
            LONG Luma = (Red * 77 + Green * 151 + Blue * 28) >> 8;
            LONG Grain = (LONG)Noise[i] - DWM_MATERIAL_NOISE;
            Red = Luma + DwmSaturateDelta(Red - Luma) + Grain;
            Green = Luma + DwmSaturateDelta(Green - Luma) + Grain;
            Blue = Luma + DwmSaturateDelta(Blue - Luma) + Grain;
            if (Red < 0) Red = 0; else if (Red > 255) Red = 255;
            if (Green < 0) Green = 0; else if (Green > 255) Green = 255;
            if (Blue < 0) Blue = 0; else if (Blue > 255) Blue = 255;
            Out[i] = 0xff000000u | ((ULONG)Red << 16) | ((ULONG)Green << 8) | (ULONG)Blue;
        }
        Left += Count;
    }
}

static void
DwmBlurUpsample(const ULONG *Half, LONG HalfWidth, LONG HalfHeight,
                ULONG *Composition, LONG Width,
                LONG Left, LONG Top, LONG Right, LONG Bottom, ULONG Alpha)
{
    LONG x, y;

    for (y = Top; y < Bottom; ++y)
    {
        LONG qy = 2 * y - 1;
        LONG hy0 = qy >> 2, fy = qy & 3, hy1;
        const ULONG *Row0, *Row1;
        ULONG *Out = Composition + (SIZE_T)y * Width;

        if (hy0 < 0) hy0 = 0;
        if (hy0 > HalfHeight - 1) hy0 = HalfHeight - 1;
        hy1 = (hy0 + 1 < HalfHeight) ? hy0 + 1 : hy0;
        Row0 = Half + (SIZE_T)hy0 * HalfWidth;
        Row1 = Half + (SIZE_T)hy1 * HalfWidth;
        for (x = Left; x < Right; ++x)
        {
            /* Adjacent interior pixels share the same four samples. Keep
             * the unrounded vertical sums until the final /16, so both
             * outputs are identical to the original bilinear weights. */
            if (Alpha == 255 && x > 0 && (x & 1) && x + 1 < Right &&
                x / 2 + 1 < HalfWidth)
            {
                LONG hx = x / 2;
                ULONG p00 = Row0[hx], p10 = Row0[hx + 1];
                ULONG p01 = Row1[hx], p11 = Row1[hx + 1];
                ULONG rb0 = (p00 & 0xff00ffu) * (4 - fy) + (p01 & 0xff00ffu) * fy;
                ULONG rb1 = (p10 & 0xff00ffu) * (4 - fy) + (p11 & 0xff00ffu) * fy;
                ULONG g0 = (p00 & 0xff00u) * (4 - fy) + (p01 & 0xff00u) * fy;
                ULONG g1 = (p10 & 0xff00u) * (4 - fy) + (p11 & 0xff00u) * fy;
                ULONG First = (((rb0 * 3 + rb1) >> 4) & 0xff00ffu) |
                              (((g0 * 3 + g1) >> 4) & 0xff00u);
                ULONG Second = (((rb0 + rb1 * 3) >> 4) & 0xff00ffu) |
                               (((g0 + g1 * 3) >> 4) & 0xff00u);
                Out[x] = First;
                Out[x + 1] = Second;
                ++x;
                continue;
            }
            LONG qx = 2 * x - 1;
            LONG hx0 = qx >> 2, fx = qx & 3, hx1;
            ULONG w00, w10, w01, w11, p00, p10, p01, p11, rb, g, Blurred;

            if (hx0 < 0) hx0 = 0;
            if (hx0 > HalfWidth - 1) hx0 = HalfWidth - 1;
            hx1 = (hx0 + 1 < HalfWidth) ? hx0 + 1 : hx0;
            w11 = (ULONG)(fx * fy);
            w10 = (ULONG)(fx * (4 - fy));
            w01 = (ULONG)((4 - fx) * fy);
            w00 = 16u - w11 - w10 - w01;
            p00 = Row0[hx0]; p10 = Row0[hx1]; p01 = Row1[hx0]; p11 = Row1[hx1];
            rb = (p00 & 0xff00ffu) * w00 + (p10 & 0xff00ffu) * w10 +
                 (p01 & 0xff00ffu) * w01 + (p11 & 0xff00ffu) * w11;
            g = (p00 & 0xff00u) * w00 + (p10 & 0xff00u) * w10 +
                (p01 & 0xff00u) * w01 + (p11 & 0xff00u) * w11;
            Blurred = ((rb >> 4) & 0xff00ffu) | ((g >> 4) & 0xff00u);
            Blurred = DwmMaterialFinish(Blurred, x, y);
            if (Alpha < 255)
            {
                ULONG Base = Out[x];
                ULONG Inverse = 255u - Alpha;

                Blurred =
                    0xff000000u |
                    ((((Blurred >> 16) & 0xffu) * Alpha +
                      ((Base >> 16) & 0xffu) * Inverse) / 255u << 16) |
                    ((((Blurred >> 8) & 0xffu) * Alpha +
                      ((Base >> 8) & 0xffu) * Inverse) / 255u << 8) |
                    (((Blurred & 0xffu) * Alpha +
                      (Base & 0xffu) * Inverse) / 255u);
            }
            Out[x] = Blurred;
        }
        if (Alpha == 255) DwmMaterialFinishRow(Out, Left, Right, y);
    }
}

static LONG
DwmScaledBlurRadius(LONG Radius96)
{
    LONG Radius = MulDiv(Radius96,
                         g_shadowDpi > 0 ? g_shadowDpi : 96, 96);

    if (Radius < 1)
        Radius = 1;
    if (Radius > DWM_BLUR_RADIUS_MAX)
        Radius = DWM_BLUR_RADIUS_MAX;
    return Radius;
}

static LONG
DwmBlurRadius(void)
{
    return DwmScaledBlurRadius(DWM_BLUR_RADIUS_96);
}

static LONG
DwmMaterialBlurRadius(void)
{
    return DwmScaledBlurRadius(DWM_MATERIAL_BLUR_RADIUS_96);
}

/* Adds a buffer-relative rectangle, clipped to the buffer, to the damage
 * bounds and to the list of separately repaired parts. */
static void
DwmUnionDamage(LONG *Left, LONG *Top, LONG *Right, LONG *Bottom,
               RECT *Parts, ULONG *PartCount,
               LONGLONG L, LONGLONG T, LONGLONG R, LONGLONG B)
{
    L = max(L, 0); T = max(T, 0);
    R = min(R, (LONGLONG)g_W); B = min(B, (LONGLONG)g_H);
    if (R <= L || B <= T)
        return;
    *Left = min(*Left, (LONG)L);
    *Top = min(*Top, (LONG)T);
    *Right = max(*Right, (LONG)R);
    *Bottom = max(*Bottom, (LONG)B);
    SetRect(&Parts[(*PartCount)++], (LONG)L, (LONG)T, (LONG)R, (LONG)B);
}

static BOOL
DwmClipBlurRect(const RECTL *Rectangle, LONG WindowX, LONG WindowY,
                const DWM_WIN *Window,
                LONG ClipLeft, LONG ClipTop, LONG ClipRight, LONG ClipBottom,
                LONG Width, LONG Height, RECTL *Out)
{
    LONG Left = WindowX + Rectangle->left;
    LONG Top = WindowY + Rectangle->top;
    LONG Right = WindowX + Rectangle->right;
    LONG Bottom = WindowY + Rectangle->bottom;
    LONG WindowRight = WindowX + Window->cx;
    LONG WindowBottom = WindowY + Window->cy;

    if (Left < WindowX) Left = WindowX;
    if (Top < WindowY) Top = WindowY;
    if (Right > WindowRight) Right = WindowRight;
    if (Bottom > WindowBottom) Bottom = WindowBottom;
    if (Left < ClipLeft) Left = ClipLeft;
    if (Top < ClipTop) Top = ClipTop;
    if (Right > ClipRight) Right = ClipRight;
    if (Bottom > ClipBottom) Bottom = ClipBottom;
    if (Left < 0) Left = 0;
    if (Top < 0) Top = 0;
    if (Right > Width) Right = Width;
    if (Bottom > Height) Bottom = Height;
    if (Right <= Left || Bottom <= Top)
        return FALSE;
    Out->left = Left;
    Out->top = Top;
    Out->right = Right;
    Out->bottom = Bottom;
    return TRUE;
}

/*
 * Which blur path won on this machine: negative while still measuring, 0 for
 * software, positive for hardware. Small taskbar strips and large window
 * backdrops have separate decisions because GPU setup and transfer costs do
 * not scale like the software filter.
 */
#define DWM_BLUR_CALIBRATION_SAMPLES 12
#define DWM_BLUR_LARGE_PIXELS 65536
static int g_blurUseGpu = -1;
static int g_blurLargeUseGpu = -1;
static ULONG g_blurCalibrationFrames;
static ULONG g_blurLargeCalibrationFrames;
static ULONGLONG g_blurGpuTicks, g_blurGpuPixels;
static ULONGLONG g_blurCpuTicks, g_blurCpuPixels;
static ULONGLONG g_blurLargeGpuTicks, g_blurLargeGpuPixels;
static ULONGLONG g_blurLargeCpuTicks, g_blurLargeCpuPixels;
static ULONG g_blurGpuDeclines;
static ULONG g_blurLargeGpuDeclines;
static BOOL g_blurGpuWarmed;

/* The software cascade, factored out so both callers run the same code. */
static const ULONG *
DwmBlurSoftwarePasses(LONG hL, LONG hT, LONG hR, LONG hB,
                      LONG HalfWidth, LONG HalfHeight, LONG HalfRadius)
{
    const ULONG *Result = g_blurSource;
    LONG Pass;

    for (Pass = DWM_BLUR_PASSES - 1; Pass >= 0; --Pass)
    {
        LONG Grow = HalfRadius * Pass;
        LONG Left = hL - Grow, Top = hT - Grow;
        LONG Right = hR + Grow, Bottom = hB + Grow;
        ULONG *Dest = (Result == g_blurSource) ? g_blurPass : g_blurSource;

        if (Left < 0) Left = 0;
        if (Top < 0) Top = 0;
        if (Right > HalfWidth) Right = HalfWidth;
        if (Bottom > HalfHeight) Bottom = HalfHeight;
        DwmBoxBlurPass(Result, Dest, HalfWidth, HalfHeight,
                       Left, Top, Right, Bottom, HalfRadius);
        Result = Dest;
    }
    return Result;
}

static RECTL
DwmBlurHalfBounds(const RECTL *Rect, LONG Grow, LONG Width, LONG Height)
{
    /* Bilinear upsampling reads the neighbour on either side of the output
     * interval. Include it before adding the convolution's dependency halo. */
    RECTL Half = {Rect->left / 2 - 1 - Grow,
                  Rect->top / 2 - 1 - Grow,
                  (Rect->right + 1) / 2 + 1 + Grow,
                  (Rect->bottom + 1) / 2 + 1 + Grow};

    if (Half.left < 0) Half.left = 0;
    if (Half.top < 0) Half.top = 0;
    if (Half.right > Width) Half.right = Width;
    if (Half.bottom > Height) Half.bottom = Height;
    return Half;
}

static const ULONG *
DwmBlurSoftwareRegions(const ULONG *Composition, LONG Width, LONG Height,
                        const RECTL *Regions, ULONG Count, LONG HalfRadius)
{
    LONG HalfWidth = (Width + 1) / 2, HalfHeight = (Height + 1) / 2;
    const ULONG *Result = g_blurSource;
    LONG Pass;
    ULONG Index;

    /* Snapshot every input before filtering. Processing one strip all the
     * way through upsampling first would blur its neighbours a second time. */
    for (Index = 0; Index < Count; ++Index)
    {
        RECTL Half = DwmBlurHalfBounds(&Regions[Index],
                                       HalfRadius * DWM_BLUR_PASSES,
                                       HalfWidth, HalfHeight);
        DwmDownsampleHalf(Composition, Width, Height, g_blurSource, HalfWidth,
                          Half.left, Half.top, Half.right, Half.bottom);
    }
    for (Pass = DWM_BLUR_PASSES - 1; Pass >= 0; --Pass)
    {
        ULONG *Dest = (Result == g_blurSource) ? g_blurPass : g_blurSource;

        for (Index = 0; Index < Count; ++Index)
        {
            RECTL Half = DwmBlurHalfBounds(&Regions[Index], HalfRadius * Pass,
                                           HalfWidth, HalfHeight);
            DwmBoxBlurPass(Result, Dest, HalfWidth, HalfHeight,
                           Half.left, Half.top, Half.right, Half.bottom,
                           HalfRadius);
        }
        Result = Dest;
    }
    return Result;
}

/*
 * Accumulates one timing sample and, once both paths have been exercised
 * enough, latches the faster.  Comparing time per pixel rather than per frame
 * keeps regions of different sizes commensurable.
 */
static void
DwmBlurRecordSample(BOOL Gpu, BOOL Large, const RECT *Region, LONGLONG Ticks)
{
    ULONGLONG Pixels;
    int *UseGpu = Large ? &g_blurLargeUseGpu : &g_blurUseGpu;
    ULONG *Frames = Large ? &g_blurLargeCalibrationFrames :
                            &g_blurCalibrationFrames;
    ULONGLONG *GpuTicks = Large ? &g_blurLargeGpuTicks : &g_blurGpuTicks;
    ULONGLONG *GpuPixels = Large ? &g_blurLargeGpuPixels : &g_blurGpuPixels;
    ULONGLONG *CpuTicks = Large ? &g_blurLargeCpuTicks : &g_blurCpuTicks;
    ULONGLONG *CpuPixels = Large ? &g_blurLargeCpuPixels : &g_blurCpuPixels;

    if (Ticks < 0)
        return;
    Pixels = (ULONGLONG)(Region->right - Region->left) *
             (ULONGLONG)(Region->bottom - Region->top);
    if (Pixels == 0)
        return;

    if (Gpu)
    {
        *GpuTicks += (ULONGLONG)Ticks;
        *GpuPixels += Pixels;
    }
    else
    {
        *CpuTicks += (ULONGLONG)Ticks;
        *CpuPixels += Pixels;
    }
    ++*Frames;

    if (*Frames < DWM_BLUR_CALIBRATION_SAMPLES ||
        *GpuPixels == 0 || *CpuPixels == 0)
    {
        return;
    }

    /*
     * Cross-multiplied so the comparison stays in integers:
     *   gpuTicks/gpuPixels < cpuTicks/cpuPixels
     */
    if (*GpuTicks * *CpuPixels < *CpuTicks * *GpuPixels)
    {
        *UseGpu = 1;
        DwmDebugOutputA(Large ?
            "DWM: large blur path = GPU (measured faster)\n" :
            "DWM: small blur path = GPU (measured faster)\n");
    }
    else
    {
        *UseGpu = 0;
        DwmDebugOutputA(Large ?
            "DWM: large blur path = software (measured faster)\n" :
            "DWM: small blur path = software (measured faster)\n");
    }
}

static void
DwmApplyBlur(const ULONG *Input, ULONG *Composition, LONG Width, LONG Height,
             LONG ClipLeft, LONG ClipTop, LONG ClipRight, LONG ClipBottom,
             const DWM_WIN *Window, const RECTL *Rectangles, LONG Radius)
{
    RECTL Entire = {0, 0, Window->cx, Window->cy};
    RECTL Union = {0, 0, 0, 0}, Clipped;
    RECTL Regions[4];
    const RECTL *Rectangle;
    ULONG Index, Count, Alpha = 255;
    LONG HalfRadius, HalfWidth, HalfHeight, WindowX, WindowY;
    LONG hL, hT, hR, hB, Reach;
    const ULONG *Result = NULL;
    BOOL HaveUnion = FALSE;
    ULONG RegionCount = 0;
    LARGE_INTEGER BlurStart, BlurDown, BlurFilter, BlurEnd;

    if (!(Window->BlurFlags & DWM_BLUR_ENABLE) ||
        Window->cx <= 0 || Window->cy <= 0)
        return;
    if (Window->LayerFlags & DWM_LWA_ALPHA)
        Alpha = Window->Alpha;
    if (Alpha == 0)
        return;
    if (Window->BlurFlags & DWM_BLUR_REGION_ENTIRE_WINDOW)
    {
        Rectangle = &Entire;
        Count = 1;
    }
    else
    {
        Rectangle = Rectangles;
        Count = Window->BlurRectCount;
        if (Rectangle == NULL || Count == 0)
            return;
    }
    if (!DwmEnsureBlurBuffers(Width, Height))
        return;
    DwmEnsureNoise();

    HalfRadius = (Radius + 1) / 2;
    if (HalfRadius < 1)
        HalfRadius = 1;
    HalfWidth = (Width + 1) / 2;
    HalfHeight = (Height + 1) / 2;
    WindowX = Window->x - g_originX;
    WindowY = Window->y - g_originY;

    for (Index = 0; Index < Count; ++Index)
    {
        if (!DwmClipBlurRect(&Rectangle[Index], WindowX, WindowY, Window,
                             ClipLeft, ClipTop, ClipRight, ClipBottom,
                             Width, Height, &Clipped))
            continue;
        if (RegionCount < ARRAYSIZE(Regions))
            Regions[RegionCount++] = Clipped;
        if (!HaveUnion)
        {
            Union = Clipped;
            HaveUnion = TRUE;
            continue;
        }
        if (Clipped.left < Union.left) Union.left = Clipped.left;
        if (Clipped.top < Union.top) Union.top = Clipped.top;
        if (Clipped.right > Union.right) Union.right = Clipped.right;
        if (Clipped.bottom > Union.bottom) Union.bottom = Clipped.bottom;
    }
    if (!HaveUnion)
        return;

    DwmStatCounter(&BlurStart);
    BlurDown = BlurStart;

    /* Non-client glass is four thin strips, not the opaque client between
     * them. Filter the strips separately when their halos cost less than the
     * bounding box. Keep the existing GPU calibration for dense regions. */
    if (Count <= ARRAYSIZE(Regions) && RegionCount > 1 &&
        (g_blurUseGpu == 0 || !DwmGpuIsActive()))
    {
        ULONGLONG SparsePixels = 0;
        RECTL Dense = DwmBlurHalfBounds(&Union,
                                        HalfRadius * DWM_BLUR_PASSES,
                                        HalfWidth, HalfHeight);

        for (Index = 0; Index < RegionCount; ++Index)
        {
            RECTL Half = DwmBlurHalfBounds(&Regions[Index],
                                           HalfRadius * DWM_BLUR_PASSES,
                                           HalfWidth, HalfHeight);
            SparsePixels += (ULONGLONG)(Half.right - Half.left) *
                            (Half.bottom - Half.top);
        }
        if (SparsePixels < (ULONGLONG)(Dense.right - Dense.left) *
                           (Dense.bottom - Dense.top))
        {
            Result = DwmBlurSoftwareRegions(Input, Width, Height,
                                             Regions, RegionCount, HalfRadius);
            goto Upsample;
        }
    }

    Clipped = DwmBlurHalfBounds(&Union, 0, HalfWidth, HalfHeight);
    hL = Clipped.left;
    hT = Clipped.top;
    hR = Clipped.right;
    hB = Clipped.bottom;
    Reach = HalfRadius * DWM_BLUR_PASSES + 2;
    DwmDownsampleHalf(Input, Width, Height, g_blurSource, HalfWidth,
                      (hL - Reach < 0) ? 0 : hL - Reach,
                      (hT - Reach < 0) ? 0 : hT - Reach,
                      (hR + Reach > HalfWidth) ? HalfWidth : hR + Reach,
                      (hB + Reach > HalfHeight) ? HalfHeight : hB + Reach);

    DwmStatCounter(&BlurDown);

    /*
     * The software passes below are a sliding-window box blur: O(1) work per
     * pixel per axis, roughly six integer operations, independent of radius.
     * That is already cheap, so a GPU is not automatically the faster choice
     * here -- the hardware path has to pay an upload and a readback per
     * frame, which on a small GPU with uncached memory can cost more than
     * the convolution it saves.
     *
     * Rather than assume either way, measure both on this machine: spend the
     * first frames alternating between the two, accumulate time per pixel,
     * then latch whichever actually won and use it from then on.  Both paths
     * produce a blur, so the alternation is not visible.  The software path
     * remains the fallback and is what runs whenever the hardware path is
     * absent, declines a region, or loses the comparison.
     */
    {
        LONG GpuLeft = hL - HalfRadius * DWM_BLUR_PASSES;
        LONG GpuTop = hT - HalfRadius * DWM_BLUR_PASSES;
        LONG GpuRight = hR + HalfRadius * DWM_BLUR_PASSES;
        LONG GpuBottom = hB + HalfRadius * DWM_BLUR_PASSES;
        RECT GpuRect;
        BOOL TryGpu;
        BOOL Large;
        int *UseGpu;
        ULONG *CalibrationFrames, *GpuDeclines;

        if (GpuLeft < 0) GpuLeft = 0;
        if (GpuTop < 0) GpuTop = 0;
        if (GpuRight > HalfWidth) GpuRight = HalfWidth;
        if (GpuBottom > HalfHeight) GpuBottom = HalfHeight;
        GpuRect.left = GpuLeft;
        GpuRect.top = GpuTop;
        GpuRect.right = GpuRight;
        GpuRect.bottom = GpuBottom;
        Large = (ULONGLONG)(GpuRight - GpuLeft) *
                (ULONGLONG)(GpuBottom - GpuTop) >= DWM_BLUR_LARGE_PIXELS;
        UseGpu = Large ? &g_blurLargeUseGpu : &g_blurUseGpu;
        CalibrationFrames = Large ? &g_blurLargeCalibrationFrames :
                                    &g_blurCalibrationFrames;
        GpuDeclines = Large ? &g_blurLargeGpuDeclines : &g_blurGpuDeclines;

        if (!DwmGpuIsActive())
            TryGpu = FALSE;
        else if (*UseGpu > 0)
            TryGpu = TRUE;
        else if (*UseGpu == 0)
            TryGpu = FALSE;
        else
            TryGpu = (*CalibrationFrames & 1) != 0;

        if (TryGpu)
        {
            LARGE_INTEGER Start, End;
            BOOL Blurred;

            QueryPerformanceCounter(&Start);
            /* Match the reach of the box cascade so both paths look alike. */
            Blurred = DwmGpuBlurRect(g_blurSource, HalfWidth, HalfHeight,
                                     &GpuRect,
                                     (ULONG)(HalfRadius * DWM_BLUR_PASSES));
            QueryPerformanceCounter(&End);
            if (Blurred)
            {
                if (*UseGpu < 0)
                {
                    /* The first hardware call allocates persistent VC4
                     * resources. Exclude that one-time cost from the path
                     * decision, then immediately retry a measured sample. */
                    if (!g_blurGpuWarmed)
                    {
                        g_blurGpuWarmed = TRUE;
                        DwmDebugOutputA(
                            "DWM: GPU blur warmup complete (sample ignored)\n");
                    }
                    else
                    {
                        DwmBlurRecordSample(TRUE, Large, &GpuRect,
                                            End.QuadPart - Start.QuadPart);
                    }
                }
                /* The hardware path blurs g_blurSource in place. */
                Result = g_blurSource;
                goto Upsample;
            }
            /*
             * Declined.  Every attempt still costs a context switch, and a
             * hardware path that never accepts a region would otherwise keep
             * the comparison open forever, since it contributes no samples.
             * Give up on it after a bounded number of refusals.
             */
            if (*UseGpu < 0 &&
                ++*GpuDeclines >= DWM_BLUR_CALIBRATION_SAMPLES)
            {
                *UseGpu = 0;
                DwmDebugOutputA(Large ?
                    "DWM: large blur path = software (hardware declined)\n" :
                    "DWM: small blur path = software (hardware declined)\n");
            }
        }

        if (*UseGpu < 0 && DwmGpuIsActive())
        {
            LARGE_INTEGER Start, End;

            QueryPerformanceCounter(&Start);
            Result = DwmBlurSoftwarePasses(hL, hT, hR, hB, HalfWidth,
                                           HalfHeight, HalfRadius);
            QueryPerformanceCounter(&End);
            DwmBlurRecordSample(FALSE, Large, &GpuRect,
                                End.QuadPart - Start.QuadPart);
            goto Upsample;
        }
    }

    Result = DwmBlurSoftwarePasses(hL, hT, hR, hB, HalfWidth, HalfHeight,
                                   HalfRadius);

Upsample:
    DwmStatCounter(&BlurFilter);

    for (Index = 0; Index < Count; ++Index)
    {
        if (!DwmClipBlurRect(&Rectangle[Index], WindowX, WindowY, Window,
                             ClipLeft, ClipTop, ClipRight, ClipBottom,
                             Width, Height, &Clipped))
            continue;
        DwmBlurUpsample(Result, HalfWidth, HalfHeight, Composition, Width,
                        Clipped.left, Clipped.top, Clipped.right,
                        Clipped.bottom, Alpha);
    }
    DwmStatCounter(&BlurEnd);
    if (g_frameStats)
    {
        g_statBlurDownTicks += BlurDown.QuadPart - BlurStart.QuadPart;
        g_statBlurFilterTicks += BlurFilter.QuadPart - BlurDown.QuadPart;
        g_statBlurUpTicks += BlurEnd.QuadPart - BlurFilter.QuadPart;
    }
}

static BOOL
DwmCaptureReads(const DWM_WIN *Windows, ULONG First, ULONG Last,
                LONGLONG Left, LONGLONG Top, LONGLONG Right, LONGLONG Bottom)
{
    LONG FilterReach = 2 * (((DwmBlurRadius() + 1) / 2) * DWM_BLUR_PASSES + 2);
    ULONG Index;

    for (Index = First; Index < Last; ++Index)
    {
        const DWM_WIN *Capture = &Windows[Index];
        LONGLONG X = (LONGLONG)Capture->x - g_originX;
        LONGLONG Y = (LONGLONG)Capture->y - g_originY;

        if (Capture->BackdropType == DWM_BACKDROP_TRANSIENT &&
            Capture->BackdropRegion != 0 &&
            !(Capture->BlurFlags & DWM_BLUR_DISABLE_FILTER) &&
            Left < X + Capture->cx + FilterReach &&
            Right > X - FilterReach &&
            Top < Y + Capture->cy + FilterReach &&
            Bottom > Y - FilterReach)
            return TRUE;
    }
    return FALSE;
}

static BOOL
DwmWindowIsOpaque(const DWM_WIN *Window)
{
    if (Window->cx <= 0 || Window->cy <= 0)
        return FALSE;
    if (Window->AnimFlags != 0)
        return FALSE;
    if (Window->LayerFlags & DWM_LWA_COLORKEY)
        return FALSE;
    if ((Window->LayerFlags & DWM_LWA_ALPHA) && Window->Alpha < 255)
        return FALSE;
    if (Window->LayerFlags & (DWM_WINDOW_PREMULTIPLIED_ALPHA |
                              DWM_WINDOW_FRAME_ALPHA |
                              DWM_WINDOW_THEMED_FRAME))
        return FALSE;
    if (Window->BlurFlags & DWM_BLUR_ENABLE)
        return FALSE;
    if (Window->BackdropType >= DWM_BACKDROP_MAIN &&
        Window->BackdropType <= DWM_BACKDROP_TABBED &&
        Window->BackdropRegion != 0)
        return FALSE;
    return TRUE;
}

static BOOL
DwmWindowIsHidden(const DWM_WIN *Windows, ULONG Count, ULONG Index,
                  LONG ClipLeft, LONG ClipTop, LONG ClipRight, LONG ClipBottom)
{
    const DWM_WIN *Window = &Windows[Index];
    LONGLONG Left = (LONGLONG)Window->x - g_originX;
    LONGLONG Top = (LONGLONG)Window->y - g_originY;
    LONGLONG Right = Left + Window->cx;
    LONGLONG Bottom = Top + Window->cy;
    ULONG Above;

    if (Window->AnimFlags != 0)
    {
        Left = (LONGLONG)Window->AnimX - g_originX;
        Top = (LONGLONG)Window->AnimY - g_originY;
        Right = Left + Window->AnimCx;
        Bottom = Top + Window->AnimCy;
    }
    if (Window->LayerFlags & DWM_WINDOW_NC_SHADOW)
    {
        Left -= g_shadowMarginLeft;
        Top -= g_shadowMarginTop;
        Right += g_shadowMarginRight;
        Bottom += g_shadowMarginBottom;
    }
    if (Left < ClipLeft) Left = ClipLeft;
    if (Top < ClipTop) Top = ClipTop;
    if (Right > ClipRight) Right = ClipRight;
    if (Bottom > ClipBottom) Bottom = ClipBottom;
    if (Right <= Left || Bottom <= Top)
        return TRUE;

    for (Above = Index + 1; Above < Count; ++Above)
    {
        const DWM_WIN *Cover = &Windows[Above];
        LONGLONG CoverLeft, CoverTop, CoverRight, CoverBottom;

        if (!DwmWindowIsOpaque(Cover))
            continue;
        CoverLeft = (LONGLONG)Cover->x - g_originX;
        CoverTop = (LONGLONG)Cover->y - g_originY;
        CoverRight = CoverLeft + Cover->cx;
        CoverBottom = CoverTop + Cover->cy;
        if (CoverLeft <= Left && CoverTop <= Top &&
            CoverRight >= Right && CoverBottom >= Bottom &&
            !DwmCaptureReads(Windows, Index + 1, Above + 1, Left, Top, Right, Bottom))
            return TRUE;
    }
    return FALSE;
}

static BOOL
DwmWindowBlursBackdrop(const DWM_WIN *Window)
{
    if (Window->AnimFlags != 0 && Window->BackdropType != DWM_BACKDROP_TRANSIENT)
        return FALSE;
    if (Window->BlurFlags & DWM_BLUR_ENABLE)
        return TRUE;
    return Window->BackdropType == DWM_BACKDROP_TRANSIENT &&
           Window->BackdropRegion != 0 &&
           !(Window->BlurFlags & DWM_BLUR_DISABLE_FILTER);
}

#define DWM_CORNER_MAX_RECTS 129

static ULONG
DwmChannelDistance(ULONG a, ULONG b)
{
    LONG dr = (LONG)((a >> 16) & 0xFFu) - (LONG)((b >> 16) & 0xFFu);
    LONG dg = (LONG)((a >> 8) & 0xFFu) - (LONG)((b >> 8) & 0xFFu);
    LONG db = (LONG)(a & 0xFFu) - (LONG)(b & 0xFFu);

    if (dr < 0) dr = -dr;
    if (dg < 0) dg = -dg;
    if (db < 0) db = -db;
    if (dg > dr) dr = dg;
    if (db > dr) dr = db;
    return (ULONG)dr;
}

#define DWM_CONTENT_MARKER_BAND 2u

static ULONG
DwmMaterialWeight(ULONG Color, ULONG Key)
{
    return DwmChannelDistance(Color & 0x00FFFFFFu, Key & 0x00FFFFFFu) <=
           DWM_CONTENT_MARKER_BAND ? 255 : 0;
}

static ULONG
DwmGlassSourceColor(ULONG Pixel, ULONG Fill, BOOL UseFill)
{
    if (UseFill && Pixel == 0)
        return Fill;
    return Pixel & 0x00ffffffu;
}

static ULONG
DwmCornerAlpha(LONG x, LONG y, LONG cx, LONG cy, ULONG Radius)
{
    LONG r = (LONG)Radius;
    double dx, dy, Distance, Cover;

    if (r <= 0)
        return 255;
    if (r * 2 > cx)
        r = cx / 2;
    if (r * 2 > cy)
        r = cy / 2;
    if (r <= 0)
        return 255;
    if (x >= r && x < cx - r)
        return 255;
    if (y >= r && y < cy - r)
        return 255;

    dx = (x < r) ? (double)r - ((double)x + 0.5)
                 : ((double)x + 0.5) - (double)(cx - r);
    dy = (y < r) ? (double)r - ((double)y + 0.5)
                 : ((double)y + 0.5) - (double)(cy - r);
    if (dx < 0.0)
        dx = 0.0;
    if (dy < 0.0)
        dy = 0.0;

    Distance = sqrt(dx * dx + dy * dy);
    Cover = (double)r - Distance + 0.5;
    if (Cover <= 0.0)
        return 0;
    if (Cover >= 1.0)
        return 255;
    return (ULONG)(Cover * 255.0);
}

static LONG
DwmEdgeLines(const ULONG *Line, const DWM_WIN *Window, BOOL Left, LONG Width)
{
    ULONG Fill = Line[Left ? Width - 1 : Window->cx - Width] & 0x00FFFFFFu;
    LONG Lines;

    for (Lines = Width; Lines > 0; --Lines)
    {
        if ((Line[Left ? Lines - 1 : Window->cx - Lines] & 0x00FFFFFFu) != Fill)
            break;
    }
    return Lines;
}

static ULONG
DwmCornerEdgePixel(const BYTE *Pixels, const DWM_WIN *Window, LONG x, LONG y, ULONG Source)
{
    LONG r = (LONG)Window->CornerRadius, Width, Lines, Index, Column, Next;
    BOOL Left, Top;
    double dx, dy, Depth, Fraction;
    const ULONG *Line;
    ULONG Outer, Inner, Result = 0, Shift;

    if (r * 2 > Window->cx)
        r = Window->cx / 2;
    if (r * 2 > Window->cy)
        r = Window->cy / 2;
    if (r <= 0 || (x >= r && x < Window->cx - r) || (y >= r && y < Window->cy - r))
        return Source;
    Left = x < r;
    Top = y < r;
    Width = Left ? Window->ClientX : Window->cx - Window->ClientX - (LONG)Window->ClientWidth;
    if (Width > r)
        Width = r;
    if (Width <= 0)
        return Source;
    dx = Left ? (double)r - ((double)x + 0.5) : ((double)x + 0.5) - (double)(Window->cx - r);
    dy = Top ? (double)r - ((double)y + 0.5) : ((double)y + 0.5) - (double)(Window->cy - r);
    Depth = (double)r - sqrt(dx * dx + dy * dy);
    if (Depth >= (double)Width + 0.5)
        return Source;
    Line = (const ULONG *)(Pixels + (SIZE_T)(Top ? r : Window->cy - 1 - r) * Window->Stride);
    Lines = DwmEdgeLines(Line, Window, Left, Width);
    if (Lines == 0 || Depth >= (double)Lines + 0.5)
        return Source;
    Depth -= 0.5;
    if (Depth < 0.0)
        Depth = 0.0;
    Index = (LONG)Depth;
    Fraction = Depth - (double)Index;
    Column = Left ? Index : Window->cx - 1 - Index;
    Next = Left ? Index + 1 : Window->cx - 2 - Index;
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

static ULONG
DwmBuildRoundedRects(RECTL *Rects, ULONG Max, LONG cx, LONG cy, ULONG Radius)
{
    LONG r = (LONG)Radius, y;
    ULONG Count = 0;

    if (r <= 0 || cx <= 0 || cy <= 0)
        return 0;
    if (r * 2 > cx)
        r = cx / 2;
    if (r * 2 > cy)
        r = cy / 2;
    if (r <= 0 || (ULONG)(r * 2 + 1) > Max)
        return 0;

    for (y = 0; y < r; ++y)
    {
        double dy = (double)r - ((double)y + 0.5);
        double dx = sqrt((double)r * (double)r - dy * dy);
        LONG Inset = r - (LONG)(dx + 0.5);

        if (Inset < 0)
            Inset = 0;
        Rects[Count].left = Inset;
        Rects[Count].top = y;
        Rects[Count].right = cx - Inset;
        Rects[Count].bottom = y + 1;
        Count++;
    }

    Rects[Count].left = 0;
    Rects[Count].top = r;
    Rects[Count].right = cx;
    Rects[Count].bottom = cy - r;
    Count++;

    for (y = cy - r; y < cy; ++y)
    {
        double dy = ((double)y + 0.5) - (double)(cy - r);
        double dx = sqrt((double)r * (double)r - dy * dy);
        LONG Inset = r - (LONG)(dx + 0.5);

        if (Inset < 0)
            Inset = 0;
        Rects[Count].left = Inset;
        Rects[Count].top = y;
        Rects[Count].right = cx - Inset;
        Rects[Count].bottom = y + 1;
        Count++;
    }

    return Count;
}

static LONG
DwmBackdropNcBottom(const DWM_WIN *Window)
{
    LONG Bottom = Window->ClientY + (LONG)Window->BackdropNcExtend;
    LONG Limit = Window->ClientY + Window->ClientHeight;

    if (Bottom > Limit)
        Bottom = Limit;
    return Bottom;
}

static LONG
DwmBackdropNcLeft(const DWM_WIN *Window)
{
    LONG Left = Window->ClientX + (LONG)Window->BackdropNcExtendLeft;
    LONG Limit = Window->ClientX + Window->ClientWidth;

    if (Left > Limit)
        Left = Limit;
    return Left;
}

static LONG
DwmBackdropInteriorRight(const DWM_WIN *Window)
{
    LONG Right = Window->ClientX + Window->ClientWidth - (LONG)Window->BackdropNcExtendRight;
    LONG Limit = DwmBackdropNcLeft(Window);

    if (Right < Limit)
        Right = Limit;
    return Right;
}

static LONG
DwmBackdropInteriorBottom(const DWM_WIN *Window)
{
    LONG Top = Window->ClientY + Window->ClientHeight - (LONG)Window->BackdropNcExtendBottom;
    LONG Limit = DwmBackdropNcBottom(Window);

    if (Top < Limit)
        Top = Limit;
    return Top;
}

/* A content-backdrop window draws its own foreground. Only the strips
 * explicitly extended into the client may sample material; everything else
 * is copied opaquely so text and controls stay visible over the backdrop. */
static BOOL
DwmContentBackdropProtected(const DWM_WIN *Window, LONG X, LONG Y)
{
    if (!Window->ContentBackdrop ||
        Window->BackdropRegion != DWM_BACKDROP_REGION_WINDOW ||
        X < Window->ClientX ||
        X >= Window->ClientX + Window->ClientWidth ||
        Y < Window->ClientY ||
        Y >= Window->ClientY + Window->ClientHeight)
        return FALSE;
    return X >= DwmBackdropNcLeft(Window) &&
           X < DwmBackdropInteriorRight(Window) &&
           Y >= DwmBackdropNcBottom(Window) &&
           Y < DwmBackdropInteriorBottom(Window);
}

static BOOL
DwmContentBackdropMaterialPixel(ULONG Pixel, ULONG Key)
{
    return DwmChannelDistance(Pixel, Key) <= DWM_CONTENT_MARKER_BAND;
}

static BOOL
DwmContentBackdropForegroundPixel(const DWM_WIN *Window, ULONG Pixel,
                                  ULONG BackdropKey, ULONG ColorizationKey)
{
    return Window->ContentBackdrop &&
           Window->BackdropRegion == DWM_BACKDROP_REGION_WINDOW &&
           !DwmContentBackdropMaterialPixel(Pixel, BackdropKey) &&
           !DwmContentBackdropMaterialPixel(Pixel, ColorizationKey);
}

static BOOL
DwmContentBackdropPixelProtected(const DWM_WIN *Window, LONG X, LONG Y,
                                 ULONG Pixel, ULONG BackdropKey,
                                 ULONG ColorizationKey)
{
    return DwmContentBackdropProtected(Window, X, Y) ||
           DwmContentBackdropForegroundPixel(Window, Pixel, BackdropKey,
                                             ColorizationKey);
}

static ULONG
DwmFrameBackgroundRgb(const ULONG *Source, LONG Count, ULONG Frame)
{
    ULONG Candidates[4];
    ULONG Best = Frame & 0x00FFFFFFu;
    LONG BestHits = 0;
    LONG Index, Candidate;

    if (Count <= 0)
        return Best;
    Candidates[0] = Best;
    Candidates[1] = Source[0] & 0x00FFFFFFu;
    Candidates[2] = Source[Count / 2] & 0x00FFFFFFu;
    Candidates[3] = Source[Count - 1] & 0x00FFFFFFu;
    for (Candidate = 0; Candidate < 4; ++Candidate)
    {
        LONG Hits = 0;

        for (Index = 0; Index < Count; ++Index)
            if ((Source[Index] & 0x00FFFFFFu) == Candidates[Candidate])
                ++Hits;
        if (Hits > BestHits)
        {
            BestHits = Hits;
            Best = Candidates[Candidate];
        }
    }
    return Best;
}

static BOOL
DwmFramedSourceBackground(const DWM_WIN *Window, ULONG Pixel, ULONG Background,
                          ULONG Frame, BOOL ClientPixel)
{
    ULONG Rgb, Alpha;

    if (Window->LayerFlags &
        (DWM_WINDOW_PREMULTIPLIED_ALPHA | DWM_WINDOW_DX_PREMULTIPLIED_ALPHA))
        return (Pixel >> 24) == 0;
    Alpha = Pixel >> 24;
    if (Alpha != 0)
        return FALSE;
    Rgb = Pixel & 0x00FFFFFFu;
    if (ClientPixel)
        return Rgb == 0 || Rgb == (Frame & 0x00FFFFFFu);
    return Rgb == 0 || Rgb == Background || Rgb == (Frame & 0x00FFFFFFu);
}

static BOOL g_windowOutline = TRUE;
static DWORD g_colorPrevalence = 0;
static DWORD g_systemUsesLightTheme = 1;

static BOOL
DwmHasWindowOutline(const DWM_WIN *Window)
{
    return g_windowOutline &&
           Window->CornerRadius != 0 &&
           (Window->LayerFlags & DWM_WINDOW_NO_MODERN_BORDER) &&
           !(Window->LayerFlags & DWM_WINDOW_NO_BORDER_COLOR) &&
           (Window->LayerFlags & (DWM_WINDOW_FRAME_ALPHA | DWM_WINDOW_THEMED_FRAME));
}

static BOOL
DwmScrollbarArea(const DWM_WIN *Window, LONG X, LONG Y)
{
    LONG Right = Window->ClientX + Window->ClientWidth;
    LONG Bottom = Window->ClientY + Window->ClientHeight;
    LONG ScrollRight, ScrollBottom;

    if (Window->ScrollbarWidth != 0)
    {
        ScrollRight = Right + (LONG)Window->ScrollbarWidth;
        if (ScrollRight > Window->cx)
            ScrollRight = Window->cx;
    }
    else
        ScrollRight = Window->cx;

    if (Window->ScrollbarHeight != 0)
    {
        ScrollBottom = Bottom + (LONG)Window->ScrollbarHeight;
        if (ScrollBottom > Window->cy)
            ScrollBottom = Window->cy;
    }
    else
        ScrollBottom = Window->cy;

    if (Window->AnimFlags != 0 &&
        (Window->LayerFlags & (DWM_WINDOW_HSCROLL | DWM_WINDOW_VSCROLL)) != 0 &&
        g_scrollAreaDiagSeq != g_frameSeq)
    {
        g_scrollAreaDiagSeq = g_frameSeq;
        DwmLogFmt("DIAG scrollArea surf=%u anim=%lu flags=0x%08lx probe=%ld,%ld client=%ld,%ld,%ldx%ld sb=%ux%u src=%ldx%ld dst=%ld,%ld edge=%ld,%ld",
                  Window->SurfaceId, Window->AnimFlags, Window->LayerFlags,
                  X, Y, Window->ClientX, Window->ClientY,
                  Window->ClientWidth, Window->ClientHeight,
                  Window->ScrollbarWidth, Window->ScrollbarHeight,
                  Window->cx, Window->cy, Window->AnimX, Window->AnimY,
                  ScrollRight, ScrollBottom);
    }

    if ((Window->LayerFlags & DWM_WINDOW_VSCROLL) &&
        X >= Right && X < ScrollRight &&
        Y >= Window->ClientY && Y < Bottom)
        return TRUE;
    if ((Window->LayerFlags & DWM_WINDOW_HSCROLL) &&
        Y >= Bottom && Y < ScrollBottom &&
        X >= Window->ClientX && X < Right)
        return TRUE;
    if ((Window->LayerFlags & (DWM_WINDOW_HSCROLL | DWM_WINDOW_VSCROLL)) ==
        (DWM_WINDOW_HSCROLL | DWM_WINDOW_VSCROLL) &&
        X >= Right && X < ScrollRight && Y >= Bottom && Y < ScrollBottom)
        return TRUE;
    return FALSE;
}

static void
DwmVisibleBounds(const DWM_WIN *Window, LONG *Left, LONG *Top, LONG *Right, LONG *Bottom)
{
    *Left = 0;
    *Top = 0;
    *Right = Window->cx;
    *Bottom = Window->cy;
    if ((Window->LayerFlags & (DWM_WINDOW_FRAME_ALPHA | DWM_WINDOW_THEMED_FRAME)) &&
        (Window->LayerFlags &
         (DWM_WINDOW_NO_MODERN_BORDER | DWM_WINDOW_NO_BORDER_COLOR)) &&
        Window->ClientWidth > 0 && Window->ClientHeight > 0)
    {
        *Left = Window->ClientX;
        *Right = Window->ClientX + Window->ClientWidth;
        *Bottom = Window->ClientY + Window->ClientHeight;
    }
}

static void
DwmCornerBounds(const DWM_WIN *Window, LONG *Left, LONG *Top, LONG *Right, LONG *Bottom)
{
    DwmVisibleBounds(Window, Left, Top, Right, Bottom);
    if ((Window->LayerFlags & (DWM_WINDOW_FRAME_ALPHA | DWM_WINDOW_THEMED_FRAME)) &&
        (Window->LayerFlags &
         (DWM_WINDOW_NO_MODERN_BORDER | DWM_WINDOW_NO_BORDER_COLOR)) &&
        Window->ClientWidth > 0 && Window->ClientHeight > 0)
    {
        if (Window->LayerFlags & DWM_WINDOW_VSCROLL)
        {
            if (Window->ScrollbarWidth != 0)
            {
                *Right += (LONG)Window->ScrollbarWidth;
                if (*Right > Window->cx)
                    *Right = Window->cx;
            }
            else
                *Right = Window->cx;
        }
        if (Window->LayerFlags & DWM_WINDOW_HSCROLL)
        {
            if (Window->ScrollbarHeight != 0)
            {
                *Bottom += (LONG)Window->ScrollbarHeight;
                if (*Bottom > Window->cy)
                    *Bottom = Window->cy;
            }
            else
                *Bottom = Window->cy;
        }
    }
}

static ULONG
DwmVisibleCornerAlpha(const DWM_WIN *Window, LONG X, LONG Y)
{
    LONG Left, Top, Right, Bottom;

    DwmCornerBounds(Window, &Left, &Top, &Right, &Bottom);
    if (X < Left || X >= Right || Y < Top || Y >= Bottom)
        return 0;
    return DwmCornerAlpha(X - Left, Y - Top, Right - Left, Bottom - Top,
                          Window->CornerRadius);
}

static ULONG
DwmApplyWindowOutline(const DWM_WIN *Window, LONG X, LONG Y, ULONG Color)
{
    LONG Left, Top, Right, Bottom, Width, Height;
    ULONG Outer, Inner = 255, Edge, Alpha, OutlineRgb, Inverse;
    BOOL Active, Dark;

    if (!DwmHasWindowOutline(Window))
        return Color;
    if (DwmScrollbarArea(Window, X, Y))
        return Color;

    DwmCornerBounds(Window, &Left, &Top, &Right, &Bottom);
    Width = Right - Left;
    Height = Bottom - Top;
    if (Width <= 2 || Height <= 2 || X < Left || X >= Right || Y < Top || Y >= Bottom)
        return Color;

    if (Window->CornerRadius != 0)
    {
        Outer = DwmCornerAlpha(X - Left, Y - Top, Width, Height, Window->CornerRadius);
        if (Outer == 0)
            return Color;
        if (X == Left || X == Right - 1 || Y == Top || Y == Bottom - 1)
            Inner = 0;
        else
            Inner = DwmCornerAlpha(X - Left - 1, Y - Top - 1, Width - 2, Height - 2,
                                   Window->CornerRadius > 1 ? Window->CornerRadius - 1 : 0);
        Edge = Outer > Inner ? Outer - Inner : 0;
        if (Edge == 0)
            return Color;
    }
    else
    {
        if (X != Left && X != Right - 1 && Y != Top && Y != Bottom - 1)
            return Color;
        Edge = 255;
    }

    Active = (Window->LayerFlags & DWM_WINDOW_ACTIVE) != 0;
    Dark = g_systemUsesLightTheme == 0;
    if (Active && g_colorPrevalence != 0)
    {
        OutlineRgb = DwmFrameKey(Window);
        Alpha = 200u * Edge / 255u;
    }
    else
    {
        OutlineRgb = Active ? (Dark ? 0x00454545u : 0x00707070u)
                            : (Dark ? 0x00383838u : 0x00808080u);
        Alpha = (Active ? 170u : 100u) * Edge / 255u;
    }
    Inverse = 255u - Alpha;
    return ((((OutlineRgb >> 16) & 0xFFu) * Alpha + ((Color >> 16) & 0xFFu) * Inverse) / 255u << 16) |
           ((((OutlineRgb >> 8) & 0xFFu) * Alpha + ((Color >> 8) & 0xFFu) * Inverse) / 255u << 8) |
           (((OutlineRgb & 0xFFu) * Alpha + (Color & 0xFFu) * Inverse) / 255u);
}

static BOOL
DwmSuppressModernBorder(const DWM_WIN *Window, LONG X, LONG Y)
{
    if (!(Window->LayerFlags & (DWM_WINDOW_FRAME_ALPHA | DWM_WINDOW_THEMED_FRAME)))
        return FALSE;
    if (DwmScrollbarArea(Window, X, Y))
        return TRUE;
    if (!(Window->LayerFlags &
          (DWM_WINDOW_NO_MODERN_BORDER | DWM_WINDOW_NO_BORDER_COLOR)))
        return FALSE;
    if (Y < Window->ClientY)
        return FALSE;
    return X < Window->ClientX ||
           X >= Window->ClientX + Window->ClientWidth ||
           Y >= Window->ClientY + Window->ClientHeight;
}

static void
DwmBorderProbeLog(const DWM_WIN *Window, const BYTE *Pix,
                  const ULONG *FrameAtlas, ULONG FrameKey)
{
    if (!DwmDebugLoggingEnabled())
        return;

    static const char * const Names[4] = { "left", "right", "top", "bottom" };
    LONG Positions[4][2];
    ULONG Index;

    Positions[0][0] = Window->ClientX / 2;
    Positions[0][1] = Window->ClientY + Window->ClientHeight / 2;
    Positions[1][0] = Window->ClientX + Window->ClientWidth +
                      (Window->cx - Window->ClientX - Window->ClientWidth) / 2;
    Positions[1][1] = Positions[0][1];
    Positions[2][0] = Window->ClientX + Window->ClientWidth / 2;
    Positions[2][1] = Window->ClientY / 2;
    Positions[3][0] = Positions[2][0];
    Positions[3][1] = Window->ClientY + Window->ClientHeight +
                      (Window->cy - Window->ClientY - Window->ClientHeight) / 2;

    for (Index = 0; Index < 4; ++Index)
    {
        LONG X = Positions[Index][0], Y = Positions[Index][1];
        ULONG Src, Frame = FrameKey, Atlas = 0;

        if (X < 0) X = 0;
        if (Y < 0) Y = 0;
        if (X >= Window->cx) X = Window->cx - 1;
        if (Y >= Window->cy) Y = Window->cy - 1;
        if (X < 0 || Y < 0) continue;

        Src = ((const ULONG *)(Pix + (SIZE_T)Y * (ULONG)Window->Stride))[X];
        if (FrameAtlas != NULL)
        {
            Atlas = FrameAtlas[(SIZE_T)Y * (ULONG)Window->cx + (ULONG)X];
            Frame = Atlas;
        }
        DwmLogFmtThrottled("DWM borderProbe surf=%u side=%s x=%ld y=%ld src=0x%08lx srcAlpha=%u atlas=0x%08lx frame=0x%08lx suppress=%d noModern=%d colorNone=%d flags=0x%08lx",
                           Window->SurfaceId, Names[Index], X, Y, Src, Src >> 24,
                           Atlas, Frame, DwmSuppressModernBorder(Window, X, Y),
                           (Window->LayerFlags & DWM_WINDOW_NO_MODERN_BORDER) != 0,
                           (Window->LayerFlags & DWM_WINDOW_NO_BORDER_COLOR) != 0,
                           Window->LayerFlags);
    }
}

static BOOL
DwmCaptionButtonPixel(const DWM_WIN *Window, LONG X, LONG Y)
{
    ULONG Button;

    for (Button = 0; Button < DWM_CAPTION_BUTTONS; ++Button)
    {
        const RECTL *Rect = &Window->CaptionButtons[Button];

        if (X >= Rect->left && X < Rect->right &&
            Y >= Rect->top && Y < Rect->bottom)
            return TRUE;
    }
    return FALSE;
}

/* Retain the last dense, screen-space backdrop blur. During a move, nearly
 * all of the new glass overlaps the preceding frame and the pixels below it
 * are usually identical. The cache compares those source pixels exactly;
 * changed content therefore takes the ordinary blur path with no stale
 * result. A source snapshot also lets the exposed edge strips be filtered
 * independently without one strip feeding another one's convolution. */
typedef struct
{
    ULONG *Input, *Output;
    LONG Width, Height;
    LONG Radius;
    RECTL Bounds, Source;
    BOOL Valid;
    DWM_WIN Lower[DWM_MAX_WINDOWS];
    ULONG LowerCount;
    ULONG OwnerId, OwnerGeneration;
    ULONGLONG Used;
} DWM_BACKDROP_CACHE;

static DWM_BACKDROP_CACHE g_backdropCaches[3];
static DWM_BACKDROP_CACHE *g_backdropCache = g_backdropCaches;
static ULONGLONG g_backdropCacheUses;
static ULONGLONG g_statBackdropCacheHits, g_statBackdropCachePartials;
static ULONGLONG g_statBackdropCacheMisses;
static ULONGLONG g_statBackdropMetadataHits;

static void
DwmFreeBackdropCache(void)
{
    if (g_backdropCache->Input != NULL)
        VirtualFree(g_backdropCache->Input, 0, MEM_RELEASE);
    if (g_backdropCache->Output != NULL)
        VirtualFree(g_backdropCache->Output, 0, MEM_RELEASE);
    g_backdropCache->Input = g_backdropCache->Output = NULL;
    g_backdropCache->Valid = FALSE;
    g_backdropCache->Width = g_backdropCache->Height = 0;
    g_backdropCache->LowerCount = 0;
}

static BOOL
DwmEnsureBackdropCache(LONG Width, LONG Height)
{
    SIZE_T Pixels, Bytes;

    if (Width <= 0 || Height <= 0 ||
        (SIZE_T)Width > (SIZE_T)-1 / (SIZE_T)Height)
        return FALSE;
    if (g_backdropCache->Input != NULL && g_backdropCache->Output != NULL &&
        g_backdropCache->Width == Width && g_backdropCache->Height == Height)
        return TRUE;
    DwmFreeBackdropCache();
    Pixels = (SIZE_T)Width * Height;
    if (Pixels > (SIZE_T)-1 / sizeof(ULONG))
        return FALSE;
    Bytes = Pixels * sizeof(ULONG);
    g_backdropCache->Input = VirtualAlloc(NULL, Bytes,
                                        MEM_COMMIT | MEM_RESERVE,
                                        PAGE_READWRITE);
    g_backdropCache->Output = VirtualAlloc(NULL, Bytes,
                                         MEM_COMMIT | MEM_RESERVE,
                                         PAGE_READWRITE);
    if (g_backdropCache->Input == NULL || g_backdropCache->Output == NULL)
    {
        DwmFreeBackdropCache();
        return FALSE;
    }
    g_backdropCache->Width = Width;
    g_backdropCache->Height = Height;
    return TRUE;
}

static RECTL
DwmBackdropSourceBounds(const RECTL *Output, LONG Radius,
                        LONG Width, LONG Height)
{
    LONG HalfRadius = (Radius + 1) / 2;
    LONG Margin = 2 * (HalfRadius * DWM_BLUR_PASSES + 3);
    RECTL Source = {Output->left - Margin, Output->top - Margin,
                    Output->right + Margin, Output->bottom + Margin};

    if (Source.left < 0) Source.left = 0;
    if (Source.top < 0) Source.top = 0;
    if (Source.right > Width) Source.right = Width;
    if (Source.bottom > Height) Source.bottom = Height;
    return Source;
}

static BOOL
DwmRectContains(const RECTL *Outer, const RECTL *Inner)
{
    return Inner->left >= Outer->left && Inner->top >= Outer->top &&
           Inner->right <= Outer->right && Inner->bottom <= Outer->bottom;
}

static void
DwmCopyBackdropRect(ULONG *Dest, const ULONG *Source, LONG Width,
                    const RECTL *Rect)
{
    LONG y;
    SIZE_T Bytes = (SIZE_T)(Rect->right - Rect->left) * sizeof(ULONG);

    for (y = Rect->top; y < Rect->bottom; ++y)
    {
        SIZE_T Offset = (SIZE_T)y * Width + Rect->left;
        RtlCopyMemory(Dest + Offset, Source + Offset, Bytes);
    }
}

static void
DwmCopyBackdropDifference(ULONG *Dest, const ULONG *Source, LONG Width,
                          const RECTL *Current, const RECTL *Overlap)
{
    RECTL Missing[4] = {
        {Current->left, Current->top, Current->right, Overlap->top},
        {Current->left, Overlap->bottom, Current->right, Current->bottom},
        {Current->left, Overlap->top, Overlap->left, Overlap->bottom},
        {Overlap->right, Overlap->top, Current->right, Overlap->bottom}
    };
    ULONG Index;

    for (Index = 0; Index < ARRAYSIZE(Missing); ++Index)
    {
        if (Missing[Index].right > Missing[Index].left &&
            Missing[Index].bottom > Missing[Index].top)
            DwmCopyBackdropRect(Dest, Source, Width, &Missing[Index]);
    }
}

static BOOL
DwmBackdropInputEqual(const ULONG *Current, LONG Width, const RECTL *Rect)
{
    LONG y;
    SIZE_T Bytes = (SIZE_T)(Rect->right - Rect->left) * sizeof(ULONG);

    for (y = Rect->top; y < Rect->bottom; ++y)
    {
        SIZE_T Offset = (SIZE_T)y * Width + Rect->left;
        if (memcmp(Current + Offset, g_backdropCache->Input + Offset, Bytes))
            return FALSE;
    }
    return TRUE;
}

static BOOL
DwmBackdropSceneEqual(const DWM_WIN *Window, const DWM_WIN *Lower,
                      ULONG LowerCount)
{
    ULONG Index;

    if (Window == NULL || Lower == NULL || LowerCount > DWM_MAX_WINDOWS ||
        Window->SurfaceId != g_backdropCache->OwnerId ||
        Window->Generation != g_backdropCache->OwnerGeneration ||
        LowerCount != g_backdropCache->LowerCount)
        return FALSE;
    for (Index = 0; Index < LowerCount; ++Index)
    {
        DWM_WIN Current = Lower[Index];

        /* Update IDs cover shared and section-backed surfaces. Retain the
         * damage check for metadata changes. Custom blur rectangles are not
         * copied into this small snapshot and retain the pixel comparison. */
        if (Current.Damaged || Current.BlurRectCount != 0)
            return FALSE;
        Current.Damaged = 0;
        if (memcmp(&Current, &g_backdropCache->Lower[Index], sizeof(Current)))
            return FALSE;
    }
    return TRUE;
}

static void
DwmBackdropStoreScene(const DWM_WIN *Window, const DWM_WIN *Lower,
                      ULONG LowerCount)
{
    ULONG Index;

    if (Window == NULL || LowerCount > DWM_MAX_WINDOWS)
    {
        g_backdropCache->LowerCount = 0;
        return;
    }
    for (Index = 0; Index < LowerCount; ++Index)
    {
        g_backdropCache->Lower[Index] = Lower[Index];
        g_backdropCache->Lower[Index].Damaged = 0;
    }
    g_backdropCache->OwnerId = Window->SurfaceId;
    g_backdropCache->OwnerGeneration = Window->Generation;
    g_backdropCache->LowerCount = LowerCount;
}

static void
DwmCopyBackdropShape(ULONG *Dest, const ULONG *Source, LONG Width, LONG Height,
                     LONG ClipLeft, LONG ClipTop, LONG ClipRight,
                     LONG ClipBottom, const DWM_WIN *Window,
                     const RECTL *Rectangles)
{
    RECTL Entire = {0, 0, Window->cx, Window->cy};
    const RECTL *Rectangle;
    RECTL Clipped;
    ULONG Count, Index;
    LONG WindowX = Window->x - g_originX;
    LONG WindowY = Window->y - g_originY;

    if (Window->BlurFlags & DWM_BLUR_REGION_ENTIRE_WINDOW)
    {
        Rectangle = &Entire;
        Count = 1;
    }
    else
    {
        Rectangle = Rectangles;
        Count = Window->BlurRectCount;
    }
    for (Index = 0; Rectangle != NULL && Index < Count; ++Index)
    {
        if (DwmClipBlurRect(&Rectangle[Index], WindowX, WindowY, Window,
                            ClipLeft, ClipTop, ClipRight, ClipBottom,
                            Width, Height, &Clipped))
            DwmCopyBackdropRect(Dest, Source, Width, &Clipped);
    }
}

static BOOL
DwmBackdropBlurBounds(LONG Width, LONG Height,
                      LONG ClipLeft, LONG ClipTop, LONG ClipRight,
                      LONG ClipBottom, const DWM_WIN *Window,
                      const RECTL *Rectangles, RECTL *Union,
                      ULONGLONG *Pixels)
{
    RECTL Entire = {0, 0, Window->cx, Window->cy};
    const RECTL *Rectangle;
    RECTL Clipped;
    ULONG Count, Index;
    LONG WindowX = Window->x - g_originX;
    LONG WindowY = Window->y - g_originY;
    BOOL Found = FALSE;

    *Pixels = 0;
    if (Window->BlurFlags & DWM_BLUR_REGION_ENTIRE_WINDOW)
    {
        Rectangle = &Entire;
        Count = 1;
    }
    else
    {
        Rectangle = Rectangles;
        Count = Window->BlurRectCount;
    }
    for (Index = 0; Rectangle != NULL && Index < Count; ++Index)
    {
        if (!DwmClipBlurRect(&Rectangle[Index], WindowX, WindowY, Window,
                             ClipLeft, ClipTop, ClipRight, ClipBottom,
                             Width, Height, &Clipped))
            continue;
        *Pixels += (ULONGLONG)(Clipped.right - Clipped.left) *
                   (ULONGLONG)(Clipped.bottom - Clipped.top);
        if (!Found)
        {
            *Union = Clipped;
            Found = TRUE;
        }
        else
        {
            if (Clipped.left < Union->left) Union->left = Clipped.left;
            if (Clipped.top < Union->top) Union->top = Clipped.top;
            if (Clipped.right > Union->right) Union->right = Clipped.right;
            if (Clipped.bottom > Union->bottom) Union->bottom = Clipped.bottom;
        }
    }
    return Found;
}

static BOOL
DwmSelectBackdropCache(const DWM_WIN *Window, LONG Width, LONG Height)
{
    DWM_BACKDROP_CACHE *Cache, *Selected = g_backdropCaches;

    for (Cache = g_backdropCaches;
         Cache < g_backdropCaches + ARRAYSIZE(g_backdropCaches); ++Cache)
    {
        if (Cache->Valid && Cache->OwnerId == Window->SurfaceId)
        {
            Selected = Cache;
            break;
        }
        if (Cache->Used < Selected->Used)
            Selected = Cache;
    }
    g_backdropCache = Selected;
    g_backdropCache->Used = ++g_backdropCacheUses;
    return DwmEnsureBackdropCache(Width, Height);
}

static const ULONG *
DwmApplyBackdropBlurCached(ULONG *Composition, LONG Width, LONG Height,
                           LONG ClipLeft, LONG ClipTop, LONG ClipRight,
                           LONG ClipBottom, const DWM_WIN *Window,
                           const RECTL *Rectangles, BOOL Direct,
                           const DWM_WIN *Lower, ULONG LowerCount)
{
    RECTL Current, CurrentSource, Overlap, OverlapSource, Missing[4];
    DWM_WIN CacheWindow;
    ULONGLONG Pixels, CurrentArea, OverlapArea;
    LONG Radius = DwmMaterialBlurRadius();
    ULONG Index;
    BOOL Reuse = FALSE;
    BOOL SceneEqual = FALSE;

    if (!DwmBackdropBlurBounds(Width, Height, ClipLeft, ClipTop,
                               ClipRight, ClipBottom, Window, Rectangles,
                               &Current, &Pixels))
        return NULL;
    CurrentArea = (ULONGLONG)(Current.right - Current.left) *
                  (ULONGLONG)(Current.bottom - Current.top);
    if (((Window->LayerFlags & DWM_LWA_ALPHA) && Window->Alpha < 255) ||
        (DwmGpuIsActive() &&
         (Pixels >= DWM_BLUR_LARGE_PIXELS * 4ull ?
              g_blurLargeUseGpu : g_blurUseGpu) != 0) || Pixels < 65536 ||
        Pixels < CurrentArea / 2 ||
        !DwmSelectBackdropCache(Window, Width, Height))
    {
        DptCount(&g_DwmPresentTrace, DPT_BLUR_FILTER, Pixels * 4);
        DwmApplyBlur(Composition, Composition, Width, Height,
                     ClipLeft, ClipTop, ClipRight, ClipBottom,
                     Window, Rectangles, Radius);
        return NULL;
    }

    Overlap.left = Current.left > g_backdropCache->Bounds.left ?
                   Current.left : g_backdropCache->Bounds.left;
    Overlap.top = Current.top > g_backdropCache->Bounds.top ?
                  Current.top : g_backdropCache->Bounds.top;
    Overlap.right = Current.right < g_backdropCache->Bounds.right ?
                    Current.right : g_backdropCache->Bounds.right;
    Overlap.bottom = Current.bottom < g_backdropCache->Bounds.bottom ?
                     Current.bottom : g_backdropCache->Bounds.bottom;
    if (g_backdropCache->Valid && g_backdropCache->Radius == Radius &&
        Overlap.right > Overlap.left && Overlap.bottom > Overlap.top)
    {
        OverlapArea = (ULONGLONG)(Overlap.right - Overlap.left) *
                      (ULONGLONG)(Overlap.bottom - Overlap.top);
        OverlapSource = DwmBackdropSourceBounds(&Overlap, Radius,
                                                Width, Height);
        SceneEqual = DwmBackdropSceneEqual(Window, Lower, LowerCount);
        Reuse = OverlapArea * 2 >= CurrentArea &&
                DwmRectContains(&g_backdropCache->Source, &OverlapSource) &&
                (SceneEqual ||
                 DwmBackdropInputEqual(Composition, Width, &OverlapSource));
        if (Reuse && SceneEqual && g_frameStats)
            ++g_statBackdropMetadataHits;
    }
    DwmLogFmt("DWM BACKDROP id=%u gen=%u base=%llu/%llu valid=%d radius=%ld cur=%ld,%ld,%ldx%ld cache=%ld,%ld,%ldx%ld overlap=%ld,%ld,%ldx%ld scene=%d reuse=%d contains=%d direct=%d",
              Window->SurfaceId, Window->Generation,
              (unsigned long long)Window->BaseUpdateId,
              (unsigned long long)Window->BasePreviousUpdateId,
              (int)g_backdropCache->Valid, (long)Radius,
              (long)Current.left, (long)Current.top,
              (long)(Current.right - Current.left),
              (long)(Current.bottom - Current.top),
              (long)g_backdropCache->Bounds.left, (long)g_backdropCache->Bounds.top,
              (long)(g_backdropCache->Bounds.right - g_backdropCache->Bounds.left),
              (long)(g_backdropCache->Bounds.bottom - g_backdropCache->Bounds.top),
              (long)Overlap.left, (long)Overlap.top,
              (long)(Overlap.right - Overlap.left),
              (long)(Overlap.bottom - Overlap.top),
              (int)SceneEqual, (int)Reuse,
              (int)DwmRectContains(&g_backdropCache->Bounds, &Current), (int)Direct);
    CurrentSource = DwmBackdropSourceBounds(&Current, Radius, Width, Height);
    if (Reuse && DwmRectContains(&g_backdropCache->Bounds, &Current))
    {
        DwmLogFmt("DWM BACKDROP OUT id=%u result=HIT", Window->SurfaceId);
        DwmBackdropStoreScene(Window, Lower, LowerCount);
        DptCount(&g_DwmPresentTrace, DPT_BLUR_HIT,
                 (ULONGLONG)(Current.right - Current.left) * (Current.bottom - Current.top) * 4);
        if (g_frameStats) ++g_statBackdropCacheHits;
        if (Direct)
            return g_backdropCache->Output;
        DwmCopyBackdropShape(Composition, g_backdropCache->Output, Width, Height,
                             ClipLeft, ClipTop, ClipRight, ClipBottom,
                             Window, Rectangles);
        return NULL;
    }

    /* Preserve the complete lower-layer input before either cached pixels or
     * newly filtered strips are written into the composition surface. */
    if (Reuse)
        DwmCopyBackdropDifference(g_backdropCache->Input, Composition, Width,
                                  &CurrentSource, &OverlapSource);
    else
        DwmCopyBackdropRect(g_backdropCache->Input, Composition, Width,
                            &CurrentSource);
    CacheWindow = *Window;
    CacheWindow.BlurFlags = DWM_BLUR_ENABLE |
                            DWM_BLUR_REGION_ENTIRE_WINDOW;
    CacheWindow.BlurRectCount = 0;
    DptCount(&g_DwmPresentTrace, DPT_BLUR_FILTER,
             (ULONGLONG)(Current.right - Current.left) * (Current.bottom - Current.top) * 4);
    if (!Reuse)
    {
        DwmApplyBlur(g_backdropCache->Input, g_backdropCache->Output,
                     Width, Height, Current.left, Current.top,
                     Current.right, Current.bottom, &CacheWindow, NULL,
                     Radius);
        DwmLogFmt("DWM BACKDROP OUT id=%u result=MISS", Window->SurfaceId);
        if (g_frameStats) ++g_statBackdropCacheMisses;
    }
    else
    {
        Missing[0] = (RECTL){Current.left, Current.top,
                             Current.right, Overlap.top};
        Missing[1] = (RECTL){Current.left, Overlap.bottom,
                             Current.right, Current.bottom};
        Missing[2] = (RECTL){Current.left, Overlap.top,
                             Overlap.left, Overlap.bottom};
        Missing[3] = (RECTL){Overlap.right, Overlap.top,
                             Current.right, Overlap.bottom};
        for (Index = 0; Index < ARRAYSIZE(Missing); ++Index)
        {
            if (Missing[Index].right <= Missing[Index].left ||
                Missing[Index].bottom <= Missing[Index].top)
                continue;
            DwmApplyBlur(g_backdropCache->Input, g_backdropCache->Output,
                         Width, Height,
                         Missing[Index].left, Missing[Index].top,
                         Missing[Index].right, Missing[Index].bottom,
                         &CacheWindow, NULL, Radius);
        }
        DwmLogFmt("DWM BACKDROP OUT id=%u result=PARTIAL", Window->SurfaceId);
        if (g_frameStats) ++g_statBackdropCachePartials;
    }
    g_backdropCache->Bounds = Current;
    g_backdropCache->Source = CurrentSource;
    g_backdropCache->Radius = Radius;
    g_backdropCache->Valid = TRUE;
    DwmBackdropStoreScene(Window, Lower, LowerCount);
    if (Direct)
        return g_backdropCache->Output;
    DwmCopyBackdropShape(Composition, g_backdropCache->Output, Width, Height,
                         ClipLeft, ClipTop, ClipRight, ClipBottom,
                         Window, Rectangles);
    return NULL;
}

static const ULONG *
DwmApplyBackdropBlur(ULONG *Composition, LONG Width, LONG Height,
                     LONG ClipLeft, LONG ClipTop, LONG ClipRight,
                     LONG ClipBottom, const DWM_WIN *Window,
                     const DWM_WIN *Lower, ULONG LowerCount)
{
    DWM_WIN BlurWindow;
    RECTL Rectangles[4];
    LONG NcBottom;

    if (Window->BackdropType != DWM_BACKDROP_TRANSIENT ||
        (Window->BlurFlags & DWM_BLUR_DISABLE_FILTER))
        return NULL;

    BlurWindow = *Window;
    BlurWindow.BlurFlags = DWM_BLUR_ENABLE;
    if (Window->BackdropRegion == DWM_BACKDROP_REGION_WINDOW)
    {
        if (Window->LayerFlags &
            (DWM_WINDOW_NO_MODERN_BORDER | DWM_WINDOW_NO_BORDER_COLOR))
        {
            LONG visL, visT, visR, visB;

            DwmVisibleBounds(Window, &visL, &visT, &visR, &visB);
            if (visR > visL && visB > visT)
            {
                if (Window->CornerRadius != 0)
                {
                    RECTL Rounded[DWM_CORNER_MAX_RECTS];
                    ULONG Count = DwmBuildRoundedRects(Rounded, ARRAYSIZE(Rounded),
                                                       visR - visL, visB - visT,
                                                       Window->CornerRadius);
                    if (Count != 0)
                    {
                        ULONG Idx;

                        for (Idx = 0; Idx < Count; ++Idx)
                        {
                            Rounded[Idx].left += visL;
                            Rounded[Idx].right += visL;
                            Rounded[Idx].top += visT;
                            Rounded[Idx].bottom += visT;
                        }
                        BlurWindow.BlurRectCount = Count;
                        return DwmApplyBackdropBlurCached(
                            Composition, Width, Height, ClipLeft, ClipTop,
                            ClipRight, ClipBottom, &BlurWindow, Rounded,
                            !(Window->LayerFlags & (DWM_LWA_ALPHA |
                                                     DWM_LWA_COLORKEY)) &&
                            !(Window->BlurFlags & DWM_BLUR_ENABLE),
                            Lower, LowerCount);
                    }
                }
                Rectangles[0] = (RECTL){visL, visT, visR, visB};
                BlurWindow.BlurRectCount = 1;
                return DwmApplyBackdropBlurCached(
                    Composition, Width, Height, ClipLeft, ClipTop,
                    ClipRight, ClipBottom, &BlurWindow, Rectangles,
                    !(Window->LayerFlags & (DWM_LWA_ALPHA |
                                             DWM_LWA_COLORKEY)) &&
                    !(Window->BlurFlags & DWM_BLUR_ENABLE),
                    Lower, LowerCount);
            }
        }
        if (Window->CornerRadius != 0)
        {
            RECTL Rounded[DWM_CORNER_MAX_RECTS];
            ULONG Count = DwmBuildRoundedRects(Rounded, ARRAYSIZE(Rounded),
                                               Window->cx, Window->cy,
                                               Window->CornerRadius);
            if (Count != 0)
            {
                BlurWindow.BlurRectCount = Count;
                return DwmApplyBackdropBlurCached(
                    Composition, Width, Height, ClipLeft, ClipTop,
                    ClipRight, ClipBottom, &BlurWindow, Rounded,
                    !(Window->LayerFlags & (DWM_LWA_ALPHA |
                                             DWM_LWA_COLORKEY)) &&
                    !(Window->BlurFlags & DWM_BLUR_ENABLE),
                    Lower, LowerCount);
            }
        }
        BlurWindow.BlurFlags |= DWM_BLUR_REGION_ENTIRE_WINDOW;
        BlurWindow.BlurRectCount = 0;
        return DwmApplyBackdropBlurCached(
            Composition, Width, Height, ClipLeft, ClipTop, ClipRight,
            ClipBottom, &BlurWindow, NULL,
            !(Window->LayerFlags & (DWM_LWA_ALPHA | DWM_LWA_COLORKEY)) &&
            !(Window->BlurFlags & DWM_BLUR_ENABLE), Lower, LowerCount);
    }
    if (Window->BackdropRegion != DWM_BACKDROP_REGION_NONCLIENT)
        return NULL;

    {
        LONG visL = 0, visR = Window->cx, visB = Window->cy;

        if ((Window->LayerFlags &
             (DWM_WINDOW_NO_MODERN_BORDER | DWM_WINDOW_NO_BORDER_COLOR)) &&
            Window->ClientWidth > 0 && Window->ClientHeight > 0)
        {
            visL = Window->ClientX;
            visR = Window->ClientX + Window->ClientWidth;
            visB = Window->ClientY + Window->ClientHeight;
            if ((Window->LayerFlags & DWM_WINDOW_VSCROLL) && Window->ScrollbarWidth != 0)
                visR += (LONG)Window->ScrollbarWidth;
            if ((Window->LayerFlags & DWM_WINDOW_HSCROLL) && Window->ScrollbarHeight != 0)
                visB += (LONG)Window->ScrollbarHeight;
        }
        NcBottom = DwmBackdropNcBottom(Window);
        if (NcBottom > visB)
            NcBottom = visB;
        Rectangles[0] = (RECTL){visL, 0, visR, NcBottom};
        Rectangles[1] = (RECTL){visL, DwmBackdropInteriorBottom(Window),
                                visR, visB};
        Rectangles[2] = (RECTL){visL, NcBottom, DwmBackdropNcLeft(Window),
                                DwmBackdropInteriorBottom(Window)};
        Rectangles[3] = (RECTL){DwmBackdropInteriorRight(Window),
                                NcBottom, visR,
                                DwmBackdropInteriorBottom(Window)};
        BlurWindow.BlurRectCount = ARRAYSIZE(Rectangles);
        DwmApplyBackdropBlurCached(Composition, Width, Height,
                                   ClipLeft, ClipTop, ClipRight, ClipBottom,
                                   &BlurWindow, Rectangles, FALSE,
                                   Lower, LowerCount);
        return NULL;
    }
}

#define DWM_CORNER_KEEP_RADIUS 64

static ULONG g_cornerKeep[4 * DWM_CORNER_KEEP_RADIUS * DWM_CORNER_KEEP_RADIUS];

static void
DwmKeepCorners(ULONG *Composition, LONG Width, LONG Height, const DWM_WIN *Window, BOOL Restore)
{
    LONG r = (LONG)min(Window->CornerRadius, (ULONG)min(Window->cx / 2, Window->cy / 2));
    LONGLONG WindowX = (LONGLONG)Window->x - g_originX;
    LONGLONG WindowY = (LONGLONG)Window->y - g_originY;
    ULONG *Kept = g_cornerKeep;
    LONG Corner, Left, Top, x, y;

    if (r <= 0 || r > DWM_CORNER_KEEP_RADIUS)
        return;
    for (Corner = 0; Corner < 4; ++Corner)
    {
        Left = (Corner & 1) ? Window->cx - r : 0;
        Top = (Corner & 2) ? Window->cy - r : 0;
        for (y = Top; y < Top + r; ++y)
        {
            for (x = Left; x < Left + r; ++x, ++Kept)
            {
                LONGLONG ScreenX = WindowX + x, ScreenY = WindowY + y;
                ULONG *Pixel;

                if (ScreenX < 0 || ScreenY < 0 || ScreenX >= Width || ScreenY >= Height ||
                    DwmCornerAlpha(x, y, Window->cx, Window->cy, Window->CornerRadius) != 0)
                    continue;
                Pixel = Composition + (SIZE_T)ScreenY * Width + (SIZE_T)ScreenX;
                if (Restore)
                    *Pixel = *Kept;
                else
                    *Kept = *Pixel;
            }
        }
    }
}

static LONG
DwmShadowCornerInset(const DWM_WIN *Window, LONG y)
{
    LONG visL, visT, visR, visB, visW, visH;
    LONG r, x;

    DwmVisibleBounds(Window, &visL, &visT, &visR, &visB);
    visW = visR - visL;
    visH = visB - visT;
    r = (LONG)min(Window->CornerRadius, (ULONG)min(visW / 2, visH / 2));
    if (r <= 0 || (y >= r && y < visH - r))
        return 0;

    for (x = 0; x < r; ++x)
    {
        if (DwmCornerAlpha(x, y, visW, visH, Window->CornerRadius) == 255)
            break;
    }
    return x;
}

static void
DwmBlendShadowSpan(ULONG *Row, LONG X0, LONG X1, ULONG WideY, ULONG TightY)
{
    LONG x;

    for (x = X0; x < X1; ++x)
    {
        ULONG WideAlpha = (g_shadowCoverWide[x] * WideY) >> 8;
        ULONG TightAlpha = (g_shadowCoverTight[x] * TightY) >> 8;
        ULONG Alpha = WideAlpha + TightAlpha - ((WideAlpha * TightAlpha) >> 8);
        ULONG Inverse, Pixel;

        if (Alpha == 0)
            continue;
        if (Alpha > 255)
            Alpha = 255;
        Inverse = 256u - Alpha;
        Pixel = Row[x];
        Row[x] = ((((Pixel & 0xff00ffu) * Inverse) >> 8) & 0xff00ffu) |
                 ((((Pixel & 0xff00u) * Inverse) >> 8) & 0xff00u);
    }
}

static BOOL
DwmBlendShadow(ULONG *comp, LONG scrW, LONG scrH,
               LONG clipL, LONG clipT, LONG clipR, LONG clipB,
               const DWM_WIN *w)
{
    DWM_WIN AnimatedWindow;

    if (w->AnimFlags != 0)
    {
        if (w->AnimCx <= 0 || w->AnimCy <= 0)
            return TRUE;
        AnimatedWindow = *w;
        AnimatedWindow.x = w->AnimX;
        AnimatedWindow.y = w->AnimY;
        AnimatedWindow.cx = w->AnimCx;
        AnimatedWindow.cy = w->AnimCy;
        w = &AnimatedWindow;
    }

    MONITORINFO monitorInfo;
    HMONITOR monitor;
    RECT ownerRect;
    LONGLONG ownerX = (LONGLONG)w->x - g_originX;
    LONGLONG ownerY = (LONGLONG)w->y - g_originY;
    LONGLONG ownerRight = ownerX + w->cx;
    LONGLONG ownerBottom = ownerY + w->cy;

    if ((w->LayerFlags &
         (DWM_WINDOW_NO_MODERN_BORDER | DWM_WINDOW_NO_BORDER_COLOR)) &&
        w->ClientWidth > 0 && w->ClientHeight > 0)
    {
        ownerX += w->ClientX;
        ownerRight = ownerX + w->ClientWidth;
        ownerBottom = ownerY + w->ClientY + w->ClientHeight;
        if ((w->LayerFlags & DWM_WINDOW_VSCROLL) && w->ScrollbarWidth != 0)
            ownerRight += (LONG)w->ScrollbarWidth;
        if ((w->LayerFlags & DWM_WINDOW_HSCROLL) && w->ScrollbarHeight != 0)
            ownerBottom += (LONG)w->ScrollbarHeight;
    }

    LONGLONG shadowLeft = ownerX - g_shadowMarginLeft;
    LONGLONG shadowTop = ownerY - g_shadowMarginTop;
    LONGLONG shadowRight = ownerRight + g_shadowMarginRight;
    LONGLONG shadowBottom = ownerBottom + g_shadowMarginBottom;
    LONG y0, y1, x0, x1, x, y;
    ULONG wideOpacity, tightOpacity, windowAlpha = 255;
    const DWM_SHADOW_KERNEL *tightKernel;
    LONG verticalOffset;
    BOOL active, dark;

    if (g_shadowWide.Prefix == NULL ||
        g_shadowActiveTight.Prefix == NULL ||
        g_shadowInactiveTight.Prefix == NULL ||
        w->cx <= 0 || w->cy <= 0 ||
        !(w->LayerFlags & DWM_WINDOW_NC_SHADOW))
        return TRUE;

    ownerRect.left = w->x;
    ownerRect.top = w->y;
    ownerRect.right = w->x + w->cx;
    ownerRect.bottom = w->y + w->cy;
    monitor = MonitorFromRect(&ownerRect, MONITOR_DEFAULTTONEAREST);
    monitorInfo.cbSize = sizeof(monitorInfo);
    if (monitor != NULL && GetMonitorInfoW(monitor, &monitorInfo))
    {
        LONGLONG workLeft = (LONGLONG)monitorInfo.rcWork.left - g_originX;
        LONGLONG workTop = (LONGLONG)monitorInfo.rcWork.top - g_originY;
        LONGLONG workRight = (LONGLONG)monitorInfo.rcWork.right - g_originX;
        LONGLONG workBottom = (LONGLONG)monitorInfo.rcWork.bottom - g_originY;

        /* Appbars occupy the monitor area excluded from rcWork. They are
         * shell layers, not ordinary framed windows, and must not acquire an
         * active/inactive non-client shadow when their focus state changes. */
        if ((monitorInfo.rcWork.left > monitorInfo.rcMonitor.left &&
             ownerRect.right <= monitorInfo.rcWork.left) ||
            (monitorInfo.rcWork.top > monitorInfo.rcMonitor.top &&
             ownerRect.bottom <= monitorInfo.rcWork.top) ||
            (monitorInfo.rcWork.right < monitorInfo.rcMonitor.right &&
             ownerRect.left >= monitorInfo.rcWork.right) ||
            (monitorInfo.rcWork.bottom < monitorInfo.rcMonitor.bottom &&
             ownerRect.top >= monitorInfo.rcWork.bottom))
        {
            return TRUE;
        }

        if (monitorInfo.rcWork.left > monitorInfo.rcMonitor.left &&
            shadowLeft < workLeft)
            shadowLeft = workLeft;
        if (monitorInfo.rcWork.top > monitorInfo.rcMonitor.top &&
            shadowTop < workTop)
            shadowTop = workTop;
        if (monitorInfo.rcWork.right < monitorInfo.rcMonitor.right &&
            shadowRight > workRight)
            shadowRight = workRight;
        if (monitorInfo.rcWork.bottom < monitorInfo.rcMonitor.bottom &&
            shadowBottom > workBottom)
            shadowBottom = workBottom;
    }

    if (shadowRight <= clipL || shadowLeft >= clipR ||
        shadowBottom <= clipT || shadowTop >= clipB)
        return TRUE;

    x0 = (shadowLeft < clipL) ? clipL : (LONG)shadowLeft;
    x1 = (shadowRight > clipR) ? clipR : (LONG)shadowRight;
    y0 = (shadowTop < clipT) ? clipT : (LONG)shadowTop;
    y1 = (shadowBottom > clipB) ? clipB : (LONG)shadowBottom;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > scrW) x1 = scrW;
    if (y1 > scrH) y1 = scrH;
    if (x1 <= x0 || y1 <= y0)
        return TRUE;

    active = (w->LayerFlags & DWM_WINDOW_ACTIVE) != 0;
    dark = (w->LayerFlags & DWM_WINDOW_DARK) != 0;
    tightKernel = active ? &g_shadowActiveTight : &g_shadowInactiveTight;
    verticalOffset = active ? g_shadowActiveOffset : g_shadowInactiveOffset;
    if (dark)
    {
        if (active)
        {
            wideOpacity = DWM_SHADOW_DARK_ACTIVE_WIDE_OPACITY;
            tightOpacity = DWM_SHADOW_DARK_ACTIVE_TIGHT_OPACITY;
        }
        else
        {
            wideOpacity = DWM_SHADOW_DARK_INACTIVE_OPACITY;
            tightOpacity = 0;
        }
    }
    else if (active)
    {
        wideOpacity = DWM_SHADOW_ACTIVE_WIDE_OPACITY;
        tightOpacity = DWM_SHADOW_ACTIVE_TIGHT_OPACITY;
    }
    else
    {
        wideOpacity = DWM_SHADOW_INACTIVE_WIDE_OPACITY;
        tightOpacity = DWM_SHADOW_INACTIVE_TIGHT_OPACITY;
    }
    if (w->LayerFlags & DWM_LWA_ALPHA)
        windowAlpha = w->Alpha;

    LONG ownerCx = (LONG)(ownerRight - ownerX);
    LONG ownerCy = (LONG)(ownerBottom - ownerY);

    if (DwmGpuComposeIsActive())
    {
        RECT Bounds = {x0, y0, x1, y1};
        return DwmGpuComposeShadow(&Bounds, ownerX, ownerY, ownerCx, ownerCy,
                                  verticalOffset, g_shadowMarginLeft, active,
                                  wideOpacity, tightOpacity, windowAlpha);
    }

    if (!DwmEnsureShadowCoverage(scrW))
        return TRUE;
    {
        LONG xs = x1, xe = x0;

        for (x = x0; x < x1; ++x)
        {
            LONGLONG Position = (LONGLONG)x - ownerX;
            ULONG Wide = DwmShadowCoverage(&g_shadowWide, Position, ownerCx);
            ULONG Tight = DwmShadowCoverage(tightKernel, Position, ownerCx);

            g_shadowCoverWide[x] = (Wide * 256u + 32767u) / 65535u;
            g_shadowCoverTight[x] = (Tight * 256u + 32767u) / 65535u;
            if (g_shadowCoverWide[x] != 0 || g_shadowCoverTight[x] != 0)
            {
                if (x < xs) xs = x;
                xe = x + 1;
            }
        }
        x0 = xs;
        x1 = xe;
    }
    if (x1 <= x0)
        return TRUE;

    for (y = y0; y < y1; y++)
    {
        ULONG *row = comp + (SIZE_T)y * scrW;
        LONGLONG PositionY = (LONGLONG)y - ownerY - verticalOffset;
        ULONG WideY = DwmShadowCoverage(&g_shadowWide, PositionY, ownerCy);
        ULONG TightY = DwmShadowCoverage(tightKernel, PositionY, ownerCy);

        WideY = (ULONG)(((ULONGLONG)WideY * wideOpacity * windowAlpha) /
                        (65535ull * 1000ull));
        TightY = (ULONG)(((ULONGLONG)TightY * tightOpacity * windowAlpha) /
                         (65535ull * 1000ull));
        if (WideY == 0 && TightY == 0)
            continue;

        if ((LONGLONG)y >= ownerY && (LONGLONG)y < ownerBottom)
        {
            LONG inset = DwmShadowCornerInset(w, (LONG)((LONGLONG)y - ownerY));
            LONGLONG coverLeft = ownerX + inset;
            LONGLONG coverRight = ownerRight - inset;
            LONG leftEnd = (coverLeft <= x0) ? x0 :
                           (coverLeft >= x1) ? x1 : (LONG)coverLeft;
            LONG rightStart = (coverRight <= x0) ? x0 :
                              (coverRight >= x1) ? x1 : (LONG)coverRight;

            DwmBlendShadowSpan(row, x0, leftEnd, WideY, TightY);
            DwmBlendShadowSpan(row, rightStart, x1, WideY, TightY);
        }
        else
        {
            DwmBlendShadowSpan(row, x0, x1, WideY, TightY);
        }
    }
    return TRUE;
}


static ULONGLONG g_statGlassPixels, g_statBlitPixels;
static ULONGLONG g_statConstantGlassPixels, g_statFullWeightGlassPixels;

/* Exact signed /255 for every channel delta times an opacity.  Keeping this
 * in 32-bit arithmetic lets the ARM64 compiler process four pixels per
 * vector instead of widening each product to 64 bits. */
static LONG
DwmDivideChannel255(LONG Value)
{
    ULONG Magnitude = Value < 0 ? (ULONG)-Value : (ULONG)Value;
    LONG Quotient = (LONG)((Magnitude * 65794u) >> 24);

    return Value < 0 ? -Quotient : Quotient;
}

/* Uniform glass runs share all material classification. Keep the signed
 * division used by the scalar path: a weighted average rounds differently
 * when the backdrop channel is darker than the tint. */
static void
DwmBlendConstantGlass(ULONG * __restrict Dest,
                      const ULONG * __restrict Base, LONG Count,
                      ULONG Color, ULONG Key, ULONG Opacity, ULONG Weight)
{
    LONG Red = (Color >> 16) & 255, Green = (Color >> 8) & 255;
    LONG Blue = Color & 255;
    LONG KeyRed = (Key >> 16) & 255, KeyGreen = (Key >> 8) & 255;
    LONG KeyBlue = Key & 255;
    LONG Shift = (255u - Opacity) * Weight / 255u;
    LONG Index;

    for (Index = 0; Index < Count; ++Index)
    {
        ULONG Under = Base[Index];
        LONG R = Red + DwmDivideChannel255(
            ((LONG)((Under >> 16) & 255) - KeyRed) * Shift);
        LONG G = Green + DwmDivideChannel255(
            ((LONG)((Under >> 8) & 255) - KeyGreen) * Shift);
        LONG B = Blue + DwmDivideChannel255(
            ((LONG)(Under & 255) - KeyBlue) * Shift);

        if (R < 0) R = 0; else if (R > 255) R = 255;
        if (G < 0) G = 0; else if (G > 255) G = 255;
        if (B < 0) B = 0; else if (B > 255) B = 255;
        Dest[Index] = ((ULONG)R << 16) | ((ULONG)G << 8) | (ULONG)B;
    }
}

static void
DwmBlendGlassSpan(ULONG * __restrict Dest, const ULONG * __restrict Base,
                  const ULONG * __restrict Source,
                  LONG Count, ULONG BackdropKey, ULONG ColorizationKey,
                  ULONG Opacity, ULONG Fill, BOOL UseFill)
{
    LONG Index;

    for (Index = 0; Index < Count; ++Index)
    {
        ULONG Color = DwmGlassSourceColor(Source[Index], Fill, UseFill);
        ULONG Under = Base[Index];
        ULONG Near = DwmChannelDistance(Color, BackdropKey);
        ULONG Other = DwmChannelDistance(Color, ColorizationKey);
        ULONG Key = Other < Near ? ColorizationKey : BackdropKey;
        ULONG Weight, Shift;
        LONG Red, Green, Blue;

        Weight = DwmMaterialWeight(Color, Key);
        Shift = (255u - Opacity) * Weight / 255u;
        Red = ((Color >> 16) & 255) + DwmDivideChannel255(
            ((LONG)((Under >> 16) & 255) -
             (LONG)((Key >> 16) & 255)) * (LONG)Shift);
        Green = ((Color >> 8) & 255) + DwmDivideChannel255(
            ((LONG)((Under >> 8) & 255) -
             (LONG)((Key >> 8) & 255)) * (LONG)Shift);
        Blue = (Color & 255) + DwmDivideChannel255(
            ((LONG)(Under & 255) - (LONG)(Key & 255)) * (LONG)Shift);
        if (Red < 0) Red = 0; else if (Red > 255) Red = 255;
        if (Green < 0) Green = 0; else if (Green > 255) Green = 255;
        if (Blue < 0) Blue = 0; else if (Blue > 255) Blue = 255;
        Dest[Index] = ((ULONG)Red << 16) | ((ULONG)Green << 8) | (ULONG)Blue;
    }
}

static ULONG
DwmFrameMaterial(ULONG Source, ULONG Under, const DWM_WIN *Window,
                 ULONG BackdropKey, ULONG ColorizationKey,
                 const ULONG *Wallpaper)
{
    ULONG Near = DwmChannelDistance(Source, BackdropKey);
    ULONG Other = DwmChannelDistance(Source, ColorizationKey);
    ULONG Key = BackdropKey, Weight = 0, Shift;
    LONG Red, Green, Blue;

    if (Other < Near)
    {
        Near = Other;
        Key = ColorizationKey;
    }
    if (Near == 0 && Wallpaper != NULL &&
        (Window->BackdropType == DWM_BACKDROP_MAIN ||
         Window->BackdropType == DWM_BACKDROP_TABBED))
    {
        ULONG Base = *Wallpaper;
        ULONG Opacity = Window->BackdropOpacity;
        ULONG Inverse = 255u - Opacity;

        return ((((Source >> 16) & 0xFFu) * Opacity + ((Base >> 16) & 0xFFu) * Inverse) / 255u << 16) |
               ((((Source >> 8) & 0xFFu) * Opacity + ((Base >> 8) & 0xFFu) * Inverse) / 255u << 8) |
               (((Source & 0xFFu) * Opacity + (Base & 0xFFu) * Inverse) / 255u);
    }
    Weight = DwmMaterialWeight(Source, Key);
    if (Weight == 0)
        return Source;

    Shift = (255u - Window->BackdropOpacity) * Weight / 255u;
    Red = (LONG)((Source >> 16) & 0xFFu) +
          ((LONG)((Under >> 16) & 0xFFu) - (LONG)((Key >> 16) & 0xFFu)) * (LONG)Shift / 255;
    Green = (LONG)((Source >> 8) & 0xFFu) +
            ((LONG)((Under >> 8) & 0xFFu) - (LONG)((Key >> 8) & 0xFFu)) * (LONG)Shift / 255;
    Blue = (LONG)(Source & 0xFFu) +
           ((LONG)(Under & 0xFFu) - (LONG)(Key & 0xFFu)) * (LONG)Shift / 255;
    if (Red < 0) Red = 0; else if (Red > 255) Red = 255;
    if (Green < 0) Green = 0; else if (Green > 255) Green = 255;
    if (Blue < 0) Blue = 0; else if (Blue > 255) Blue = 255;
    return ((ULONG)Red << 16) | ((ULONG)Green << 8) | (ULONG)Blue;
}

static void
DwmBlendFrameBand(ULONG *Dest, const ULONG *Under, const ULONG *Source,
                  const ULONG *Wallpaper, LONG Count,
                  LONG SourceX, LONG Row, const DWM_WIN *Window,
                  BOOL UseBackdrop, ULONG BackdropKey, ULONG ColorizationKey,
                  ULONG Frame, const ULONG *FrameAtlas, const ULONG *const *Buttons, ULONG WindowAlpha)
                  
{
    static volatile LONG BlendLogGate;
    static volatile LONG BlendLogTick;
    LONG Index, ClientRight, ClientBottom;
    ULONG Button, FrameAlpha, Base, Background;
    BOOL UseMaterial, SuppressFrame, FrameImage, Premultiplied, ClientPixel;
    BOOL ScrollbarPixel;
    BOOL LegacyRendering;
    BOOL BlendLog = FALSE;
    DWORD Now = GetTickCount();

    if (Now - (DWORD)BlendLogTick >= 1000 &&
        InterlockedCompareExchange(&BlendLogGate, 1, 0) == 0)
    {
        InterlockedExchange(&BlendLogTick, (LONG)Now);
        BlendLog = TRUE;
    }
    FrameAlpha = 0;
    ClientRight = Window->ClientX + Window->ClientWidth;
    ClientBottom = Window->ClientY + Window->ClientHeight;
    Background = DwmFrameBackgroundRgb(Source, Count, Frame);
    Premultiplied = (Window->LayerFlags &
                     (DWM_WINDOW_PREMULTIPLIED_ALPHA |
                      DWM_WINDOW_DX_PREMULTIPLIED_ALPHA)) != 0;
    LegacyRendering = (Window->LayerFlags & DWM_WINDOW_LEGACY_RENDERING) != 0;

    for (Index = 0; Index < Count; ++Index)
    {
        LONG X = SourceX + Index;
        ULONG s = Source[Index], f = Frame, Alpha = (s >> 24) & 0xFFu, AtlasAlpha = 0;
        FrameImage = FALSE;
        ClientPixel = X >= Window->ClientX && X < ClientRight &&
                      Row >= Window->ClientY && Row < ClientBottom;
        ScrollbarPixel = DwmScrollbarArea(Window, X, Row);
        if ((Window->LayerFlags & (DWM_WINDOW_HSCROLL | DWM_WINDOW_VSCROLL)) ==
            (DWM_WINDOW_HSCROLL | DWM_WINDOW_VSCROLL) &&
            g_gripDiagSeq != g_frameSeq &&
            X >= Window->ClientX + Window->ClientWidth &&
            X < Window->ClientX + Window->ClientWidth + Window->ScrollbarWidth &&
            Row >= Window->ClientY + Window->ClientHeight &&
            Row < Window->ClientY + Window->ClientHeight + Window->ScrollbarHeight)
        {
            g_gripDiagSeq = g_frameSeq;
            DwmLogFmt("DIAG gripPixel surf=%u at=%ld,%ld src=0x%08lx alpha=%u scroll=%u/%u",
                      Window->SurfaceId, X, Row, s, Alpha,
                      !!(Window->LayerFlags & DWM_WINDOW_HSCROLL),
                      !!(Window->LayerFlags & DWM_WINDOW_VSCROLL));
        }

        if (FrameAtlas != NULL && X >= 0 && X < Window->cx &&
            Row >= 0 && Row < Window->cy)
        {
            f = FrameAtlas[(SIZE_T)Row * (ULONG)Window->cx + (ULONG)X];
            AtlasAlpha = (f >> 24) & 0xFFu;
            FrameImage = TRUE;
        }
        ULONG Inverse = 255u - Alpha, Coverage = WindowAlpha, d;
        ULONG Red, Green, Blue, Out;
        BOOL Content = FALSE;

        for (Button = 0; Button < DWM_CAPTION_BUTTONS; ++Button)
        {
            const RECTL *Rect = &Window->CaptionButtons[Button];

            if (Buttons[Button] != NULL && X >= Rect->left && X < Rect->right &&
                Row >= Rect->top && Row < Rect->bottom)
            {
                f = Buttons[Button][(SIZE_T)(Row - Rect->top) * (ULONG)(Rect->right - Rect->left) +
                                    (ULONG)(X - Rect->left)];
                FrameImage = TRUE;
                Content = FALSE;
                break;
            }
        }
        SuppressFrame = Button == DWM_CAPTION_BUTTONS &&
                        DwmSuppressModernBorder(Window, X, Row);
        if (LegacyRendering && !SuppressFrame)
            Content = TRUE;
        if (Button == DWM_CAPTION_BUTTONS && !SuppressFrame &&
            (ClientPixel || ScrollbarPixel) && AtlasAlpha == 0)
            Content = TRUE;
        if (Button == DWM_CAPTION_BUTTONS && !SuppressFrame &&
            DwmContentBackdropForegroundPixel(Window, s, BackdropKey, ColorizationKey))
            Content = TRUE;
        if (Button == DWM_CAPTION_BUTTONS && !SuppressFrame && FrameImage &&
            !DwmFramedSourceBackground(Window, s, Background, f,
                                       ClientPixel || ScrollbarPixel))
            Content = TRUE;
        UseMaterial = FALSE;
        if (SuppressFrame)
        {
            ULONG Rgb = s & 0x00FFFFFFu;
            ULONG FrameRgb = Frame & 0x00FFFFFFu;

            FrameAlpha = FrameImage ? ((f >> 24) & 0xFFu) : 255;
            if (FrameAlpha == 0)
                FrameAlpha = 255;
            if (ScrollbarPixel)
                Content = TRUE;
            else
                Content = Premultiplied
                          ? (Alpha != 0 && Rgb != 0 && Rgb != FrameRgb)
                          : (Rgb != FrameRgb &&
                             (Alpha != 0 || Rgb != Background));
        }
        else
        {
            FrameAlpha = !FrameImage ? 255 : ((f >> 24) & 0xFFu);
            if (UseMaterial)
                f = DwmFrameMaterial(f & 0x00FFFFFFu, Under[Index], Window, BackdropKey, ColorizationKey,
                                     Wallpaper != NULL ? &Wallpaper[Index] : NULL);
        }
        if (FrameAlpha < 255)
        {
            Base = (UseMaterial && Wallpaper != NULL) ? Wallpaper[Index] : Under[Index];
            f = ((((f >> 16) & 0xFFu) * FrameAlpha +
                  ((Base >> 16) & 0xFFu) * (255u - FrameAlpha)) / 255u << 16) |
                ((((f >> 8) & 0xFFu) * FrameAlpha +
                  ((Base >> 8) & 0xFFu) * (255u - FrameAlpha)) / 255u << 8) |
                (((f & 0xFFu) * FrameAlpha +
                  (Base & 0xFFu) * (255u - FrameAlpha)) / 255u);
        }
        if (LegacyRendering && !SuppressFrame)
            Out = s & 0x00FFFFFFu;
        else if (Content)
        {
            if (Premultiplied || (Alpha != 0 && Alpha < 255))
            {
                Red = (s >> 16 & 0xFFu) + (f >> 16 & 0xFFu) * Inverse / 255u;
                Green = (s >> 8 & 0xFFu) + (f >> 8 & 0xFFu) * Inverse / 255u;
                Blue = (s & 0xFFu) + (f & 0xFFu) * Inverse / 255u;
                if (Red > 255) Red = 255;
                if (Green > 255) Green = 255;
                if (Blue > 255) Blue = 255;
                Out = (Red << 16) | (Green << 8) | Blue;
            }
            else if (Alpha == 0 &&
                     (Background == 0 ||
                      (X >= Window->ClientX && X < ClientRight &&
                       Row < ClientBottom &&
                       Background != (f & 0x00FFFFFFu))))
            {
                ULONG sr = (s >> 16) & 0xFFu;
                ULONG sg = (s >> 8) & 0xFFu;
                ULONG sb = s & 0xFFu;
                ULONG EffAlpha = sr > sg ? sr : sg;
                ULONG EffInverse;

                if (sb > EffAlpha)
                    EffAlpha = sb;
                EffInverse = 255u - EffAlpha;
                Red = sr + ((f >> 16) & 0xFFu) * EffInverse / 255u;
                Green = sg + ((f >> 8) & 0xFFu) * EffInverse / 255u;
                Blue = sb + (f & 0xFFu) * EffInverse / 255u;
                if (Red > 255) Red = 255;
                if (Green > 255) Green = 255;
                if (Blue > 255) Blue = 255;
                Out = (Red << 16) | (Green << 8) | Blue;
            }
            else
                Out = s & 0x00FFFFFFu;
            if (UseMaterial)
                Out = DwmFrameMaterial(Out, Under[Index], Window, BackdropKey, ColorizationKey,
                                       Wallpaper != NULL ? &Wallpaper[Index] : NULL);
        }
        else
        {
            if (Alpha == 0)
                s = 0;
            Red = ((s >> 16) & 0xFFu) + ((f >> 16) & 0xFFu) * Inverse / 255u;
            Green = ((s >> 8) & 0xFFu) + ((f >> 8) & 0xFFu) * Inverse / 255u;
            Blue = (s & 0xFFu) + (f & 0xFFu) * Inverse / 255u;
            if (Red > 255) Red = 255;
            if (Green > 255) Green = 255;
            if (Blue > 255) Blue = 255;
            Out = (Red << 16) | (Green << 8) | Blue;
        }
        if (BlendLog && Index == 0)
        {
            DwmLogFmtThrottled("DWM blend surf=%u x=%ld row=%ld src=0x%08lx frame=0x%08lx frameAlpha=%u srcAlpha=%u frameImage=%d content=%d premul=%d bg=0x%06lx suppress=%d button=%u key=0x%08lx out=0x%08lx flags=0x%08lx",
                               Window->SurfaceId, X, Row, s, f, FrameAlpha, Alpha,
                               FrameImage, Content, Premultiplied, Background,
                               SuppressFrame, Button,
                               ColorizationKey, Out, Window->LayerFlags);
        }

        if ((Window->LayerFlags & DWM_WINDOW_NO_MODERN_BORDER) &&
            Row >= Window->ClientY && !ScrollbarPixel &&
            (X < Window->ClientX || X >= ClientRight || Row >= ClientBottom))
            Out = Under[Index];
        if (!SuppressFrame)
            Out = DwmApplyWindowOutline(Window, X, Row, Out);
        if (Window->CornerRadius != 0)
            Coverage = Coverage * DwmVisibleCornerAlpha(Window, X, Row) / 255u;
        if (Coverage >= 255)
        {
            Dest[Index] = Out;
            continue;
        }
        d = Dest[Index];
        Dest[Index] =
            ((((Out >> 16) & 0xFFu) * Coverage + ((d >> 16) & 0xFFu) * (255u - Coverage)) / 255u << 16) |
            ((((Out >> 8) & 0xFFu) * Coverage + ((d >> 8) & 0xFFu) * (255u - Coverage)) / 255u << 8) |
            (((Out & 0xFFu) * Coverage + (d & 0xFFu) * (255u - Coverage)) / 255u);
    }
    if (BlendLog)
        InterlockedExchange(&BlendLogGate, 0);
}

static void
DwmBlitWindow(ULONG *comp, LONG scrW,
              LONG clipL, LONG clipT, LONG clipR, LONG clipB,
              const BYTE *pix, const ULONG *wallpaper,
              const ULONG *backdropBase, const DWM_WIN *w,
              const ULONG *const *FrameButtons, const ULONG *FrameAtlas)
{
    LONG r, r0, r1, x0, x1, srcx0, dy, x, width;
    LONGLONG wx = (LONGLONG)w->x - g_originX;
    LONGLONG wy = (LONGLONG)w->y - g_originY;
    LONGLONG right, bottom;
    BOOL useKey = (w->LayerFlags & DWM_LWA_COLORKEY) != 0;
    BOOL useCorner = w->CornerRadius != 0;
    LONG cornerRows = (LONG)min(w->CornerRadius, (ULONG)min(w->cx / 2, w->cy / 2));
    BOOL useAlpha = (w->LayerFlags & DWM_LWA_ALPHA) != 0 && w->Alpha < 255;
    BOOL usePremultiplied = (w->LayerFlags & DWM_WINDOW_PREMULTIPLIED_ALPHA) != 0;
    BOOL usePixelAlpha = usePremultiplied;
    BOOL useFrame = (w->LayerFlags & DWM_WINDOW_FRAME_ALPHA) != 0;
    BOOL useThemedFrame = (w->LayerFlags & DWM_WINDOW_THEMED_FRAME) != 0;
    BOOL useFrameAtlas = useFrame || useThemedFrame;
    BOOL useBackdrop = w->BackdropType >= DWM_BACKDROP_MAIN &&
                       w->BackdropType <= DWM_BACKDROP_TABBED &&
                       w->BackdropRegion != 0 && w->BackdropOpacity < 255 &&
                       (useFrame || w->BackdropRegion == DWM_BACKDROP_REGION_WINDOW);
    LONG ncBottom = DwmBackdropNcBottom(w);
    LONG ncLeft = DwmBackdropNcLeft(w);
    LONG ncRight = DwmBackdropInteriorRight(w);
    LONG ncTop = DwmBackdropInteriorBottom(w);
    ULONG a = w->Alpha, key = 0, backdropKey = 0, colorizationKey = 0;
    ULONG frameKey = 0, frameAlpha = 255, button;
    const ULONG *frameButtons[DWM_CAPTION_BUTTONS] = { NULL };
    const ULONG *frameAtlas = NULL;
    BOOL useEdge = useBackdrop && w->BackdropRegion == DWM_BACKDROP_REGION_WINDOW;
    BOOL edgeLeft, edgeTop, edgeRight, edgeBottom;
    LONG sampleX, sampleY;
    ULONG sampleCaption, sampleClient, sampleBottom;

    if (w->cx <= 0 || w->cy <= 0 ||
        (ULONG)w->cx > ((ULONG)-1) / sizeof(ULONG) ||
        w->Stride < (ULONG)w->cx * sizeof(ULONG))
        return;

    right = wx + w->cx;
    bottom = wy + w->cy;
    if (right <= clipL || wx >= clipR || bottom <= clipT || wy >= clipB)
        return;
    x0 = (wx < clipL) ? clipL : (LONG)wx;
    x1 = (right > clipR) ? clipR : (LONG)right;
    if (x1 <= x0) return;
    srcx0 = (LONG)(x0 - wx);
    width = x1 - x0;

    r0 = (wy < clipT) ? (LONG)(clipT - wy) : 0;
    r1 = (bottom > clipB) ? (LONG)(clipB - wy) : w->cy;
    if (r1 <= r0) return;

    if (useKey)
    {
        ULONG c = w->ColorKey;
        key = ((c & 0xFFu) << 16) | (c & 0xFF00u) | ((c >> 16) & 0xFFu);
    }
    edgeLeft = wx > 0;
    edgeTop = wy > 0;
    edgeRight = right < g_W;
    edgeBottom = bottom < g_H;
    if (useBackdrop)
    {
        ULONG c = w->BackdropColor;
        backdropKey = ((c & 0xFFu) << 16) |
                      (c & 0xFF00u) | ((c >> 16) & 0xFFu);
        c = w->BackdropColorization;
        colorizationKey = ((c & 0xFFu) << 16) |
                          (c & 0xFF00u) | ((c >> 16) & 0xFFu);
    }
    if (useFrameAtlas)
    {
        frameKey = DwmFrameKey(w);
        frameAtlas = FrameAtlas;
        if (useAlpha)
            frameAlpha = a;
        for (button = 0; button < DWM_CAPTION_BUTTONS; ++button)
            frameButtons[button] = FrameButtons != NULL ? FrameButtons[button] :
                                   DwmFrameButtonImage(w, button, frameKey);
    }

    sampleX = w->ClientX + w->ClientWidth / 2;
    if (sampleX < 0) sampleX = 0;
    if (sampleX >= w->cx) sampleX = w->cx - 1;
    sampleY = w->ClientY / 2;
    if (sampleY < 0) sampleY = 0;
    if (sampleY >= w->cy) sampleY = w->cy - 1;
    sampleCaption = ((const ULONG *)(pix + (SIZE_T)sampleY * w->Stride))[sampleX];
    sampleY = w->ClientY + w->ClientHeight / 2;
    if (sampleY < 0) sampleY = 0;
    if (sampleY >= w->cy) sampleY = w->cy - 1;
    sampleClient = ((const ULONG *)(pix + (SIZE_T)sampleY * w->Stride))[sampleX];
    sampleY = w->cy - 1;
    sampleBottom = ((const ULONG *)(pix + (SIZE_T)sampleY * w->Stride))[sampleX];
    DwmLogFmtThrottled("DWM pixelState surf=%u at=%ld,%ld,%ldx%ld client=%ld,%ld,%ldx%ld flags=0x%08lx blur=0x%08lx backdrop=%u/%u/%u content=%u extend=%lu/%lu/%lu/%lu frame=%d key=0x%08lx bk=0x%08lx ck=0x%08lx atlas=%d alpha=%u usePixelAlpha=%d cap=0x%08lx client=0x%08lx bottom=0x%08lx",
                       w->SurfaceId, w->x, w->y, w->cx, w->cy,
                       w->ClientX, w->ClientY, w->ClientWidth, w->ClientHeight,
                       w->LayerFlags, w->BlurFlags, w->BackdropType,
                       w->BackdropRegion, w->BackdropOpacity, w->ContentBackdrop,
                       w->BackdropNcExtend, w->BackdropNcExtendLeft,
                       w->BackdropNcExtendRight, w->BackdropNcExtendBottom,
                       useFrame, frameKey, backdropKey, colorizationKey,
                        frameAtlas != NULL, w->Alpha,
                       usePixelAlpha, sampleCaption, sampleClient, sampleBottom);
    DwmBorderProbeLog(w, pix, frameAtlas, frameKey);

    for (r = r0; r < r1; r++)
    {
        const ULONG *srcrow;
        const ULONG *wallpaperrow = NULL;
        const ULONG *baserow;
        ULONG *dstrow;
        LONG opaqueStart = 0, opaqueEnd = 0;
        LONG glassStart = 0, glassEnd = width;
        LONG directStart = 0, directEnd = 0;
        BOOL glassRun = FALSE;
        LONG bandStart[5], bandEnd[5], bandCount = 0, band = 0, segEnd;

        if (g_frameStats) InterlockedExchangeAdd64((volatile LONG64 *)&g_statBlitPixels, width);
        dy = (LONG)(wy + r);
        srcrow = (const ULONG *)(pix + (SIZE_T)r * w->Stride) + srcx0;
        dstrow = comp + (SIZE_T)dy * scrW + x0;
        baserow = dstrow;
        if (wallpaper != NULL)
            wallpaperrow = wallpaper + (SIZE_T)dy * scrW + x0;
        if (backdropBase != NULL)
        {
            LONG visL, visT, visR, visB, visW, visH;
            LONG Radius = (LONG)w->CornerRadius;
            LONG Inset = 0;

            DwmVisibleBounds(w, &visL, &visT, &visR, &visB);
            visW = visR - visL;
            visH = visB - visT;
            baserow = backdropBase + (SIZE_T)dy * scrW + x0;
            if (Radius > visW / 2) Radius = visW / 2;
            if (Radius > visH / 2) Radius = visH / 2;
            if (Radius > 0 && (r < visT + Radius || r >= visB - Radius))
            {
                double CornerY = r < visT + Radius ?
                    (double)Radius - ((double)(r - visT) + 0.5) :
                    ((double)(r - visT) + 0.5) - (double)(visH - Radius);
                double CornerX = sqrt((double)Radius * Radius -
                                      CornerY * CornerY);
                Inset = Radius - (LONG)(CornerX + 0.5);
                if (Inset < 0) Inset = 0;
            }
            directStart = (visL + Inset) > srcx0 ? (visL + Inset) - srcx0 : 0;
            directEnd = visR - Inset - srcx0;
            if (directEnd > width) directEnd = width;
        }

        if (useFrameAtlas)
        {
            LONG Left[4], Right[4], Count = 0, Index;
            LONG ClientRight = w->ClientX + w->ClientWidth;

            if (r < w->ClientY || r >= w->ClientY + w->ClientHeight)
            {
                Left[Count] = 0;
                Right[Count++] = w->cx;
            }
            else
            {
                if (w->ClientX > 0)
                {
                    Left[Count] = 0;
                    Right[Count++] = w->ClientX;
                }
                if (useFrame)
                {
                    if (r < ncBottom || r >= ncTop)
                    {
                        Left[Count] = w->ClientX;
                        Right[Count++] = ClientRight;
                    }
                    else
                    {
                        if (w->BackdropNcExtendLeft != 0 && ncLeft > w->ClientX)
                        {
                            Left[Count] = w->ClientX;
                            Right[Count++] = ncLeft;
                        }
                        if (w->BackdropNcExtendRight != 0 && ncRight < ClientRight)
                        {
                            Left[Count] = ncRight;
                            Right[Count++] = ClientRight;
                        }
                    }
                }
                if (ClientRight < w->cx)
                {
                    Left[Count] = ClientRight;
                    Right[Count++] = w->cx;
                }
            }
            for (Index = 0; Index < Count; ++Index)
            {
                LONG Start = Left[Index] - srcx0, End = Right[Index] - srcx0;

                if (Start < 0) Start = 0;
                if (End > width) End = width;
                if (Start >= End)
                    continue;
                bandStart[bandCount] = Start;
                bandEnd[bandCount] = End;
                bandCount++;
            }
        }

        if (!useKey && !useAlpha && !usePixelAlpha && !useBackdrop &&
            (!(w->LayerFlags & (DWM_WINDOW_FRAME_ALPHA | DWM_WINDOW_THEMED_FRAME)) ||
             (!(w->LayerFlags & (DWM_WINDOW_NO_MODERN_BORDER | DWM_WINDOW_NO_BORDER_COLOR)) &&
              (!useCorner || (r >= cornerRows && r < w->cy - cornerRows)))) &&
            bandCount == 0)
        {
            RtlCopyMemory(dstrow, srcrow, (SIZE_T)width * 4);
            continue;
        }

        /* Glass and rounded corners do not make the interior of a normal
         * client translucent. Copy its span without evaluating material,
         * corner coverage and alpha for every pixel during a drag. */
        if (!useKey && !useAlpha && !usePixelAlpha && !useEdge &&
            (!useBackdrop ||
             (w->BackdropRegion == DWM_BACKDROP_REGION_NONCLIENT &&
              r >= ncBottom && r < ncTop)))
        {
            LONG visL, visT, visR, visB, visW, visH;
            LONG left, right, radius = (LONG)w->CornerRadius;

            DwmVisibleBounds(w, &visL, &visT, &visR, &visB);
            visW = visR - visL;
            visH = visB - visT;
            left = useBackdrop ? ncLeft : visL;
            right = useBackdrop ? ncRight : visR;
            if (radius > visW / 2) radius = visW / 2;
            if (radius > visH / 2) radius = visH / 2;
            if (useCorner && (r < visT + radius || r >= visB - radius))
            {
                if (left < visL + radius) left = visL + radius;
                if (right > visR - radius) right = visR - radius;
            }
            if (DwmHasWindowOutline(w))
            {
                if (r == visT || r == visB - 1)
                {
                    left = right = 0;
                }
                else
                {
                    if (left <= visL) left = visL + 1;
                    if (right >= visR) right = visR - 1;
                }
            }
            opaqueStart = left > srcx0 ? left - srcx0 : 0;
            opaqueEnd = right - srcx0;
            if (opaqueEnd > width) opaqueEnd = width;
        }

        if (!useKey && !useAlpha && !usePixelAlpha &&
            w->BackdropType == DWM_BACKDROP_TRANSIENT &&
            (w->BackdropRegion == DWM_BACKDROP_REGION_NONCLIENT ||
             w->BackdropRegion == DWM_BACKDROP_REGION_WINDOW) &&
            w->BackdropOpacity < 255)
        {
            LONG Radius = (LONG)w->CornerRadius;
            LONG Inset = 0;

            if (Radius > w->cx / 2) Radius = w->cx / 2;
            if (Radius > w->cy / 2) Radius = w->cy / 2;
            if (useCorner && (r < Radius || r >= w->cy - Radius))
                Inset = Radius;
            /* The scalar path still handles rounded coverage and the
             * one-pixel material rim. Interior runs have full coverage. */
            if (useEdge && Inset < 1) Inset = 1;
            if (glassStart < Inset - srcx0) glassStart = Inset - srcx0;
            if (glassEnd > w->cx - Inset - srcx0)
                glassEnd = w->cx - Inset - srcx0;
            if (backdropBase != NULL)
            {
                if (glassStart < directStart) glassStart = directStart;
                if (glassEnd > directEnd) glassEnd = directEnd;
            }
            if (!useEdge || (r > 0 && r < w->cy - 1))
                glassRun = TRUE;
        }

        x = 0;
next_segment:
        segEnd = band < bandCount ? bandStart[band] : width;
        for (; x < segEnd; x++)
        {
            LONG sourceX = srcx0 + x;
            BOOL suppressBorder = !DwmCaptionButtonPixel(w, sourceX, r) &&
                                  DwmSuppressModernBorder(w, sourceX, r);

            if (suppressBorder)
                continue;
            if (x >= opaqueStart && x < opaqueEnd)
            {
                for (; x < opaqueEnd && x < segEnd; ++x)
                    dstrow[x] = srcrow[x] & 0x00ffffffu;
                --x;
                continue;
            }
            if (glassRun && !suppressBorder && x >= glassStart && x < glassEnd)
            {
                LONG Limit = glassEnd < segEnd ? glassEnd : segEnd, End;
                ULONG Pixel = srcrow[x];
                ULONG Color = DwmGlassSourceColor(Pixel, backdropKey, FALSE);
                ULONG CompareMask = 0x00ffffffu;
                BOOL Protected = DwmContentBackdropPixelProtected(w, sourceX, r,
                                                                   Pixel,
                                                                   backdropKey,
                                                                   colorizationKey);
                BOOL Material = w->BackdropRegion == DWM_BACKDROP_REGION_WINDOW ||
                                r < ncBottom || r >= ncTop;

                if (!Material && sourceX < ncLeft)
                {
                    Material = TRUE;
                    if (Limit > ncLeft - srcx0) Limit = ncLeft - srcx0;
                }
                if (sourceX >= ncRight) Material = TRUE;
                if (Material)
                {
                    for (End = x + 1; End < Limit; ++End)
                        if ((srcrow[End] & CompareMask) != (Pixel & CompareMask)) break;
                    if (End - x >= 8 &&
                        !(w->ContentBackdrop && w->BackdropRegion == DWM_BACKDROP_REGION_WINDOW))
                    {
                        if (Protected)
                        {
                            LONG Copy;

                            for (Copy = x; Copy < End; ++Copy)
                                dstrow[Copy] = srcrow[Copy] & CompareMask;
                        }
                        else
                        {
                            ULONG Near = DwmChannelDistance(Color, backdropKey);
                            ULONG Other = DwmChannelDistance(Color, colorizationKey);
                            ULONG Key = backdropKey, Weight = 0;

                            if (Other < Near)
                            {
                                Key = colorizationKey;
                            }
                            Weight = DwmMaterialWeight(Color, Key);
                            DwmBlendConstantGlass(dstrow + x, baserow + x,
                                                 End - x, Color, Key,
                                                 w->BackdropOpacity, Weight);
                            if (g_frameStats)
                            {
                                InterlockedExchangeAdd64((volatile LONG64 *)&g_statGlassPixels, End - x);
                                InterlockedExchangeAdd64((volatile LONG64 *)&g_statConstantGlassPixels, End - x);
                                if (Weight == 255)
                                    InterlockedExchangeAdd64((volatile LONG64 *)&g_statFullWeightGlassPixels, End - x);
                            }
                        }
                        x = End - 1;
                        continue;
                    }
                    /* This interior span has no key, alpha, edge or corner
                     * work. Classify varying source colours in a bounded
                     * batch so the compiler can vectorize the channel math. */
                    End = x + 64;
                    if (End > Limit) End = Limit;
                    if (w->ContentBackdrop && w->BackdropRegion == DWM_BACKDROP_REGION_WINDOW)
                    {
                        for (; End < Limit &&
                               DwmContentBackdropPixelProtected(w, srcx0 + End, r,
                                                                 srcrow[End],
                                                                 backdropKey,
                                                                 colorizationKey) == Protected;
                             ++End)
                            ;
                    }
                    if (Protected)
                    {
                        LONG Copy;

                        for (Copy = x; Copy < End; ++Copy)
                            dstrow[Copy] = srcrow[Copy] & CompareMask;
                    }
                    else
                        DwmBlendGlassSpan(dstrow + x, baserow + x, srcrow + x,
                                          End - x,
                                          backdropKey, colorizationKey,
                                          w->BackdropOpacity, backdropKey,
                                          FALSE);
                    if (g_frameStats) InterlockedExchangeAdd64((volatile LONG64 *)&g_statGlassPixels, End - x);
                    x = End - 1;
                    continue;
                }
            }
            ULONG s = srcrow[x], d, pixelAlpha = 255, sourceScale = 255, cornerAlpha = 255;
            BOOL Protected = DwmContentBackdropPixelProtected(w, sourceX, r, s,
                                                               backdropKey,
                                                               colorizationKey);
            BOOL materialPixel = FALSE;
            ULONG materialWeight = 0, materialKey = 0, edge = 0;

            if (useCorner)
            {
                cornerAlpha = DwmVisibleCornerAlpha(w, sourceX, r);
                s = DwmCornerEdgePixel(pix, w, sourceX, r, s);
            }
            if (useEdge && !suppressBorder &&
                !(w->LayerFlags &
                  (DWM_WINDOW_NO_MODERN_BORDER | DWM_WINDOW_NO_BORDER_COLOR)))
            {
                ULONG inner;

                if ((sourceX == 0 && edgeLeft) || (r == 0 && edgeTop) ||
                    (sourceX == w->cx - 1 && edgeRight) ||
                    (r == w->cy - 1 && edgeBottom))
                    inner = 0;
                else if (useCorner)
                    inner = DwmCornerAlpha(sourceX - 1, r - 1,
                                           w->cx - 2, w->cy - 2,
                                           w->CornerRadius - 1);
                else
                    inner = 255;
                edge = cornerAlpha > inner ? cornerAlpha - inner : 0;
            }

            if (useKey && (s & 0x00FFFFFFu) == key)
                continue;
            if (!suppressBorder && useBackdrop && !Protected)
            {
                if (w->BackdropRegion == DWM_BACKDROP_REGION_WINDOW ||
                    sourceX < ncLeft ||
                    sourceX >= ncRight ||
                    r < ncBottom ||
                    r >= ncTop)
                {
                    ULONG Near = DwmChannelDistance(s, backdropKey);
                    ULONG Other = DwmChannelDistance(s, colorizationKey);

                    materialKey = backdropKey;
                    if (Other < Near)
                    {
                        Near = Other;
                        materialKey = colorizationKey;
                    }
                    if (Near == 0)
                    {
                        materialPixel = TRUE;
                        materialWeight = 255;
                    }
                    else
                    {
                        materialWeight = DwmMaterialWeight(s, materialKey);
                    }
                }
            }
            if (usePixelAlpha)
                pixelAlpha = (s >> 24) & 0xffu;
            d = backdropBase != NULL && x >= directStart && x < directEnd ?
                baserow[x] : dstrow[x];
            if (materialPixel &&
                (w->BackdropType == DWM_BACKDROP_MAIN ||
                 w->BackdropType == DWM_BACKDROP_TABBED) &&
                wallpaperrow != NULL)
            {
                ULONG base = wallpaperrow[x];
                ULONG opacity = w->BackdropOpacity;
                ULONG inverse = 255u - opacity;

                s = ((((s >> 16) & 0xFFu) * opacity +
                      ((base >> 16) & 0xFFu) * inverse) / 255u << 16) |
                    ((((s >> 8) & 0xFFu) * opacity +
                      ((base >> 8) & 0xFFu) * inverse) / 255u << 8) |
                    (((s & 0xFFu) * opacity +
                      (base & 0xFFu) * inverse) / 255u);
            }
            else if (materialWeight != 0)
            {
                ULONG Shift = (255u - w->BackdropOpacity) * materialWeight / 255u;
                LONG sr = (LONG)((s >> 16) & 0xFFu);
                LONG sg = (LONG)((s >> 8) & 0xFFu);
                LONG sb = (LONG)(s & 0xFFu);

                sr += ((LONG)((d >> 16) & 0xFFu) -
                       (LONG)((materialKey >> 16) & 0xFFu)) * (LONG)Shift / 255;
                sg += ((LONG)((d >> 8) & 0xFFu) -
                       (LONG)((materialKey >> 8) & 0xFFu)) * (LONG)Shift / 255;
                sb += ((LONG)(d & 0xFFu) -
                       (LONG)(materialKey & 0xFFu)) * (LONG)Shift / 255;
                if (sr < 0) sr = 0; else if (sr > 255) sr = 255;
                if (sg < 0) sg = 0; else if (sg > 255) sg = 255;
                if (sb < 0) sb = 0; else if (sb > 255) sb = 255;
                s = ((ULONG)sr << 16) | ((ULONG)sg << 8) | (ULONG)sb;
            }
            if (edge != 0 && (!useBackdrop || materialPixel))
            {
                ULONG lift = DWM_MATERIAL_EDGE_LIGHT * edge / 255u;
                ULONG sr = ((s >> 16) & 0xFFu) + lift;
                ULONG sg = ((s >> 8) & 0xFFu) + lift;
                ULONG sb = (s & 0xFFu) + lift;

                if (sr > 255) sr = 255;
                if (sg > 255) sg = 255;
                if (sb > 255) sb = 255;
                s = (sr << 16) | (sg << 8) | sb;
            }
            if (useAlpha)
            {
                pixelAlpha = pixelAlpha * a / 255u;
                sourceScale = sourceScale * a / 255u;
            }
            if (useCorner)
            {
                pixelAlpha = pixelAlpha * cornerAlpha / 255u;
                sourceScale = sourceScale * cornerAlpha / 255u;
            }
            if (pixelAlpha == 0)
                continue;
            if (!suppressBorder)
                s = DwmApplyWindowOutline(w, sourceX, r, s);
            if (pixelAlpha == 255)
            {
                dstrow[x] = s & 0x00ffffffu;
                continue;
            }
            {
                ULONG inverse = 255u - pixelAlpha;
                ULONG sourceWeight = usePremultiplied ? sourceScale : pixelAlpha;
                dstrow[x] =
                    ((((s >> 16) & 0xFFu) * sourceWeight +
                      ((d >> 16) & 0xFFu) * inverse) / 255u << 16) |
                    ((((s >> 8) & 0xFFu) * sourceWeight +
                      ((d >> 8) & 0xFFu) * inverse) / 255u << 8) |
                    (((s & 0xFFu) * sourceWeight +
                      (d & 0xFFu) * inverse) / 255u);
            }
        }
        if (band < bandCount)
        {
            DwmBlendFrameBand(dstrow + bandStart[band],
                              (backdropBase != NULL ? baserow : dstrow) + bandStart[band],
                              srcrow + bandStart[band],
                              wallpaperrow != NULL ? wallpaperrow + bandStart[band] : NULL,
                              bandEnd[band] - bandStart[band], srcx0 + bandStart[band], r,
                              w, useBackdrop,
                              backdropKey, colorizationKey, frameKey, frameAtlas,
                              frameButtons, frameAlpha);
            x = bandEnd[band];
            band++;
            goto next_segment;
        }
    }
}

/* Find one opaque cover, inset by the sampling reach of every intervening
 * blur. A skipped lower pixel can only affect pixels inside this cover before
 * its opaque client overwrites them. Keep shadows and blur passes intact. */
static BOOL
DwmFindOpaqueCover(const DWM_WIN *Windows, ULONG Count, ULONG Index,
                   LONG ClipLeft, LONG ClipTop, LONG ClipRight, LONG ClipBottom,
                   RECTL *Result)
{
    LONGLONG Reach = 0, BestArea = 0;
    LONG FilterReach = 2 * (((DwmBlurRadius() + 1) / 2) * DWM_BLUR_PASSES + 2);
    ULONG Above;

    /* GPU blur has its own sampling footprint. Use the uncropped path while
     * calibrating or using that filter. */
    if ((g_blurUseGpu != 0 || g_blurLargeUseGpu != 0) &&
        DwmGpuIsActive())
        return FALSE;
    for (Above = Index + 1; Above < Count; ++Above)
    {
        const DWM_WIN *Cover = &Windows[Above];
        LONGLONG Left = 0, Top = 0, Right = Cover->cx, Bottom = Cover->cy;
        LONGLONG X = (LONGLONG)Cover->x - g_originX;
        LONGLONG Y = (LONGLONG)Cover->y - g_originY;
        LONGLONG Radius = Cover->CornerRadius, Area;
        BOOL Backdrop = Cover->BackdropType >= DWM_BACKDROP_MAIN &&
                        Cover->BackdropType <= DWM_BACKDROP_TABBED &&
                        Cover->BackdropRegion != 0;

        if (Cover->AnimFlags != 0)
            return FALSE;
        if (Cover->BlurFlags & DWM_BLUR_ENABLE)
            Reach += FilterReach;
        if (Cover->BackdropType == DWM_BACKDROP_TRANSIENT &&
            Cover->BackdropRegion != 0 &&
            !(Cover->BlurFlags & DWM_BLUR_DISABLE_FILTER))
            Reach += FilterReach;
        if (Cover->cx <= 0 || Cover->cy <= 0 ||
            (Cover->LayerFlags & DWM_LWA_COLORKEY) ||
            ((Cover->LayerFlags & DWM_LWA_ALPHA) && Cover->Alpha < 255) ||
            (Cover->LayerFlags & DWM_WINDOW_PREMULTIPLIED_ALPHA) ||
            (Cover->BlurFlags & DWM_BLUR_ENABLE))
            continue;
        if (Backdrop || (Cover->LayerFlags &
                         (DWM_WINDOW_FRAME_ALPHA | DWM_WINDOW_THEMED_FRAME)))
        {
            if (Backdrop && Cover->BackdropRegion != DWM_BACKDROP_REGION_NONCLIENT)
                continue;
            Left = DwmBackdropNcLeft(Cover);
            Top = DwmBackdropNcBottom(Cover);
            Right = DwmBackdropInteriorRight(Cover);
            Bottom = DwmBackdropInteriorBottom(Cover);
        }
        if (Radius > Cover->cx / 2) Radius = Cover->cx / 2;
        if (Radius > Cover->cy / 2) Radius = Cover->cy / 2;
        if (Left < Radius) Left = Radius;
        if (Top < Radius) Top = Radius;
        if (Right > Cover->cx - Radius) Right = Cover->cx - Radius;
        if (Bottom > Cover->cy - Radius) Bottom = Cover->cy - Radius;
        Left += X + Reach; Top += Y + Reach;
        Right += X - Reach; Bottom += Y - Reach;
        if (Left < ClipLeft) Left = ClipLeft;
        if (Top < ClipTop) Top = ClipTop;
        if (Right > ClipRight) Right = ClipRight;
        if (Bottom > ClipBottom) Bottom = ClipBottom;
        if (Right <= Left || Bottom <= Top)
            continue;
        if (DwmCaptureReads(Windows, Index + 1, Above, Left, Top, Right, Bottom))
            continue;
        Area = (Right - Left) * (Bottom - Top);
        if (Area > BestArea)
        {
            Result->left = (LONG)Left; Result->top = (LONG)Top;
            Result->right = (LONG)Right; Result->bottom = (LONG)Bottom;
            BestArea = Area;
        }
    }
    return BestArea != 0;
}

#define DWM_BLIT_MAX_WORKERS 7
#define DWM_BLIT_PARALLEL_PIXELS 65536
#define DWM_BLIT_BAND_ROWS 16

typedef struct _DWM_BLIT_JOB
{
    ULONG *Composition;
    LONG Width;
    LONG Left, Top, Right, Bottom;
    const BYTE *Pixels;
    const ULONG *Wallpaper;
    const ULONG *BackdropBase;
    const DWM_WIN *Window;
    const ULONG *FrameButtons[DWM_CAPTION_BUTTONS];
    const ULONG *FrameAtlas;
    LONG BandRows;
    LONG Bands;
    volatile LONG NextBand;
    volatile LONG Active;
} DWM_BLIT_JOB;

static HANDLE g_blitThreads[DWM_BLIT_MAX_WORKERS];
static ULONG g_blitWorkers;
static HANDLE g_blitStart;
static HANDLE g_blitDone;
static DWM_BLIT_JOB *g_blitJob;
static volatile LONG g_blitStop;

static BOOL
DwmBlitRunBands(DWM_BLIT_JOB *Job)
{
    LONG Band;

    while ((Band = InterlockedIncrement(&Job->NextBand) - 1) < Job->Bands)
    {
        LONG Top = Job->Top + Band * Job->BandRows;
        LONG Bottom = Top + Job->BandRows;

        if (Bottom > Job->Bottom)
            Bottom = Job->Bottom;
        DwmBlitWindow(Job->Composition, Job->Width, Job->Left, Top,
                      Job->Right, Bottom, Job->Pixels, Job->Wallpaper,
                      Job->BackdropBase, Job->Window, Job->FrameButtons,
                      Job->FrameAtlas);
    }
    return InterlockedDecrement(&Job->Active) == 0;
}

static DWORD WINAPI
DwmBlitWorker(LPVOID Parameter)
{
    UNREFERENCED_PARAMETER(Parameter);

    for (;;)
    {
        if (WaitForSingleObject(g_blitStart, INFINITE) != WAIT_OBJECT_0 ||
            g_blitStop)
            return 0;
        if (DwmBlitRunBands(g_blitJob))
            SetEvent(g_blitDone);
    }
}

static void
DwmBlitStartWorkers(void)
{
    SYSTEM_INFO Info;
    ULONG Count, Index;

    GetSystemInfo(&Info);
    Count = Info.dwNumberOfProcessors > 1 ? Info.dwNumberOfProcessors - 1 : 0;
    if (Count > DWM_BLIT_MAX_WORKERS)
        Count = DWM_BLIT_MAX_WORKERS;
    if (Count == 0)
        return;

    g_blitStop = FALSE;
    g_blitStart = CreateSemaphoreW(NULL, 0, DWM_BLIT_MAX_WORKERS, NULL);
    g_blitDone = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_blitStart == NULL || g_blitDone == NULL)
    {
        if (g_blitStart != NULL)
            CloseHandle(g_blitStart);
        if (g_blitDone != NULL)
            CloseHandle(g_blitDone);
        g_blitStart = g_blitDone = NULL;
        return;
    }
    for (Index = 0; Index < Count; ++Index)
    {
        g_blitThreads[Index] = CreateThread(NULL, 0, DwmBlitWorker, NULL, 0, NULL);
        if (g_blitThreads[Index] == NULL)
            break;
    }
    g_blitWorkers = Index;
}

static void
DwmBlitStopWorkers(void)
{
    ULONG Index;

    if (g_blitWorkers != 0)
    {
        g_blitStop = TRUE;
        ReleaseSemaphore(g_blitStart, (LONG)g_blitWorkers, NULL);
        WaitForMultipleObjects(g_blitWorkers, g_blitThreads, TRUE, INFINITE);
        for (Index = 0; Index < g_blitWorkers; ++Index)
            CloseHandle(g_blitThreads[Index]);
        g_blitWorkers = 0;
    }
    if (g_blitStart != NULL)
        CloseHandle(g_blitStart);
    if (g_blitDone != NULL)
        CloseHandle(g_blitDone);
    g_blitStart = g_blitDone = NULL;
}

static void
DwmBlitWindowBands(ULONG *Composition, LONG Width,
                   LONG Left, LONG Top, LONG Right, LONG Bottom,
                   const BYTE *Pixels, const ULONG *Wallpaper,
                   const ULONG *BackdropBase, const DWM_WIN *Window)
{
    LONGLONG WindowLeft = (LONGLONG)Window->x - g_originX;
    LONGLONG WindowTop = (LONGLONG)Window->y - g_originY;
    LONGLONG RowTop = WindowTop > Top ? WindowTop : Top;
    LONGLONG RowBottom = WindowTop + Window->cy < Bottom ? WindowTop + Window->cy : Bottom;
    LONGLONG ColumnLeft = WindowLeft > Left ? WindowLeft : Left;
    LONGLONG ColumnRight = WindowLeft + Window->cx < Right ? WindowLeft + Window->cx : Right;
    DWM_BLIT_JOB Job;
    const ULONG *FrameButtons[DWM_CAPTION_BUTTONS] = { NULL };
    const ULONG *FrameAtlas;
    LONG Rows, Wake;
    ULONG Button;
    BOOL UseFrame = (Window->LayerFlags &
                     (DWM_WINDOW_FRAME_ALPHA | DWM_WINDOW_THEMED_FRAME)) != 0;
    ULONG FrameKey = UseFrame ? DwmFrameKey(Window) : 0;

    FrameAtlas = UseFrame ? DwmFrameBackgroundImage(Window, FrameKey) : NULL;
    if (UseFrame)
    {
        for (Button = 0; Button < DWM_CAPTION_BUTTONS; ++Button)
            FrameButtons[Button] = DwmFrameButtonImage(Window, Button, FrameKey);
    }
    if (g_blitWorkers == 0 || RowBottom <= RowTop || ColumnRight <= ColumnLeft ||
        (RowBottom - RowTop) * (ColumnRight - ColumnLeft) < DWM_BLIT_PARALLEL_PIXELS ||
        RowBottom - RowTop < 2 * DWM_BLIT_BAND_ROWS)
    {
        DwmBlitWindow(Composition, Width, Left, Top, Right, Bottom,
                      Pixels, Wallpaper, BackdropBase, Window,
                      FrameButtons, FrameAtlas);
        return;
    }

    Rows = (LONG)(RowBottom - RowTop);
    Job.Composition = Composition;
    Job.Width = Width;
    Job.Left = Left;
    Job.Top = (LONG)RowTop;
    Job.Right = Right;
    Job.Bottom = (LONG)RowBottom;
    Job.Pixels = Pixels;
    Job.Wallpaper = Wallpaper;
    Job.BackdropBase = BackdropBase;
    Job.Window = Window;
    for (Button = 0; Button < DWM_CAPTION_BUTTONS; ++Button)
        Job.FrameButtons[Button] = FrameButtons[Button];
    Job.FrameAtlas = FrameAtlas;
    Job.Bands = (LONG)(g_blitWorkers + 1) * 4;
    if (Job.Bands > Rows / DWM_BLIT_BAND_ROWS)
        Job.Bands = Rows / DWM_BLIT_BAND_ROWS;
    Job.BandRows = (Rows + Job.Bands - 1) / Job.Bands;
    Job.Bands = (Rows + Job.BandRows - 1) / Job.BandRows;
    Wake = Job.Bands - 1;
    if (Wake > (LONG)g_blitWorkers)
        Wake = (LONG)g_blitWorkers;
    Job.NextBand = 0;
    Job.Active = Wake + 1;
    g_blitJob = &Job;
    if (!ReleaseSemaphore(g_blitStart, Wake, NULL))
        Job.Active = 1;
    if (!DwmBlitRunBands(&Job))
        WaitForSingleObject(g_blitDone, INFINITE);
}

static void
DwmBlitWindowVisible(ULONG *Composition, LONG Width,
                     LONG Left, LONG Top, LONG Right, LONG Bottom,
                     const BYTE *Pixels, const ULONG *Wallpaper,
                     const ULONG *BackdropBase, const DWM_WIN *Window,
                     const RECTL *Cover)
{
    if (Cover == NULL)
    {
        DwmBlitWindowBands(Composition, Width, Left, Top, Right, Bottom,
                           Pixels, Wallpaper, BackdropBase, Window);
        return;
    }
    DwmBlitWindowBands(Composition, Width, Left, Top, Right, Cover->top,
                       Pixels, Wallpaper, BackdropBase, Window);
    DwmBlitWindowBands(Composition, Width, Left, Cover->bottom, Right, Bottom,
                       Pixels, Wallpaper, BackdropBase, Window);
    DwmBlitWindowBands(Composition, Width, Left, Cover->top, Cover->left, Cover->bottom,
                       Pixels, Wallpaper, BackdropBase, Window);
    DwmBlitWindowBands(Composition, Width, Cover->right, Cover->top, Right, Cover->bottom,
                       Pixels, Wallpaper, BackdropBase, Window);
}

#define DWM_ANIM_TAPS 4

static LONG *g_animCols;
static SIZE_T g_animColCount;

static BOOL
DwmEnsureAnimColumns(LONG Width)
{
    LONG *Cols;
    SIZE_T Count = (SIZE_T)Width * 3;

    if (Width <= 0)
        return FALSE;
    if (g_animCols != NULL && g_animColCount == Count)
        return TRUE;
    Cols = VirtualAlloc(NULL, Count * sizeof(LONG), MEM_COMMIT | MEM_RESERVE,
                        PAGE_READWRITE);
    if (Cols == NULL)
        return FALSE;
    if (g_animCols != NULL)
        VirtualFree(g_animCols, 0, MEM_RELEASE);
    g_animCols = Cols;
    g_animColCount = Count;
    return TRUE;
}

static ULONG
DwmCoverPixel(ULONG Prior, ULONG Pixel, ULONG Cover)
{
    ULONG Inverse = 255u - Cover;

    return ((((Pixel >> 16) & 0xFFu) * Cover + ((Prior >> 16) & 0xFFu) * Inverse) / 255u << 16) |
           ((((Pixel >> 8) & 0xFFu) * Cover + ((Prior >> 8) & 0xFFu) * Inverse) / 255u << 8) |
           (((Pixel & 0xFFu) * Cover + (Prior & 0xFFu) * Inverse) / 255u);
}

void
DwmBlitScaled(ULONG *comp, LONG scrW,
              LONG clipL, LONG clipT, LONG clipR, LONG clipB,
              const BYTE *pix, LONG srcCx, LONG srcCy, ULONG srcStride,
              LONG dstX, LONG dstY, LONG dstCx, LONG dstCy, ULONG alpha,
              const DWM_WIN *material, const ULONG *backdropBase,
              ULONG cornerRadius)
{
    static const ULONG TapRecip[DWM_ANIM_TAPS * DWM_ANIM_TAPS + 1] =
    {
        0, 65536, 32768, 21846, 16384, 13108, 10923, 9363, 8192,
        7282, 6554, 5958, 5462, 5042, 4682, 4370, 4096
    };
    LONG y, x, y0, y1, x0, x1;
    LONG *sx0Tab, *sx1Tab, *stepXTab;
    ULONG matKey = 0xFFFFFFFFu, matKey2 = 0xFFFFFFFFu, matOpacity = 255;
    BOOL matWholeWindow = FALSE;
    BOOL premultiplied = material != NULL &&
                         (material->LayerFlags & DWM_WINDOW_PREMULTIPLIED_ALPHA) != 0;
    LONG matCx0 = 0, matCy0 = 0, matCx1 = 0, matCy1 = 0;
    ULONG lastColor = 0xFFFFFFFFu, lastKey = 0, lastWeight = 0;
    BOOL matProtected = FALSE;
    BOOL useFrame = material != NULL &&
                    (material->LayerFlags &
                     (DWM_WINDOW_FRAME_ALPHA | DWM_WINDOW_THEMED_FRAME)) != 0;
    ULONG frameKey = 0, button;
    RECTL frameInterior = { 0, 0, 0, 0 };
    const ULONG *frameButtons[DWM_CAPTION_BUTTONS] = { NULL };
    const ULONG *frameAtlas = NULL;

    if (useFrame)
    {
        frameKey = DwmFrameKey(material);
        frameAtlas = DwmFrameBackgroundImage(material, frameKey);
        DwmFrameInterior(material, &frameInterior);
        for (button = 0; button < DWM_CAPTION_BUTTONS; ++button)
            frameButtons[button] = DwmFrameButtonImage(material, button, frameKey);
    }

    if (material != NULL &&
        material->BackdropType >= DWM_BACKDROP_MAIN &&
        material->BackdropType <= DWM_BACKDROP_TABBED &&
        material->BackdropRegion != 0)
    {
        ULONG c = material->BackdropColor;

        matWholeWindow =
            (material->BackdropRegion == DWM_BACKDROP_REGION_WINDOW);
        matCx0 = DwmBackdropNcLeft(material);
        matCy0 = DwmBackdropNcBottom(material);
        matCx1 = DwmBackdropInteriorRight(material);
        matCy1 = DwmBackdropInteriorBottom(material);

        matKey = ((c & 0xFFu) << 16) | (c & 0xFF00u) | ((c >> 16) & 0xFFu);
        c = material->BackdropColorization;
        matKey2 = ((c & 0xFFu) << 16) | (c & 0xFF00u) | ((c >> 16) & 0xFFu);
        matOpacity = material->BackdropOpacity;
    }

    if (pix == NULL || srcCx <= 0 || srcCy <= 0 || dstCx <= 0 || dstCy <= 0 ||
        alpha == 0)
        return;
    if ((ULONG)srcCx > ((ULONG)-1) / sizeof(ULONG) ||
        srcStride < (ULONG)srcCx * sizeof(ULONG))
        return;

    y0 = (dstY < clipT) ? clipT : dstY;
    y1 = (dstY + dstCy > clipB) ? clipB : dstY + dstCy;
    x0 = (dstX < clipL) ? clipL : dstX;
    x1 = (dstX + dstCx > clipR) ? clipR : dstX + dstCx;
    if (y1 <= y0 || x1 <= x0)
        return;
    if (!DwmEnsureAnimColumns(scrW))
        return;
    sx0Tab = g_animCols;
    sx1Tab = g_animCols + scrW;
    stepXTab = g_animCols + 2 * (SIZE_T)scrW;

    for (x = x0; x < x1; x++)
    {
        LONG sx0 = (LONG)(((LONGLONG)(x - dstX) * srcCx) / dstCx);
        LONG sx1 = (LONG)(((LONGLONG)(x - dstX + 1) * srcCx) / dstCx);
        LONG stepX;

        if (sx1 <= sx0) sx1 = sx0 + 1;
        if (sx1 > srcCx) sx1 = srcCx;
        stepX = (sx1 - sx0 + DWM_ANIM_TAPS - 1) / DWM_ANIM_TAPS;
        if (stepX < 1) stepX = 1;
        sx0Tab[x] = sx0;
        sx1Tab[x] = sx1;
        stepXTab[x] = stepX;
    }

    for (y = y0; y < y1; y++)
    {
        ULONG *dstrow = comp + (SIZE_T)y * scrW;
        LONG sy0 = (LONG)(((LONGLONG)(y - dstY) * srcCy) / dstCy);
        LONG sy1 = (LONG)(((LONGLONG)(y - dstY + 1) * srcCy) / dstCy);
        LONG stepY;
        BOOL cornerRow = cornerRadius != 0 &&
                         (y - dstY < (LONG)cornerRadius ||
                          y - dstY >= dstCy - (LONG)cornerRadius);
        const ULONG *glassRow = NULL;

        if (sy1 <= sy0) sy1 = sy0 + 1;
        if (sy1 > srcCy) sy1 = srcCy;
        stepY = (sy1 - sy0 + DWM_ANIM_TAPS - 1) / DWM_ANIM_TAPS;
        if (stepY < 1) stepY = 1;
        if (!cornerRow && !premultiplied && alpha >= 255 &&
            matWholeWindow && sy1 - sy0 <= stepY &&
            material->BackdropType == DWM_BACKDROP_TRANSIENT)
            glassRow = (const ULONG *)(pix + (SIZE_T)sy0 * srcStride);

        for (x = x0; x < x1; x++)
        {
            LONG sx0 = sx0Tab[x], sx1 = sx1Tab[x], stepX = stepXTab[x];
            LONG sy, sx;
            ULONG taps = 0, rb = 0, g = 0, sourceAlpha = 0, s, d, inverse, recip;
            ULONG cover = 255, prior = dstrow[x];
            BOOL scrollbarPixel = material != NULL && DwmScrollbarArea(material, sx0, sy0);
            BOOL suppressBorder = material != NULL && !scrollbarPixel &&
                                  !DwmCaptionButtonPixel(material, sx0, sy0) &&
                                  DwmSuppressModernBorder(material, sx0, sy0);

            if (material != NULL && scrollbarPixel && !suppressBorder &&
                material->AnimFlags != 0 && g_scrollPixelDiagSeq != g_frameSeq)
            {
                g_scrollPixelDiagSeq = g_frameSeq;
                DwmLogFmt("DIAG scrollPixel surf=%u anim=%lu flags=0x%08lx src=%ld,%ld dst=%ld,%ld client=%ld,%ld,%ldx%ld sb=%ux%u base=%llu",
                          material->SurfaceId, material->AnimFlags, material->LayerFlags,
                          sx0, sy0, x, y,
                          material->ClientX, material->ClientY,
                          material->ClientWidth, material->ClientHeight,
                          material->ScrollbarWidth, material->ScrollbarHeight,
                          (unsigned long long)material->BaseUpdateId);
            }
            if (suppressBorder)
                continue;
            if (cornerRow)
            {
                cover = DwmCornerAlpha(x - dstX, y - dstY, dstCx, dstCy, cornerRadius);
                if (cover == 0)
                    continue;
            }

            if (sy1 - sy0 <= stepY && sx1 - sx0 <= stepX)
            {
                ULONG c = ((const ULONG *)(pix + (SIZE_T)sy0 * srcStride))[sx0];

                s = c & 0x00FFFFFFu;
                sourceAlpha = c >> 24;
                recip = 65536u;
            }
            else
            {
                for (sy = sy0; sy < sy1; sy += stepY)
                {
                    const ULONG *srcrow =
                        (const ULONG *)(pix + (SIZE_T)sy * srcStride);

                    for (sx = sx0; sx < sx1; sx += stepX)
                    {
                        ULONG c = srcrow[sx];

                        rb += c & 0xFF00FFu;
                        g += c & 0xFF00u;
                        sourceAlpha += c >> 24;
                        taps++;
                    }
                }
                if (taps == 0)
                    continue;
                recip = (taps <= DWM_ANIM_TAPS * DWM_ANIM_TAPS) ? TapRecip[taps]
                                                                : 65536u / taps;
                s = ((((rb >> 16) & 0xFFFFu) * recip >> 16) << 16) |
                    ((((g >> 8) & 0xFFFFu) * recip >> 16) << 8) |
                    ((rb & 0xFFFFu) * recip >> 16);
            }
            matProtected = material != NULL && material->ContentBackdrop &&
                           material->BackdropRegion == DWM_BACKDROP_REGION_WINDOW &&
                           sx0 >= matCx0 && sx0 < matCx1 &&
                           sy0 >= matCy0 && sy0 < matCy1;
            if (useFrame && !suppressBorder && !scrollbarPixel &&
                (sx0 < material->ClientX || sx0 >= material->ClientX + material->ClientWidth ||
                 sy0 < material->ClientY || sy0 >= material->ClientY + material->ClientHeight ||
                 (sx0 < frameInterior.left || sy0 < frameInterior.top ||
                  sx0 >= frameInterior.right || sy0 >= frameInterior.bottom)))
            {
                ULONG srcA = min(255u, sourceAlpha * recip >> 16);
                ULONG frameInverse = 255u - srcA;
                ULONG f = frameKey, frameAlpha = 255, red, green, blue;
                BOOL content = !DwmFramedSourceBackground(material, s | (srcA << 24), 0, frameKey, FALSE);

                if (frameAtlas != NULL && sx0 >= 0 && sx0 < material->cx &&
                    sy0 >= 0 && sy0 < material->cy)
                {
                    ULONG atlasPixel = frameAtlas[(SIZE_T)sy0 * (ULONG)material->cx + (ULONG)sx0];

                    f = atlasPixel & 0x00FFFFFFu;
                    frameAlpha = (atlasPixel >> 24) & 0xFFu;
                    content = !DwmFramedSourceBackground(material, s | (srcA << 24), 0, f, FALSE);
                }

                for (button = 0; button < DWM_CAPTION_BUTTONS; ++button)
                {
                    const RECTL *Rect = &material->CaptionButtons[button];

                    if (frameButtons[button] != NULL && sx0 >= Rect->left && sx0 < Rect->right &&
                        sy0 >= Rect->top && sy0 < Rect->bottom)
                    {
                        ULONG btnPixel = frameButtons[button][(SIZE_T)(sy0 - Rect->top) * (ULONG)(Rect->right - Rect->left) +
                                                             (ULONG)(sx0 - Rect->left)];
                        f = btnPixel & 0x00FFFFFFu;
                        frameAlpha = (btnPixel >> 24) & 0xFFu;
                        content = FALSE;
                        break;
                    }
                }
                if (frameAlpha < 255)
                {
                    ULONG base = backdropBase != NULL ? backdropBase[(SIZE_T)y * scrW + x] : dstrow[x];

                    f = ((((f >> 16) & 0xFFu) * frameAlpha + ((base >> 16) & 0xFFu) * (255u - frameAlpha)) / 255u << 16) |
                        ((((f >> 8) & 0xFFu) * frameAlpha + ((base >> 8) & 0xFFu) * (255u - frameAlpha)) / 255u << 8) |
                        (((f & 0xFFu) * frameAlpha + (base & 0xFFu) * (255u - frameAlpha)) / 255u);
                }
                if (!content)
                {
                    if (srcA == 0)
                        s = 0;
                    red = ((s >> 16) & 0xFFu) + ((f >> 16) & 0xFFu) * frameInverse / 255u;
                    green = ((s >> 8) & 0xFFu) + ((f >> 8) & 0xFFu) * frameInverse / 255u;
                    blue = (s & 0xFFu) + (f & 0xFFu) * frameInverse / 255u;

                    s = (min(red, 255u) << 16) | (min(green, 255u) << 8) | min(blue, 255u);
                }
                else if (srcA != 0)
                {
                    red = ((s >> 16) & 0xFFu) + ((f >> 16) & 0xFFu) * frameInverse / 255u;
                    green = ((s >> 8) & 0xFFu) + ((f >> 8) & 0xFFu) * frameInverse / 255u;
                    blue = (s & 0xFFu) + (f & 0xFFu) * frameInverse / 255u;

                    s = (min(red, 255u) << 16) | (min(green, 255u) << 8) | min(blue, 255u);
                }
                else
                {
                    ULONG sr = (s >> 16) & 0xFFu;
                    ULONG sg = (s >> 8) & 0xFFu;
                    ULONG sb = s & 0xFFu;
                    ULONG effAlpha = sr > sg ? sr : sg;
                    ULONG effInverse;

                    if (sb > effAlpha)
                        effAlpha = sb;
                    effInverse = 255u - effAlpha;
                    red = sr + ((f >> 16) & 0xFFu) * effInverse / 255u;
                    green = sg + ((f >> 8) & 0xFFu) * effInverse / 255u;
                    blue = sb + (f & 0xFFu) * effInverse / 255u;
                    s = (min(red, 255u) << 16) | (min(green, 255u) << 8) | min(blue, 255u);
                }
            }
            if (!suppressBorder && matWholeWindow && !matProtected && !premultiplied &&
                sourceAlpha == 0 && s == 0)
            {
                s = matKey;
                sourceAlpha = 255;
            }
            if (!suppressBorder && useFrame && material != NULL)
                s = DwmApplyWindowOutline(material, sx0, sy0, s);
            if (premultiplied)
            {
                ULONG pixelAlpha = (sourceAlpha * recip >> 16) * alpha / 255u;

                if (pixelAlpha == 0)
                    continue;
                if (pixelAlpha == 255 && alpha == 255)
                {
                    dstrow[x] = cover < 255 ? DwmCoverPixel(prior, s, cover) : s;
                    continue;
                }
                d = dstrow[x];
                inverse = 255u - pixelAlpha;
                dstrow[x] =
                    ((((s >> 16) & 0xFFu) * alpha + ((d >> 16) & 0xFFu) * inverse) / 255u << 16) |
                    ((((s >> 8) & 0xFFu) * alpha + ((d >> 8) & 0xFFu) * inverse) / 255u << 8) |
                    (((s & 0xFFu) * alpha + (d & 0xFFu) * inverse) / 255u);
                if (cover < 255)
                    dstrow[x] = DwmCoverPixel(prior, dstrow[x], cover);
                continue;
            }
            if (!suppressBorder && !matProtected && matKey != 0xFFFFFFFFu &&
                (matWholeWindow ||
                 sx0 < matCx0 || sx0 >= matCx1 ||
                 sy0 < matCy0 || sy0 >= matCy1))
            {
                ULONG Key = lastKey, Weight = lastWeight;

                if (s != lastColor)
                {
                    ULONG Near = DwmChannelDistance(s, matKey);
                    ULONG Other = DwmChannelDistance(s, matKey2);

                    Key = matKey;
                    Weight = 0;
                    if (Other < Near)
                    {
                        Key = matKey2;
                    }
                    Weight = DwmMaterialWeight(s, Key);
                    lastColor = s;
                    lastKey = Key;
                    lastWeight = Weight;
                }
                if (Weight != 0 && glassRow != NULL && sx1 - sx0 <= stepX)
                {
                    LONG End = x + 1;

                    while (End < x1 && sx1Tab[End] - sx0Tab[End] <= stepXTab[End] &&
                           (glassRow[sx0Tab[End]] & 0x00FFFFFFu) == s)
                        ++End;
                    if (End - x >= 8)
                    {
                        DwmBlendConstantGlass(
                            dstrow + x,
                            (backdropBase != NULL ? backdropBase + (SIZE_T)y * scrW : dstrow) + x,
                            End - x, s, Key, matOpacity, Weight);
                        x = End - 1;
                        continue;
                    }
                }
                if (Weight != 0)
                {
                    ULONG Shift = (255u - matOpacity) * Weight / 255u;
                    LONG sr = (LONG)((s >> 16) & 0xFFu);
                    LONG sg = (LONG)((s >> 8) & 0xFFu);
                    LONG sb = (LONG)(s & 0xFFu);

                    d = backdropBase != NULL ? backdropBase[(SIZE_T)y * scrW + x] : dstrow[x];
                    sr += DwmDivideChannel255(((LONG)((d >> 16) & 0xFFu) -
                                               (LONG)((Key >> 16) & 0xFFu)) * (LONG)Shift);
                    sg += DwmDivideChannel255(((LONG)((d >> 8) & 0xFFu) -
                                               (LONG)((Key >> 8) & 0xFFu)) * (LONG)Shift);
                    sb += DwmDivideChannel255(((LONG)(d & 0xFFu) -
                                               (LONG)(Key & 0xFFu)) * (LONG)Shift);
                    if (sr < 0) sr = 0; else if (sr > 255) sr = 255;
                    if (sg < 0) sg = 0; else if (sg > 255) sg = 255;
                    if (sb < 0) sb = 0; else if (sb > 255) sb = 255;
                    s = ((ULONG)sr << 16) | ((ULONG)sg << 8) | (ULONG)sb;
                }
            }
            if (alpha >= 255)
            {
                dstrow[x] = cover < 255 ? DwmCoverPixel(prior, s, cover) : s;
                continue;
            }
            d = dstrow[x];
            inverse = 255u - alpha;
            dstrow[x] =
                ((((s >> 16) & 0xFFu) * alpha +
                  ((d >> 16) & 0xFFu) * inverse) / 255u << 16) |
                ((((s >> 8) & 0xFFu) * alpha +
                  ((d >> 8) & 0xFFu) * inverse) / 255u << 8) |
                (((s & 0xFFu) * alpha + (d & 0xFFu) * inverse) / 255u);
            if (cover < 255)
                dstrow[x] = DwmCoverPixel(prior, dstrow[x], cover);
        }
    }
}

static void
DwmBlitWindowAnimated(ULONG *comp, LONG scrW,
                      LONG clipL, LONG clipT, LONG clipR, LONG clipB,
                      const BYTE *pix, const BYTE *dxpix, const DWM_WIN *w,
                      const ULONG *backdropBase, DWORD Index)
{
    LONG dstX = w->AnimX - g_originX;
    LONG dstY = w->AnimY - g_originY;
    LONG dstCx = w->AnimCx, dstCy = w->AnimCy;
    RECT Bounds3D;
    ULONG alpha = 255;

    if (Dwm3dBounds(Index, w, &Bounds3D))
    {
        dstX = Bounds3D.left - g_originX;
        dstY = Bounds3D.top - g_originY;
        dstCx = Bounds3D.right - Bounds3D.left;
        dstCy = Bounds3D.bottom - Bounds3D.top;
    }
    if (w->cx <= 0 || w->cy <= 0 || dstCx <= 0 || dstCy <= 0)
        return;
    DwmLogFmt("DWM ANIMBLIT id=%u src=%ld,%ld,%ld dst=%ld,%ld,%ldx%ld flags=0x%08lx client=%ld,%ld,%ldx%ld sb=%ux%u base=%llu/%llu gen=%u anim=0x%08lx,%ld,%ld,%ldx%ld",
              w->SurfaceId, w->cx, w->cy, w->Stride,
              dstX, dstY, w->AnimCx, w->AnimCy, w->LayerFlags,
              w->ClientX, w->ClientY, w->ClientWidth, w->ClientHeight,
              w->ScrollbarWidth, w->ScrollbarHeight,
              (unsigned long long)w->BaseUpdateId,
              (unsigned long long)w->BasePreviousUpdateId,
              w->Generation, w->AnimFlags,
              w->AnimX, w->AnimY, w->AnimCx, w->AnimCy);
    if ((w->LayerFlags & DWM_LWA_ALPHA) && w->Alpha < 255)
        alpha = w->Alpha;

    DwmBlitScaled(comp, scrW, clipL, clipT, clipR, clipB,
                  pix, w->cx, w->cy, w->Stride,
                  dstX, dstY, dstCx, dstCy, alpha, w,
                  backdropBase, w->CornerRadius);

    if (dxpix != NULL && w->DxWidth != 0 && w->DxHeight != 0)
    {
        LONG cx = (LONG)((LONGLONG)w->DxDrawWidth * dstCx / w->cx);
        LONG cy = (LONG)((LONGLONG)w->DxDrawHeight * dstCy / w->cy);

        clipL = max(clipL, dstX + (LONG)((LONGLONG)w->DxClip.left * dstCx / w->cx));
        clipT = max(clipT, dstY + (LONG)((LONGLONG)w->DxClip.top * dstCy / w->cy));
        clipR = min(clipR, dstX + (LONG)((LONGLONG)w->DxClip.right * dstCx / w->cx));
        clipB = min(clipB, dstY + (LONG)((LONGLONG)w->DxClip.bottom * dstCy / w->cy));
        if (clipL >= clipR || clipT >= clipB)
            return;
        if (cx < 1) cx = 1;
        if (cy < 1) cy = 1;
        DwmBlitScaled(comp, scrW, clipL, clipT, clipR, clipB,
                      dxpix, (LONG)w->DxWidth, (LONG)w->DxHeight, w->DxPitch,
                      dstX + (LONG)((LONGLONG)w->DxClientX * dstCx / w->cx),
                      dstY + (LONG)((LONGLONG)w->DxClientY * dstCy / w->cy),
                      cx, cy, alpha, NULL, NULL, 0);
    }
}

static HDC     g_hdcComp;
static HBITMAP g_hbmComp;
static void   *g_compBits;
static ULONGLONG g_qpcPerSecond;
static ULONGLONG g_refreshPeriodQpc;
static ULONGLONG g_lastFrameQpc;

/*
 * Frame accounting.  The compositor's cost is dominated by whole-surface work
 * -- clearing the backdrop, blitting each window, and the final blit to the
 * screen -- all of which scale with the damaged area rather than with the
 * number of effects, so the useful measure is nanoseconds per damaged pixel
 * alongside the wall-clock split between composing and presenting.
 * Set DWM_FRAME_STATS=1 to enable the stage timers and serial reports.
 */
/* Amortize serial output so an enabled diagnostic does not dominate a drag. */
#define DWM_STAT_FRAMES 60
static ULONG g_statFrames;
static ULONG g_statFirstFrames;

static void
DwmStatCounter(LARGE_INTEGER *Counter)
{
    if (g_frameStats)
        QueryPerformanceCounter(Counter);
    else
        Counter->QuadPart = 0;
}

static ULONGLONG g_statBlurTicks;
static ULONGLONG g_statBackdropBlurTicks;
static ULONGLONG g_statShadowTicks;
static ULONGLONG g_statBlitTicks;
static ULONGLONG g_statAnimTicks;
static ULONG g_statWindows;
static ULONGLONG g_statComposeTicks;
static ULONGLONG g_statPresentTicks;
static ULONGLONG g_statBackdropTicks;
static ULONGLONG g_statPixels;
static ULONGLONG g_statFrameMin;
static ULONGLONG g_statFrameMax;
static ULONGLONG g_statFetchTicks;
static ULONGLONG g_statPrepareTicks;
static ULONGLONG g_frameFetchTicks;
static ULONGLONG g_framePrepareTicks;
static ULONGLONG g_statGpuDrawKernel100ns;
static ULONGLONG g_statGpuDrawUser100ns;

typedef struct
{
    ULONGLONG Kernel, User;
    BOOL Valid;
} DWM_THREAD_TIME;

static void
DwmStatThreadTime(DWM_THREAD_TIME *Time)
{
    FILETIME Creation, Exit, Kernel, User;
    Time->Valid = g_frameStats && GetThreadTimes(GetCurrentThread(), &Creation,
                                                &Exit, &Kernel, &User);
    if (Time->Valid)
    {
        Time->Kernel = ((ULONGLONG)Kernel.dwHighDateTime << 32) | Kernel.dwLowDateTime;
        Time->User = ((ULONGLONG)User.dwHighDateTime << 32) | User.dwLowDateTime;
    }
}


static void
DwmFrameStat(ULONGLONG BackdropTicks, ULONGLONG ComposeTicks,
             ULONGLONG PresentTicks, ULONGLONG Pixels)
{
    ULONGLONG Total = BackdropTicks + ComposeTicks + PresentTicks;
    char Message[224];

    if (!g_frameStats)
        return;

    g_statFetchTicks += g_frameFetchTicks;
    g_statPrepareTicks += g_framePrepareTicks;
    g_statBackdropTicks += BackdropTicks;
    g_statComposeTicks += ComposeTicks;
    g_statPresentTicks += PresentTicks;
    g_statPixels += Pixels;
    if (g_statFrames == 0 || Total < g_statFrameMin)
        g_statFrameMin = Total;
    if (Total > g_statFrameMax)
        g_statFrameMax = Total;
    if (g_qpcPerSecond == 0)
        return;

    if (g_statFirstFrames < 4)
    {
        _snprintf(Message, sizeof(Message) - 1,
                  "DWM: frame#%lu %llu us (backdrop %llu, compose %llu, "
                  "present %llu) %llu px\n",
                  (unsigned long)g_statFirstFrames,
                  (Total * 1000000ull) / g_qpcPerSecond,
                  (BackdropTicks * 1000000ull) / g_qpcPerSecond,
                  (ComposeTicks * 1000000ull) / g_qpcPerSecond,
                  (PresentTicks * 1000000ull) / g_qpcPerSecond,
                  Pixels);
        Message[sizeof(Message) - 1] = '\0';
        DwmDebugOutputA(Message);

        ++g_statFirstFrames;
    }

    if (++g_statFrames < DWM_STAT_FRAMES)
        return;

    {
        ULONGLONG Us = 1000000ull;
        ULONGLONG Frames = g_statFrames;
        ULONGLONG AllTicks = g_statBackdropTicks + g_statComposeTicks +
                             g_statPresentTicks;

        _snprintf(Message, sizeof(Message) - 1,
                  "DWM: GPU draw CPU avg user %llu us, kernel %llu us over %llu frames\n",
                  g_statGpuDrawUser100ns / (10 * Frames),
                  g_statGpuDrawKernel100ns / (10 * Frames), Frames);
        Message[sizeof(Message) - 1] = '\0';
        DwmDebugOutputA(Message);

        _snprintf(Message, sizeof(Message) - 1,
                  "DWM: preparation avg fetch %llu us, backdrop/metadata %llu us, "
                  "render %llu us over %llu frames\n",
                  (g_statFetchTicks * Us) / (g_qpcPerSecond * Frames),
                  (g_statPrepareTicks * Us) / (g_qpcPerSecond * Frames),
                  (AllTicks * Us) / (g_qpcPerSecond * Frames), Frames);
        Message[sizeof(Message) - 1] = '\0';
        DwmDebugOutputA(Message);

        _snprintf(Message, sizeof(Message) - 1,
                  "DWM: frame avg %llu us (backdrop %llu, compose %llu, "
                  "present %llu) min %llu max %llu, %llu Mpix, %llu ns/pix\n",
                  (AllTicks * Us) / (g_qpcPerSecond * Frames),
                  (g_statBackdropTicks * Us) / (g_qpcPerSecond * Frames),
                  (g_statComposeTicks * Us) / (g_qpcPerSecond * Frames),
                  (g_statPresentTicks * Us) / (g_qpcPerSecond * Frames),
                  (g_statFrameMin * Us) / g_qpcPerSecond,
                  (g_statFrameMax * Us) / g_qpcPerSecond,
                  g_statPixels / 1048576ull,
                  g_statPixels ? (AllTicks * 1000000000ull) /
                                     (g_qpcPerSecond * g_statPixels) : 0);
        Message[sizeof(Message) - 1] = '\0';
        DwmDebugOutputA(Message);

        if (DwmGpuComposeIsActive())
        {
            ULONGLONG Filtered, Reused;
            DwmGpuComposeBlurStats(&Filtered, &Reused);
            _snprintf(Message, sizeof(Message) - 1,
                      "DWM: GPU blur filtered %llu, reused %llu over %llu frames\n",
                      Filtered, Reused, Frames);
            Message[sizeof(Message) - 1] = '\0';
            DwmDebugOutputA(Message);
        }

        _snprintf(Message, sizeof(Message) - 1,
                  "DWM: compose split blur %llu, backdrop %llu, shadow %llu, "
                  "blit %llu, anim %llu us/frame over %lu window-visits, glass %llu/%llu px\n",
                  (g_statBlurTicks * Us) / (g_qpcPerSecond * Frames),
                  (g_statBackdropBlurTicks * Us) / (g_qpcPerSecond * Frames),
                  (g_statShadowTicks * Us) / (g_qpcPerSecond * Frames),
                  (g_statBlitTicks * Us) / (g_qpcPerSecond * Frames),
                  (g_statAnimTicks * Us) / (g_qpcPerSecond * Frames),
                  (unsigned long)g_statWindows, g_statGlassPixels, g_statBlitPixels);
        Message[sizeof(Message) - 1] = '\0';
        DwmDebugOutputA(Message);

        _snprintf(Message, sizeof(Message) - 1,
                  "DWM: glass constant %llu px, full-weight %llu px of %llu fast px\n",
                  g_statConstantGlassPixels, g_statFullWeightGlassPixels,
                  g_statGlassPixels);
        Message[sizeof(Message) - 1] = '\0';
        DwmDebugOutputA(Message);
    }
    {
        char Message[192];
        _snprintf(Message, sizeof(Message) - 1,
                  "DWM: blur split down %llu, filter %llu, finish %llu us/frame, "
                  "backdrop cache %llu full/%llu partial/%llu miss, %llu metadata\n",
                  g_statBlurDownTicks * 1000000ull / (g_qpcPerSecond * g_statFrames),
                  g_statBlurFilterTicks * 1000000ull / (g_qpcPerSecond * g_statFrames),
                  g_statBlurUpTicks * 1000000ull / (g_qpcPerSecond * g_statFrames),
                  g_statBackdropCacheHits, g_statBackdropCachePartials,
                  g_statBackdropCacheMisses, g_statBackdropMetadataHits);
        Message[sizeof(Message) - 1] = '\0';
        DwmDebugOutputA(Message);
    }
    g_statBlurDownTicks = g_statBlurFilterTicks = g_statBlurUpTicks = 0;
    g_statBackdropCacheHits = g_statBackdropCachePartials = 0;
    g_statBackdropCacheMisses = 0;
    g_statBackdropMetadataHits = 0;
    g_statFrames = 0;
    g_statBlurTicks = 0;
    g_statBackdropBlurTicks = 0;
    g_statShadowTicks = 0;
    g_statBlitTicks = 0;
    g_statAnimTicks = 0;
    g_statWindows = 0;
    g_statGlassPixels = g_statBlitPixels = 0;
    g_statConstantGlassPixels = g_statFullWeightGlassPixels = 0;
    g_statBackdropTicks = 0;
    g_statComposeTicks = 0;
    g_statPresentTicks = 0;
    g_statPixels = 0;
    g_statFrameMin = 0;
    g_statFrameMax = 0;
    g_statFetchTicks = g_statPrepareTicks = 0;
    g_statGpuDrawKernel100ns = g_statGpuDrawUser100ns = 0;
}
static HDC     g_hdcBackdrop;
static HBITMAP g_hbmBackdrop;
static void   *g_backdropBits;
static BYTE   *g_buf;
static ULONG   g_bufSize;

static BOOL
DwmCreateSurfaces(HDC hdcScreen, LONG W, LONG H)
{
    BITMAPINFO bmi;
    HDC hdcNew;
    HDC hdcBackdropNew;
    HBITMAP hbmNew;
    HBITMAP hbmBackdropNew;
    void *bitsNew = NULL;
    void *backdropBitsNew = NULL;
    BOOL restoreGpu;

    if (W <= 0 || H <= 0 || (ULONG)W > ((ULONG)-1) / sizeof(ULONG) ||
        (ULONG)H > ((ULONG)-1) / ((ULONG)W * sizeof(ULONG)))
        return FALSE;

    hdcNew = CreateCompatibleDC(hdcScreen);
    if (hdcNew == NULL)
        return FALSE;

    RtlZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = W;
    bmi.bmiHeader.biHeight = -H;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    hbmNew = CreateDIBSection(hdcScreen, &bmi, DIB_RGB_COLORS, &bitsNew, NULL, 0);
    if (hbmNew == NULL || bitsNew == NULL)
    {
        if (hbmNew != NULL)
            DeleteObject(hbmNew);
        DeleteDC(hdcNew);
        return FALSE;
    }
    if (SelectObject(hdcNew, hbmNew) == NULL)
    {
        DeleteObject(hbmNew);
        DeleteDC(hdcNew);
        return FALSE;
    }

    hdcBackdropNew = CreateCompatibleDC(hdcScreen);
    if (hdcBackdropNew == NULL)
    {
        DeleteDC(hdcNew);
        DeleteObject(hbmNew);
        return FALSE;
    }

    hbmBackdropNew = CreateDIBSection(hdcScreen, &bmi, DIB_RGB_COLORS,
                                      &backdropBitsNew, NULL, 0);
    if (hbmBackdropNew == NULL || backdropBitsNew == NULL)
    {
        if (hbmBackdropNew != NULL)
            DeleteObject(hbmBackdropNew);
        DeleteDC(hdcBackdropNew);
        DeleteDC(hdcNew);
        DeleteObject(hbmNew);
        return FALSE;
    }
    if (SelectObject(hdcBackdropNew, hbmBackdropNew) == NULL)
    {
        DeleteObject(hbmBackdropNew);
        DeleteDC(hdcBackdropNew);
        DeleteDC(hdcNew);
        DeleteObject(hbmNew);
        return FALSE;
    }

    if (g_buf == NULL)
    {
        g_bufSize = DWM_FRAME_BYTES;
        g_buf = (BYTE *)VirtualAlloc(NULL, g_bufSize, MEM_COMMIT | MEM_RESERVE,
                                     PAGE_READWRITE);
        if (g_buf == NULL)
        {
            DeleteDC(hdcBackdropNew);
            DeleteObject(hbmBackdropNew);
            DeleteDC(hdcNew);
            DeleteObject(hbmNew);
            return FALSE;
        }
    }

    /* Allocate every replacement before retiring the old output. The GPU
     * canvas and wallpaper use that output's dimensions; they must stop
     * reading before either CPU bitmap is replaced by a different size. */
    restoreGpu = DwmGpuComposeIsActive();
    if (restoreGpu)
        DwmGpuComposeShutdown();

    if (g_hdcComp != NULL)
        DeleteDC(g_hdcComp);
    if (g_hbmComp != NULL)
        DeleteObject(g_hbmComp);
    if (g_hdcBackdrop != NULL)
        DeleteDC(g_hdcBackdrop);
    if (g_hbmBackdrop != NULL)
        DeleteObject(g_hbmBackdrop);
    g_hdcComp = hdcNew;
    g_hbmComp = hbmNew;
    g_compBits = bitsNew;
    g_hdcBackdrop = hdcBackdropNew;
    g_hbmBackdrop = hbmBackdropNew;
    g_backdropBits = backdropBitsNew;

    g_W = W;
    g_H = H;
    if (restoreGpu && !DwmGpuComposeInitialize(W, H))
    {
        /* Registration has immutable geometry. Recreate the Direct3D carrier
         * and its source claim together; the main loop keeps the last scanout
         * visible until the complete WDDM chain can be created again. */
        DwmGpuComposeShutdown();
        DwmLog("DWM: Direct3D output recreation deferred\n");
    }
    return TRUE;
}

static BOOL g_composeDetached;

static void
DwmComposeLoop(HANDLE hStopEvent)
{
    LARGE_INTEGER stgA = {{0}};
    LARGE_INTEGER stgB = {{0}};
    LARGE_INTEGER statFrameStart = {{0}};
    LARGE_INTEGER statFetchStart = {{0}};
    LARGE_INTEGER statFetchEnd = {{0}};
    DWM_THREAD_TIME statDrawCpuStart, statDrawCpuEnd;
    LARGE_INTEGER statBackdropEnd = {{0}};
    LARGE_INTEGER statComposeEnd = {{0}};
    LARGE_INTEGER statPresentEnd = {{0}};
    HDC hdcScreen = GetDC(NULL);
    DWM_ATTACH att;
    HANDLE hWake;
    HANDLE hConnection;
    HWND SettingsWindow;
    DWM_SETTINGS Settings = {DWM_EFFECT_ALL, FALSE, FALSE, FALSE, DwmGpuComposeIsActive,
                             0, FALSE, 0, FALSE, 0, FALSE, 0, FALSE, 1, FALSE, 0, 1, 0};
    BOOL forceFull = TRUE;
    BOOL gpuDeferred = FALSE;
    DWORD gpuLastOutputCheck = 0;
    DWORD settingsLastPoll = 0;
    DWORD appliedRenderType = 0;
    LONG vw, vh, primW, primH;
    LONG attachStatus;
    LONG connectionStatus;
    ULONG ViewIndex;
    ULONG GpuFallbackLogCount = 0;
    ULONG SoftwarePresentLogCount = 0;

    if (hdcScreen == NULL)
    {
        DwmLogFmt("DWM: screen DC unavailable lastError=%lu", GetLastError());
        return;
    }
    if (!DwmSettingsCompositionAllowed())
    {
        DwmLog("DWM: composition disabled by registry");
        ReleaseDC(NULL, hdcScreen);
        return;
    }
    DwmLogFmt("DWM: registry UseMachineCheck=%d", DwmSettingsUseMachineCheck());

    primW = GetSystemMetrics(SM_CXSCREEN);
    primH = GetSystemMetrics(SM_CYSCREEN);
    vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    g_originX = GetSystemMetrics(SM_XVIRTUALSCREEN);
    g_originY = GetSystemMetrics(SM_YVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0)
    {
        vw = (primW > 0) ? primW : 800;
        vh = (primH > 0) ? primH : 600;
        g_originX = g_originY = 0;
    }
    DwmLogFmt("DWM: compose loop enter primary=%ldx%ld virtual=%ldx%ld origin=%ld,%ld",
              primW, primH, vw, vh, g_originX, g_originY);

    if (!DwmCreateSurfaces(hdcScreen, vw, vh))
    {
        DwmLogFmt("DWM: surface creation failed lastError=%lu", GetLastError());
        return;
    }
    DwmShadowInit(hdcScreen);

    {
        WCHAR Value[8];
        DWORD Length = GetEnvironmentVariableW(L"DWM_FRAME_STATS", Value,
                                               ARRAYSIZE(Value));
        /* Profiling must not add thread queries or serial traffic by default. */
        g_frameStats = Length == 1 && Value[0] == L'1';
    }

    {
        LARGE_INTEGER Frequency;
        LONG Hz = GetDeviceCaps(hdcScreen, VREFRESH);

        if (QueryPerformanceFrequency(&Frequency) && Frequency.QuadPart > 0)
        {
            g_qpcPerSecond = (ULONGLONG)Frequency.QuadPart;
            if (Hz < 24 || Hz > 480)
                Hz = 60;
            g_refreshPeriodQpc = g_qpcPerSecond / (ULONGLONG)Hz;
        }
    }

    RtlZeroMemory(&att, sizeof(att));
    att.Attach = 1;
    attachStatus = (LONG)NtUserCallOneParam((DWORD_PTR)&att, DWM_ROUTINE_ATTACH);
    if (attachStatus < 0)
    {
        DwmLogFmt("DWM: attach refused status=0x%08lx lastError=%lu",
                  (ULONG)attachStatus, GetLastError());
        return;
    }
    hWake = att.hWake;
    if (att.hVblank != NULL)
        CloseHandle(att.hVblank);
    if (hWake == NULL)
    {
        DwmLogFmt("DWM: attach refused (no composition on this display stack) status=0x%08lx",
                  (ULONG)attachStatus);
        return;
    }
    attachStatus = NtDCompositionCreateConnection(FALSE, hWake, &hConnection);
    if (attachStatus < 0)
    {
        DwmLogFmt("DWM: composition connection creation failed status=0x%08lx lastError=%lu",
                  (ULONG)attachStatus, GetLastError());
        RtlZeroMemory(&att, sizeof(att));
        att.Attach = 0;
        (void)NtUserCallOneParam((DWORD_PTR)&att, DWM_ROUTINE_ATTACH);
        CloseHandle(hWake);
        ReleaseDC(NULL, hdcScreen);
        return;
    }

    /* Registration of the trusted Direct3D swapchain is accepted only after
     * this process has attached as the desktop compositor. OpenGL is a separate
     * ICD contract and is never used to conceal a Direct3D/WDDM failure. */
    if (DwmGpuComposeInitialize(g_W, g_H))
        DwmLog("DWM: Direct3D composition enabled; GPU copy to scanout");
    else
        DwmLogFmt("DWM: Direct3D composition unavailable lastError=%lu", GetLastError());

    if (DwmSettingsRead(&Settings.Effects) != ERROR_SUCCESS)
        DwmLogFmt("DWM: could not read effect preferences lastError=%lu", GetLastError());
    Settings.CornerRadiusSet =
        DwmSettingsReadCornerRadius(&Settings.CornerRadius) == ERROR_SUCCESS;
    Settings.DisableModernBordersSet =
        DwmSettingsReadDisableModernBorders(&Settings.DisableModernBorders) == ERROR_SUCCESS;
    Settings.RenderType = 0;
    if (DwmSettingsReadRenderType(&Settings.RenderType) != ERROR_SUCCESS ||
        Settings.RenderType > 2)
        Settings.RenderType = 0;
    SettingsWindow = DwmSettingsCreateWindow(GetModuleHandleW(NULL), &Settings);
    NtUserCallOneParam(Settings.RenderType, DWM_ROUTINE_SETRENDERTYPE);
    appliedRenderType = Settings.RenderType;
    DwmBlitStartWorkers();
    DwmApplyThemeAnimation();

    for (;;)
    {
        PDWM_FRAME_HEADER hdr = (PDWM_FRAME_HEADER)g_buf;
        PDWM_WIN wins;
        PRECTL blurRects;
        LONG st;
        ULONG i;
        MSG message;
        DPT_SCOPE FetchTrace;

        DwmDxReleaseRedirectionMappings();

        /* This thread owns the GPU carrier. Service sent messages even
         * while composition is idle, so broadcasts cannot block Explorer. */
        while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }

        if (GetTickCount() - settingsLastPoll >= 250)
        {
            DwmSettingsRefresh(&Settings);
            settingsLastPoll = GetTickCount();
        }
        if (Settings.RenderType != appliedRenderType)
        {
            NtUserCallOneParam(Settings.RenderType, DWM_ROUTINE_SETRENDERTYPE);
            appliedRenderType = Settings.RenderType;
        }

        if (DwmApplyThemeFrameReload())
            forceFull = TRUE;

        if (Settings.Changed)
        {
            /* A preference change can expose pixels outside ordinary
             * window damage. Rebuild the scene and its cached backdrops. */
            forceFull = TRUE;
            DwmRequestThemeFrameReload();
            SendMessageTimeoutW(HWND_BROADCAST, WM_THEMECHANGED, 0,
                                Settings.ColorOnlyChanged ? DWM_THEMECHANGED_COLOR_ONLY : 0,
                                SMTO_ABORTIFHUNG, 100, NULL);
            Settings.ColorOnlyChanged = FALSE;
            Settings.NonColorChanged = FALSE;
            Settings.Changed = FALSE;
        }

        if (WaitForSingleObject(hStopEvent, 0) == WAIT_OBJECT_0)
            break;

        if (gpuDeferred)
        {
            DWORD Elapsed = GetTickCount() - gpuLastOutputCheck;
            DWM_GPU_RESULT Output;

            /* Keep servicing this thread's windows while an exclusive owner
             * has the output. Dirty notifications must not turn suspension
             * into a render loop; only test output availability periodically. */
            if (Elapsed < 200)
            {
                if (MsgWaitForMultipleObjects(1, &hStopEvent, FALSE,
                                              200 - Elapsed, QS_ALLINPUT) == WAIT_OBJECT_0)
                    break;
                continue;
            }
            Output = DwmGpuComposeCheckOutput();
            gpuLastOutputCheck = GetTickCount();
            if (Output == DWM_GPU_DEFERRED)
                continue;
            gpuDeferred = FALSE;
            forceFull = TRUE;
            g_lastFrameQpc = 0;
            if (Output == DWM_GPU_FAILED)
            {
                DwmGpuComposeShutdown();
                if (DwmGpuComposeInitialize(g_W, g_H))
                    DwmLog("DWM: Direct3D device and swapchain recreated\n");
                else
                    DwmLog("DWM: Direct3D output recovery deferred\n");
                continue;
            }
            else
            {
                DwmLog("DWM: GPU output available; repairing the desktop\n");
            }
        }

        /* Budget from the start of the last frame. Waiting a full refresh
         * period after presentation adds rendering time to every interval. */
        if (g_refreshPeriodQpc != 0 && g_lastFrameQpc != 0)
        {
            LARGE_INTEGER Counter;
            ULONGLONG Elapsed;
            QueryPerformanceCounter(&Counter);
            Elapsed = (ULONGLONG)Counter.QuadPart - g_lastFrameQpc;
            if (Elapsed < g_refreshPeriodQpc)
            {
                DWORD WaitMs = (DWORD)(((g_refreshPeriodQpc - Elapsed) *
                                        1000ull) / g_qpcPerSecond);

                if (WaitMs != 0)
                {
                    if (DwmDxWaitForVBlank())
                    {
                        if (WaitForSingleObject(hStopEvent, 0) == WAIT_OBJECT_0)
                            break;
                    }
                    else if (WaitForSingleObject(hStopEvent, WaitMs) == WAIT_OBJECT_0)
                        break;
                }
            }
        }

        hdr->Magic = DWM_FRAME_MAGIC;
        hdr->BufBytes = g_bufSize;

        DwmStatCounter(&statFetchStart);
        FetchTrace = DptBegin(&g_DwmPresentTrace, DPT_FETCH);
        st = (LONG)NtUserCallOneParam((DWORD_PTR)g_buf, DWM_ROUTINE_GETFRAME);
        DptEnd(&g_DwmPresentTrace, FetchTrace, st >= 0, 0);
        DwmStatCounter(&statFetchEnd);
        g_frameFetchTicks = (ULONGLONG)(statFetchEnd.QuadPart - statFetchStart.QuadPart);
        if (st == STATUS_ACCESS_DENIED)
        {
            DwmLogFmt("DWM: composition was detached; attaching again status=0x%08lx lastError=%lu",
                      (ULONG)st, GetLastError());
            g_composeDetached = TRUE;
            break;
        }
        if (st < 0)
        {
            Sleep(50);
            continue;
        }

        if (hdr->Magic != DWM_FRAME_MAGIC ||
            hdr->WinArrayBase != DWM_WINARRAY_BASE ||
            hdr->BlurRectArrayBase != DWM_BLURRECTARRAY_BASE ||
            hdr->Count > DWM_MAX_WINDOWS ||
            hdr->BlurRectCount > DWM_MAX_BLUR_RECTS ||
            hdr->ScreenW > MAXLONG || hdr->ScreenH > MAXLONG)
        {
            DwmLogFmt("DWM: invalid frame metadata status=0x%08lx magic=0x%08lx count=%u blur=%u",
                      (ULONG)st, (ULONG)hdr->Magic, hdr->Count, hdr->BlurRectCount);
            Sleep(50);
            continue;
        }

        wins = (PDWM_WIN)(g_buf + hdr->WinArrayBase);
        if (DwmCloseTrackFrame(wins, hdr->Count, g_frameSeq,
                               hdr->CloseSurfaceId, hdr->CloseGeneration) ||
            DwmCloseActive())
            forceFull = TRUE;
        if (Dwm3dFlipChanged() || Dwm3dIsFlip3D())
            forceFull = TRUE;
        DwmDxHoldFrames(wins, hdr->Count);
        DwmDxSweepSurfaces(wins, hdr->Count);

        if ((LONG)hdr->ScreenW != primW || (LONG)hdr->ScreenH != primH)
        {
            LONG newPrimW = (LONG)hdr->ScreenW;
            LONG newPrimH = (LONG)hdr->ScreenH;
            LONG newOriginX = GetSystemMetrics(SM_XVIRTUALSCREEN);
            LONG newOriginY = GetSystemMetrics(SM_YVIRTUALSCREEN);

            vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
            vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
            if (vw <= 0 || vh <= 0) { vw = newPrimW; vh = newPrimH; newOriginX = newOriginY = 0; }
            if (newPrimW == 0 || newPrimH == 0 || !DwmCreateSurfaces(hdcScreen, vw, vh))
            {
                Sleep(50);
                continue;
            }
            primW = newPrimW;
            primH = newPrimH;
            g_originX = newOriginX;
            g_originY = newOriginY;
            DwmShadowInit(hdcScreen);
            if (!DwmGpuComposeIsActive() && DwmGpuComposeInitialize(g_W, g_H))
                DwmLog("DWM: native Direct3D compositor available\n");
            g_lastFrameQpc = 0;
            forceFull = TRUE;
            continue;
        }

        if (hdr->Dirty == 0 && !forceFull)
        {
            HANDLE WaitHandles[2] = {hStopEvent, hWake};

            if (MsgWaitForMultipleObjects(ARRAYSIZE(WaitHandles), WaitHandles,
                                          FALSE, 200, QS_ALLINPUT) == WAIT_OBJECT_0)
                break;
            continue;
        }

        {
            LONG pl, pt, pr, pb;
            LONG cl, ct, cr, cb;
            BOOL completeFrame = TRUE;
            BOOL refreshBackdrop = forceFull || hdr->FullDamage;
            BOOL windowDamage = hdr->DmgR > hdr->DmgL && hdr->DmgB > hdr->DmgT;
            BOOL contentDamage = hdr->ContentR > hdr->ContentL && hdr->ContentB > hdr->ContentT;
            RECT damageParts[2];
            ULONG damagePartCount = 0;

            if (forceFull || hdr->FullDamage || (!windowDamage && !contentDamage))
            {
                pl = 0; pt = 0; pr = g_W; pb = g_H;
            }
            else
            {
                pl = g_W; pt = g_H; pr = 0; pb = 0;
                if (windowDamage)
                {
                    /* Window damage can move or reveal a shadow. */
                    DwmUnionDamage(&pl, &pt, &pr, &pb, damageParts, &damagePartCount,
                                   (LONGLONG)hdr->DmgL - g_originX - g_shadowMarginLeft,
                                   (LONGLONG)hdr->DmgT - g_originY - g_shadowMarginTop,
                                   (LONGLONG)hdr->DmgR - g_originX + g_shadowMarginRight,
                                   (LONGLONG)hdr->DmgB - g_originY + g_shadowMarginBottom);
                }
                if (contentDamage)
                {
                    DwmUnionDamage(&pl, &pt, &pr, &pb, damageParts, &damagePartCount,
                                   (LONGLONG)hdr->ContentL - g_originX,
                                   (LONGLONG)hdr->ContentT - g_originY,
                                   (LONGLONG)hdr->ContentR - g_originX,
                                   (LONGLONG)hdr->ContentB - g_originY);
                }
                if (pr <= pl || pb <= pt)
                {
                    /* Offscreen damage still needs a frame that consumes
                     * its publications. */
                    pl = min(pl, g_W - 1);
                    pt = min(pt, g_H - 1);
                    pr = pl + 1;
                    pb = pt + 1;
                }
            }
            for (i = 0; i < hdr->Count; ++i)
                DwmSettingsApplyWindow(&Settings, &wins[i]);
            Dwm3dUpdateFrames(wins, hdr->Count);
            for (i = 0; i < hdr->Count; ++i)
            {
                RECT Bounds3D;

                if (Dwm3dIsFlip3D())
                    Dwm3dCarouselRect(i, hdr->Count, g_W, g_H, &Bounds3D);
                else if (!Dwm3dBounds(i, &wins[i], &Bounds3D))
                    continue;
                pl = min(pl, Bounds3D.left - g_originX);
                pt = min(pt, Bounds3D.top - g_originY);
                pr = max(pr, Bounds3D.right - g_originX);
                pb = max(pb, Bounds3D.bottom - g_originY);
            }

            DwmLogFmt("DWM FRAME seq=%u full=%u dirty=%u dmg=%ld,%ld,%ldx%ld content=%ld,%ld,%ldx%ld clip=%ld,%ld,%ldx%ld count=%u",
                      (unsigned)g_frameSeq, hdr->FullDamage, hdr->Dirty,
                      hdr->DmgL, hdr->DmgT, hdr->DmgR - hdr->DmgL, hdr->DmgB - hdr->DmgT,
                      hdr->ContentL, hdr->ContentT,
                      hdr->ContentR - hdr->ContentL, hdr->ContentB - hdr->ContentT,
                      pl, pt, pr - pl, pb - pt, hdr->Count);
            for (i = 0; i < hdr->Count; ++i)
            {
                DwmLogFmt("DWM WSURF id=%u rect=%ld,%ld,%ldx%ld anim=%lu flags=0x%08lx blur=0x%08lx dmg=%u base=%llu/%llu baseDirty=%ld,%ld,%ldx%ld gen=%u client=%ld,%ld,%ldx%ld sb=%ux%u",
                          wins[i].SurfaceId, wins[i].x, wins[i].y, wins[i].cx, wins[i].cy,
                          wins[i].AnimFlags, wins[i].LayerFlags, wins[i].BlurFlags,
                          wins[i].Damaged,
                          (unsigned long long)wins[i].BaseUpdateId,
                          (unsigned long long)wins[i].BasePreviousUpdateId,
                          wins[i].BaseDirtyRect.left, wins[i].BaseDirtyRect.top,
                          wins[i].BaseDirtyRect.right - wins[i].BaseDirtyRect.left,
                          wins[i].BaseDirtyRect.bottom - wins[i].BaseDirtyRect.top,
                          wins[i].Generation,
                          wins[i].ClientX, wins[i].ClientY,
                          wins[i].ClientWidth, wins[i].ClientHeight,
                          wins[i].ScrollbarWidth, wins[i].ScrollbarHeight);
            }

            g_windowOutline = !Settings.WindowOutlineSet || Settings.WindowOutline != 0;
            g_colorPrevalence = Settings.ColorPrevalence;
            g_systemUsesLightTheme = Settings.SystemUsesLightTheme;

            for (i = 0; i < DWM_MAX_WINDOWS; ++i)
                g_prevAnimFlags[i] = i < hdr->Count ? wins[i].AnimFlags : 0;

            cl = pl; ct = pt; cr = pr; cb = pb;
            for (i = 0; i < hdr->Count; i++)
            {
                LONGLONG wl, wt, wr, wb;
                LONG margin;

                if (!DwmWindowBlursBackdrop(&wins[i]))
                    continue;
                wl = (LONGLONG)wins[i].x - g_originX;
                wt = (LONGLONG)wins[i].y - g_originY;
                wr = wl + wins[i].cx;
                wb = wt + wins[i].cy;
                if (wins[i].AnimFlags != 0)
                {
                    wl = (LONGLONG)wins[i].AnimX - g_originX;
                    wt = (LONGLONG)wins[i].AnimY - g_originY;
                    wr = wl + wins[i].AnimCx;
                    wb = wt + wins[i].AnimCy;
                }
                if (wr <= pl || wl >= pr || wb <= pt || wt >= pb)
                    continue;
                margin = DwmBlurRadius() * DWM_BLUR_PASSES + 1;
                cl = pl - margin; ct = pt - margin;
                cr = pr + margin; cb = pb + margin;
                if (cl < 0) cl = 0;
                if (ct < 0) ct = 0;
                if (cr > g_W) cr = g_W;
                if (cb > g_H) cb = g_H;
                break;
            }

            forceFull = FALSE;

            if (pr > pl && pb > pt)
            {
                if (refreshBackdrop)
                {
                    RECT fullBackdrop = {0, 0, g_W, g_H};

                    /* A refreshed wallpaper also changes glass outside the
                     * original window damage, such as the bottom of a tall
                     * taskbar. Present the whole refreshed scene. */
                    pl = cl = 0; pt = ct = 0;
                    pr = cr = g_W; pb = cb = g_H;
                    for (i = 0; i < ARRAYSIZE(g_backdropCaches); i++)
                        g_backdropCaches[i].Valid = FALSE;
                    if (!PaintDesktop(g_hdcBackdrop) &&
                        !FillRect(g_hdcBackdrop, &fullBackdrop,
                                  GetSysColorBrush(COLOR_DESKTOP)))
                    {
                        forceFull = TRUE;
                        continue;
                    }
                }

                QueryPerformanceCounter(&statFrameStart);
                g_framePrepareTicks = g_frameStats ?
                    (ULONGLONG)(statFrameStart.QuadPart - statFetchEnd.QuadPart) : 0;

                /* Hardware frame. Every window is drawn from a resident
                 * texture and the finished frame reaches scanout through the
                 * native Direct3D/WDDM presentation path without CPU readback. */
                if (DwmGpuComposeIsActive())
                {
                    DPT_SCOPE FrameTrace = DptBegin(&g_DwmPresentTrace, DPT_FRAME);
                    DPT_SCOPE AckTrace;
                    ULONGLONG TraceDrawStart = 0, TraceDrawEnd = 0, TracePresentEnd = 0;
                    BOOL gpuFrame;
                    BOOL Flip = Dwm3dIsFlip3D();
                    DWM_GPU_RESULT gpuResult;
                    RECT gpuDamage[2] = {{pl, pt, pr, pb}};
                    ULONG gpuDamageCount = 1;
                    RECT gpuShadowMargins = {g_shadowMarginLeft, g_shadowMarginTop,
                                              g_shadowMarginRight, g_shadowMarginBottom};
                    /* A dirty frame includes metadata/preparation before Begin.
                     * The fetch counter also exposes an unfinished metadata call. */
                    if (FrameTrace.Epoch && FrameTrace.Epoch == FetchTrace.Epoch)
                        FrameTrace.Start = FetchTrace.Start;
                    /* Repair window and content damage apart: one bounding
                     * box of both can span most of the screen. */
                    if (!Flip && (pl != 0 || pt != 0 || pr != g_W || pb != g_H) && damagePartCount != 0)
                    {
                        memcpy(gpuDamage, damageParts, damagePartCount * sizeof(damageParts[0]));
                        gpuDamageCount = damagePartCount;
                    }
                    DwmGpuComposeScene(wins, hdr->Count,
                                        (const RECTL *)(g_buf + hdr->BlurRectArrayBase),
                                        hdr->BlurRectCount, g_originX, g_originY,
                                        refreshBackdrop, DwmBlurRadius(), &gpuShadowMargins);
                    gpuFrame = DwmGpuComposeBegin(GetSysColor(COLOR_DESKTOP),
                                                       g_backdropBits, refreshBackdrop,
                                                       Flip ? NULL : gpuDamage,
                                                       Flip ? 0 : gpuDamageCount);
                    if (Flip)
                        Dwm3dBeginFlipFrame(hdr->Count);

                    DwmStatCounter(&statBackdropEnd);
                    if (FrameTrace.Epoch) TraceDrawStart = DptNow();

                    DwmStatThreadTime(&statDrawCpuStart);
                    for (i = 0; gpuFrame && i < hdr->Count; i++)
                    {
                        const BYTE *gpix;

                        /* Submit the scene in order. Begin's scissor limits
                         * raster work to the repaired buffer region. */
                        gpix = DwmGpuComposeNeedsSurfacePixels(&wins[i]) ?
                                   DwmGetSurfaceView(&wins[i]) : NULL;
                        DwmGpuComposePrepareWindow(&wins[i], i);
                        if (wins[i].BlurRectBase > hdr->BlurRectCount ||
                            wins[i].BlurRectCount > hdr->BlurRectCount - wins[i].BlurRectBase)
                        {
                            gpuFrame = FALSE;
                            break;
                        }
                        BOOL Drew = TRUE;

                        if (!Flip)
                            Drew = DwmGpuComposeBlurWindow(&wins[i],
                                       wins[i].BlurRectCount != 0 ?
                                           &((const RECTL *)(g_buf + hdr->BlurRectArrayBase))[wins[i].BlurRectBase] : NULL,
                                       g_originX, g_originY, DwmBlurRadius()) &&
                                   DwmBlendShadow(NULL, g_W, g_H, 0, 0, g_W, g_H, &wins[i]);
                        if (Drew && !DwmGpuComposeWindow(&wins[i], gpix,
                                                         g_originX, g_originY))
                            gpuFrame = FALSE;
                    }
                    if (Flip)
                        Dwm3dEndFlipFrame();

                    DwmStatThreadTime(&statDrawCpuEnd);
                    if (statDrawCpuStart.Valid && statDrawCpuEnd.Valid)
                    {
                        g_statGpuDrawKernel100ns += statDrawCpuEnd.Kernel - statDrawCpuStart.Kernel;
                        g_statGpuDrawUser100ns += statDrawCpuEnd.User - statDrawCpuStart.User;
                    }
                    DwmStatCounter(&statComposeEnd);
                    if (FrameTrace.Epoch) TraceDrawEnd = DptNow();

                    /* Presenting waits for scanout. Return the producers'
                     * shared buffers once DWM's copies of them are done. */
                    if (gpuFrame && DwmGpuComposeClientCopiesRetired())
                    {
                        AckTrace = DptBegin(&g_DwmPresentTrace, DPT_ACK);
                        for (i = 0; i < hdr->Count; ++i)
                            DwmDxAcknowledgeSurface(&wins[i]);
                        DptEnd(&g_DwmPresentTrace, AckTrace, TRUE, 0);
                    }

                    gpuResult = gpuFrame ? DwmGpuComposeEnd() : DwmGpuComposeAbort();
                    if (gpuResult != DWM_GPU_COMPLETE && gpuResult != DWM_GPU_DEFERRED)
                    {
                        ++GpuFallbackLogCount;
                        if (GpuFallbackLogCount <= 16 || (GpuFallbackLogCount & 255) == 0)
                            DwmLogFmt("DWM: GPU frame fallback result=%d gpuFrame=%d windows=%u lastError=%lu",
                                      (int)gpuResult, gpuFrame, hdr->Count, GetLastError());
                    }
                    if (FrameTrace.Epoch) TracePresentEnd = DptNow();
                    if (gpuResult == DWM_GPU_COMPLETE ||
                        gpuResult == DWM_GPU_DEFERRED)
                    {
                        DwmStatCounter(&statPresentEnd);
                        /* A deferred present has still completed the GPU
                         * copies into DWM-owned textures. Release those client
                         * publications without claiming output was displayed. */
                        AckTrace = DptBegin(&g_DwmPresentTrace, DPT_ACK);
                        for (i = 0; i < hdr->Count; ++i)
                            DwmDxAcknowledgeSurface(&wins[i]);
                        DptEnd(&g_DwmPresentTrace, AckTrace, TRUE, 0);
                    }
                    if (gpuResult == DWM_GPU_COMPLETE)
                    {
                        NtUserCallOneParam(0, DWM_ROUTINE_PRESENTED);
                        g_lastFrameQpc = (ULONGLONG)statFrameStart.QuadPart;
                        /* On the GPU path these fields mean clear/context,
                         * window draw/upload, and swap/direct-flip.  Keeping
                         * the existing labels makes the serial format stable
                         * while exposing where a slow hardware frame waits. */
                        DwmFrameStat(
                                     (ULONGLONG)(statBackdropEnd.QuadPart -
                                                 statFrameStart.QuadPart),
                                     (ULONGLONG)(statComposeEnd.QuadPart -
                                                 statBackdropEnd.QuadPart),
                                     (ULONGLONG)(statPresentEnd.QuadPart -
                                                 statComposeEnd.QuadPart),
                                     (ULONGLONG)((pr - pl) * (pb - pt)));
                        DptEnd(&g_DwmPresentTrace, FrameTrace, TRUE, 0);
                        DwmPresentTraceFrame(FrameTrace, TraceDrawStart, TraceDrawEnd, TracePresentEnd);
                        ++g_frameSeq;
                        if ((g_frameSeq & 255) == 0)
                            DwmSweepViews();
                        forceFull = FALSE;
                        continue;
                    }
                    DptEnd(&g_DwmPresentTrace, FrameTrace, FALSE, 0);
                    if (gpuResult == DWM_GPU_RETRY)
                    {
                        /* A GDI FRONT can be replaced after GETFRAME but
                         * before its OpenResource. Preserve the last complete
                         * scanout and pull current metadata before retrying. */
                        forceFull = TRUE;
                        continue;
                    }
                    if (gpuResult == DWM_GPU_DEFERRED)
                    {
                        gpuDeferred = TRUE;
                        gpuLastOutputCheck = GetTickCount();
                        forceFull = TRUE;
                        DwmLog("DWM: GPU output occluded; retaining composition until it is available\n");
                        continue;
                    }
                    /* Direct3D device removal invalidates the whole interface
                     * chain. Release it, retire publications only after all
                     * reads have stopped, and recreate every device resource. */
                    DwmGpuComposeShutdown();
                    for (i = 0; i < hdr->Count; ++i)
                        DwmDxAcknowledgeSurface(&wins[i]);
                    if (DwmGpuComposeInitialize(g_W, g_H))
                    {
                        DwmLogFmt("DWM: Direct3D device and swapchain recreated after frame failure result=%d lastError=%lu",
                                  (int)gpuResult, GetLastError());
                        forceFull = TRUE;
                        continue;
                    }
                    DwmLogFmt("DWM: Direct3D device recreation deferred result=%d lastError=%lu",
                              (int)gpuResult, GetLastError());
                    forceFull = TRUE;
                    continue;
                }

                {
                    BOOL covered = FALSE;

                    for (i = 0; i < hdr->Count; i++)
                    {
                        LONGLONG wl, wt, wr, wb;

                        if (!DwmWindowIsOpaque(&wins[i]))
                            continue;
                        wl = (LONGLONG)wins[i].x - g_originX;
                        wt = (LONGLONG)wins[i].y - g_originY;
                        wr = wl + wins[i].cx;
                        wb = wt + wins[i].cy;
                        if (wl <= cl && wt <= ct && wr >= cr && wb >= cb)
                        {
                            covered = TRUE;
                            break;
                        }
                    }

                    if (!covered &&
                        !BitBlt(g_hdcComp, cl, ct, cr - cl, cb - ct,
                                g_hdcBackdrop, cl, ct, SRCCOPY))
                    {
                        forceFull = TRUE;
                        continue;
                    }
                }

                DwmStatCounter(&statBackdropEnd);

                blurRects = (PRECTL)(g_buf + hdr->BlurRectArrayBase);
                for (i = 0; i < hdr->Count; i++)
                {
                    const BYTE *pix;
                    const BYTE *dxpix;
                    const ULONG *backdropBase;
                    const RECTL *windowBlurRects = NULL;
                    RECTL Cover;
                    BOOL HaveCover;
                    ULONG ScrollFlags;

                    if (DwmWindowIsHidden(wins, hdr->Count, i, cl, ct, cr, cb))
                        continue;
                    ScrollFlags = wins[i].LayerFlags &
                                  (DWM_WINDOW_HSCROLL | DWM_WINDOW_VSCROLL);
                    if (g_prevDiagId[i] == wins[i].SurfaceId &&
                        (g_prevX[i] != wins[i].x || g_prevY[i] != wins[i].y ||
                         g_prevCx[i] != wins[i].cx || g_prevCy[i] != wins[i].cy ||
                         g_prevAnimFlags[i] != wins[i].AnimFlags))
                    {
                        DwmLogFmt("DIAG state surf=%u anim=%lu->%lu rect=%ld,%ld,%ldx%ld prev=%ld,%ld,%ldx%ld scroll=0x%lx client=%ld,%ld,%ldx%ld sb=%ux%u base=%llu/%llu full=%u dirty=%u clip=%ld,%ld,%ldx%ld",
                                  wins[i].SurfaceId, g_prevAnimFlags[i], wins[i].AnimFlags,
                                  wins[i].x, wins[i].y, wins[i].cx, wins[i].cy,
                                  g_prevX[i], g_prevY[i], g_prevCx[i], g_prevCy[i],
                                  ScrollFlags,
                                  wins[i].ClientX, wins[i].ClientY,
                                  wins[i].ClientWidth, wins[i].ClientHeight,
                                  wins[i].ScrollbarWidth, wins[i].ScrollbarHeight,
                                  (unsigned long long)wins[i].BaseUpdateId,
                                  (unsigned long long)wins[i].BasePreviousUpdateId,
                                  hdr->FullDamage, hdr->Dirty,
                                  cl, ct, cr - cl, cb - ct);
                    }
                    if (wins[i].AnimFlags != 0 &&
                        g_prevScrollDiagId[i] == wins[i].SurfaceId &&
                        (g_prevScrollFlags[i] != ScrollFlags ||
                         g_prevScrollClientX[i] != wins[i].ClientX ||
                         g_prevScrollClientY[i] != wins[i].ClientY ||
                         g_prevScrollClientCx[i] != wins[i].ClientWidth ||
                         g_prevScrollClientCy[i] != wins[i].ClientHeight ||
                         g_prevScrollbarWidth[i] != wins[i].ScrollbarWidth ||
                         g_prevScrollbarHeight[i] != wins[i].ScrollbarHeight ||
                         g_prevScrollBaseUpdateId[i] != wins[i].BaseUpdateId))
                    {
                        DwmLogFmt("DIAG heldStyle surf=%u anim=%lu scroll=0x%lx->0x%lx client=%ld,%ld,%ldx%ld prev=%ld,%ld,%ldx%ld sb=%ux%u prevSb=%ux%u base=%llu->%llu rect=%ld,%ld,%ldx%ld dst=%ld,%ld,%ldx%ld",
                                  wins[i].SurfaceId, wins[i].AnimFlags,
                                  g_prevScrollFlags[i], ScrollFlags,
                                  wins[i].ClientX, wins[i].ClientY,
                                  wins[i].ClientWidth, wins[i].ClientHeight,
                                  g_prevScrollClientX[i], g_prevScrollClientY[i],
                                  g_prevScrollClientCx[i], g_prevScrollClientCy[i],
                                  wins[i].ScrollbarWidth, wins[i].ScrollbarHeight,
                                  g_prevScrollbarWidth[i], g_prevScrollbarHeight[i],
                                  (unsigned long long)g_prevScrollBaseUpdateId[i],
                                  (unsigned long long)wins[i].BaseUpdateId,
                                  wins[i].x, wins[i].y, wins[i].cx, wins[i].cy,
                                  wins[i].AnimX, wins[i].AnimY,
                                  wins[i].AnimCx, wins[i].AnimCy);
                    }
                    g_prevDiagId[i] = wins[i].SurfaceId;
                    g_prevX[i] = wins[i].x; g_prevY[i] = wins[i].y;
                    g_prevCx[i] = wins[i].cx; g_prevCy[i] = wins[i].cy;
                    g_prevAnimFlags[i] = wins[i].AnimFlags;
                    g_prevScrollDiagId[i] = wins[i].SurfaceId;
                    g_prevScrollFlags[i] = ScrollFlags;
                    g_prevScrollClientX[i] = wins[i].ClientX;
                    g_prevScrollClientY[i] = wins[i].ClientY;
                    g_prevScrollClientCx[i] = wins[i].ClientWidth;
                    g_prevScrollClientCy[i] = wins[i].ClientHeight;
                    g_prevScrollbarWidth[i] = wins[i].ScrollbarWidth;
                    g_prevScrollbarHeight[i] = wins[i].ScrollbarHeight;
                    g_prevScrollBaseUpdateId[i] = wins[i].BaseUpdateId;
                    HaveCover = DwmFindOpaqueCover(wins, hdr->Count, i,
                                                    cl, ct, cr, cb, &Cover);
                    pix = DwmGetSurfaceView(&wins[i]);
                    if (pix == NULL)
                    {
                        completeFrame = FALSE;
                        break;
                    }
                    if (wins[i].BlurRectBase > hdr->BlurRectCount ||
                        wins[i].BlurRectCount >
                            hdr->BlurRectCount - wins[i].BlurRectBase)
                    {
                        completeFrame = FALSE;
                        break;
                    }
                    if (wins[i].BlurRectCount != 0)
                        windowBlurRects = &blurRects[wins[i].BlurRectBase];
                    if (g_frameStats)
                        ++g_statWindows;
                    if (Dwm3dIsFlip3D())
                    {
                        DWM_WIN Flip = wins[i];
                        RECT FlipRect;

                        Dwm3dCarouselRect(i, hdr->Count, g_W, g_H, &FlipRect);
                        Flip.AnimFlags = DWM_ANIM_MOVE;
                        Flip.AnimX = FlipRect.left + g_originX;
                        Flip.AnimY = FlipRect.top + g_originY;
                        Flip.AnimCx = FlipRect.right - FlipRect.left;
                        Flip.AnimCy = FlipRect.bottom - FlipRect.top;
                        DwmKeepCorners((ULONG *)g_compBits, g_W, g_H, &Flip, FALSE);
                        DwmBlitWindowAnimated((ULONG *)g_compBits, g_W,
                                              cl, ct, cr, cb, pix,
                                              DwmDxGetSurfaceSnapshot(&wins[i]),
                                              &Flip, NULL, i);
                        continue;
                    }
                    if (wins[i].AnimFlags != 0)
                    {
                        DWM_WIN Animated = wins[i];
                        const ULONG *animatedBackdrop;

                        Animated.x = wins[i].AnimX;
                        Animated.y = wins[i].AnimY;
                        Animated.cx = wins[i].AnimCx;
                        Animated.cy = wins[i].AnimCy;
                        Animated.AnimFlags = 0;
                        DwmKeepCorners((ULONG *)g_compBits, g_W, g_H, &Animated, FALSE);
                        animatedBackdrop = DwmApplyBackdropBlur(
                            (ULONG *)g_compBits, g_W, g_H,
                            pl, pt, pr, pb, &Animated, wins, i);
                        DwmKeepCorners((ULONG *)g_compBits, g_W, g_H, &Animated, TRUE);
                        DwmBlendShadow((ULONG *)g_compBits, g_W, g_H,
                                       cl, ct, cr, cb, &wins[i]);
                        DwmStatCounter(&stgA);
                        DwmBlitWindowAnimated((ULONG *)g_compBits, g_W,
                                              cl, ct, cr, cb, pix,
                                              DwmDxGetSurfaceSnapshot(&wins[i]),
                                              &wins[i], animatedBackdrop, i);
                        DwmStatCounter(&stgB);
                        if (g_frameStats)
                            g_statAnimTicks += (ULONGLONG)(stgB.QuadPart - stgA.QuadPart);
                        continue;
                    }
                    DwmStatCounter(&stgA);
                    DwmKeepCorners((ULONG *)g_compBits, g_W, g_H, &wins[i], FALSE);
                    DwmApplyBlur((const ULONG *)g_compBits,
                                 (ULONG *)g_compBits, g_W, g_H,
                                 pl, pt, pr, pb, &wins[i],
                                 windowBlurRects, DwmBlurRadius());
                    DwmStatCounter(&stgB);
                    if (g_frameStats)
                        g_statBlurTicks += (ULONGLONG)(stgB.QuadPart - stgA.QuadPart);
                    backdropBase = DwmApplyBackdropBlur(
                        (ULONG *)g_compBits, g_W, g_H,
                        pl, pt, pr, pb, &wins[i], wins, i);
                    DwmKeepCorners((ULONG *)g_compBits, g_W, g_H, &wins[i], TRUE);
                    DwmStatCounter(&stgA);
                    if (g_frameStats)
                        g_statBackdropBlurTicks += (ULONGLONG)(stgA.QuadPart - stgB.QuadPart);
                    /* A non-client shadow is a compositor layer immediately
                     * below its owner. Since wins[] is bottom-to-top, higher
                     * windows and their shadows naturally occlude lower ones. */
                    DwmBlendShadow((ULONG *)g_compBits, g_W, g_H,
                                   cl, ct, cr, cb, &wins[i]);
                    DwmStatCounter(&stgB);
                    if (g_frameStats)
                        g_statShadowTicks += (ULONGLONG)(stgB.QuadPart - stgA.QuadPart);
                    DwmBlitWindowVisible((ULONG *)g_compBits, g_W, cl, ct, cr, cb,
                                         pix, (const ULONG *)g_backdropBits,
                                         backdropBase, &wins[i],
                                         HaveCover ? &Cover : NULL);
                    DwmStatCounter(&stgA);
                    if (g_frameStats)
                        g_statBlitTicks += (ULONGLONG)(stgA.QuadPart - stgB.QuadPart);

                    dxpix = DwmDxGetSurfaceSnapshot(&wins[i]);
                    if (dxpix != NULL)
                    {
                        DWM_WIN client = wins[i];
                        LONG ClipL = max(cl, wins[i].x - g_originX + wins[i].DxClip.left);
                        LONG ClipT = max(ct, wins[i].y - g_originY + wins[i].DxClip.top);
                        LONG ClipR = min(cr, wins[i].x - g_originX + wins[i].DxClip.right);
                        LONG ClipB = min(cb, wins[i].y - g_originY + wins[i].DxClip.bottom);

                        client.x += wins[i].DxClientX;
                        client.y += wins[i].DxClientY;
                        client.cx = (LONG)wins[i].DxWidth;
                        client.cy = (LONG)wins[i].DxHeight;
                        client.Stride = wins[i].DxPitch;
                        client.LayerFlags &= ~(DWM_WINDOW_FRAME_ALPHA |
                                               DWM_WINDOW_THEMED_FRAME);
                        client.CaptionState = 0;
                        if (client.BackdropRegion == DWM_BACKDROP_REGION_NONCLIENT)
                            client.BackdropType = 0;
                        if (ClipL < ClipR && ClipT < ClipB)
                        {
                            DwmBlitWindowVisible((ULONG *)g_compBits, g_W,
                                                 ClipL, ClipT, ClipR, ClipB, dxpix,
                                                 (const ULONG *)g_backdropBits,
                                                 NULL, &client,
                                                 HaveCover ? &Cover : NULL);
                        }
                    }
                }

                DwmCloseDrawSoftware((ULONG *)g_compBits, g_W,
                                     pl, pt, pr, pb, g_originX, g_originY);

                /* Never replace the last complete scan-out with a partially
                 * composed buffer. A surface can legitimately be recreated
                 * between GETFRAME and OPENSURFACE; the next idle metadata
                 * pull contains all current FRONTs and retries this frame. */
                if (!completeFrame)
                {
                    forceFull = TRUE;
                }
                else
                {
                    BOOL bltResult;
                    BOOL flushResult;

                    DwmStatCounter(&statComposeEnd);
                    DWM_PRESENT_BITMAP publication;
                    publication.Bitmap = (ULONG_PTR)g_hbmComp;
                    publication.Rect = (RECTL){pl, pt, pr, pb};
                    bltResult = g_originX == 0 && g_originY == 0 &&
                        ExtEscape(hdcScreen, DWM_ESCAPE_PRESENT_BITMAP,
                                  sizeof(publication), (LPCSTR)&publication,
                                  0, NULL) > 0;
                    if (bltResult)
                    {
                        static BOOL Reported;
                        flushResult = TRUE; /* The escape completes synchronously. */
                        if (g_frameStats && !Reported)
                        {
                            DwmDebugOutputA("DWM: cached bitmap presentation active\n");
                            Reported = TRUE;
                        }
                    }
                    else
                    {
                        bltResult = BitBlt(hdcScreen, g_originX + pl, g_originY + pt,
                                           pr - pl, pb - pt, g_hdcComp, pl, pt,
                                           SRCCOPY);
                        flushResult = GdiFlush();
                    }
                    DwmStatCounter(&statPresentEnd);
                    DwmFrameStat(
                        (ULONGLONG)(statBackdropEnd.QuadPart - statFrameStart.QuadPart),
                        (ULONGLONG)(statComposeEnd.QuadPart - statBackdropEnd.QuadPart),
                        (ULONGLONG)(statPresentEnd.QuadPart - statComposeEnd.QuadPart),
                        (ULONGLONG)((pr - pl) * (pb - pt)));
                    if (!bltResult || !flushResult)
                    {
                        ++SoftwarePresentLogCount;
                        if (SoftwarePresentLogCount <= 16 ||
                            (SoftwarePresentLogCount & 255) == 0)
                            DwmLogFmt("DWM: software present failed blt=%d flush=%d lastError=%lu",
                                      bltResult, flushResult, GetLastError());
                        forceFull = TRUE;
                    }
                    else
                    {
                        g_lastFrameQpc = (ULONGLONG)statFrameStart.QuadPart;
                        DptCount(&g_DwmPresentTrace, DPT_FRAME, (ULONGLONG)(pr - pl) * (pb - pt) * 4);
                        for (i = 0; i < hdr->Count; ++i)
                        {
                            /* Native GPU textures have no linear CPU view.
                             * A software frame cannot acknowledge their use. */
                            if (wins[i].DxPitch != 0)
                                DwmDxAcknowledgeSurface(&wins[i]);
                        }
                        NtUserCallOneParam(0, DWM_ROUTINE_PRESENTED);
                    }
                }
            }
        }

        g_frameSeq++;
        if ((g_frameSeq & 255) == 0)
            DwmSweepViews();
    }

    DwmLogFmt("DWM: compose loop exit detached=%d lastError=%lu",
              g_composeDetached, GetLastError());
    DwmBlitStopWorkers();
    if (SettingsWindow != NULL)
        DestroyWindow(SettingsWindow);
    DwmGpuComposeShutdown();
    for (g_backdropCache = g_backdropCaches;
         g_backdropCache < g_backdropCaches + ARRAYSIZE(g_backdropCaches);
         ++g_backdropCache)
    {
        DwmFreeBackdropCache();
    }
    g_backdropCache = g_backdropCaches;
    DwmDxCleanupSurfaces();
    for (ViewIndex = 0; ViewIndex < DWM_VIEW_CACHE_SIZE; ++ViewIndex)
        DwmDropView(&g_views[ViewIndex]);
    connectionStatus = NtDCompositionDestroyConnection(hConnection);
    RtlZeroMemory(&att, sizeof(att));
    att.Attach = 0;
    attachStatus = (LONG)NtUserCallOneParam((DWORD_PTR)&att, DWM_ROUTINE_ATTACH);
    CloseHandle(hWake);
    ReleaseDC(NULL, hdcScreen);
    DwmLogFmt("DWM: compose teardown complete connection=0x%08lx detach=0x%08lx lastError=%lu",
              (ULONG)connectionStatus, (ULONG)attachStatus, GetLastError());
}

DWORD WINAPI
DwmCoreCompositorThread(LPVOID Parameter)
{
    do
    {
        g_composeDetached = FALSE;
        DwmComposeLoop((HANDLE)Parameter);
    } while (g_composeDetached && WaitForSingleObject((HANDLE)Parameter, 0) != WAIT_OBJECT_0);
    DwmLogFmt("DWM: compositor thread exit detached=%d lastError=%lu",
              g_composeDetached, GetLastError());
    return 0;
}
