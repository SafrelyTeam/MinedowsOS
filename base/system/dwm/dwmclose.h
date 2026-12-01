/*
 * PROJECT:     MinedowsOS Desktop Window Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Fade-out layers for windows removed from the frame
 * COPYRIGHT:   Copyright 2026 MinedowsOS contributors
 */

#pragma once

#include <windef.h>
#include <reactos/dwmframe.h>

#ifdef __cplusplus
extern "C" {
#endif

VOID DwmCloseLog(const char *Format, ...);
BOOL DwmCloseTrackFrame(const DWM_WIN *Windows, DWORD Count, DWORD FrameSeq,
                        ULONG CloseSurfaceId, ULONG CloseGeneration);
BOOL DwmCloseActive(VOID);
VOID DwmCloseDrawSoftware(ULONG *Comp, LONG ScrW,
                          LONG ClipL, LONG ClipT, LONG ClipR, LONG ClipB,
                          LONG OriginX, LONG OriginY);

#ifdef __cplusplus
}
#endif
