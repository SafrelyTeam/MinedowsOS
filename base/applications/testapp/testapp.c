/*
 * PROJECT:     MinedowsOS Test Application
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Visual gallery of standard and common controls
 * COPYRIGHT:   Copyright 2026 MinedowsOS contributors
 */

#include <stdlib.h>
#include <windef.h>
#include <winbase.h>
#include <winuser.h>
#include <wingdi.h>
#include <commctrl.h>

#define TESTAPP_PANEL_CLASS L"MinedowsTestAppPanel"
#define TESTAPP_CONTENT_WIDTH 980
#define TESTAPP_LEFT_X 16
#define TESTAPP_RIGHT_X 500
#define TESTAPP_COLUMN_WIDTH 460

#define IDC_OWNERDRAW 201
#define IDC_TAB 202
#define IDC_TABPAGE_0 203
#define IDC_TABPAGE_1 204
#define IDC_TABPAGE_2 205
#define IDC_TOOLBAR_NEW 300
#define IDC_TOOLBAR_OPEN 301
#define IDC_TOOLBAR_SAVE 302
#define IDC_STATUS 400

enum TESTAPP_PANEL_BORDER
{
    PANEL_NONE,
    PANEL_SINGLE,
    PANEL_DOUBLE,
    PANEL_DOTTED,
    PANEL_FLAT,
    PANEL_RAISED,
    PANEL_SUNKEN,
    PANEL_ETCHED,
    PANEL_BUMP,
    PANEL_CLIENT_EDGE,
    PANEL_STATIC_EDGE
};

static const struct
{
    LPCWSTR Text;
    UINT Border;
} PanelStyles[] =
{
    { L"None", PANEL_NONE },
    { L"Single", PANEL_SINGLE },
    { L"Double", PANEL_DOUBLE },
    { L"Dotted", PANEL_DOTTED },
    { L"Flat", PANEL_FLAT },
    { L"Raised 3D", PANEL_RAISED },
    { L"Sunken 3D", PANEL_SUNKEN },
    { L"Etched 3D", PANEL_ETCHED },
    { L"Bumped 3D", PANEL_BUMP },
    { L"Client edge", PANEL_CLIENT_EDGE },
    { L"Static edge", PANEL_STATIC_EDGE }
};

static HINSTANCE g_hInstance;
static HFONT g_hBoldFont;
static HIMAGELIST g_hImageList;
static HBITMAP g_hBitmap;
static HWND g_hwndStatus;
static HWND g_hwndTab;
static HWND g_hwndTabPages[3];
static HWND g_hwndProgress;
static int g_iProgress;
static int g_iContentHeight;
static int g_iScrollX;
static int g_iScrollY;

static HWND
AddControl(HWND hwndParent,
           LPCWSTR lpClassName,
           LPCWSTR lpWindowName,
           DWORD dwExStyle,
           DWORD dwStyle,
           int x,
           int y,
           int cx,
           int cy,
           UINT_PTR id)
{
    return CreateWindowExW(dwExStyle,
                           lpClassName,
                           lpWindowName,
                           WS_CHILD | WS_VISIBLE | dwStyle,
                           x,
                           y,
                           cx,
                           cy,
                           hwndParent,
                           (HMENU)id,
                           g_hInstance,
                           NULL);
}

static HWND
AddLabel(HWND hwndParent, LPCWSTR lpText, int x, int y, int cx)
{
    return AddControl(hwndParent, WC_STATICW, lpText, 0, SS_LEFT, x, y, cx, 16, 0);
}

static void
AddSection(HWND hwndParent, int x, int *py, int cx, LPCWSTR lpText)
{
    HWND hwnd = AddControl(hwndParent, WC_STATICW, lpText, 0, SS_LEFT, x, *py, cx, 20, 0);
    if (hwnd != NULL)
        SendMessageW(hwnd, WM_SETFONT, (WPARAM)g_hBoldFont, (LPARAM)TRUE);

    *py += 24;
    AddControl(hwndParent, WC_STATICW, L"", 0, SS_ETCHEDHORZ, x, *py, cx, 2, 0);
    *py += 10;
}

static void
DrawPanelRect(HDC hdc, LPCRECT lpRect, int inset, COLORREF color, UINT style)
{
    HPEN hPen = CreatePen(style, 1, color);
    HPEN hOldPen = SelectObject(hdc, hPen);

    Rectangle(hdc,
              lpRect->left + inset,
              lpRect->top + inset,
              lpRect->right - inset,
              lpRect->bottom - inset);

    SelectObject(hdc, hOldPen);
    DeleteObject(hPen);
}

static LRESULT CALLBACK
PanelWndProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    switch (uMsg)
    {
        case WM_ERASEBKGND:
            return TRUE;

        case WM_PAINT:
        {
            PAINTSTRUCT ps;
            HDC hdc;
            RECT rc;
            UINT border;

            hdc = BeginPaint(hwnd, &ps);
            GetClientRect(hwnd, &rc);
            border = (UINT)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
            FillRect(hdc, &rc, (HBRUSH)(COLOR_BTNFACE + 1));

            switch (border)
            {
                case PANEL_SINGLE:
                    DrawPanelRect(hdc, &rc, 0, RGB(0, 0, 0), PS_SOLID);
                    break;

                case PANEL_DOUBLE:
                    DrawPanelRect(hdc, &rc, 0, RGB(0, 0, 0), PS_SOLID);
                    DrawPanelRect(hdc, &rc, 2, RGB(0, 0, 0), PS_SOLID);
                    break;

                case PANEL_DOTTED:
                    DrawPanelRect(hdc, &rc, 0, GetSysColor(COLOR_3DSHADOW), PS_DOT);
                    break;

                case PANEL_FLAT:
                    DrawPanelRect(hdc, &rc, 0, GetSysColor(COLOR_3DSHADOW), PS_SOLID);
                    break;

                case PANEL_RAISED:
                    DrawEdge(hdc, &rc, EDGE_RAISED, BF_RECT);
                    break;

                case PANEL_SUNKEN:
                    DrawEdge(hdc, &rc, EDGE_SUNKEN, BF_RECT);
                    break;

                case PANEL_ETCHED:
                    DrawEdge(hdc, &rc, EDGE_ETCHED, BF_RECT);
                    break;

                case PANEL_BUMP:
                    DrawEdge(hdc, &rc, EDGE_BUMP, BF_RECT);
                    break;

                default:
                    break;
            }

            EndPaint(hwnd, &ps);
            return 0;
        }

        default:
            return DefWindowProcW(hwnd, uMsg, wParam, lParam);
    }
}

