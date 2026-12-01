/*
 * PROJECT:     MinedowsOS Desktop Window Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Read AMAP window animations through uxtheme and publish them
 * COPYRIGHT:   Copyright 2026 MinedowsOS contributors
 */

#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>
#include <winnls.h>
#include <uxtheme.h>
#include <reactos/dwmframe.h>

#include <stdio.h>

#include "dwm3d.h"
#include "settings.h"
#include "themeanim.h"

typedef struct _AMAP_TRANSFORM_3D
{
    DWORD Type, TimingFunctionId, StartTime, DurationTime, Flags;
    float X, Y, Z, InitialX, InitialY, InitialZ, OriginX, OriginY, OriginZ;
} AMAP_TRANSFORM_3D;

typedef HRESULT (WINAPI *FN_GetThemeAnimationProperty)(HTHEME, int, int,
        TA_PROPERTY, void *, DWORD, DWORD *);
typedef HRESULT (WINAPI *FN_GetThemeAnimationTransform)(HTHEME, int, int,
        DWORD, TA_TRANSFORM *, DWORD, DWORD *);
typedef HRESULT (WINAPI *FN_GetThemeTimingFunction)(HTHEME, int,
        TA_TIMINGFUNCTION *, DWORD, DWORD *);
typedef HTHEME (WINAPI *FN_OpenThemeData)(HWND, LPCWSTR);
typedef HRESULT (WINAPI *FN_CloseThemeData)(HTHEME);

static ULONG_PTR
DwmPackAnimation(FN_GetThemeAnimationProperty GetProperty,
                 FN_GetThemeAnimationTransform GetTransform,
                 HTHEME Theme, int Storyboard, int Target)
{
    TA_TRANSFORM_CLIP Transform;
    DWORD Count = 0, cb = 0, cbTransform = 0;
    DWORD Total = 0, FadeMode = DWM_THEME_ANIM_FADE_NONE;
    DWORD Delay = 0, FadeDuration = 0;
    DWORD i;
    HRESULT hr;

    hr = GetProperty(Theme, Storyboard, Target, TAP_TRANSFORMCOUNT,
                     &Count, sizeof(Count), &cb);
    if (FAILED(hr) || Count == 0 || Count > 16)
        return 0;

    for (i = 0; i < Count; i++)
    {
        DWORD End;

        ZeroMemory(&Transform, sizeof(Transform));
        hr = GetTransform(Theme, Storyboard, Target, i,
                          (TA_TRANSFORM *)&Transform, sizeof(Transform), &cbTransform);
        if (FAILED(hr))
            continue;

        End = Transform.header.dwStartTime + Transform.header.dwDurationTime;
        if (End > Total)
            Total = End;

        if (Transform.header.eTransformType == TATT_OPACITY &&
            cbTransform >= sizeof(TA_TRANSFORM_OPACITY))
        {
            const TA_TRANSFORM_OPACITY *Opacity =
                (const TA_TRANSFORM_OPACITY *)&Transform;

            if (Opacity->rInitialOpacity >= 0.5f && Opacity->rOpacity < 0.5f)
                FadeMode = DWM_THEME_ANIM_FADE_OUT;
            else if (Opacity->rInitialOpacity < 0.5f && Opacity->rOpacity >= 0.5f)
                FadeMode = DWM_THEME_ANIM_FADE_IN;
            Delay = Transform.header.dwStartTime;
            FadeDuration = Transform.header.dwDurationTime;
        }
    }

    if (Total == 0 || Total > 255)
        return 0;
    if (Delay > 255)
        Delay = 255;
    if (FadeDuration > 255)
        FadeDuration = 255;
    return DWM_THEME_ANIM_PACK(Total, FadeMode, Delay, FadeDuration);
}

