/*
 * PROJECT:     MinedowsOS Desktop Window Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Theme-driven 3D window transforms for the compositor
 * COPYRIGHT:   Copyright 2026 MinedowsOS contributors
 */

#pragma once

#include <windef.h>
#include <reactos/dwmframe.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DWM3D_MAX_TRANSFORMS 8

typedef struct _DWM3D_TRANSFORM
{
    DWORD Type;
    DWORD TimingFunctionId;
    DWORD StartTime;
    DWORD DurationTime;
    DWORD Flags;
    float X, Y, Z;
    float InitialX, InitialY, InitialZ;
    float OriginX, OriginY, OriginZ;
} DWM3D_TRANSFORM, *PDWM3D_TRANSFORM;

typedef struct _DWM3D_ANIMATION
{
    DWORD Count;
    DWORD TotalDuration;
    float Perspective;
    UCHAR Curve[4];
    DWM3D_TRANSFORM Transforms[DWM3D_MAX_TRANSFORMS];
} DWM3D_ANIMATION, *PDWM3D_ANIMATION;

VOID Dwm3dCacheAnimation(DWORD Slot, const DWM3D_ANIMATION *Animation);
VOID Dwm3dUpdateFrames(const DWM_WIN *Windows, DWORD Count);
BOOL Dwm3dGetMatrix(DWORD Index, FLOAT Matrix[4][4]);
BOOL Dwm3dBounds(DWORD Index, const DWM_WIN *Window, RECT *Bounds);
BOOL WINAPI DwmToggleFlip3D(VOID);
BOOL Dwm3dIsFlip3D(VOID);
BOOL Dwm3dFlipChanged(VOID);
VOID Dwm3dBeginFlipFrame(DWORD Count);
VOID Dwm3dEndFlipFrame(VOID);
VOID Dwm3dCarouselRect(DWORD Index, DWORD Count, LONG Width, LONG Height, RECT *Rect);
float Dwm3dThemeEase(const UCHAR Curve[4], float Progress);

#ifdef __cplusplus
}
#endif