static HWND
AddPanel(HWND hwndParent, int x, int y, int cx, int cy, UINT border)
{
    DWORD dwExStyle = 0;
    HWND hwnd;

    if (border == PANEL_CLIENT_EDGE)
        dwExStyle = WS_EX_CLIENTEDGE;
    else if (border == PANEL_STATIC_EDGE)
        dwExStyle = WS_EX_STATICEDGE;

    hwnd = AddControl(hwndParent, TESTAPP_PANEL_CLASS, L"", dwExStyle, 0, x, y, cx, cy, 0);
    if (hwnd != NULL)
    {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)border);
        InvalidateRect(hwnd, NULL, TRUE);
    }

    return hwnd;
}

static HIMAGELIST
CreateTestImageList(void)
{
    static const COLORREF colors[4] =
    {
        RGB(196, 48, 48),
        RGB(48, 144, 64),
        RGB(48, 88, 192),
        RGB(208, 168, 32)
    };
    HIMAGELIST himl;
    HDC hdc;
    UINT i;

    himl = ImageList_Create(16, 16, ILC_COLOR32 | ILC_MASK, 4, 1);
    if (himl == NULL)
        return NULL;

    hdc = GetDC(NULL);
    if (hdc == NULL)
        return himl;

    for (i = 0; i < 4; i++)
    {
        HBITMAP hbm = CreateCompatibleBitmap(hdc, 16, 16);
        HDC hdcMem;
        HBITMAP hbmOld;
        RECT rc = { 0, 0, 16, 16 };
        HBRUSH hbr;

        if (hbm == NULL)
            continue;

        hdcMem = CreateCompatibleDC(hdc);
        hbmOld = SelectObject(hdcMem, hbm);
        hbr = CreateSolidBrush(colors[i]);

        FillRect(hdcMem, &rc, hbr);
        DrawEdge(hdcMem, &rc, EDGE_SUNKEN, BF_RECT);
        DeleteObject(hbr);

        SelectObject(hdcMem, hbmOld);
        DeleteDC(hdcMem);

        ImageList_Add(himl, hbm, NULL);
        DeleteObject(hbm);
    }

    ReleaseDC(NULL, hdc);
    return himl;
}

static HBITMAP
CreateTestBitmap(void)
{
    HDC hdc = GetDC(NULL);
    HBITMAP hbm;

    if (hdc == NULL)
        return NULL;

    hbm = CreateCompatibleBitmap(hdc, 32, 32);
    if (hbm != NULL)
    {
        HDC hdcMem = CreateCompatibleDC(hdc);
        HBITMAP hbmOld = SelectObject(hdcMem, hbm);
        RECT rc = { 0, 0, 32, 32 };
        HBRUSH hbr = CreateSolidBrush(RGB(48, 128, 196));

        FillRect(hdcMem, &rc, hbr);
        DrawEdge(hdcMem, &rc, EDGE_RAISED, BF_RECT);
        DeleteObject(hbr);

        SelectObject(hdcMem, hbmOld);
        DeleteDC(hdcMem);
    }

    ReleaseDC(NULL, hdc);
    return hbm;
}

static HTREEITEM
InsertTreeItem(HWND hwndTree, HTREEITEM hParent, LPCWSTR lpText, int iImage)
{
    TVINSERTSTRUCTW insert = { 0 };

    insert.hParent = hParent;
    insert.hInsertAfter = TVI_LAST;
    insert.item.mask = TVIF_TEXT | TVIF_IMAGE | TVIF_SELECTEDIMAGE;
    insert.item.pszText = (LPWSTR)lpText;
    insert.item.iImage = iImage;
    insert.item.iSelectedImage = iImage;

    return TreeView_InsertItem(hwndTree, &insert);
}

static void
FillListBox(HWND hwndList, LPCWSTR *items, UINT count)
{
    UINT i;

    for (i = 0; i < count; i++)
        SendMessageW(hwndList, LB_ADDSTRING, 0, (LPARAM)items[i]);
}

static void
FillComboBox(HWND hwndCombo, LPCWSTR *items, UINT count)
{
    UINT i;

    for (i = 0; i < count; i++)
        SendMessageW(hwndCombo, CB_ADDSTRING, 0, (LPARAM)items[i]);

    SendMessageW(hwndCombo, CB_SETCURSEL, 0, 0);
}

static void
CreateButtonControls(HWND hwnd, int x, int *py)
{
    HWND hwndRadio;

    AddControl(hwnd, WC_BUTTONW, L"Push button", 0, BS_PUSHBUTTON | WS_TABSTOP, x, *py, 140, 26, 0);
    AddControl(hwnd, WC_BUTTONW, L"Default", 0, BS_DEFPUSHBUTTON | WS_TABSTOP, x + 150, *py, 140, 26, 0);
    AddControl(hwnd, WC_BUTTONW, L"Disabled", 0, BS_PUSHBUTTON | WS_DISABLED, x + 300, *py, 140, 26, 0);
    *py += 34;

    AddControl(hwnd, WC_BUTTONW, L"Check box", 0, BS_AUTOCHECKBOX | WS_TABSTOP, x, *py, 140, 22, 0);
    AddControl(hwnd, WC_BUTTONW, L"Three state", 0, BS_AUTO3STATE | WS_TABSTOP, x + 150, *py, 140, 22, 0);
    hwndRadio = AddControl(hwnd, WC_BUTTONW, L"Three state (manual)", 0, BS_3STATE | WS_TABSTOP, x + 300, *py, 150, 22, 0);
    if (hwndRadio != NULL)
        SendMessageW(hwndRadio, BM_SETCHECK, BST_INDETERMINATE, 0);
    *py += 30;

    AddControl(hwnd, WC_BUTTONW, L"Radio buttons", 0, BS_GROUPBOX, x, *py, 220, 94, 0);

    AddControl(hwnd, WC_BUTTONW, L"Option one", 0, BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, x + 10, *py + 20, 190, 20, 0);
    AddControl(hwnd, WC_BUTTONW, L"Option two", 0, BS_AUTORADIOBUTTON | WS_TABSTOP, x + 10, *py + 42, 190, 20, 0);
    AddControl(hwnd, WC_BUTTONW, L"Option three", 0, BS_AUTORADIOBUTTON | WS_TABSTOP, x + 10, *py + 64, 190, 20, 0);
    AddControl(hwnd, WC_BUTTONW, L"Non-auto radio", 0, BS_RADIOBUTTON | WS_GROUP | WS_TABSTOP, x + 230, *py + 20, 200, 20, 0);
    *py += 102;

    AddControl(hwnd, WC_BUTTONW, L"Split button", 0, BS_SPLITBUTTON | WS_TABSTOP, x, *py, 140, 28, 0);
    AddControl(hwnd, WC_BUTTONW, L"Command link\nSecondary text", 0, BS_COMMANDLINK | WS_TABSTOP, x + 150, *py, 230, 36, 0);
    *py += 44;

    AddControl(hwnd, WC_BUTTONW, L"Flat button", 0, BS_FLAT | WS_TABSTOP, x, *py, 140, 24, 0);
    AddControl(hwnd, WC_BUTTONW, L"Push-like check", 0, BS_AUTOCHECKBOX | BS_PUSHLIKE | WS_TABSTOP, x + 150, *py, 140, 24, 0);
    AddControl(hwnd, WC_BUTTONW, L"Owner draw", 0, BS_OWNERDRAW | WS_TABSTOP, x + 300, *py, 140, 24, IDC_OWNERDRAW);
    *py += 34;
}

