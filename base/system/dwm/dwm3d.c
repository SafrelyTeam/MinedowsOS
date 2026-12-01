/*
 * PROJECT:     MinedowsOS Desktop Window Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Theme-driven 3D window transforms for the compositor
 * COPYRIGHT:   Copyright 2026 MinedowsOS contributors
 */

#include <windef.h>
#include <winbase.h>
#include <winuser.h>
#include <math.h>

#include "dwm3d.h"

#define DWM3D_TRANSLATE 258
#define DWM3D_SCALE     259
#define DWM3D_ROTATE    260
#define DWM3D_TARGET_USER 0x1
#define DWM3D_HAS_INITIAL 0x2

#define DWM3D_SLOT_MIN         0
#define DWM3D_SLOT_RESTORE     1
#define DWM3D_SLOT_MOVE        2
#define DWM3D_SLOT_RESTORE_MAX 3
#define DWM3D_SLOT_OPEN        4
#define DWM3D_SLOT_CLOSE       5
#define DWM3D_SLOT_COUNT       6

#define DWM3D_MAX_WINDOWS 256

static DWM3D_ANIMATION g_Animations[DWM3D_SLOT_COUNT];
static FLOAT g_Matrices[DWM3D_MAX_WINDOWS][4][4];
static BOOL g_Valid[DWM3D_MAX_WINDOWS];
static DWORD g_PrevFlags[DWM3D_MAX_WINDOWS];
static ULONGLONG g_Started[DWM3D_MAX_WINDOWS];
static DWORD g_ActiveSlot[DWM3D_MAX_WINDOWS];
static BOOL g_Flip3D;
static BOOL g_FlipChanged;
static DWORD g_FlipCount;

VOID
Dwm3dCacheAnimation(DWORD Slot, const DWM3D_ANIMATION *Animation)
{
    if (Slot >= DWM3D_SLOT_COUNT)
        return;
    g_Animations[Slot] = *Animation;
}

static VOID
MatIdentity(FLOAT M[4][4])
{
    ULONG Row, Column;

    for (Row = 0; Row < 4; ++Row)
        for (Column = 0; Column < 4; ++Column)
            M[Row][Column] = Row == Column ? 1.0f : 0.0f;
}

static VOID
MatPrepend(FLOAT M[4][4], const FLOAT X[4][4])
{
    FLOAT Result[4][4];
    ULONG Row, Column, Index;

    for (Row = 0; Row < 4; ++Row)
    {
        for (Column = 0; Column < 4; ++Column)
        {
            FLOAT Value = 0;
            for (Index = 0; Index < 4; ++Index)
                Value += X[Row][Index] * M[Index][Column];
            Result[Row][Column] = Value;
        }
    }
    for (Row = 0; Row < 4; ++Row)
        for (Column = 0; Column < 4; ++Column)
            M[Row][Column] = Result[Row][Column];
}

static VOID
MatTranslate(FLOAT M[4][4], float X, float Y, float Z)
{
    FLOAT T[4][4];

    MatIdentity(T);
    T[0][3] = X;
    T[1][3] = Y;
    T[2][3] = Z;
    MatPrepend(M, T);
}

static VOID
MatScale(FLOAT M[4][4], float X, float Y, float Z, float Ox, float Oy, float Oz)
{
    FLOAT S[4][4], O[4][4], R[4][4];

    MatIdentity(R);
    MatIdentity(O);
    O[0][3] = -Ox; O[1][3] = -Oy; O[2][3] = -Oz;
    MatPrepend(R, O);
    MatIdentity(S);
    S[0][0] = X;
    S[1][1] = Y;
    S[2][2] = Z;
    MatPrepend(R, S);
    O[0][3] = Ox; O[1][3] = Oy; O[2][3] = Oz;
    MatPrepend(R, O);
    MatPrepend(M, R);
}

