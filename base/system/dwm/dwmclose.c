/*
 * PROJECT:     MinedowsOS Desktop Window Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Fade-out layers for windows removed from the frame
 * COPYRIGHT:   Copyright 2026 MinedowsOS contributors
 */

#include <windef.h>
#include <winbase.h>
#include <winuser.h>
#include <stdio.h>

#include <reactos/dwmframe.h>

#include "dwm3d.h"
#include "dwmclose.h"
#include "settings.h"

#ifndef min
#define min(a, b) (((a) < (b)) ? (a) : (b))
#endif
#ifndef max
#define max(a, b) (((a) > (b)) ? (a) : (b))
#endif

#define DWM_CLOSE_MAX_LAYERS 16
#define DWM_CLOSE_MAX_WINDOWS 256

typedef struct _DWM_CLOSE_LAYER
{
    BOOL Valid;
    ULONG SurfaceId, Generation;
    LONG x, y, cx, cy, Stride;
    ULONG LayerFlags;
    ULONGLONG Started;
    DWORD Duration, Delay, FadeDuration;
    UCHAR FadeMode;
    UCHAR Curve[4];
    BYTE *Pixels;
} DWM_CLOSE_LAYER, *PDWM_CLOSE_LAYER;


static DWM_CLOSE_LAYER g_Layers[DWM_CLOSE_MAX_LAYERS];
#define DWM_CLOSE_HISTORY_SIZE 64
static DWM_WIN g_History[DWM_CLOSE_HISTORY_SIZE];
static DWORD g_HistoryCount;
static DWORD g_HistoryHead;
static DWORD g_LastFrameSeq = MAXDWORD;

extern const BYTE *DwmGetSurfaceView(const DWM_WIN *Window);
extern VOID DwmBlitScaled(ULONG *comp, LONG scrW,
                          LONG clipL, LONG clipT, LONG clipR, LONG clipB,
                          const BYTE *src, LONG srcCx, LONG srcCy, ULONG srcStride,
                          LONG dstX, LONG dstY, LONG dstCx, LONG dstCy, ULONG alpha,
                          const DWM_WIN *material, const ULONG *backdropBase,
                          ULONG cornerRadius);

static VOID
ReleaseLayer(PDWM_CLOSE_LAYER Layer)
{
    if (Layer->Pixels != NULL)
    {
        HeapFree(GetProcessHeap(), 0, Layer->Pixels);
        Layer->Pixels = NULL;
    }
    Layer->Valid = FALSE;
}

static ULONG
ReadCloseProperty(ULONGLONG Now)
{
    HWND Desktop = GetDesktopWindow();
    ULONG_PTR Packed, CurveValue;
    DWORD Duration, Delay, FadeDuration;

    if (Desktop == NULL)
        return 0;
    Packed = (ULONG_PTR)GetPropW(Desktop, DWM_PROP_THEME_ANIM_CLOSE);
    if (Packed == 0)
        return 0;
    Duration = (DWORD)(Packed & 0xFF);
    Delay = (DWORD)((Packed >> 16) & 0xFF);
    FadeDuration = (DWORD)((Packed >> 24) & 0xFF);
    if (Duration == 0)
        return 0;
    (void)Now;
    (void)CurveValue;
    return (Duration << 16) | (Delay << 8) | min(FadeDuration, 255u);
}