static void
CreateStaticControls(HWND hwnd, int x, int *py)
{
    HWND hwndImage;

    AddLabel(hwnd, L"Text static", x, *py, 120);
    AddLabel(hwnd, L"Disabled static", x + 150, *py, 120);
    AddControl(hwnd, WC_STATICW, L"Disabled", 0, SS_LEFT | WS_DISABLED, x + 150, *py, 140, 16, 0);
    *py += 22;

    AddControl(hwnd, WC_STATICW, L"", 0, SS_ETCHEDHORZ, x, *py, 140, 2, 0);
    AddControl(hwnd, WC_STATICW, L"", 0, SS_ETCHEDVERT, x + 150, *py, 2, 22, 0);
    AddControl(hwnd, WC_STATICW, L"", 0, SS_ETCHEDFRAME, x + 170, *py, 120, 22, 0);
    AddControl(hwnd, WC_STATICW, L"", 0, SS_SUNKEN, x + 300, *py, 120, 22, 0);
    *py += 30;

    AddControl(hwnd, WC_STATICW, L"", 0, SS_GRAYFRAME, x, *py, 100, 26, 0);
    AddControl(hwnd, WC_STATICW, L"", 0, SS_WHITEFRAME, x + 110, *py, 100, 26, 0);
    AddControl(hwnd, WC_STATICW, L"", 0, SS_BLACKFRAME, x + 220, *py, 100, 26, 0);
    AddControl(hwnd, WC_STATICW, L"", 0, SS_ETCHEDFRAME | SS_CENTERIMAGE, x + 330, *py, 110, 26, 0);
    *py += 34;

    hwndImage = AddControl(hwnd, WC_STATICW, L"", 0, SS_BITMAP | SS_CENTERIMAGE, x, *py, 44, 36, 0);
    if (hwndImage != NULL && g_hBitmap != NULL)
        SendMessageW(hwndImage, STM_SETIMAGE, (WPARAM)IMAGE_BITMAP, (LPARAM)g_hBitmap);
    hwndImage = AddControl(hwnd, WC_STATICW, L"", 0, SS_ICON | SS_CENTERIMAGE, x + 60, *py, 44, 36, 0);
    if (hwndImage != NULL)
        SendMessageW(hwndImage, STM_SETIMAGE, (WPARAM)IMAGE_ICON, (LPARAM)LoadIcon(NULL, IDI_INFORMATION));
    AddLabel(hwnd, L"Static bitmap / icon", x + 120, *py + 10, 180);
    *py += 44;
}

static void
CreatePanelControls(HWND hwnd, int x, int *py)
{
    UINT i;

    for (i = 0; i < _countof(PanelStyles); i++)
    {
        int col = i % 3;
        int row = i / 3;
        int px = x + col * 150;
        int pyRow = *py + row * 54;

        AddLabel(hwnd, PanelStyles[i].Text, px, pyRow, 140);
        AddPanel(hwnd, px, pyRow + 18, 140, 30, PanelStyles[i].Border);
    }

    *py += 54 * ((_countof(PanelStyles) + 2) / 3);
}

static void
CreateEditControls(HWND hwnd, int x, int *py)
{
    HWND hwndEdit;
    LPCWSTR text = L"Sample text";

    AddLabel(hwnd, L"Single-line", x, *py, 120);
    AddControl(hwnd, WC_EDITW, text, WS_EX_CLIENTEDGE, ES_AUTOHSCROLL | WS_TABSTOP, x + 130, *py - 2, 200, 22, 0);
    *py += 28;

    AddLabel(hwnd, L"Password", x, *py, 120);
    AddControl(hwnd, WC_EDITW, L"secret", WS_EX_CLIENTEDGE, ES_PASSWORD | ES_AUTOHSCROLL | WS_TABSTOP, x + 130, *py - 2, 200, 22, 0);
    *py += 28;

    AddLabel(hwnd, L"Read-only", x, *py, 120);
    AddControl(hwnd, WC_EDITW, L"Cannot edit this", WS_EX_CLIENTEDGE, ES_READONLY | ES_AUTOHSCROLL, x + 130, *py - 2, 200, 22, 0);
    *py += 28;

    AddLabel(hwnd, L"Numbers", x, *py, 120);
    AddControl(hwnd, WC_EDITW, L"12345", WS_EX_CLIENTEDGE, ES_NUMBER | ES_AUTOHSCROLL | WS_TABSTOP, x + 130, *py - 2, 200, 22, 0);
    *py += 28;

    AddLabel(hwnd, L"Case filters", x, *py, 120);
    AddControl(hwnd, WC_EDITW, L"UPPER", WS_EX_CLIENTEDGE, ES_UPPERCASE | ES_AUTOHSCROLL | WS_TABSTOP, x + 130, *py - 2, 96, 22, 0);
    AddControl(hwnd, WC_EDITW, L"lower", WS_EX_CLIENTEDGE, ES_LOWERCASE | ES_AUTOHSCROLL | WS_TABSTOP, x + 234, *py - 2, 96, 22, 0);
    *py += 28;

    AddLabel(hwnd, L"Multiline", x, *py, 120);
    hwndEdit = AddControl(hwnd, WC_EDITW,
                          L"Line one\r\nLine two\r\nLine three",
                          WS_EX_CLIENTEDGE,
                          ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL | WS_VSCROLL | WS_HSCROLL | WS_TABSTOP,
                          x + 130, *py - 2, 300, 68, 0);
    if (hwndEdit != NULL)
        SendMessageW(hwndEdit, WM_SETFONT, (WPARAM)g_hBoldFont, (LPARAM)TRUE);
    *py += 76;

    AddLabel(hwnd, L"Rich edit", x, *py, 120);
    AddControl(hwnd, L"RichEdit20W", L"Rich formatted text control", WS_EX_CLIENTEDGE,
               ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP,
               x + 130, *py - 2, 300, 58, 0);
    *py += 66;
}

