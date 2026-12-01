/*
 * PROJECT:     MinedowsOS API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Tests for the theme animation (AMAP) APIs
 * COPYRIGHT:   Copyright 2026 MinedowsOS contributors
 */

#include <apitest.h>
#include <windows.h>
#include <uxtheme.h>
#include <reactos/uxundoc.h>

typedef HRESULT (WINAPI *FN_OpenThemeFile)(LPCWSTR, LPCWSTR, LPCWSTR, HTHEMEFILE *, DWORD);
typedef HRESULT (WINAPI *FN_CloseThemeFile)(HTHEMEFILE);
typedef HTHEME (WINAPI *FN_OpenThemeDataFromFile)(HTHEMEFILE, HWND, LPCWSTR, DWORD);

START_TEST(Animation)
{
    HMODULE module = GetModuleHandleW(L"uxtheme.dll");
    FN_OpenThemeFile open_theme_file = (FN_OpenThemeFile)GetProcAddress(module, MAKEINTRESOURCEA(2));
    FN_CloseThemeFile close_theme_file = (FN_CloseThemeFile)GetProcAddress(module, MAKEINTRESOURCEA(3));
    FN_OpenThemeDataFromFile open_theme_data = (FN_OpenThemeDataFromFile)GetProcAddress(module, MAKEINTRESOURCEA(16));
    WCHAR path[MAX_PATH], color[MAX_PATH], size[MAX_PATH];
    HTHEMEFILE file = NULL;
    HTHEME theme = NULL;
    TA_CUBIC_BEZIER bezier;
    TA_TRANSFORM_CLIP transform;
    DWORD cb, cb2, count;
    HRESULT hr;

    if (!open_theme_file || !close_theme_file || !open_theme_data)
    {
        skip("Undocumented theme file APIs are not available\n");
        return;
    }

    cb = 0xdeadbeef;
    hr = GetThemeAnimationProperty(NULL, 51, 1, TAP_TRANSFORMCOUNT, NULL, 0, &cb);
    ok_hex(hr, E_HANDLE);
    hr = GetThemeAnimationTransform(NULL, 51, 1, 0, NULL, 0, &cb);
    ok_hex(hr, E_HANDLE);
    hr = GetThemeTimingFunction(NULL, 1, NULL, 0, &cb);
    ok_hex(hr, E_HANDLE);

    hr = GetThemeAnimationProperty(NULL, 51, 1, TAP_TRANSFORMCOUNT, NULL, 0, NULL);
    ok_hex(hr, E_POINTER);

    hr = GetCurrentThemeName(path, ARRAY_SIZE(path), color, ARRAY_SIZE(color), size, ARRAY_SIZE(size));
    if (FAILED(hr))
    {
        skip("No active theme (%lx)\n", hr);
        return;
    }
    hr = open_theme_file(path, NULL, NULL, &file, 0);
    if (FAILED(hr))
    {
        skip("Could not open the active theme %s (%lx)\n", wine_dbgstr_w(path), hr);
        return;
    }
    theme = open_theme_data(file, NULL, L"Window", 0);
    if (!theme)
    {
        skip("Theme has no Window class\n");
        goto done;
    }

    cb = 0xdeadbeef;
    hr = GetThemeAnimationProperty(theme, 51, 1, TAP_TRANSFORMCOUNT, NULL, 0, &cb);
    if (hr == E_PROP_ID_UNSUPPORTED)
    {
        skip("Active theme has no AMAP resource\n");
        goto done;
    }
    ok_hex(hr, S_OK);
    ok_int(cb, 4);

    count = 0xdeadbeef;
    cb2 = 0xdeadbeef;
    hr = GetThemeAnimationProperty(theme, 51, 1, TAP_TRANSFORMCOUNT, &count, sizeof(count), &cb2);
    ok_hex(hr, S_OK);
    ok_int(cb2, 4);
    ok(count > 0, "WindowMinimize reported %lu transforms\n", count);

    count = 0xdeadbeef;
    cb2 = 0xdeadbeef;
    hr = GetThemeAnimationProperty(theme, 51, 1, TAP_TRANSFORMCOUNT, &count, 0, &cb2);
    ok_hex(hr, S_FALSE);
    ok_int(cb2, 4);

    cb = 0xdeadbeef;
    hr = GetThemeAnimationTransform(theme, 51, 1, 0, NULL, 0, &cb);
    ok_hex(hr, S_OK);
    ok(cb == sizeof(TA_TRANSFORM_OPACITY) || cb == sizeof(TA_TRANSFORM_2D) ||
       cb == sizeof(TA_TRANSFORM_CLIP), "Unexpected transform size %lu\n", cb);

    ZeroMemory(&transform, sizeof(transform));
    cb2 = 0xdeadbeef;
    hr = GetThemeAnimationTransform(theme, 51, 1, 0, (TA_TRANSFORM *)&transform,
                                    sizeof(transform), &cb2);
    ok_hex(hr, S_OK);
    ok_int(cb2, cb);
    trace("WindowMinimize transform type %d, timing %lu, duration %lu\n",
          transform.header.eTransformType, transform.header.dwTimingFunctionId,
          transform.header.dwDurationTime);
    ok(transform.header.dwDurationTime > 0, "Transform has no duration\n");

    cb2 = 0xdeadbeef;
    hr = GetThemeAnimationTransform(theme, 51, 1, 1000, (TA_TRANSFORM *)&transform,
                                    sizeof(transform), &cb2);
    ok_hex(hr, E_INVALIDARG);

    cb = 0xdeadbeef;
    hr = GetThemeTimingFunction(theme, 1, NULL, 0, &cb);
    ok_hex(hr, S_OK);
    ok_int(cb, sizeof(bezier));

    ZeroMemory(&bezier, sizeof(bezier));
    cb2 = 0xdeadbeef;
    hr = GetThemeTimingFunction(theme, 1, (TA_TIMINGFUNCTION *)&bezier, sizeof(bezier), &cb2);
    ok_hex(hr, S_OK);
    ok_int(cb2, sizeof(bezier));
    ok_int(bezier.header.eTimingFunctionType, TTFT_CUBIC_BEZIER);
    trace("Linear bezier (%f,%f)->(%f,%f)\n", bezier.rX0, bezier.rY0, bezier.rX1, bezier.rY1);
    ok(bezier.rX0 == 0.0f && bezier.rY0 == 0.0f &&
       bezier.rX1 == 1.0f && bezier.rY1 == 1.0f, "Unexpected Linear curve\n");

done:
    if (theme)
        CloseThemeData(theme);
    close_theme_file(file);
}