static VOID
DwmCache3D(FN_GetThemeAnimationProperty GetProperty,
           FN_GetThemeAnimationTransform GetTransform,
           FN_GetThemeTimingFunction GetTimingFunction,
           HTHEME Theme, DWORD Slot, int Storyboard, int Target)
{
    DWM3D_ANIMATION Animation;
    DWORD Count = 0, cb = 0, Total = 0;
    DWORD Index;
    HRESULT hr;

    ZeroMemory(&Animation, sizeof(Animation));
    Animation.Perspective = 1000.0f;

    hr = GetProperty(Theme, Storyboard, Target, TAP_TRANSFORMCOUNT,
                     &Count, sizeof(Count), &cb);
    if (FAILED(hr) || Count == 0 || Count > DWM3D_MAX_TRANSFORMS)
    {
        Dwm3dCacheAnimation(Slot, &Animation);
        return;
    }

    for (Index = 0; Index < Count; ++Index)
    {
        AMAP_TRANSFORM_3D Raw;
        DWORD End;

        ZeroMemory(&Raw, sizeof(Raw));
        cb = 0;
        hr = GetTransform(Theme, Storyboard, Target, Index,
                          (TA_TRANSFORM *)&Raw, sizeof(Raw), &cb);
        if (FAILED(hr))
            continue;

        End = Raw.StartTime + Raw.DurationTime;
        if (End > Total)
            Total = End;

        if (cb < sizeof(Raw) || (Raw.Type != 258 && Raw.Type != 259 && Raw.Type != 260))
            continue;

        {
            DWM3D_TRANSFORM *T = &Animation.Transforms[Animation.Count++];
            T->Type = Raw.Type;
            T->TimingFunctionId = Raw.TimingFunctionId;
            T->StartTime = Raw.StartTime;
            T->DurationTime = Raw.DurationTime;
            T->Flags = Raw.Flags;
            T->X = Raw.X; T->Y = Raw.Y; T->Z = Raw.Z;
            T->InitialX = Raw.InitialX;
            T->InitialY = Raw.InitialY;
            T->InitialZ = Raw.InitialZ;
            T->OriginX = Raw.OriginX;
            T->OriginY = Raw.OriginY;
            T->OriginZ = Raw.OriginZ;
        }

        if (Animation.Curve[0] == 0 && Animation.Curve[1] == 0 &&
            Animation.Curve[2] == 0 && Animation.Curve[3] == 0)
        {
            TA_CUBIC_BEZIER Bezier;
            DWORD cbBezier = 0;

            ZeroMemory(&Bezier, sizeof(Bezier));
            hr = GetTimingFunction(Theme, Raw.TimingFunctionId,
                                   (TA_TIMINGFUNCTION *)&Bezier, sizeof(Bezier), &cbBezier);
            if (SUCCEEDED(hr) && cbBezier >= sizeof(Bezier) &&
                Bezier.header.eTimingFunctionType == TTFT_CUBIC_BEZIER)
            {
                Animation.Curve[0] = (UCHAR)(Bezier.rX0 * 255.0f);
                Animation.Curve[1] = (UCHAR)(Bezier.rY0 * 255.0f);
                Animation.Curve[2] = (UCHAR)(Bezier.rX1 * 255.0f);
                Animation.Curve[3] = (UCHAR)(Bezier.rY1 * 255.0f);
            }
        }
    }
    Animation.TotalDuration = Total;
    Dwm3dCacheAnimation(Slot, &Animation);
}