static void
CreateListControls(HWND hwnd, int x, int *py)
{
    static LPCWSTR items[] = { L"Alpha", L"Beta", L"Gamma", L"Delta" };
    HWND hwndComboEx;
    COMBOBOXEXITEMW item = { 0 };
    static LPCWSTR names[3] = { L"First", L"Second", L"Third" };
    INT_PTR i;

    AddLabel(hwnd, L"ListBox (single)", x, *py, 210);
    AddLabel(hwnd, L"ListBox (multiple)", x + 230, *py, 210);
    FillListBox(AddControl(hwnd, WC_LISTBOXW, L"", WS_EX_CLIENTEDGE, LBS_NOTIFY | WS_VSCROLL | WS_TABSTOP, x, *py + 18, 210, 76, 0), items, 4);
    FillListBox(AddControl(hwnd, WC_LISTBOXW, L"", WS_EX_CLIENTEDGE, LBS_MULTIPLESEL | WS_VSCROLL | WS_TABSTOP, x + 230, *py + 18, 210, 76, 0), items, 4);
    *py += 104;

    AddLabel(hwnd, L"ListBox (extended)", x, *py, 210);
    FillListBox(AddControl(hwnd, WC_LISTBOXW, L"", WS_EX_CLIENTEDGE, LBS_EXTENDEDSEL | WS_VSCROLL | WS_TABSTOP, x, *py + 18, 440, 58, 0), items, 4);
    *py += 86;

    AddLabel(hwnd, L"ComboBox", x, *py, 140);
    AddLabel(hwnd, L"Drop-down list", x + 150, *py, 140);
    AddLabel(hwnd, L"Simple", x + 300, *py, 140);
    FillComboBox(AddControl(hwnd, WC_COMBOBOXW, L"", 0, CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP, x, *py + 18, 140, 100, 0), items, 4);
    FillComboBox(AddControl(hwnd, WC_COMBOBOXW, L"", 0, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, x + 150, *py + 18, 140, 100, 0), items, 4);
    FillComboBox(AddControl(hwnd, WC_COMBOBOXW, L"", 0, CBS_SIMPLE | WS_VSCROLL | WS_TABSTOP, x + 300, *py + 18, 140, 88, 0), items, 4);
    *py += 116;

    AddLabel(hwnd, L"ComboBoxEx", x, *py, 300);
    hwndComboEx = AddControl(hwnd, WC_COMBOBOXEXW, L"", 0, CBS_DROPDOWNLIST | WS_TABSTOP, x, *py + 18, 300, 100, 0);
    if (hwndComboEx != NULL)
    {
        SendMessageW(hwndComboEx, CBEM_SETIMAGELIST, 0, (LPARAM)g_hImageList);
        for (i = 0; i < 3; i++)
        {
            item.mask = CBEIF_TEXT | CBEIF_IMAGE | CBEIF_SELECTEDIMAGE;
            item.iItem = i;
            item.pszText = (LPWSTR)names[i];
            item.iImage = (int)i;
            item.iSelectedImage = (int)i;
            SendMessageW(hwndComboEx, CBEM_INSERTITEMW, 0, (LPARAM)&item);
        }
        SendMessageW(hwndComboEx, CB_SETCURSEL, 0, 0);
    }
    *py += 126;
}