static VOID
MatRotate(FLOAT M[4][4], float Ax, float Ay, float Az,
          float Ox, float Oy, float Oz)
{
    FLOAT R[4][4], O[4][4], X[4][4], Y[4][4], Z[4][4];
    FLOAT Cx = (FLOAT)cos(Ax), Sx = (FLOAT)sin(Ax);
    FLOAT Cy = (FLOAT)cos(Ay), Sy = (FLOAT)sin(Ay);
    FLOAT Cz = (FLOAT)cos(Az), Sz = (FLOAT)sin(Az);

    MatIdentity(R);
    MatIdentity(O);
    O[0][3] = -Ox; O[1][3] = -Oy; O[2][3] = -Oz;
    MatPrepend(R, O);

    MatIdentity(X);
    X[1][1] = Cx; X[1][2] = -Sx;
    X[2][1] = Sx; X[2][2] = Cx;
    MatPrepend(R, X);

    MatIdentity(Y);
    Y[0][0] = Cy; Y[0][2] = Sy;
    Y[2][0] = -Sy; Y[2][2] = Cy;
    MatPrepend(R, Y);

    MatIdentity(Z);
    Z[0][0] = Cz; Z[0][1] = -Sz;
    Z[1][0] = Sz; Z[1][1] = Cz;
    MatPrepend(R, Z);

    O[0][3] = Ox; O[1][3] = Oy; O[2][3] = Oz;
    MatPrepend(R, O);
    MatPrepend(M, R);
}

static float
BezierPoint(float Control1, float Control2, float Time)
{
    float U = Time, V = 1.0f - Time;
    return 3.0f * V * V * U * Control1 +
           3.0f * V * U * U * Control2 +
           U * U * U;
}

float
Dwm3dThemeEase(const UCHAR Curve[4], float Progress)
{
    float Low = 0.0f, High = 1.0f, Middle;
    ULONG Index;

    for (Index = 0; Index < 16; ++Index)
    {
        Middle = (Low + High) / 2.0f;
        if (BezierPoint((float)Curve[0] / 255.0f, (float)Curve[2] / 255.0f, Middle) <= Progress)
            Low = Middle;
        else
            High = Middle;
    }
    return BezierPoint((float)Curve[1] / 255.0f, (float)Curve[3] / 255.0f, Low);
}

static float
TransformProgress(const DWM3D_TRANSFORM *Transform,
                  const DWM3D_ANIMATION *Animation, ULONGLONG ElapsedMs)
{
    ULONG Start = Transform->StartTime, Duration = Transform->DurationTime;
    float t;

    if (Duration == 0)
        return ElapsedMs >= Start ? 1.0f : 0.0f;
    if (ElapsedMs <= Start)
        return 0.0f;
    if (ElapsedMs >= Start + Duration)
        return 1.0f;
    t = (float)(ElapsedMs - Start) / (float)Duration;
    return Dwm3dThemeEase(Animation->Curve, t);
}

static float
Mix(float From, float To, float Progress)
{
    return From + (To - From) * Progress;
}

static VOID
BuildMatrix(const DWM3D_ANIMATION *Animation, ULONGLONG ElapsedMs,
            FLOAT Matrix[4][4])
{
    DWORD Index;

    MatIdentity(Matrix);
    for (Index = 0; Index < Animation->Count; ++Index)
    {
        const DWM3D_TRANSFORM *T = &Animation->Transforms[Index];
        float Progress = TransformProgress(T, Animation, ElapsedMs);
        float X, Y, Z;
        float Ix, Iy, Iz;
        float Ox, Oy, Oz;

        if ((T->Flags & DWM3D_TARGET_USER) && T->X == 0.0f &&
            T->Y == 0.0f && T->Z == 0.0f)
            continue;

        Ox = T->OriginX * 2.0f - 1.0f;
        Oy = 1.0f - T->OriginY * 2.0f;
        Oz = T->OriginZ * 2.0f - 1.0f;

        if (T->Flags & DWM3D_HAS_INITIAL)
        {
            Ix = T->InitialX; Iy = T->InitialY; Iz = T->InitialZ;
        }
        else
        {
            Ix = T->Type == DWM3D_SCALE ? 1.0f : 0.0f;
            Iy = Ix;
            Iz = Ix;
        }
        X = Mix(Ix, T->X, Progress);
        Y = Mix(Iy, T->Y, Progress);
        Z = Mix(Iz, T->Z, Progress);

        if (T->Type == DWM3D_TRANSLATE)
            MatTranslate(Matrix, X, Y, Z);
        else if (T->Type == DWM3D_SCALE)
            MatScale(Matrix, X, Y, Z, Ox, Oy, Oz);
        else if (T->Type == DWM3D_ROTATE)
            MatRotate(Matrix, X * 0.01745329252f, Y * 0.01745329252f,
                      Z * 0.01745329252f, Ox, Oy, Oz);
    }
    {
        FLOAT Projection[4][4];
        FLOAT Perspective = Animation->Perspective;

        MatIdentity(Projection);
        if (Perspective < 1.0f)
            Perspective = 1000.0f;
        Projection[3][2] = -1.0f / Perspective;
        MatPrepend(Matrix, Projection);
    }
}

