/*
 * PROJECT:     MinedowsOS uxtheme
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Theme animation (AMAP) APIs
 * COPYRIGHT:   Copyright 2026 MinedowsOS contributors
 */

#include <stdarg.h>
#include <stdlib.h>

#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "winnls.h"
#include "vfwmsgs.h"
#include "uxtheme.h"

#include "msstyles.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(uxtheme);

#define AMAP_TATT_TRANSLATE_3D 258
#define AMAP_TATT_SCALE_3D 259
#define AMAP_TATT_ROTATE_3D 260
#define AMAP_TRANSFORM_3D_SIZE 56

static BOOL AMAP_GetTransform(const PAMAP_ANIMATION animation, DWORD index,
                              const BYTE **ppTransform, DWORD *pcbSize)
{
    const BYTE *p = animation->transforms;
    DWORD remaining = animation->cbTransforms;
    DWORD i;

    for (i = 0; i <= index; i++)
    {
        DWORD type;

        if (remaining < sizeof(TA_TRANSFORM))
            return FALSE;
        type = MSSTYLES_AmapReadU32(p);
        DWORD size, padding;

        switch (type)
        {
        case TATT_TRANSLATE_2D:
        case TATT_SCALE_2D:
            size = sizeof(TA_TRANSFORM_2D);
            break;
        case TATT_OPACITY:
            size = sizeof(TA_TRANSFORM_OPACITY);
            break;
        case TATT_CLIP:
            size = sizeof(TA_TRANSFORM_CLIP);
            break;
        case AMAP_TATT_TRANSLATE_3D:
        case AMAP_TATT_SCALE_3D:
        case AMAP_TATT_ROTATE_3D:
            size = AMAP_TRANSFORM_3D_SIZE;
            break;
        default:
            return FALSE;
        }

        padding = ((size + 39) & ~7u) - 32 - size;
        if (i == index)
        {
            *ppTransform = p;
            *pcbSize = size;
            return TRUE;
        }
        if (remaining < size + padding)
            return FALSE;
        p += size + padding;
        remaining -= size + padding;
    }
    return FALSE;
}

static HRESULT AMAP_CopyOut(void *pvProperty, DWORD cbSize, const void *source,
                            DWORD cbSource, DWORD *pcbSizeOut)
{
    *pcbSizeOut = cbSource;
    if (!pvProperty)
        return S_OK;
    if (cbSize < cbSource)
        return S_FALSE;
    memcpy(pvProperty, source, cbSource);
    return S_OK;
}

HRESULT WINAPI GetThemeAnimationProperty(HTHEME hTheme, int iStoryboardId, int iTargetId,
                                         TA_PROPERTY eProperty, void *pvProperty,
                                         DWORD cbSize, DWORD *pcbSizeOut)
{
    PTHEME_CLASS tc = (PTHEME_CLASS)hTheme;
    PAMAP_ANIMATION animation;
    DWORD value;

    TRACE("(%p, %d, %d, %d, %p, %lu, %p)\n", hTheme, iStoryboardId, iTargetId,
          eProperty, pvProperty, cbSize, pcbSizeOut);

    if (!pcbSizeOut)
        return E_POINTER;
    *pcbSizeOut = 0;
    if (!MSSTYLES_ValidateHandle(hTheme))
        return E_HANDLE;

    animation = MSSTYLES_FindAnimation(tc->tf, iStoryboardId, iTargetId);
    if (!animation)
        return E_PROP_ID_UNSUPPORTED;

    switch (eProperty)
    {
    case TAP_FLAGS:
        value = animation->dwFlags;
        break;
    case TAP_TRANSFORMCOUNT:
        value = animation->dwTransformCount;
        break;
    case TAP_STAGGERDELAY:
        value = animation->dwStaggerDelay;
        break;
    case TAP_STAGGERDELAYCAP:
        value = animation->dwStaggerDelayCap;
        break;
    case TAP_STAGGERDELAYFACTOR:
        memcpy(&value, &animation->rStaggerDelayFactor, sizeof(value));
        break;
    case TAP_ZORDER:
        value = (DWORD)animation->zOrder;
        break;
    default:
        return E_INVALIDARG;
    }

    return AMAP_CopyOut(pvProperty, cbSize, &value, sizeof(value), pcbSizeOut);
}

HRESULT WINAPI GetThemeAnimationTransform(HTHEME hTheme, int iStoryboardId, int iTargetId,
                                          DWORD dwTransformIndex, TA_TRANSFORM *pTransform,
                                          DWORD cbSize, DWORD *pcbSizeOut)
{
    PTHEME_CLASS tc = (PTHEME_CLASS)hTheme;
    PAMAP_ANIMATION animation;
    const BYTE *transform;
    DWORD cbTransform;

    TRACE("(%p, %d, %d, %lu, %p, %lu, %p)\n", hTheme, iStoryboardId, iTargetId,
          dwTransformIndex, pTransform, cbSize, pcbSizeOut);

    if (!pcbSizeOut)
        return E_POINTER;
    *pcbSizeOut = 0;
    if (!MSSTYLES_ValidateHandle(hTheme))
        return E_HANDLE;

    animation = MSSTYLES_FindAnimation(tc->tf, iStoryboardId, iTargetId);
    if (!animation)
        return E_PROP_ID_UNSUPPORTED;
    if (dwTransformIndex >= animation->dwTransformCount)
        return E_INVALIDARG;
    if (!AMAP_GetTransform(animation, dwTransformIndex, &transform, &cbTransform))
        return E_FAIL;

    return AMAP_CopyOut(pTransform, cbSize, transform, cbTransform, pcbSizeOut);
}

HRESULT WINAPI GetThemeTimingFunction(HTHEME hTheme, int iTimingFunctionId,
                                      TA_TIMINGFUNCTION *pTimingFunction,
                                      DWORD cbSize, DWORD *pcbSizeOut)
{
    PTHEME_CLASS tc = (PTHEME_CLASS)hTheme;
    PAMAP_TIMINGFUNCTION function;

    TRACE("(%p, %d, %p, %lu, %p)\n", hTheme, iTimingFunctionId,
          pTimingFunction, cbSize, pcbSizeOut);

    if (!pcbSizeOut)
        return E_POINTER;
    *pcbSizeOut = 0;
    if (!MSSTYLES_ValidateHandle(hTheme))
        return E_HANDLE;

    function = MSSTYLES_FindTimingFunction(tc->tf, iTimingFunctionId);
    if (!function)
        return E_PROP_ID_UNSUPPORTED;

    return AMAP_CopyOut(pTimingFunction, cbSize, &function->cubic,
                        sizeof(function->cubic), pcbSizeOut);
}