static ULONG_PTR
DwmPackCurve(FN_GetThemeAnimationTransform GetTransform,
             FN_GetThemeTimingFunction GetTimingFunction,
             HTHEME Theme, int Storyboard)
{
    TA_TRANSFORM Transform;
    TA_CUBIC_BEZIER Bezier;
    DWORD cb = 0, cbBezier = 0;
    HRESULT hr;

    ZeroMemory(&Transform, sizeof(Transform));
    hr = GetTransform(Theme, Storyboard, 1, 0, &Transform, sizeof(Transform), &cb);
    if (FAILED(hr) || cb < sizeof(TA_TRANSFORM))
        return 0;

    ZeroMemory(&Bezier, sizeof(Bezier));
    hr = GetTimingFunction(Theme, Transform.dwTimingFunctionId,
                           (TA_TIMINGFUNCTION *)&Bezier, sizeof(Bezier), &cbBezier);
    if (FAILED(hr) || cbBezier < sizeof(Bezier) ||
        Bezier.header.eTimingFunctionType != TTFT_CUBIC_BEZIER)
        return 0;

    if (Bezier.rX0 < 0.0f) Bezier.rX0 = 0.0f;
    if (Bezier.rX0 > 1.0f) Bezier.rX0 = 1.0f;
    if (Bezier.rY0 < 0.0f) Bezier.rY0 = 0.0f;
    if (Bezier.rY0 > 1.0f) Bezier.rY0 = 1.0f;
    if (Bezier.rX1 < 0.0f) Bezier.rX1 = 0.0f;
    if (Bezier.rX1 > 1.0f) Bezier.rX1 = 1.0f;
    if (Bezier.rY1 < 0.0f) Bezier.rY1 = 0.0f;
    if (Bezier.rY1 > 1.0f) Bezier.rY1 = 1.0f;

    return DWM_THEME_ANIM_CURVE_PACK((DWORD)(Bezier.rX0 * 255.0f),
                                     (DWORD)(Bezier.rY0 * 255.0f),
                                     (DWORD)(Bezier.rX1 * 255.0f),
                                     (DWORD)(Bezier.rY1 * 255.0f));
}

static VOID
DwmClear3DCache(VOID)
{
    DWM3D_ANIMATION Empty;
    DWORD Index;

    ZeroMemory(&Empty, sizeof(Empty));
    Empty.Perspective = 1000.0f;
    for (Index = 0; Index < 6; ++Index)
        Dwm3dCacheAnimation(Index, &Empty);
}

static VOID
DwmClearAnimationProperties(HWND Desktop)
{
    RemovePropW(Desktop, DWM_PROP_THEME_ANIM_MIN);
    RemovePropW(Desktop, DWM_PROP_THEME_ANIM_RESTORE);
    RemovePropW(Desktop, DWM_PROP_THEME_ANIM_MOVE);
    RemovePropW(Desktop, DWM_PROP_THEME_ANIM_RESTORE_MAX);
    RemovePropW(Desktop, DWM_PROP_THEME_ANIM_OPEN);
    RemovePropW(Desktop, DWM_PROP_THEME_ANIM_CLOSE);
    RemovePropW(Desktop, DWM_PROP_THEME_ANIM_CURVE);
}