static DWORD
SlotForFlags(ULONG Flags)
{
    if (Flags == DWM_ANIM_MINIMIZE) return DWM3D_SLOT_MIN;
    if (Flags == DWM_ANIM_RESTORE) return DWM3D_SLOT_RESTORE;
    if (Flags == DWM_ANIM_MOVE) return DWM3D_SLOT_MOVE;
    if (Flags == DWM_ANIM_RESTORE_MAX) return DWM3D_SLOT_RESTORE_MAX;
    if (Flags == DWM_ANIM_OPEN) return DWM3D_SLOT_OPEN;
    if (Flags == DWM_ANIM_CLOSE) return DWM3D_SLOT_CLOSE;
    return DWM3D_SLOT_COUNT;
}

VOID
Dwm3dUpdateFrames(const DWM_WIN *Windows, DWORD Count)
{
    ULONGLONG Now = GetTickCount64();
    DWORD Index;

    if (Count > DWM3D_MAX_WINDOWS)
        Count = DWM3D_MAX_WINDOWS;

    for (Index = 0; Index < Count; ++Index)
    {
        DWORD Slot = SlotForFlags(Windows[Index].AnimFlags);

        g_Valid[Index] = FALSE;
        if (Slot == DWM3D_SLOT_COUNT || g_Animations[Slot].Count == 0)
        {
            g_PrevFlags[Index] = Windows[Index].AnimFlags;
            continue;
        }
        if (g_PrevFlags[Index] != Windows[Index].AnimFlags)
        {
            g_Started[Index] = Now;
            g_ActiveSlot[Index] = Slot;
        }
        g_PrevFlags[Index] = Windows[Index].AnimFlags;
        {
            const DWM3D_ANIMATION *Animation = &g_Animations[g_ActiveSlot[Index]];
            ULONGLONG Elapsed = Now - g_Started[Index];
            ULONGLONG Total = Animation->TotalDuration;

            if (Total != 0 && Elapsed > Total)
                Elapsed = Total;
            BuildMatrix(Animation, Elapsed, g_Matrices[Index]);
            g_Valid[Index] = TRUE;
        }
    }
    for (; Index < DWM3D_MAX_WINDOWS; ++Index)
        g_Valid[Index] = FALSE;
}

BOOL WINAPI
DwmToggleFlip3D(VOID)
{
    g_Flip3D = !g_Flip3D;
    g_FlipChanged = TRUE;
    return g_Flip3D;
}

BOOL
Dwm3dIsFlip3D(VOID)
{
    return g_Flip3D;
}

BOOL
Dwm3dFlipChanged(VOID)
{
    BOOL Changed = g_FlipChanged;

    g_FlipChanged = FALSE;
    return Changed;
}

VOID
Dwm3dBeginFlipFrame(DWORD Count)
{
    g_FlipCount = Count;
    Dwm3dUpdateFrames(NULL, 0);
}

VOID
Dwm3dEndFlipFrame(VOID)
{
    g_FlipCount = 0;
}

static VOID
CarouselMatrix(DWORD Index, DWORD Count, FLOAT Matrix[4][4])
{
    float Angle;
    FLOAT Projection[4][4];

    MatIdentity(Matrix);
    if (Count == 0)
        return;
    Angle = (float)Index * 6.28318530718f / (float)Count;
    MatTranslate(Matrix, sin(Angle) * 0.55f, 0.0f, -cos(Angle) * 0.55f - 0.55f);
    MatRotate(Matrix, 0.0f, -Angle, 0.0f, 0.0f, 0.0f, 0.0f);
    MatScale(Matrix, 0.45f, 0.45f, 0.45f, 0.0f, 0.0f, 0.0f);
    MatIdentity(Projection);
    Projection[3][2] = -1.0f / 800.0f;
    MatPrepend(Matrix, Projection);
}