static void
CreateViewControls(HWND hwnd, int x, int *py)
{
    static LPCWSTR columns[] = { L"Name", L"Type", L"Size" };
    static LPCWSTR rows[3][3] =
    {
        { L"Alpha", L"Document", L"12 KB" },
        { L"Beta", L"Picture", L"84 KB" },
        { L"Gamma", L"Folder", L"4 KB" }
    };
    static LPCWSTR tabNames[] = { L"First page", L"Second page", L"Third page" };
    HWND hwndList;
    HWND hwndTree;
    HWND hwndHeader;
    HWND hwndTab;
    HTREEITEM hRoot;
    HTREEITEM hChild;
    LVCOLUMNW column = { 0 };
    LVITEMW item = { 0 };
    HDITEMW headerItem = { 0 };
    TCITEMW tabItem = { 0 };
    UINT i;
    int j;

    AddLabel(hwnd, L"ListView (report) with subitems", x, *py, 440);
    hwndList = AddControl(hwnd, WC_LISTVIEWW, L"", WS_EX_CLIENTEDGE,
                          LVS_REPORT | LVS_SHOWSELALWAYS | WS_VSCROLL | WS_HSCROLL | WS_TABSTOP,
                          x, *py + 18, 440, 108, 0);
    if (hwndList != NULL)
    {
        SendMessageW(hwndList, LVM_SETIMAGELIST, LVSIL_SMALL, (LPARAM)g_hImageList);
        for (i = 0; i < 3; i++)
        {
            column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
            column.pszText = (LPWSTR)columns[i];
            column.cx = (i == 0) ? 150 : 130;
            column.iSubItem = (int)i;
            ListView_InsertColumn(hwndList, (int)i, &column);
        }
        for (i = 0; i < 3; i++)
        {
            item.mask = LVIF_TEXT | LVIF_IMAGE;
            item.iItem = (int)i;
            item.iSubItem = 0;
            item.pszText = (LPWSTR)rows[i][0];
            item.iImage = (int)i;
            ListView_InsertItem(hwndList, &item);
            ListView_SetItemText(hwndList, (int)i, 1, (LPWSTR)rows[i][1]);
            ListView_SetItemText(hwndList, (int)i, 2, (LPWSTR)rows[i][2]);
        }
        ListView_SetExtendedListViewStyle(hwndList, LVS_EX_GRIDLINES | LVS_EX_FULLROWSELECT | LVS_EX_CHECKBOXES);
    }
    *py += 134;

    AddLabel(hwnd, L"TreeView with child items", x, *py, 220);
    AddLabel(hwnd, L"TreeView (plain)", x + 230, *py, 210);
    hwndTree = AddControl(hwnd, WC_TREEVIEWW, L"", WS_EX_CLIENTEDGE,
                          TVS_HASLINES | TVS_LINESATROOT | TVS_HASBUTTONS | TVS_CHECKBOXES | TVS_SHOWSELALWAYS | WS_TABSTOP,
                          x, *py + 18, 210, 122, 0);
    if (hwndTree != NULL)
    {
        TreeView_SetImageList(hwndTree, g_hImageList, TVSIL_NORMAL);
        hRoot = InsertTreeItem(hwndTree, TVI_ROOT, L"Root item", 0);
        hChild = InsertTreeItem(hwndTree, hRoot, L"Child item", 1);
        InsertTreeItem(hwndTree, hChild, L"Grandchild item", 2);
        InsertTreeItem(hwndTree, hRoot, L"Second child", 3);
        InsertTreeItem(hwndTree, TVI_ROOT, L"Another root", 1);
        SendMessageW(hwndTree, TVM_EXPAND, TVE_EXPAND, (LPARAM)hRoot);
    }
    AddControl(hwnd, WC_TREEVIEWW, L"", WS_EX_CLIENTEDGE,
               TVS_HASBUTTONS | TVS_SHOWSELALWAYS | WS_TABSTOP,
               x + 230, *py + 18, 210, 122, 0);
    *py += 148;

    AddLabel(hwnd, L"Header control", x, *py, 440);
    hwndHeader = AddControl(hwnd, WC_HEADERW, L"", WS_EX_CLIENTEDGE, HDS_BUTTONS, x, *py + 18, 440, 22, 0);
    if (hwndHeader != NULL)
    {
        SendMessageW(hwndHeader, HDM_SETIMAGELIST, 0, (LPARAM)g_hImageList);
        for (i = 0; i < 3; i++)
        {
            headerItem.mask = HDI_WIDTH | HDI_TEXT | HDI_FORMAT | HDI_IMAGE;
            headerItem.cxy = 140;
            headerItem.pszText = (LPWSTR)columns[i];
            headerItem.fmt = HDF_LEFT | HDF_STRING | HDF_IMAGE;
            headerItem.iImage = (int)i;
            Header_InsertItem(hwndHeader, (int)i, &headerItem);
        }
    }
    *py += 48;

    AddLabel(hwnd, L"TabControl", x, *py, 440);
    g_hwndTab = AddControl(hwnd, WC_TABCONTROLW, L"", 0, WS_TABSTOP, x, *py + 18, 440, 112, IDC_TAB);
    if (g_hwndTab != NULL)
    {
        SendMessageW(g_hwndTab, TCM_SETIMAGELIST, 0, (LPARAM)g_hImageList);
        for (i = 0; i < 3; i++)
        {
            tabItem.mask = TCIF_TEXT | TCIF_IMAGE;
            tabItem.pszText = (LPWSTR)tabNames[i];
            tabItem.iImage = (int)i;
            TabCtrl_InsertItem(g_hwndTab, (int)i, &tabItem);
        }
    }
    for (j = 0; j < 3; j++)
    {
        g_hwndTabPages[j] = AddControl(hwnd, WC_STATICW,
                                       L"Page content",
                                       0,
                                       SS_CENTER | SS_SUNKEN,
                                       x + 6,
                                       *py + 44,
                                       428,
                                       80,
                                       IDC_TABPAGE_0 + (UINT_PTR)j);
        if (j != 0 && g_hwndTabPages[j] != NULL)
            ShowWindow(g_hwndTabPages[j], SW_HIDE);
    }
    *py += 140;
}