BOOL
DwmCloseTrackFrame(const DWM_WIN *Windows, DWORD Count, DWORD FrameSeq,
                   ULONG CloseSurfaceId, ULONG CloseGeneration)
{
    BOOL Changed = FALSE;
    HWND Desktop = GetDesktopWindow();
    static LPCWSTR CloseProps[4] = {
        DWM_PROP_CLOSE_INFO0, DWM_PROP_CLOSE_INFO1,
        DWM_PROP_CLOSE_INFO2, DWM_PROP_CLOSE_INFO3
    };
    ULONG_PTR CurveValue, CloseInfo[4] = {0, 0, 0, 0};
    DWORD Index, Slot, Prop;
    DWORD Info;
    ULONGLONG Now = GetTickCount64();
    static ULONG LastNoticeState = 0xFFFFFFFFu;
    static BOOL FirstCall = TRUE;
    if (Count > 0)
    {
        ULONG State = Windows[0].CloseNoticeState;

        if (FirstCall || State != LastNoticeState)
        {
            DwmCloseLog("DWM CLOSE kernel destroy=%u found=%u attempts=%u",
                        (unsigned)(State & 0xFFFFu), (unsigned)((State >> 16) & 0xFFFFu),
                        (unsigned)((State >> 24) & 0x0Fu));
            FirstCall = FALSE;
            LastNoticeState = State;
        }
    }
    if (Count > 0)
        DwmCloseLog("DWM CLOSE enter seq=%u count=%u state=%08lx",
                    (unsigned)FrameSeq, (unsigned)Count,
                    (unsigned)Windows[0].CloseNoticeState);
    if (Count > DWM_CLOSE_MAX_WINDOWS)
        Count = DWM_CLOSE_MAX_WINDOWS;
    if (FrameSeq == g_LastFrameSeq)
        return FALSE;
    g_LastFrameSeq = FrameSeq;

    if (CloseSurfaceId != 0)
    {
        CloseInfo[0] = CloseSurfaceId | ((ULONG_PTR)CloseGeneration << 16);
        DwmCloseLog("DWM CLOSE notice surf=%u gen=%u", CloseSurfaceId, CloseGeneration);
    }

    Info = ReadCloseProperty(Now);
    {
        static DWORD PollTick;

        if ((PollTick++ & 63) == 0)
            DwmCloseLog("DWM CLOSE poll seq=%u slots=%08lx,%08lx,%08lx,%08lx info=%08lx hist=%u",
                        (unsigned)FrameSeq, (unsigned long)CloseInfo[0],
                        (unsigned long)CloseInfo[1], (unsigned long)CloseInfo[2],
                        (unsigned long)CloseInfo[3], (unsigned long)Info,
                        (unsigned)g_HistoryCount);
    }
    if (Info == 0)
    {
        for (Index = 0; Index < DWM_CLOSE_MAX_LAYERS; ++Index)
        {
            if (!g_Layers[Index].Valid)
                continue;
            ReleaseLayer(&g_Layers[Index]);
            Changed = TRUE;
        }
    }
    else
    {
        for (Index = 0; Index < DWM_CLOSE_MAX_LAYERS; ++Index)
        {
            PDWM_CLOSE_LAYER Layer = &g_Layers[Index];
            DWORD Duration = (Info >> 16) & 0xFF;
            DWORD Delay = (Info >> 8) & 0xFF;
            DWORD FadeDuration = Info & 0xFF;
            DWORD Total = max(Duration, Delay + FadeDuration);

            if (!Layer->Valid)
                continue;
            if (Now - Layer->Started > (ULONGLONG)Total + 60ULL)
            {
                DwmCloseLog("DWM CLOSE layer expired surf=%u gen=%u total=%u",
                            (unsigned)Layer->SurfaceId,
                            (unsigned)Layer->Generation, (unsigned)Total);
                ReleaseLayer(Layer);
                Changed = TRUE;
            }
        }

        if (Desktop != NULL)
            CurveValue = (ULONG_PTR)GetPropW(Desktop, DWM_PROP_THEME_ANIM_CURVE);
        else
            CurveValue = 0;

        for (Prop = 0; Prop < 4; ++Prop)
        {
            ULONG Surface = (ULONG)(CloseInfo[Prop] & 0xFFFFu);
            ULONG Generation = (ULONG)((CloseInfo[Prop] >> 16) & 0xFFFFu);
            const DWM_WIN *Old = NULL;
            DWM_WIN View;
            const BYTE *Pixels;

            if (CloseInfo[Prop] == 0)
                continue;
            for (Index = 0; Index < g_HistoryCount; ++Index)
            {
                if (g_History[Index].SurfaceId == Surface &&
                    g_History[Index].Generation == Generation)
                {
                    Old = &g_History[Index];
                    break;
                }
            }
            if (Old == NULL && Generation == 0)
            {
                /* Some windows are destroyed before their first front
                 * surface generation is published. Fall back to the most
                 * recent remembered entry for that surface id. */
                for (Index = 0; Index < g_HistoryCount; ++Index)
                {
                    if (g_History[Index].SurfaceId == Surface)
                    {
                        Old = &g_History[Index];
                        break;
                    }
                }
            }
            if (Old == NULL)
            {
                DwmCloseLog("DWM CLOSE no history surf=%u gen=%u",
                            (unsigned)Surface, (unsigned)Generation);
                continue;
            }
            if (Old->cx <= 0 || Old->cy <= 0 || Old->SurfaceId == 0)
            {
                DwmCloseLog("DWM CLOSE bad history rect surf=%u gen=%u %ld,%ld,%ldx%ld",
                            (unsigned)Surface, (unsigned)Generation,
                            Old->x, Old->y, Old->cx, Old->cy);
                continue;
            }
            ZeroMemory(&View, sizeof(View));
            View.SurfaceId = Old->SurfaceId;
            View.Generation = Old->Generation;
            Pixels = DwmGetSurfaceView(&View);
            if (Pixels == NULL)
            {
                DwmCloseLog("DWM CLOSE no view surf=%u gen=%u",
                            (unsigned)Surface, (unsigned)Generation);
                continue;
            }

            for (Slot = 0; Slot < DWM_CLOSE_MAX_LAYERS && g_Layers[Slot].Valid; ++Slot)
                ;
            if (Slot == DWM_CLOSE_MAX_LAYERS)
            {
                DwmCloseLog("DWM CLOSE no free layer slot");
                continue;
            }
            {
                PDWM_CLOSE_LAYER Layer = &g_Layers[Slot];

                Layer->Valid = TRUE;
                Layer->SurfaceId = Old->SurfaceId;
                Layer->Generation = Old->Generation;
                Layer->x = Old->x;
                Layer->y = Old->y;
                Layer->cx = Old->cx;
                Layer->cy = Old->cy;
                Layer->Stride = Old->Stride;
                Layer->LayerFlags = Old->LayerFlags;
                Layer->Started = Now;
                Layer->Duration = (Info >> 16) & 0xFF;
                Layer->Delay = (Info >> 8) & 0xFF;
                Layer->FadeDuration = Info & 0xFF;
                Layer->FadeMode = (UCHAR)((ULONG_PTR)GetPropW(Desktop, DWM_PROP_THEME_ANIM_CLOSE) >> 8);
                Layer->Curve[0] = (UCHAR)(CurveValue & 0xFF);
                Layer->Curve[1] = (UCHAR)((CurveValue >> 8) & 0xFF);
                Layer->Curve[2] = (UCHAR)((CurveValue >> 16) & 0xFF);
                Layer->Curve[3] = (UCHAR)((CurveValue >> 24) & 0xFF);
                {
                    LONG SourceStride = Old->Stride > 0 ? Old->Stride : Old->cx * 4;
                    LONG RowBytes = Old->cx * 4;
                    SIZE_T Bytes = (SIZE_T)RowBytes * (SIZE_T)Old->cy;
                    BYTE *Copy = (BYTE *)HeapAlloc(GetProcessHeap(), 0, Bytes);
                    LONG Row;

                    if (Copy != NULL)
                    {
                        for (Row = 0; Row < Old->cy; ++Row)
                            CopyMemory(Copy + Row * RowBytes,
                                       Pixels + Row * SourceStride, RowBytes);
                        Layer->Pixels = Copy;
                        Layer->Stride = RowBytes;
                    }
                }
                if (Layer->Pixels == NULL)
                {
                    DwmCloseLog("DWM CLOSE pixel copy failed surf=%u gen=%u %ldx%ld stride=%ld",
                                (unsigned)Surface, (unsigned)Generation,
                                Old->cx, Old->cy, Old->Stride);
                    ReleaseLayer(Layer);
                    continue;
                }
                DwmCloseLog("DWM CLOSE layer created slot=%u surf=%u gen=%u rect=%ld,%ld,%ldx%ld duration=%u fade=%u/%u mode=%u",
                            (unsigned)Slot, (unsigned)Layer->SurfaceId,
                            (unsigned)Layer->Generation, Layer->x, Layer->y,
                            Layer->cx, Layer->cy, (unsigned)Layer->Duration,
                            (unsigned)Layer->Delay, (unsigned)Layer->FadeDuration,
                            (unsigned)Layer->FadeMode);
            }
            if (Desktop != NULL)
                RemovePropW(Desktop, CloseProps[Prop]);
            CloseInfo[Prop] = 0;
            Changed = TRUE;
        }
    }

    /* Close notices are consumed once. Leaving an unmatched slot around
     * could create a layer later when a window with a similar id appears. */
    if (Desktop != NULL)
    {
        for (Prop = 0; Prop < 4; ++Prop)
            RemovePropW(Desktop, CloseProps[Prop]);
    }

    /* Retain a rolling window of windows we have seen, so a window that
     * appeared and vanished within a single frame interval still has a
     * remembered rectangle. */
    for (Index = 0; Index < Count && Index < DWM_CLOSE_MAX_WINDOWS; ++Index)
    {
        DWORD HistoryIndex;
        BOOL Found = FALSE;

        for (HistoryIndex = 0; HistoryIndex < g_HistoryCount; ++HistoryIndex)
        {
            if (g_History[HistoryIndex].SurfaceId == Windows[Index].SurfaceId &&
                g_History[HistoryIndex].Generation == Windows[Index].Generation)
            {
                g_History[HistoryIndex] = Windows[Index];
                Found = TRUE;
                break;
            }
        }
        if (Found)
            continue;
        g_History[g_HistoryHead] = Windows[Index];
        g_HistoryHead = (g_HistoryHead + 1) % DWM_CLOSE_HISTORY_SIZE;
        if (g_HistoryCount < DWM_CLOSE_HISTORY_SIZE)
            g_HistoryCount++;
    }
    return Changed;
}