VOID
DwmApplyThemeAnimation(VOID)
{
    HMODULE Module;
    FN_GetThemeAnimationProperty GetProperty;
    FN_GetThemeAnimationTransform GetTransform;
    FN_GetThemeTimingFunction GetTimingFunction;
    FN_OpenThemeData OpenThemeData;
    FN_CloseThemeData CloseThemeData;
    HTHEME Theme;
    HWND Desktop = GetDesktopWindow();
    ULONG_PTR Min = 0, Restore = 0, Move = 0, RestoreMax = 0;
    ULONG_PTR Open = 0, Close = 0, Curve = 0;
    char Text[160];

    if (Desktop == NULL)
        return;

    DwmClear3DCache();
    Module = LoadLibraryW(L"uxtheme.dll");
    if (Module == NULL)
    {
        DwmClearAnimationProperties(Desktop);
        return;
    }

    GetProperty = (FN_GetThemeAnimationProperty)GetProcAddress(Module, "GetThemeAnimationProperty");
    GetTransform = (FN_GetThemeAnimationTransform)GetProcAddress(Module, "GetThemeAnimationTransform");
    GetTimingFunction = (FN_GetThemeTimingFunction)GetProcAddress(Module, "GetThemeTimingFunction");
    OpenThemeData = (FN_OpenThemeData)GetProcAddress(Module, "OpenThemeData");
    CloseThemeData = (FN_CloseThemeData)GetProcAddress(Module, "CloseThemeData");
    if (!GetProperty || !GetTransform || !GetTimingFunction || !OpenThemeData || !CloseThemeData)
    {
        DwmClearAnimationProperties(Desktop);
        goto done;
    }

    Theme = OpenThemeData(NULL, L"Window");
    if (Theme == NULL)
    {
        DwmClearAnimationProperties(Desktop);
        goto done;
    }

    Min = DwmPackAnimation(GetProperty, GetTransform, Theme, 51, 1);
    if (Min != 0)
        SetPropW(Desktop, DWM_PROP_THEME_ANIM_MIN, (HANDLE)Min);
    else
        RemovePropW(Desktop, DWM_PROP_THEME_ANIM_MIN);

    Restore = DwmPackAnimation(GetProperty, GetTransform, Theme, 53, 1);
    if (Restore != 0)
        SetPropW(Desktop, DWM_PROP_THEME_ANIM_RESTORE, (HANDLE)Restore);
    else
        RemovePropW(Desktop, DWM_PROP_THEME_ANIM_RESTORE);

    Move = DwmPackAnimation(GetProperty, GetTransform, Theme, 52, 1);
    if (Move != 0)
        SetPropW(Desktop, DWM_PROP_THEME_ANIM_MOVE, (HANDLE)Move);
    else
        RemovePropW(Desktop, DWM_PROP_THEME_ANIM_MOVE);

    RestoreMax = DwmPackAnimation(GetProperty, GetTransform, Theme, 54, 3);
    if (RestoreMax != 0)
        SetPropW(Desktop, DWM_PROP_THEME_ANIM_RESTORE_MAX, (HANDLE)RestoreMax);
    else
        RemovePropW(Desktop, DWM_PROP_THEME_ANIM_RESTORE_MAX);

    DwmCache3D(GetProperty, GetTransform, GetTimingFunction, Theme, 0, 51, 1);
    DwmCache3D(GetProperty, GetTransform, GetTimingFunction, Theme, 1, 53, 1);
    DwmCache3D(GetProperty, GetTransform, GetTimingFunction, Theme, 2, 52, 1);
    DwmCache3D(GetProperty, GetTransform, GetTimingFunction, Theme, 3, 54, 3);

    {
        ANIMATIONINFO ai;
        ai.cbSize = sizeof(ai);
        SystemParametersInfoW(SPI_GETANIMATIONINFO, sizeof(ai), &ai, 0);
        if (ai.iMinAnimate != 1)
        {
            RemovePropW(Desktop, DWM_PROP_THEME_ANIM_OPEN);
            RemovePropW(Desktop, DWM_PROP_THEME_ANIM_CLOSE);
        }
        else
        {
            Open = DwmPackAnimation(GetProperty, GetTransform, Theme, 49, 1);
            if (Open != 0)
                SetPropW(Desktop, DWM_PROP_THEME_ANIM_OPEN, (HANDLE)Open);
            else
                RemovePropW(Desktop, DWM_PROP_THEME_ANIM_OPEN);

            Close = DwmPackAnimation(GetProperty, GetTransform, Theme, 50, 1);
            if (Close != 0)
                SetPropW(Desktop, DWM_PROP_THEME_ANIM_CLOSE, (HANDLE)Close);
            else
                RemovePropW(Desktop, DWM_PROP_THEME_ANIM_CLOSE);
        }
    }

    DwmCache3D(GetProperty, GetTransform, GetTimingFunction, Theme, 4, 49, 1);
    DwmCache3D(GetProperty, GetTransform, GetTimingFunction, Theme, 5, 50, 1);

    Curve = DwmPackCurve(GetTransform, GetTimingFunction, Theme, 51);
    if (Curve != 0)
        SetPropW(Desktop, DWM_PROP_THEME_ANIM_CURVE, (HANDLE)Curve);
    else
        RemovePropW(Desktop, DWM_PROP_THEME_ANIM_CURVE);

    snprintf(Text, sizeof(Text),
             "DWM: theme animations min=%08lx restore=%08lx move=%08lx restoremax=%08lx open=%08lx close=%08lx curve=%08lx\n",
             (unsigned long)Min, (unsigned long)Restore, (unsigned long)Move,
             (unsigned long)RestoreMax, (unsigned long)Open, (unsigned long)Close,
             (unsigned long)Curve);
    DwmDebugOutputA(Text);

    CloseThemeData(Theme);

done:
    FreeLibrary(Module);
}