static void
CreateBarControls(HWND hwnd, int x, int *py)
{
    static WCHAR toolbarStrings[] = L"New\0Open\0Save\0";
    WCHAR comboBandText[] = L"Combo band";
    HWND hwndToolbar;
    HWND hwndRebar;
    HWND hwndRebarCombo;
    HWND hwndTrack;
    HWND hwndUpDown;
    HWND hwndSpin;
    HWND hwndPager;
    static LPCWSTR rebarItems[] = { L"Rebar item 1", L"Rebar item 2" };
    TBBUTTON buttons[5] = { 0 };
    REBARBANDINFOW band = { 0 };
    int parts[3] = { 140, 280, -1 };
    int iString;
    int i;

    AddLabel(hwnd, L"ToolBar", x, *py, 440);
    hwndToolbar = AddControl(hwnd, TOOLBARCLASSNAMEW, L"", 0,
                             TBSTYLE_FLAT | TBSTYLE_LIST | TBSTYLE_TOOLTIPS | WS_TABSTOP,
                             x, *py + 18, 440, 28, 0);
    if (hwndToolbar != NULL)
    {
        SendMessageW(hwndToolbar, TB_BUTTONSTRUCTSIZE, (WPARAM)sizeof(TBBUTTON), 0);
        SendMessageW(hwndToolbar, TB_SETIMAGELIST, 0, (LPARAM)g_hImageList);
        iString = (int)SendMessageW(hwndToolbar, TB_ADDSTRINGW, 0, (LPARAM)toolbarStrings);

        for (i = 0; i < 3; i++)
        {
            buttons[i].iBitmap = i;
            buttons[i].idCommand = IDC_TOOLBAR_NEW + i;
            buttons[i].fsState = TBSTATE_ENABLED;
            buttons[i].fsStyle = BTNS_BUTTON;
            buttons[i].iString = iString + i;
        }
        buttons[3].fsStyle = BTNS_SEP;
        buttons[4].iBitmap = 3;
        buttons[4].idCommand = 0;
        buttons[4].fsState = 0;
        buttons[4].fsStyle = BTNS_BUTTON;
        buttons[4].iString = 0;
        SendMessageW(hwndToolbar, TB_ADDBUTTONSW, 3, (LPARAM)buttons);
        SendMessageW(hwndToolbar, TB_ADDBUTTONSW, 2, (LPARAM)(buttons + 3));
        SendMessageW(hwndToolbar, TB_AUTOSIZE, 0, 0);
    }
    *py += 54;

    AddLabel(hwnd, L"ReBar", x, *py, 440);
    hwndRebar = AddControl(hwnd, REBARCLASSNAMEW, L"", 0,
                           RBS_BANDBORDERS | RBS_VARHEIGHT,
                           x, *py + 18, 440, 46, 0);
    if (hwndRebar != NULL)
    {
        hwndRebarCombo = AddControl(hwndRebar, WC_COMBOBOXW, L"", 0,
                                    CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                                    0, 0, 160, 90, 0);
        FillComboBox(hwndRebarCombo, rebarItems, 2);

        band.cbSize = sizeof(band);
        band.fMask = RBBIM_TEXT | RBBIM_CHILD | RBBIM_CHILDSIZE | RBBIM_SIZE;
        band.fStyle = RBBS_CHILDEDGE | RBBS_FIXEDSIZE;
        band.lpText = comboBandText;
        band.cch = (UINT)(sizeof(comboBandText) / sizeof(comboBandText[0]));
        band.hwndChild = hwndRebarCombo;
        band.cxMinChild = 160;
        band.cyMinChild = 22;
        band.cx = 300;
        SendMessageW(hwndRebar, RB_INSERTBANDW, 0, (LPARAM)&band);
    }
    *py += 72;

    AddLabel(hwnd, L"TrackBar", x, *py, 260);
    hwndTrack = AddControl(hwnd, TRACKBAR_CLASSW, L"", 0,
                           TBS_AUTOTICKS | TBS_TOOLTIPS | WS_TABSTOP,
                           x, *py + 18, 280, 42, 0);
    if (hwndTrack != NULL)
    {
        SendMessageW(hwndTrack, TBM_SETRANGE, (WPARAM)TRUE, MAKELPARAM(0, 10));
        SendMessageW(hwndTrack, TBM_SETTICFREQ, 2, 0);
        SendMessageW(hwndTrack, TBM_SETPOS, (WPARAM)TRUE, 4);
    }
    hwndTrack = AddControl(hwnd, TRACKBAR_CLASSW, L"", 0,
                           TBS_AUTOTICKS | TBS_VERT | WS_TABSTOP,
                           x + 300, *py + 18, 42, 92, 0);
    if (hwndTrack != NULL)
    {
        SendMessageW(hwndTrack, TBM_SETRANGE, (WPARAM)TRUE, MAKELPARAM(0, 10));
        SendMessageW(hwndTrack, TBM_SETPOS, (WPARAM)TRUE, 6);
    }
    *py += 118;

    AddLabel(hwnd, L"ProgressBar", x, *py, 440);
    g_hwndProgress = AddControl(hwnd, PROGRESS_CLASSW, L"", 0, PBS_SMOOTH, x, *py + 18, 250, 22, 0);
    if (g_hwndProgress != NULL)
    {
        SendMessageW(g_hwndProgress, PBM_SETRANGE32, 0, 100);
        SendMessageW(g_hwndProgress, PBM_SETPOS, 40, 0);
    }
    hwndTrack = AddControl(hwnd, PROGRESS_CLASSW, L"", 0, PBS_VERTICAL | PBS_SMOOTH, x + 264, *py + 18, 22, 64, 0);
    if (hwndTrack != NULL)
    {
        SendMessageW(hwndTrack, PBM_SETRANGE32, 0, 100);
        SendMessageW(hwndTrack, PBM_SETPOS, 70, 0);
    }
    hwndTrack = AddControl(hwnd, PROGRESS_CLASSW, L"", 0, PBS_MARQUEE, x + 300, *py + 18, 140, 22, 0);
    if (hwndTrack != NULL)
        SendMessageW(hwndTrack, PBM_SETMARQUEE, TRUE, 40);
    *py += 92;

    AddLabel(hwnd, L"UpDown (buddy edit)", x, *py, 220);
    hwndUpDown = AddControl(hwnd, WC_EDITW, L"25", WS_EX_CLIENTEDGE, ES_AUTOHSCROLL | WS_TABSTOP, x, *py + 18, 160, 22, 0);
    hwndSpin = AddControl(hwnd, UPDOWN_CLASSW, L"", 0, UDS_SETBUDDYINT | UDS_ALIGNRIGHT | WS_TABSTOP, x + 160, *py + 18, 20, 22, 0);
    if (hwndSpin != NULL && hwndUpDown != NULL)
    {
        SendMessageW(hwndSpin, UDM_SETBUDDY, (WPARAM)hwndUpDown, 0);
        SendMessageW(hwndSpin, UDM_SETRANGE, 0, MAKELPARAM(100, 0));
    }
    *py += 48;

    AddLabel(hwnd, L"ScrollBar", x, *py, 280);
    AddControl(hwnd, WC_SCROLLBARW, L"", 0, SBS_HORZ, x, *py + 18, 280, 18, 0);
    AddControl(hwnd, WC_SCROLLBARW, L"", 0, SBS_VERT, x + 300, *py + 18, 18, 54, 0);
    *py += 80;

    AddLabel(hwnd, L"Pager", x, *py, 240);
    hwndPager = AddControl(hwnd, WC_PAGESCROLLERW, L"", WS_EX_CLIENTEDGE, PGS_HORZ, x, *py + 18, 240, 42, 0);
    if (hwndPager != NULL)
        AddControl(hwndPager, WC_BUTTONW, L"Paged child", 0, BS_PUSHBUTTON | WS_TABSTOP, 0, 4, 180, 26, 0);
    *py += 68;

    g_hwndStatus = AddControl(hwnd, STATUSCLASSNAMEW, L"Ready", 0, 0, 0, 0, 0, 0, IDC_STATUS);
    if (g_hwndStatus != NULL)
        SendMessageW(g_hwndStatus, SB_SETPARTS, 3, (LPARAM)parts);
}

static void
CreatePickerControls(HWND hwnd, int x, int *py)
{
    SYSTEMTIME time = { 0 };
    HWND hwndPicker;
    HWND hwndIp;

    AddLabel(hwnd, L"DateTimePicker", x, *py, 220);
    AddLabel(hwnd, L"Time picker", x + 230, *py, 210);
    time.wYear = 2026;
    time.wMonth = 11;
    time.wDay = 29;
    hwndPicker = AddControl(hwnd, DATETIMEPICK_CLASSW, L"", 0,
                            DTS_SHORTDATEFORMAT | WS_TABSTOP,
                            x, *py + 18, 210, 24, 0);
    if (hwndPicker != NULL)
        DateTime_SetSystemtime(hwndPicker, GDT_VALID, &time);
    hwndPicker = AddControl(hwnd, DATETIMEPICK_CLASSW, L"", 0,
                            DTS_TIMEFORMAT | DTS_UPDOWN | WS_TABSTOP,
                            x + 230, *py + 18, 210, 24, 0);
    if (hwndPicker != NULL)
        DateTime_SetSystemtime(hwndPicker, GDT_VALID, &time);
    *py += 52;

    AddLabel(hwnd, L"MonthCalendar", x, *py, 220);
    AddLabel(hwnd, L"HotKey", x + 230, *py, 210);
    hwndPicker = AddControl(hwnd, MONTHCAL_CLASSW, L"", 0, WS_TABSTOP, x, *py + 18, 210, 168, 0);
    if (hwndPicker != NULL)
        MonthCal_SetCurSel(hwndPicker, &time);
    AddControl(hwnd, HOTKEY_CLASSW, L"", 0, WS_TABSTOP, x + 230, *py + 18, 200, 24, 0);
    *py += 196;

    AddLabel(hwnd, L"IP Address", x, *py, 220);
    hwndIp = AddControl(hwnd, WC_IPADDRESSW, L"", 0, WS_TABSTOP, x, *py + 18, 200, 24, 0);
    if (hwndIp != NULL)
        SendMessageW(hwndIp, IPM_SETADDRESS, 0, MAKEIPADDRESS(192, 168, 1, 1));
    *py += 52;

    AddLabel(hwnd, L"SysLink", x, *py, 440);
    AddControl(hwnd, WC_LINK, L"<a href=\"https://github.com/KRR1751/MinedowsOS\">MinedowsOS on GitHub</a>",
               0, WS_TABSTOP, x, *py + 18, 440, 22, 0);
    *py += 48;

    AddLabel(hwnd, L"NativeFontCtl", x, *py, 440);
    AddControl(hwnd, WC_NATIVEFONTCTLW, L"Native font control", 0, WS_TABSTOP, x, *py + 18, 440, 22, 0);
    *py += 48;
}