BOOL
DwmCloseActive(VOID)
{
    DWORD Index;

    for (Index = 0; Index < DWM_CLOSE_MAX_LAYERS; ++Index)
        if (g_Layers[Index].Valid)
            return TRUE;
    return FALSE;
}

VOID
DwmCloseDrawSoftware(ULONG *Comp, LONG ScrW,
                     LONG ClipL, LONG ClipT, LONG ClipR, LONG ClipB,
                     LONG OriginX, LONG OriginY)
{
    ULONGLONG Now = GetTickCount64();
    DWORD Index;
    static DWORD EntryTick;

    if ((EntryTick++ & 7) == 0)
        DwmCloseLog("DWM CLOSE draw entry layers=%u",
                    (unsigned)DwmCloseActive());
    for (Index = 0; Index < DWM_CLOSE_MAX_LAYERS; ++Index)
    {
        PDWM_CLOSE_LAYER Layer = &g_Layers[Index];
        ULONG Alpha = 0;
        DWORD Elapsed;
        DWM_WIN Ghost;

        if (!Layer->Valid)
            continue;
        Elapsed = (DWORD)(Now - Layer->Started);
        if (Elapsed > Layer->Delay && Layer->FadeDuration != 0 &&
            Elapsed < Layer->Delay + Layer->FadeDuration)
        {
            float Progress = (float)(Elapsed - Layer->Delay) / (float)Layer->FadeDuration;

            Progress = Dwm3dThemeEase(Layer->Curve, Progress);
            Alpha = (ULONG)(255.0f * Progress);
            if (Layer->FadeMode == DWM_THEME_ANIM_FADE_OUT)
                Alpha = 255 - Alpha;
        }
        else if (Elapsed <= Layer->Delay)
        {
            Alpha = Layer->FadeMode == DWM_THEME_ANIM_FADE_OUT ? 255 : 0;
        }
        else
        {
            Alpha = Layer->FadeMode == DWM_THEME_ANIM_FADE_OUT ? 0 : 255;
        }
        DwmCloseLog("DWM CLOSE draw surf=%u elapsed=%u alpha=%u pixels=%p clip=%ld,%ld,%ldx%ld",
                    (unsigned)Layer->SurfaceId, (unsigned)Elapsed,
                    (unsigned)Alpha, Layer->Pixels,
                    ClipL, ClipT, ClipR, ClipB);
        if (Alpha == 0 || Layer->Pixels == NULL)
            continue;

        ZeroMemory(&Ghost, sizeof(Ghost));
        Ghost.SurfaceId = Layer->SurfaceId;
        Ghost.Generation = Layer->Generation;
        Ghost.x = Layer->x;
        Ghost.y = Layer->y;
        Ghost.cx = Layer->cx;
        Ghost.cy = Layer->cy;
        Ghost.Stride = Layer->Stride;
        Ghost.LayerFlags = DWM_LWA_ALPHA;
        Ghost.Alpha = Alpha;
        DwmBlitScaled(Comp, ScrW, ClipL, ClipT, ClipR, ClipB,
                      Layer->Pixels, Layer->cx, Layer->cy, Layer->Stride,
                      Layer->x - OriginX, Layer->y - OriginY,
                      Layer->cx, Layer->cy, Alpha, &Ghost, NULL, 0);
    }
}