BOOL
Dwm3dGetMatrix(DWORD Index, FLOAT Matrix[4][4])
{
    if (Index >= DWM3D_MAX_WINDOWS)
        return FALSE;
    if (g_Flip3D)
    {
        CarouselMatrix(Index, g_FlipCount, Matrix);
        return TRUE;
    }
    if (!g_Valid[Index])
        return FALSE;
    for (DWORD Row = 0; Row < 4; ++Row)
        for (DWORD Column = 0; Column < 4; ++Column)
            Matrix[Row][Column] = g_Matrices[Index][Row][Column];
    return TRUE;
}

VOID
Dwm3dCarouselRect(DWORD Index, DWORD Count, LONG Width, LONG Height, RECT *Rect)
{
    float Angle, Depth, Scale;
    LONG CenterX = Width / 2, CenterY = Height / 2;
    LONG W, H;

    if (Count == 0)
        Count = 1;
    Angle = (float)Index * 6.28318530718f / (float)Count;
    Depth = (1.0f + cos(Angle)) / 2.0f;
    Scale = 0.45f + 0.35f * Depth;
    W = (LONG)(Width * 0.55f * Scale);
    H = (LONG)(Height * 0.55f * Scale);
    Rect->left = CenterX + (LONG)(sin(Angle) * Width * 0.28f) - W / 2;
    Rect->top = CenterY - H / 2;
    Rect->right = Rect->left + W;
    Rect->bottom = Rect->top + H;
}

BOOL
Dwm3dBounds(DWORD Index, const DWM_WIN *Window, RECT *Bounds)
{
    FLOAT Matrix[4][4];

    if (Dwm3dIsFlip3D())
    {
        LONG Left = Window->x, Top = Window->y;
        LONG Right = Left + Window->cx, Bottom = Top + Window->cy;

        if (Window->AnimFlags != 0)
        {
            Left = Window->AnimX; Top = Window->AnimY;
            Right = Left + Window->AnimCx; Bottom = Top + Window->AnimCy;
        }
        SetRect(Bounds, Left, Top, Right, Bottom);
        return FALSE;
    }
    FLOAT Corners[4][2];
    LONG Left = Window->x, Top = Window->y;
    LONG Right, Bottom;
    DWORD Corner;

    if (Window->AnimFlags != 0)
    {
        Left = Window->AnimX;
        Top = Window->AnimY;
        Right = Left + Window->AnimCx;
        Bottom = Top + Window->AnimCy;
    }
    else
    {
        Right = Left + Window->cx;
        Bottom = Top + Window->cy;
    }

    if (!Dwm3dGetMatrix(Index, Matrix))
    {
        SetRect(Bounds, Left, Top, Right, Bottom);
        return FALSE;
    }
    Corners[0][0] = (FLOAT)Left; Corners[0][1] = (FLOAT)Top;
    Corners[1][0] = (FLOAT)Right; Corners[1][1] = (FLOAT)Top;
    Corners[2][0] = (FLOAT)Right; Corners[2][1] = (FLOAT)Bottom;
    Corners[3][0] = (FLOAT)Left; Corners[3][1] = (FLOAT)Bottom;
    Bounds->left = Left; Bounds->top = Top;
    Bounds->right = Right; Bounds->bottom = Bottom;
    for (Corner = 0; Corner < 4; ++Corner)
    {
        FLOAT X = Corners[Corner][0], Y = Corners[Corner][1];
        FLOAT Tx = Matrix[0][0] * X + Matrix[0][1] * Y + Matrix[0][3];
        FLOAT Ty = Matrix[1][0] * X + Matrix[1][1] * Y + Matrix[1][3];
        if (Tx < Bounds->left) Bounds->left = (LONG)Tx;
        if (Ty < Bounds->top) Bounds->top = (LONG)Ty;
        if (Tx > Bounds->right) Bounds->right = (LONG)Tx;
        if (Ty > Bounds->bottom) Bounds->bottom = (LONG)Ty;
    }
    return TRUE;
}