static void
CreateAllControls(HWND hwnd)
{
    int leftY = TESTAPP_LEFT_X;
    int rightY = TESTAPP_LEFT_X;

    AddSection(hwnd, TESTAPP_LEFT_X, &leftY, TESTAPP_COLUMN_WIDTH, L"Buttons");
    CreateButtonControls(hwnd, TESTAPP_LEFT_X, &leftY);

    AddSection(hwnd, TESTAPP_LEFT_X, &leftY, TESTAPP_COLUMN_WIDTH, L"Static controls and frames");
    CreateStaticControls(hwnd, TESTAPP_LEFT_X, &leftY);

    AddSection(hwnd, TESTAPP_LEFT_X, &leftY, TESTAPP_COLUMN_WIDTH, L"Panels and border styles");
    CreatePanelControls(hwnd, TESTAPP_LEFT_X, &leftY);

    AddSection(hwnd, TESTAPP_RIGHT_X, &rightY, TESTAPP_COLUMN_WIDTH, L"Edit controls");
    CreateEditControls(hwnd, TESTAPP_RIGHT_X, &rightY);

    AddSection(hwnd, TESTAPP_RIGHT_X, &rightY, TESTAPP_COLUMN_WIDTH, L"List boxes and combo boxes");
    CreateListControls(hwnd, TESTAPP_RIGHT_X, &rightY);

    AddSection(hwnd, TESTAPP_RIGHT_X, &rightY, TESTAPP_COLUMN_WIDTH, L"List, tree, header and tab views");
    CreateViewControls(hwnd, TESTAPP_RIGHT_X, &rightY);

    AddSection(hwnd, TESTAPP_RIGHT_X, &rightY, TESTAPP_COLUMN_WIDTH, L"Bars and ranges");
    CreateBarControls(hwnd, TESTAPP_RIGHT_X, &rightY);

    AddSection(hwnd, TESTAPP_RIGHT_X, &rightY, TESTAPP_COLUMN_WIDTH, L"Pickers and link");
    CreatePickerControls(hwnd, TESTAPP_RIGHT_X, &rightY);

    g_iContentHeight = (leftY > rightY ? leftY : rightY) + TESTAPP_LEFT_X;
}

static int
GetStatusHeight(void)
{
    RECT rc;

    if (g_hwndStatus == NULL || !GetWindowRect(g_hwndStatus, &rc))
        return 0;

    return rc.bottom - rc.top;
}

static void
UpdateScrollRanges(HWND hwnd)
{
    RECT rc;
    SCROLLINFO si;
    int statusHeight;

    GetClientRect(hwnd, &rc);
    statusHeight = GetStatusHeight();

    si.cbSize = sizeof(si);
    si.fMask = SIF_RANGE | SIF_PAGE;
    si.nMin = 0;
    si.nMax = TESTAPP_CONTENT_WIDTH;
    si.nPage = (UINT)rc.right;
    SetScrollInfo(hwnd, SB_HORZ, &si, TRUE);

    si.nMax = g_iContentHeight;
    si.nPage = (UINT)(rc.bottom - statusHeight);
    SetScrollInfo(hwnd, SB_VERT, &si, TRUE);
}

static void
UpdateStatusBarPos(HWND hwnd)
{
    RECT rc;
    int cy;

    if (g_hwndStatus == NULL)
        return;

    GetClientRect(hwnd, &rc);
    cy = GetStatusHeight();
    SetWindowPos(g_hwndStatus, NULL, 0, rc.bottom - cy, rc.right, cy,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    SendMessageW(g_hwndStatus, WM_SIZE, 0, MAKELPARAM(rc.right, cy));
}

static void
ScrollContent(HWND hwnd, int bar, UINT code, UINT pos)
{
    RECT rc;
    SCROLLINFO si;
    int clientSize;
    int limit;
    int newPos;
    int delta;

    GetClientRect(hwnd, &rc);
    si.cbSize = sizeof(si);
    si.fMask = SIF_POS;
    GetScrollInfo(hwnd, bar, &si);
    newPos = si.nPos;

    if (bar == SB_VERT)
    {
        clientSize = rc.bottom - GetStatusHeight();
        limit = g_iContentHeight - clientSize;
        switch (code)
        {
            case SB_LINEUP: newPos -= 16; break;
            case SB_LINEDOWN: newPos += 16; break;
            case SB_PAGEUP: newPos -= clientSize; break;
            case SB_PAGEDOWN: newPos += clientSize; break;
            case SB_THUMBTRACK:
            case SB_THUMBPOSITION: newPos = (int)pos; break;
            case SB_TOP: newPos = 0; break;
            case SB_BOTTOM: newPos = limit; break;
            default: break;
        }
    }
    else
    {
        clientSize = rc.right;
        limit = TESTAPP_CONTENT_WIDTH - clientSize;
        switch (code)
        {
            case SB_LINELEFT: newPos -= 16; break;
            case SB_LINERIGHT: newPos += 16; break;
            case SB_PAGELEFT: newPos -= clientSize; break;
            case SB_PAGERIGHT: newPos += clientSize; break;
            case SB_THUMBTRACK:
            case SB_THUMBPOSITION: newPos = (int)pos; break;
            default: break;
        }
    }

    if (limit < 0)
        limit = 0;
    if (newPos < 0)
        newPos = 0;
    if (newPos > limit)
        newPos = limit;

    if (bar == SB_VERT)
        delta = newPos - g_iScrollY;
    else
        delta = newPos - g_iScrollX;

    if (delta == 0)
        return;

    ScrollWindowEx(hwnd,
                   bar == SB_HORZ ? -delta : 0,
                   bar == SB_VERT ? -delta : 0,
                   NULL,
                   NULL,
                   NULL,
                   NULL,
                   SW_SCROLLCHILDREN | SW_INVALIDATE | SW_ERASE);

    if (bar == SB_VERT)
        g_iScrollY = newPos;
    else
        g_iScrollX = newPos;

    SetScrollPos(hwnd, bar, newPos, TRUE);
    UpdateStatusBarPos(hwnd);
}

static LRESULT CALLBACK
MainWndProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    switch (uMsg)
    {
        case WM_CREATE:
            CreateAllControls(hwnd);
            UpdateStatusBarPos(hwnd);
            UpdateScrollRanges(hwnd);
            SetTimer(hwnd, 1, 250, NULL);
            return 0;

        case WM_SIZE:
            UpdateStatusBarPos(hwnd);
            UpdateScrollRanges(hwnd);
            return 0;

        case WM_VSCROLL:
            if (lParam == 0)
                ScrollContent(hwnd, SB_VERT, LOWORD(wParam), HIWORD(wParam));
            return 0;

        case WM_HSCROLL:
            if (lParam == 0)
                ScrollContent(hwnd, SB_HORZ, LOWORD(wParam), HIWORD(wParam));
            return 0;

        case WM_TIMER:
            if (g_hwndProgress != NULL)
            {
                g_iProgress += 4;
                if (g_iProgress > 100)
                    g_iProgress = 0;
                SendMessageW(g_hwndProgress, PBM_SETPOS, g_iProgress, 0);
            }
            return 0;

        case WM_COMMAND:
            if (g_hwndStatus != NULL && HIWORD(wParam) == BN_CLICKED)
                SendMessageW(g_hwndStatus, SB_SETTEXTW, 1, (LPARAM)L"Control activated");
            return 0;

        case WM_NOTIFY:
        {
            NMHDR *pnmh = (NMHDR *)lParam;
            int sel;
            int i;

            if (pnmh != NULL && pnmh->hwndFrom == g_hwndTab && pnmh->code == TCN_SELCHANGE)
            {
                sel = TabCtrl_GetCurSel(g_hwndTab);
                for (i = 0; i < 3; i++)
                {
                    if (g_hwndTabPages[i] != NULL)
                        ShowWindow(g_hwndTabPages[i], (i == sel) ? SW_SHOW : SW_HIDE);
                }
            }
            return 0;
        }

        case WM_DRAWITEM:
        {
            DRAWITEMSTRUCT *pdis = (DRAWITEMSTRUCT *)lParam;
            RECT rc;
            HBRUSH hbr;
            COLORREF oldText;

            if (pdis == NULL || pdis->CtlID != IDC_OWNERDRAW)
                break;

            hbr = (HBRUSH)(COLOR_BTNFACE + 1);
            FillRect(pdis->hDC, &pdis->rcItem, hbr);
            DrawEdge(pdis->hDC, &pdis->rcItem,
                     (pdis->itemState & ODS_SELECTED) ? EDGE_SUNKEN : EDGE_RAISED,
                     BF_RECT);

            rc = pdis->rcItem;
            oldText = SetTextColor(pdis->hDC, GetSysColor(COLOR_BTNTEXT));
            SetBkMode(pdis->hDC, TRANSPARENT);
            DrawTextW(pdis->hDC, L"Owner draw", -1, &rc,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SetTextColor(pdis->hDC, oldText);
            return TRUE;
        }

        case WM_DESTROY:
            KillTimer(hwnd, 1);
            PostQuitMessage(0);
            return 0;

        default:
            return DefWindowProcW(hwnd, uMsg, wParam, lParam);
    }

    return DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

int WINAPI
wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, PWSTR lpCmdLine, int nCmdShow)
{
    static const WCHAR mainClass[] = L"MinedowsTestAppMain";
    WNDCLASSEXW wcex = { 0 };
    INITCOMMONCONTROLSEX iccx = { 0 };
    HWND hwnd;
    MSG msg = { 0 };

    (void)hPrevInstance;
    (void)lpCmdLine;

    g_hInstance = hInstance;

    iccx.dwSize = sizeof(iccx);
    iccx.dwICC = ICC_WIN95_CLASSES | ICC_DATE_CLASSES | ICC_USEREX_CLASSES |
                 ICC_COOL_CLASSES | ICC_INTERNET_CLASSES | ICC_PAGESCROLLER_CLASS |
                 ICC_NATIVEFNTCTL_CLASS | ICC_STANDARD_CLASSES | ICC_LINK_CLASS;
    InitCommonControlsEx(&iccx);

    LoadLibraryW(L"riched20.dll");

    wcex.cbSize = sizeof(wcex);
    wcex.style = CS_HREDRAW | CS_VREDRAW;
    wcex.lpfnWndProc = MainWndProc;
    wcex.cbClsExtra = 0;
    wcex.cbWndExtra = 0;
    wcex.hInstance = hInstance;
    wcex.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    wcex.hCursor = LoadCursor(NULL, IDC_ARROW);
    wcex.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wcex.lpszMenuName = NULL;
    wcex.lpszClassName = mainClass;
    wcex.hIconSm = NULL;
    RegisterClassExW(&wcex);

    wcex.lpfnWndProc = PanelWndProc;
    wcex.lpszClassName = TESTAPP_PANEL_CLASS;
    RegisterClassExW(&wcex);

    g_hBoldFont = CreateFontW(16, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                              DEFAULT_PITCH | FF_DONTCARE, L"MS Shell Dlg 2");
    g_hImageList = CreateTestImageList();
    g_hBitmap = CreateTestBitmap();

    hwnd = CreateWindowExW(0,
                           mainClass,
                           L"MinedowsOS Control Test Application",
                           WS_OVERLAPPEDWINDOW | WS_VSCROLL | WS_HSCROLL,
                           CW_USEDEFAULT,
                           CW_USEDEFAULT,
                           1100,
                           760,
                           NULL,
                           NULL,
                           hInstance,
                           NULL);
    if (hwnd == NULL)
        return 1;

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    while (GetMessageW(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_hBitmap != NULL)
        DeleteObject(g_hBitmap);
    if (g_hImageList != NULL)
        ImageList_Destroy(g_hImageList);
    if (g_hBoldFont != NULL)
        DeleteObject(g_hBoldFont);

    return (int)msg.wParam;
}
