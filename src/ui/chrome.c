#include "ui/app.h"
#include "ui/filebrowser.h"
#include "core/util.h"
#include "core/encoding.h"

#include <commctrl.h>
#include <shellapi.h>
#include <windowsx.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define CLR_TOOLBAR_BG RGB(240, 240, 240)
#define CLR_BORDER RGB(166, 166, 166)
#define CLR_ACCENT RGB(58, 110, 165)
#define CLR_HOVER_BG RGB(220, 235, 250)
#define CLR_HOVER_BORDER RGB(134, 182, 232)
#define CLR_TEXT RGB(30, 30, 30)
#define CLR_TEXT_DIS RGB(165, 165, 165)
#define CLR_PANEL_BG RGB(255, 255, 255)
#define CLR_HEADER_BG RGB(230, 236, 243)
#define CLR_TAB_INACTIVE RGB(222, 222, 222)
#define CLR_TAB_HOVER RGB(238, 238, 238)
#define CLR_SELECTION RGB(204, 228, 247)

static const wchar_t *TOOLBAR_CLASS = L"PlexToolbar";
static const wchar_t *LINKBAR_CLASS = L"PlexLinkBar";
static const wchar_t *TABBAR_CLASS = L"PlexTabBar";
static const wchar_t *PANEL_CLASS = L"PlexPanel";
static const wchar_t *STATUS_CLASS = L"PlexStatusBar";
static const wchar_t *QUICKBAR_CLASS = L"PlexQuickBar";
static const wchar_t *TABVIEW_CLASS = L"PlexTabView";
static const wchar_t *SPLITTER_CLASS = L"PlexSplitter";
static const wchar_t *DRAGPREVIEW_CLASS = L"PlexDragPreview";

static HFONT select_ui_font(HDC dc, bool bold, HFONT *old) {
    HFONT f = bold && g_app.font_bold ? g_app.font_bold : g_app.font;
    if (!f) f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    *old = (HFONT)SelectObject(dc, f);
    return *old;
}

static int g_draw_scale = 1;

static void fill_col(HDC dc, int x, int y, int w, int h, COLORREF col) {
    int s = g_draw_scale;
    RECT r = {x * s, y * s, (x + w) * s, (y + h) * s};
    HBRUSH b = CreateSolidBrush(col);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

static void frame_col(HDC dc, int x, int y, int w, int h, COLORREF col, int thick) {
    fill_col(dc, x, y, w, thick, col);
    fill_col(dc, x, y + h - thick, w, thick, col);
    fill_col(dc, x, y, thick, h, col);
    fill_col(dc, x + w - thick, y, thick, h, col);
}

static void line_col(HDC dc, int x0, int y0, int x1, int y1, COLORREF col, int thick) {
    int s = g_draw_scale;
    HPEN pen = CreatePen(PS_SOLID, thick * s, col);
    HGDIOBJ old = SelectObject(dc, pen);
    MoveToEx(dc, x0 * s, y0 * s, NULL);
    LineTo(dc, x1 * s, y1 * s);
    SelectObject(dc, old);
    DeleteObject(pen);
}

static void fill_circle(HDC dc, int cx, int cy, int d, COLORREF col) {
    HBRUSH b = CreateSolidBrush(col);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, cx - d / 2, cy - d / 2, cx - d / 2 + d, cy - d / 2 + d);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(b);
}

static void ellipse_col(HDC dc, int cx, int cy, int rx, int ry, COLORREF col, int thick) {
    int s = g_draw_scale;
    HPEN pen = CreatePen(PS_SOLID, thick * s, col);
    HGDIOBJ op = SelectObject(dc, pen);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, (cx - rx) * s, (cy - ry) * s, (cx + rx) * s, (cy + ry) * s);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(pen);
}

static void draw_text_rect(HDC dc, const wchar_t *text, RECT rc, COLORREF col, UINT flags, bool bold) {
    HFONT old;
    select_ui_font(dc, bold, &old);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, col);
    DrawTextW(dc, text, -1, &rc, flags);
    SelectObject(dc, old);
}

static HDC begin_buffer(HWND hwnd, PAINTSTRUCT *ps, HBITMAP *bmp, HGDIOBJ *old, int *w, int *h) {
    HDC dc = BeginPaint(hwnd, ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    *w = rc.right - rc.left;
    *h = rc.bottom - rc.top;
    if (*w < 1) *w = 1;
    if (*h < 1) *h = 1;
    HDC mem = CreateCompatibleDC(dc);
    /* Use a 32bpp top-down DIB so GDI ClearType stays enabled in the offscreen buffer. */
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof bmi);
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = *w;
    bmi.bmiHeader.biHeight = -*h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    *bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!*bmp) *bmp = CreateCompatibleBitmap(dc, *w, *h);
    *old = SelectObject(mem, *bmp);
    return mem;
}

static void end_buffer(HWND hwnd, PAINTSTRUCT *ps, HDC mem, HBITMAP bmp, HGDIOBJ old, int w, int h) {
    BitBlt(ps->hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, ps);
}

/* ---------------- Toolbar ---------------- */

typedef struct {
    int id;
    const wchar_t *label;
    const wchar_t *tip;
    bool sep_before;
    bool dropdown;
} ToolbarItem;

static const ToolbarItem g_tb_items[] = {
    {IDM_FILE_NEW_SESSION, NULL, L"新建会话 (Alt+N)", false, false},
    {IDM_VIEW_PANEL, NULL, L"会话 (Alt+O)", true, false},
    {IDM_VIEW_SPLIT_H, L"左右分屏", L"左右分屏 (Alt+H)", true, false},
    {IDM_VIEW_SPLIT_V, L"上下分屏", L"上下分屏 (Alt+V)", false, false},
    {IDM_EDIT_COPY, L"复制", L"复制选区 (Ctrl+Insert / Ctrl+Shift+C)", true, false},
    {IDM_EDIT_PASTE, L"粘贴", L"粘贴 (Shift+Insert / Ctrl+V)", false, false},
    {IDM_EDIT_FIND, L"查找", L"查找 (Ctrl+F)", false, false},
    {IDM_VIEW_COLOR_SCHEME, NULL, L"配色方案", true, true},
    {IDM_VIEW_ENCODING, NULL, L"编码", false, true},
    {IDM_VIEW_FONT_SIZE, NULL, L"字体大小", false, true},
    {IDM_TOOLS_LOG, L"日志", L"日志记录 (Alt+L)", true, false},
    {IDM_TOOLS_NOTIFY_DONE, L"提醒", L"命令执行完成后提醒", false, false},
    {IDM_VIEW_FILEPANEL, L"文件", L"文件浏览 (SFTP 上传/下载/编辑)", false, false},
    {IDM_TOOLS_XFTP, L"Xftp", L"用 Xftp 打开当前会话 (SFTP)", false, false},
    {IDM_TOOLS_DISCONNECT, L"断开", L"断开连接 (Alt+D)", false, false},
};
#define TB_COUNT ((int)(sizeof(g_tb_items) / sizeof(g_tb_items[0])))

static RECT g_tb_rc[TB_COUNT];
static RECT g_tb_tip_rc[TB_COUNT];
static RECT g_tb_arrow_rc;
static int g_tb_hover = -1;
static bool g_tb_arrow_hover = false;
static bool g_tb_tracking = false;
static HWND g_tb_tip = NULL;
static int g_tb_tip_count = 0;

int chrome_toolbar_height(void) {
    return g_app.show_toolbar ? MulDiv(23, g_app.dpi, 96) : 0;
}

static int toolbar_icon_size(void) {
    int s = MulDiv(17, g_app.dpi, 96);
    return s < 14 ? 14 : s;
}

static bool toolbar_enabled(int id) {
    Pane *p = App_ActivePane();
    bool has = p != NULL;
    bool conn = p && session_connected(p->session);
    switch (id) {
        case IDM_EDIT_COPY: return has && p->sel_active;
        case IDM_EDIT_PASTE: return conn;
        case IDM_TOOLS_LOG: return conn;
        case IDM_TOOLS_NOTIFY_DONE: return conn || (p && p->cmd_notify_armed);
        case IDM_TOOLS_XFTP: return p && p->has_profile && p->profile.protocol == PLEX_PROTO_SSH && p->profile.host[0];
        case IDM_TOOLS_DISCONNECT: return p && p->session && p->state != SS_IDLE && p->state != SS_DISCONNECTED && p->state != SS_FAILED;
        case IDM_VIEW_SPLIT_H:
        case IDM_VIEW_SPLIT_V: return has;
        case IDM_VIEW_COLOR_SCHEME:
        case IDM_VIEW_FONT_SIZE: return has;
        case IDM_VIEW_ENCODING: return has && p && p->has_profile;
        default: return true;
    }
}

static void toolbar_calc(HWND hwnd) {
    HDC dc = GetDC(hwnd);
    HFONT old;
    select_ui_font(dc, false, &old);
    int x = 3;
    int isz = toolbar_icon_size();
    int pad = MulDiv(4, g_app.dpi, 96);
    int arrow_w = MulDiv(13, g_app.dpi, 96);
    SetRectEmpty(&g_tb_arrow_rc);
    for (int i = 0; i < TB_COUNT; i++) {
        if (g_tb_items[i].sep_before) x += 6;
        int w;
        if (g_tb_items[i].dropdown) {
            w = pad + isz + arrow_w;
        } else if (g_tb_items[i].label && g_tb_items[i].label[0]) {
            SIZE sz;
            GetTextExtentPoint32W(dc, g_tb_items[i].label, (int)wcslen(g_tb_items[i].label), &sz);
            w = 4 + isz + 3 + sz.cx + 5;
        } else {
            w = isz + pad * 2;
        }
        g_tb_rc[i].left = x;
        g_tb_rc[i].top = 1;
        g_tb_rc[i].right = x + w;
        g_tb_rc[i].bottom = chrome_toolbar_height() - 1;
        x += w;
        if (g_tb_items[i].id == IDM_VIEW_PANEL) {
            g_tb_arrow_rc.left = x;
            g_tb_arrow_rc.top = 1;
            g_tb_arrow_rc.right = x + arrow_w;
            g_tb_arrow_rc.bottom = g_tb_rc[i].bottom;
            x += arrow_w;
        }
    }
    SelectObject(dc, old);
    ReleaseDC(hwnd, dc);
}

static void toolbar_sync_tips(HWND hwnd) {
    if (!g_tb_tip) return;
    bool same = g_tb_tip_count == TB_COUNT;
    if (same) {
        for (int i = 0; i < TB_COUNT; i++) {
            if (!EqualRect(&g_tb_tip_rc[i], &g_tb_rc[i])) {
                same = false;
                break;
            }
        }
    }
    if (same) return;
    for (int i = 1; i <= g_tb_tip_count; i++) {
        TOOLINFOW ti;
        memset(&ti, 0, sizeof ti);
        ti.cbSize = sizeof ti;
        ti.hwnd = hwnd;
        ti.uId = (UINT_PTR)i;
        SendMessageW(g_tb_tip, TTM_DELTOOLW, 0, (LPARAM)&ti);
    }
    g_tb_tip_count = 0;
    for (int i = 0; i < TB_COUNT; i++) {
        TOOLINFOW ti;
        memset(&ti, 0, sizeof ti);
        ti.cbSize = sizeof ti;
        ti.uFlags = TTF_SUBCLASS;
        ti.hwnd = hwnd;
        ti.uId = (UINT_PTR)(i + 1);
        ti.rect = g_tb_rc[i];
        ti.lpszText = (LPWSTR)g_tb_items[i].tip;
        if (SendMessageW(g_tb_tip, TTM_ADDTOOLW, 0, (LPARAM)&ti)) {
            g_tb_tip_rc[i] = g_tb_rc[i];
            g_tb_tip_count++;
        }
    }
}

static void tb_fill(HDC dc, int x, int y, int w, int h, COLORREF c) {
    fill_col(dc, x, y, w, h, c);
}

/* Pixel-aligned toolbar icons drawn on a 16-unit grid, rasterized at the target pixel size. */
static void draw_tool_icon16(HDC dc, int id, int x, int y, bool disabled, bool active) {
    COLORREF blue = disabled ? RGB(170, 170, 170) : RGB(58, 110, 165);
    COLORREF lblue = disabled ? RGB(205, 205, 205) : RGB(176, 205, 235);
    COLORREF green = disabled ? RGB(170, 170, 170) : RGB(40, 160, 80);
    COLORREF yellow = disabled ? RGB(180, 180, 180) : RGB(240, 190, 40);
    COLORREF red = disabled ? RGB(170, 170, 170) : RGB(205, 60, 50);
    COLORREF white = RGB(255, 255, 255);
    COLORREF gray = disabled ? RGB(170, 170, 170) : RGB(120, 120, 120);
    switch (id) {
        case IDM_FILE_NEW_SESSION:
            frame_col(dc, x + 1, y + 2, 12, 9, blue, 1);
            tb_fill(dc, x + 2, y + 3, 10, 7, white);
            tb_fill(dc, x + 3, y + 4, 8, 1, lblue);
            tb_fill(dc, x + 11, y + 11, 4, 2, green);
            tb_fill(dc, x + 12, y + 10, 2, 4, green);
            break;
        case IDM_FILE_QUICK_CONNECT: {
            POINT pts[7] = {{x + 9, y + 1}, {x + 4, y + 9}, {x + 8, y + 9}, {x + 6, y + 15},
                            {x + 12, y + 7}, {x + 8, y + 7}, {x + 10, y + 1}};
            int s = g_draw_scale;
            for (int i = 0; i < 7; i++) {
                pts[i].x *= s;
                pts[i].y *= s;
            }
            HBRUSH b = CreateSolidBrush(yellow);
            HGDIOBJ ob = SelectObject(dc, b);
            HPEN p = CreatePen(PS_SOLID, s, disabled ? gray : RGB(190, 130, 10));
            HGDIOBJ op = SelectObject(dc, p);
            Polygon(dc, pts, 7);
            SelectObject(dc, op);
            SelectObject(dc, ob);
            DeleteObject(p);
            DeleteObject(b);
            break;
        }
        case IDM_VIEW_PANEL:
            frame_col(dc, x + 1, y + 2, 14, 12, blue, 1);
            tb_fill(dc, x + 2, y + 3, 4, 10, lblue);
            tb_fill(dc, x + 7, y + 4, 6, 1, blue);
            tb_fill(dc, x + 7, y + 7, 5, 1, blue);
            tb_fill(dc, x + 7, y + 10, 6, 1, blue);
            break;
        case IDM_VIEW_SPLIT_H:
            frame_col(dc, x + 1, y + 2, 14, 12, blue, 1);
            tb_fill(dc, x + 2, y + 3, 6, 10, lblue);
            tb_fill(dc, x + 9, y + 3, 5, 10, white);
            line_col(dc, x + 8, y + 2, x + 8, y + 13, blue, 1);
            break;
        case IDM_VIEW_SPLIT_V:
            frame_col(dc, x + 1, y + 2, 14, 12, blue, 1);
            tb_fill(dc, x + 2, y + 3, 12, 5, lblue);
            tb_fill(dc, x + 2, y + 9, 12, 4, white);
            line_col(dc, x + 1, y + 8, x + 14, y + 8, blue, 1);
            break;
        case IDM_EDIT_COPY:
            frame_col(dc, x + 6, y + 2, 8, 10, gray, 1);
            tb_fill(dc, x + 7, y + 3, 6, 8, white);
            frame_col(dc, x + 2, y + 5, 9, 10, blue, 1);
            tb_fill(dc, x + 3, y + 6, 7, 8, white);
            tb_fill(dc, x + 4, y + 8, 5, 1, blue);
            tb_fill(dc, x + 4, y + 11, 5, 1, blue);
            break;
        case IDM_EDIT_PASTE:
            frame_col(dc, x + 3, y + 2, 10, 13, blue, 1);
            tb_fill(dc, x + 4, y + 3, 8, 11, white);
            tb_fill(dc, x + 6, y + 1, 4, 3, gray);
            tb_fill(dc, x + 5, y + 7, 6, 1, blue);
            tb_fill(dc, x + 5, y + 10, 6, 1, blue);
            tb_fill(dc, x + 5, y + 13, 4, 1, blue);
            break;
        case IDM_EDIT_FIND:
            frame_col(dc, x + 2, y + 2, 9, 9, blue, 1);
            tb_fill(dc, x + 4, y + 4, 5, 5, white);
            line_col(dc, x + 10, y + 10, x + 14, y + 14, blue, 2);
            break;
        case IDM_TOOLS_LOG: {
            COLORREF lc = active ? RGB(30, 150, 70) : blue;
            frame_col(dc, x + 3, y + 1, 10, 14, lc, 1);
            tb_fill(dc, x + 4, y + 2, 8, 12, active ? RGB(235, 248, 238) : white);
            tb_fill(dc, x + 5, y + 4, 6, 1, lc);
            tb_fill(dc, x + 5, y + 7, 6, 1, lc);
            tb_fill(dc, x + 5, y + 10, 6, 1, lc);
            tb_fill(dc, x + 5, y + 13, 4, 1, lc);
            if (active && !disabled) tb_fill(dc, x + 11, y + 1, 3, 3, red);
            break;
        }
        case IDM_TOOLS_NOTIFY_DONE: {
            COLORREF bell = disabled ? RGB(165, 165, 165) : (active ? RGB(205, 120, 15) : blue);
            COLORREF bellfill = disabled ? RGB(212, 212, 212) : (active ? RGB(255, 208, 110) : lblue);
            tb_fill(dc, x + 7, y + 1, 2, 2, bell);
            tb_fill(dc, x + 6, y + 3, 4, 1, bell);
            tb_fill(dc, x + 5, y + 4, 6, 1, bell);
            tb_fill(dc, x + 4, y + 5, 8, 5, bellfill);
            tb_fill(dc, x + 4, y + 5, 1, 5, bell);
            tb_fill(dc, x + 11, y + 5, 1, 5, bell);
            tb_fill(dc, x + 3, y + 10, 10, 2, bell);
            tb_fill(dc, x + 7, y + 13, 2, 2, bell);
            if (active && !disabled) tb_fill(dc, x + 1, y + 1, 3, 3, red);
            break;
        }
        case IDM_VIEW_FILEPANEL: {
            COLORREF fold = disabled ? RGB(170, 170, 170) : (active ? RGB(205, 150, 30) : RGB(220, 170, 50));
            tb_fill(dc, x + 1, y + 3, 13, 2, fold);
            tb_fill(dc, x + 1, y + 2, 6, 2, fold);
            frame_col(dc, x + 2, y + 5, 12, 9, blue, 1);
            tb_fill(dc, x + 3, y + 6, 10, 7, white);
            tb_fill(dc, x + 3, y + 6, 10, 1, lblue);
            break;
        }
        case IDM_TOOLS_XFTP: {
            COLORREF xgreen = disabled ? RGB(170, 170, 170) : RGB(40, 150, 80);
            line_col(dc, x + 2, y + 4, x + 12, y + 4, blue, 2);
            line_col(dc, x + 9, y + 2, x + 12, y + 4, blue, 2);
            line_col(dc, x + 9, y + 6, x + 12, y + 4, blue, 2);
            line_col(dc, x + 14, y + 11, x + 4, y + 11, xgreen, 2);
            line_col(dc, x + 7, y + 9, x + 4, y + 11, xgreen, 2);
            line_col(dc, x + 7, y + 13, x + 4, y + 11, xgreen, 2);
            break;
        }
        case IDM_TOOLS_DISCONNECT:
            line_col(dc, x + 3, y + 3, x + 12, y + 12, red, 2);
            line_col(dc, x + 12, y + 3, x + 3, y + 12, red, 2);
            break;
        case IDM_VIEW_COLOR_SCHEME:
            frame_col(dc, x + 2, y + 2, 6, 6, blue, 1);
            tb_fill(dc, x + 3, y + 3, 4, 4, RGB(200, 200, 200));
            frame_col(dc, x + 8, y + 2, 6, 6, blue, 1);
            tb_fill(dc, x + 9, y + 3, 4, 4, white);
            frame_col(dc, x + 2, y + 8, 6, 6, blue, 1);
            tb_fill(dc, x + 3, y + 9, 4, 4, blue);
            frame_col(dc, x + 8, y + 8, 6, 6, blue, 1);
            tb_fill(dc, x + 9, y + 9, 4, 4, yellow);
            break;
        case IDM_VIEW_ENCODING:
            ellipse_col(dc, x + 8, y + 8, 6, 6, blue, 1);
            ellipse_col(dc, x + 8, y + 8, 3, 6, blue, 1);
            line_col(dc, x + 2, y + 8, x + 14, y + 8, blue, 1);
            line_col(dc, x + 3, y + 5, x + 13, y + 5, blue, 1);
            line_col(dc, x + 3, y + 11, x + 13, y + 11, blue, 1);
            break;
        case IDM_VIEW_FONT_SIZE:
            line_col(dc, x + 11, y + 2, x + 7, y + 14, blue, 1);
            line_col(dc, x + 11, y + 2, x + 15, y + 14, blue, 1);
            line_col(dc, x + 8, y + 10, x + 14, y + 10, blue, 1);
            line_col(dc, x + 4, y + 7, x + 2, y + 14, blue, 1);
            line_col(dc, x + 4, y + 7, x + 6, y + 14, blue, 1);
            line_col(dc, x + 3, y + 12, x + 5, y + 12, blue, 1);
            break;
        default:
            frame_col(dc, x + 2, y + 2, 12, 12, gray, 1);
            break;
    }
    (void)id;
}

static void draw_tool_icon_scaled(HDC dc, int id, int x, int y, int size, bool disabled, bool active, COLORREF bg) {
    if (size < 8) size = 8;
    if (size <= 16) {
        draw_tool_icon16(dc, id, x, y, disabled, active);
        return;
    }
    /* Scaled DPI: render the 16-unit icon at 4x into a DIB, then area-average down
       to the exact target pixel size so edges stay smooth without StretchBlt blur. */
    const int SS = 4;
    const int SW = 16 * SS;
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof bmi);
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = SW;
    bmi.bmiHeader.biHeight = -SW;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(mem);
        draw_tool_icon16(dc, id, x, y, disabled, active);
        return;
    }
    HGDIOBJ old = SelectObject(mem, bmp);
    HBRUSH br = CreateSolidBrush(bg);
    RECT r = {0, 0, SW, SW};
    FillRect(mem, &r, br);
    DeleteObject(br);
    g_draw_scale = SS;
    draw_tool_icon16(mem, id, 0, 0, disabled, active);
    g_draw_scale = 1;
    SelectObject(mem, old);
    DeleteDC(mem);

    unsigned char *dst = xcalloc((size_t)size * (size_t)size, 4);
    const unsigned char *src = (const unsigned char *)bits;
    for (int dy = 0; dy < size; dy++) {
        float fy0 = (float)dy * (float)SW / (float)size;
        float fy1 = (float)(dy + 1) * (float)SW / (float)size;
        int iy0 = (int)fy0;
        int iy1 = (int)(fy1 - 0.0001f) + 1;
        if (iy1 > SW) iy1 = SW;
        for (int dx = 0; dx < size; dx++) {
            float fx0 = (float)dx * (float)SW / (float)size;
            float fx1 = (float)(dx + 1) * (float)SW / (float)size;
            int ix0 = (int)fx0;
            int ix1 = (int)(fx1 - 0.0001f) + 1;
            if (ix1 > SW) ix1 = SW;
            float wsum = 0.0f, sb = 0.0f, sg = 0.0f, sr = 0.0f;
            for (int sy = iy0; sy < iy1; sy++) {
                float wy0 = (float)sy > fy0 ? (float)sy : fy0;
                float wy1 = (float)(sy + 1) < fy1 ? (float)(sy + 1) : fy1;
                float wy = wy1 - wy0;
                if (wy <= 0.0f) continue;
                for (int sx = ix0; sx < ix1; sx++) {
                    float wx0 = (float)sx > fx0 ? (float)sx : fx0;
                    float wx1 = (float)(sx + 1) < fx1 ? (float)(sx + 1) : fx1;
                    float wx = wx1 - wx0;
                    if (wx <= 0.0f) continue;
                    float wt = wx * wy;
                    const unsigned char *px = src + ((size_t)sy * SW + (size_t)sx) * 4;
                    sb += px[0] * wt;
                    sg += px[1] * wt;
                    sr += px[2] * wt;
                    wsum += wt;
                }
            }
            unsigned char *o = dst + ((size_t)dy * size + (size_t)dx) * 4;
            if (wsum > 0.0f) {
                o[0] = (unsigned char)(sb / wsum + 0.5f);
                o[1] = (unsigned char)(sg / wsum + 0.5f);
                o[2] = (unsigned char)(sr / wsum + 0.5f);
            }
            o[3] = 255;
        }
    }
    DeleteObject(bmp);
    BITMAPINFO dbmi;
    memset(&dbmi, 0, sizeof dbmi);
    dbmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    dbmi.bmiHeader.biWidth = size;
    dbmi.bmiHeader.biHeight = -size;
    dbmi.bmiHeader.biPlanes = 1;
    dbmi.bmiHeader.biBitCount = 32;
    dbmi.bmiHeader.biCompression = BI_RGB;
    StretchDIBits(dc, x, y, size, size, 0, 0, size, size, dst, &dbmi, DIB_RGB_COLORS, SRCCOPY);
    free(dst);
}

typedef struct {
    char (*items)[128];
    int count;
    int cap;
} ToolbarFolders;

static void toolbar_add_folder(ToolbarFolders *fl, const char *folder) {
    if (!folder || !folder[0]) return;
    for (int i = 0; i < fl->count; i++) {
        if (str_ieq(fl->items[i], folder)) return;
    }
    if (fl->count >= fl->cap) return;
    str_copy(fl->items[fl->count], 128, folder);
    fl->count++;
    const char *slash = strrchr(folder, '/');
    if (slash && slash != folder) {
        char parent[128];
        size_t n = (size_t)(slash - folder);
        if (n >= sizeof parent) n = sizeof parent - 1;
        memcpy(parent, folder, n);
        parent[n] = 0;
        toolbar_add_folder(fl, parent);
    }
}

static bool toolbar_folder_child(const char *f, const char *parent, const char **leaf) {
    if (!parent[0]) {
        if (strchr(f, '/')) return false;
        if (leaf) *leaf = f;
        return true;
    }
    size_t n = strlen(parent);
    if (_strnicmp(f, parent, n) != 0) return false;
    if (f[n] != '/') return false;
    const char *rest = f + n + 1;
    if (!rest[0] || strchr(rest, '/')) return false;
    if (leaf) *leaf = rest;
    return true;
}

static int toolbar_menu_populate(HMENU m, ToolbarFolders *fl, const char *folder) {
    int child_count = 0, sess_count = 0;
    for (int i = 0; i < fl->count; i++) {
        if (toolbar_folder_child(fl->items[i], folder, NULL)) child_count++;
    }
    for (int i = 0; i < g_app.cfg->profile_count; i++) {
        if (str_ieq(g_app.cfg->profiles[i].folder, folder)) sess_count++;
    }
    for (int i = 0; i < fl->count; i++) {
        const char *leaf = NULL;
        if (!toolbar_folder_child(fl->items[i], folder, &leaf)) continue;
        HMENU sub = CreatePopupMenu();
        if (!sub) continue;
        toolbar_menu_populate(sub, fl, fl->items[i]);
        wchar_t *wl = utf8_to_wide(leaf);
        AppendMenuW(m, MF_POPUP, (UINT_PTR)sub, wl);
        free(wl);
    }
    if (child_count > 0 && sess_count > 0) AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    for (int i = 0; i < g_app.cfg->profile_count; i++) {
        if (!str_ieq(g_app.cfg->profiles[i].folder, folder)) continue;
        const char *nm = g_app.cfg->profiles[i].name[0] ? g_app.cfg->profiles[i].name : "（未命名）";
        wchar_t *wn = utf8_to_wide(nm);
        AppendMenuW(m, MF_STRING, (UINT_PTR)(100 + i), wn);
        free(wn);
    }
    if (child_count == 0 && sess_count == 0 && folder[0]) {
        AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"（空）");
    }
    return child_count + sess_count;
}

static void toolbar_open_session_menu(HWND hwnd) {
    if (!g_app.cfg) return;
    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING, 1, L"打开(&O)...\tAlt+O");
    AppendMenuW(m, MF_STRING, 2, L"本地Shell(&L)");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    ToolbarFolders fl;
    memset(&fl, 0, sizeof fl);
    fl.cap = PLEX_MAX_PROFILES;
    fl.items = xcalloc((size_t)fl.cap, 128);
    if (fl.items) {
        for (int i = 0; i < g_app.cfg->session_folder_count; i++) {
            toolbar_add_folder(&fl, g_app.cfg->session_folders[i]);
        }
        for (int i = 0; i < g_app.cfg->profile_count; i++) {
            toolbar_add_folder(&fl, g_app.cfg->profiles[i].folder);
        }
        toolbar_menu_populate(m, &fl, "");
        free(fl.items);
    }
    if (g_app.cfg->profile_count == 0) {
        AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"（无会话）");
    }
    RECT ar = g_tb_arrow_rc;
    POINT pt = {ar.left, ar.bottom};
    ClientToScreen(hwnd, &pt);
    SetForegroundWindow(g_app.main);
    int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, 0,
                                  g_app.main, NULL);
    DestroyMenu(m);
    PostMessageW(g_app.main, WM_NULL, 0, 0);
    if (cmd == 1) {
        dialogs_show_sessions(g_app.main);
    } else if (cmd == 2) {
        PostMessageW(g_app.main, WM_COMMAND, (WPARAM)IDM_TAB_NEW, 0);
    } else if (cmd >= 100) {
        int idx = cmd - 100;
        if (idx >= 0 && idx < g_app.cfg->profile_count) {
            App_ConnectInActivePaneOrNewTab(&g_app.cfg->profiles[idx], true);
        }
    }
}

static void toolbar_restore_focus(void) {
    Pane *ap = App_ActivePane();
    if (ap && ap->hwnd) SetFocus(ap->hwnd);
}

static void toolbar_open_color_menu(HWND hwnd, RECT r) {
    int count = 0;
    const PlexTheme *presets = plex_theme_presets(&count);
    if (!presets || count <= 0) return;
    const PlexTheme *cur = pane_theme(App_ActivePane());
    int cur_idx = cur ? plex_theme_find(cur->id) : 0;
    HMENU m = CreatePopupMenu();
    if (!m) return;
    for (int i = 0; i < count; i++) {
        AppendMenuW(m, MF_STRING, (UINT_PTR)(i + 1), presets[i].name ? presets[i].name : L"");
        CheckMenuItem(m, (UINT)(i + 1), MF_BYCOMMAND | (i == cur_idx ? MF_CHECKED : MF_UNCHECKED));
    }
    POINT pt = {r.left, r.bottom};
    ClientToScreen(hwnd, &pt);
    SetForegroundWindow(g_app.main);
    int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, 0,
                                  g_app.main, NULL);
    DestroyMenu(m);
    PostMessageW(g_app.main, WM_NULL, 0, 0);
    if (cmd >= 1 && cmd <= count) {
        App_SetColorScheme(presets[cmd - 1].id);
        App_ToolbarRefresh();
    }
    toolbar_restore_focus();
}

static void toolbar_open_encoding_menu(HWND hwnd, RECT r) {
    int count = 0;
    const PlexEncoding *encs = plex_encoding_list(&count);
    if (!encs || count <= 0) return;
    int cur_idx = plex_encoding_find(App_ActiveEncoding());
    if (cur_idx < 0) cur_idx = 0;
    HMENU m = CreatePopupMenu();
    if (!m) return;
    for (int i = 0; i < count; i++) {
        AppendMenuW(m, MF_STRING, (UINT_PTR)(i + 1), encs[i].name ? encs[i].name : L"");
        CheckMenuItem(m, (UINT)(i + 1), MF_BYCOMMAND | (i == cur_idx ? MF_CHECKED : MF_UNCHECKED));
    }
    POINT pt = {r.left, r.bottom};
    ClientToScreen(hwnd, &pt);
    SetForegroundWindow(g_app.main);
    int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, 0,
                                  g_app.main, NULL);
    DestroyMenu(m);
    PostMessageW(g_app.main, WM_NULL, 0, 0);
    if (cmd >= 1 && cmd <= count) {
        App_SetEncoding(encs[cmd - 1].id);
        App_ToolbarRefresh();
    }
    toolbar_restore_focus();
}

static void toolbar_open_font_menu(HWND hwnd, RECT r) {
    POINT pt = {r.left, r.bottom};
    ClientToScreen(hwnd, &pt);
    HWND owner = g_app.main ? g_app.main : hwnd;
    dialogs_show_font_popup(owner, pt.x, pt.y);
}

static LRESULT CALLBACK toolbar_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {    switch (msg) {
        case WM_CREATE:
            g_tb_tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                                       CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, hwnd, NULL,
                                       g_app.inst, NULL);
            if (g_tb_tip) SendMessageW(g_tb_tip, TTM_SETDELAYTIME, TTDT_INITIAL, MAKELPARAM(350, 0));
            g_tb_tip_count = 0;
            return 0;
        case WM_DESTROY:
            if (g_tb_tip) {
                if (IsWindow(g_tb_tip)) DestroyWindow(g_tb_tip);
                g_tb_tip = NULL;
            }
            g_tb_tip_count = 0;
            return 0;
        case WM_SIZE:
            toolbar_calc(hwnd);
            toolbar_sync_tips(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HBITMAP bmp;
            HGDIOBJ old;
            int w, h;
            HDC dc = begin_buffer(hwnd, &ps, &bmp, &old, &w, &h);
            toolbar_calc(hwnd);
            toolbar_sync_tips(hwnd);
            HBRUSH bg = CreateSolidBrush(CLR_TOOLBAR_BG);
            FillRect(dc, &ps.rcPaint, bg);
            RECT all = {0, 0, w, h};
            FillRect(dc, &all, bg);
            DeleteObject(bg);
            fill_col(dc, 0, 0, w, 1, RGB(255, 255, 255));
            fill_col(dc, 0, h - 1, w, 1, CLR_BORDER);
            int isz = toolbar_icon_size();
            int sy = MulDiv(4, g_app.dpi, 96);
            int arrow_w = MulDiv(13, g_app.dpi, 96);
            int icon_pad = MulDiv(4, g_app.dpi, 96);
            int panel_idx = -1;
            for (int i = 0; i < TB_COUNT; i++) {
                if (g_tb_items[i].id == IDM_VIEW_PANEL) panel_idx = i;
            }
            for (int i = 0; i < TB_COUNT; i++) {
                if (g_tb_items[i].sep_before) {
                    int sx = g_tb_rc[i].left - 4;
                    line_col(dc, sx, sy, sx, h - sy, RGB(190, 190, 190), 1);
                    line_col(dc, sx + 1, sy, sx + 1, h - sy, RGB(255, 255, 255), 1);
                }
                RECT r = g_tb_rc[i];
                bool en = toolbar_enabled(g_tb_items[i].id);
                bool checked = false;
                bool is_panel = g_tb_items[i].id == IDM_VIEW_PANEL;
                if (is_panel) checked = g_app.show_panel;
                bool is_filepanel = g_tb_items[i].id == IDM_VIEW_FILEPANEL;
                if (is_filepanel) checked = g_app.show_filepanel;
                Pane *ap = App_ActivePane();
                bool log_active = g_tb_items[i].id == IDM_TOOLS_LOG && ap && ap->logging && session_log_active(ap->session);
                bool notify_active = g_tb_items[i].id == IDM_TOOLS_NOTIFY_DONE && ap && ap->cmd_notify_armed;
                if (log_active || notify_active) checked = true;
                COLORREF icon_bg = CLR_TOOLBAR_BG;
                bool hover = g_tb_hover == i && en;
                bool active_hover = is_panel ? (hover || g_tb_arrow_hover) : hover;
                RECT br = r;
                if (is_panel && !IsRectEmpty(&g_tb_arrow_rc)) br.right = g_tb_arrow_rc.right;
                COLORREF active_border = log_active ? RGB(90, 170, 110)
                                           : notify_active ? RGB(220, 160, 60)
                                                           : CLR_HOVER_BORDER;
                if (active_hover) {
                    icon_bg = CLR_HOVER_BG;
                    fill_col(dc, br.left, br.top, br.right - br.left, br.bottom - br.top, icon_bg);
                    frame_col(dc, br.left, br.top, br.right - br.left, br.bottom - br.top, active_border, 1);
                } else if (checked) {
                    icon_bg = log_active ? RGB(223, 242, 228)
                                        : notify_active ? RGB(255, 244, 214)
                                                        : RGB(226, 236, 248);
                    fill_col(dc, br.left, br.top, br.right - br.left, br.bottom - br.top, icon_bg);
                    frame_col(dc, br.left, br.top, br.right - br.left, br.bottom - br.top,
                              log_active ? RGB(110, 185, 130)
                                         : notify_active ? RGB(225, 180, 90)
                                                         : RGB(180, 200, 225),
                              1);
                }
                bool has_label = g_tb_items[i].label && g_tb_items[i].label[0];
                bool is_dd = g_tb_items[i].dropdown;
                int ix;
                if (is_dd) ix = r.left + icon_pad;
                else if (has_label) ix = r.left + 4;
                else ix = r.left + (r.right - r.left - isz) / 2;
                draw_tool_icon_scaled(dc, g_tb_items[i].id, ix,
                                      r.top + (r.bottom - r.top) / 2 - isz / 2, isz, !en,
                                      log_active || notify_active || (is_filepanel && g_app.show_filepanel), icon_bg);
                if (is_dd) {
                    int cx = r.right - arrow_w / 2;
                    int cy = (r.top + r.bottom) / 2;
                    int hw = MulDiv(4, g_app.dpi, 96);
                    if (hw < 3) hw = 3;
                    int hh = MulDiv(2, g_app.dpi, 96);
                    if (hh < 2) hh = 2;
                    POINT tri[3] = {{cx - hw, cy - hh}, {cx + hw, cy - hh}, {cx, cy + hh}};
                    COLORREF ac = en ? RGB(60, 60, 60) : RGB(165, 165, 165);
                    HBRUSH tb = CreateSolidBrush(ac);
                    HPEN tp = CreatePen(PS_SOLID, 1, ac);
                    HGDIOBJ ob = SelectObject(dc, tb);
                    HGDIOBJ op = SelectObject(dc, tp);
                    Polygon(dc, tri, 3);
                    SelectObject(dc, op);
                    SelectObject(dc, ob);
                    DeleteObject(tp);
                    DeleteObject(tb);
                }
                if (has_label) {
                    RECT tr = {r.left + 4 + isz + 3, r.top, r.right - 4, r.bottom};
                    draw_text_rect(dc, g_tb_items[i].label, tr,
                                   !en ? CLR_TEXT_DIS
                                       : (log_active ? RGB(25, 110, 55)
                                                     : notify_active ? RGB(145, 90, 10) : CLR_TEXT),
                                   DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS, false);
                }
            }
            if (!IsRectEmpty(&g_tb_arrow_rc)) {
                RECT ar = g_tb_arrow_rc;
                bool panel_hi = g_tb_arrow_hover || (panel_idx >= 0 && g_tb_hover == panel_idx);
                COLORREF sep = panel_hi ? RGB(170, 170, 170) : RGB(205, 205, 205);
                line_col(dc, ar.left, ar.top + 2, ar.left, ar.bottom - 2, sep, 1);
                int cx = (ar.left + ar.right) / 2;
                int cy = (ar.top + ar.bottom) / 2;
                int hw = MulDiv(4, g_app.dpi, 96);
                if (hw < 3) hw = 3;
                int hh = MulDiv(2, g_app.dpi, 96);
                if (hh < 2) hh = 2;
                POINT tri[3] = {{cx - hw, cy - hh}, {cx + hw, cy - hh}, {cx, cy + hh}};
                HBRUSH tb = CreateSolidBrush(RGB(60, 60, 60));
                HPEN tp = CreatePen(PS_SOLID, 1, RGB(60, 60, 60));
                HGDIOBJ ob = SelectObject(dc, tb);
                HGDIOBJ op = SelectObject(dc, tp);
                Polygon(dc, tri, 3);
                SelectObject(dc, op);
                SelectObject(dc, ob);
                DeleteObject(tp);
                DeleteObject(tb);
            }
            end_buffer(hwnd, &ps, dc, bmp, old, w, h);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!g_tb_tracking) {
                TRACKMOUSEEVENT tme = {sizeof tme, TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                g_tb_tracking = true;
            }
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            int hit = -1;
            for (int i = 0; i < TB_COUNT; i++) {
                if (PtInRect(&g_tb_rc[i], pt)) {
                    hit = i;
                    break;
                }
            }
            bool arrow_hit = !IsRectEmpty(&g_tb_arrow_rc) && PtInRect(&g_tb_arrow_rc, pt);
            if (hit != g_tb_hover || arrow_hit != g_tb_arrow_hover) {
                g_tb_hover = hit;
                g_tb_arrow_hover = arrow_hit;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            g_tb_tracking = false;
            g_tb_hover = -1;
            g_tb_arrow_hover = false;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_LBUTTONDOWN: {
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (!IsRectEmpty(&g_tb_arrow_rc) && PtInRect(&g_tb_arrow_rc, pt)) {
                toolbar_open_session_menu(hwnd);
                return 0;
            }
            for (int i = 0; i < TB_COUNT; i++) {
                if (PtInRect(&g_tb_rc[i], pt)) {
                    if (toolbar_enabled(g_tb_items[i].id)) {
                        if (g_tb_items[i].dropdown) {
                            switch (g_tb_items[i].id) {
                                case IDM_VIEW_COLOR_SCHEME:
                                    toolbar_open_color_menu(hwnd, g_tb_rc[i]);
                                    break;
                                case IDM_VIEW_ENCODING:
                                    toolbar_open_encoding_menu(hwnd, g_tb_rc[i]);
                                    break;
                                case IDM_VIEW_FONT_SIZE:
                                    toolbar_open_font_menu(hwnd, g_tb_rc[i]);
                                    break;
                                default:
                                    break;
                            }
                            InvalidateRect(hwnd, NULL, FALSE);
                        } else {
                            Pane *ap = App_ActivePane();
                            if (ap && ap->hwnd) SetFocus(ap->hwnd);
                            PostMessageW(g_app.main, WM_COMMAND, (WPARAM)g_tb_items[i].id, 0);
                        }
                    }
                    return 0;
                }
            }
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

/* ---------------- Tab bar ---------------- */

static bool g_tab_drag_pending = false;
static bool g_tab_drag_active = false;
static Group *g_tab_drag_group = NULL;
static Tab *g_tab_drag_tab = NULL;
static POINT g_tab_drag_start;
static Group *g_tab_drop_group = NULL;
static int g_tab_drop_index = -1;
static int g_tab_drop_edge = -1;

int chrome_tabbar_height(void) {
    return g_app.show_tabbar ? MulDiv(24, g_app.dpi, 96) : 0;
}

static int tabbar_arrow_w(void) {
    return MulDiv(18, g_app.dpi, 96);
}

/* Tab captions are shown as "<number> <session name>". */
static void tab_display_title(Group *g, int idx, wchar_t *buf, size_t cap) {
    if (!buf || cap == 0) return;
    Tab *tab = (g && idx >= 0 && idx < g->tab_count) ? g->tabs[idx] : NULL;
    const wchar_t *title = (tab && tab->title[0]) ? tab->title : L"新会话";
    _snwprintf(buf, cap, L"%d %ls", idx + 1, title);
    buf[cap - 1] = 0;
}

static COLORREF tab_pane_status_color(Pane *p) {
    if (!p || !p->session) return RGB(220, 55, 45);
    switch (p->state) {
        case SS_CONNECTING:
        case SS_HANDSHAKING:
            return RGB(230, 150, 30);
        case SS_HOSTKEY:
        case SS_AUTHENTICATING:
        case SS_OPENING:
            return RGB(60, 130, 210);
        case SS_CONNECTED:
            return RGB(40, 170, 80);
        default:
            return RGB(220, 55, 45);
    }
}

static COLORREF tab_status_color(Group *g, int idx) {
    Tab *tab = (g && idx >= 0 && idx < g->tab_count) ? g->tabs[idx] : NULL;
    return tab_pane_status_color(tab ? tab->active : NULL);
}

/* Address text shared by link/tab tooltip callbacks (one tooltip is visible
   at a time, and TTN_GETDISPINFO is handled synchronously on the UI thread). */
static wchar_t g_tip_text[704];

/* Build an Xshell-style connection URL for tooltips, e.g.
   ssh://root@192.168.23.6:61555. Default ports are omitted, matching Xshell. */
static bool profile_conn_url(const Profile *p, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = 0;
    if (!p) return false;
    const char *scheme = "ssh";
    int defport = 22;
    if (p->protocol == PLEX_PROTO_TELNET) {
        scheme = "telnet";
        defport = 23;
    } else if (p->protocol == PLEX_PROTO_SERIAL) {
        scheme = "serial";
        defport = 0;
    }
    char hostbuf[320];
    const char *host = p->host;
    if (p->protocol == PLEX_PROTO_SERIAL) {
        host = p->serial_port[0] ? p->serial_port : p->host;
        snprintf(hostbuf, sizeof hostbuf, "%s", host ? host : "");
    } else {
        if (!host || !host[0]) return false;
        if (strchr(host, ':')) snprintf(hostbuf, sizeof hostbuf, "[%s]", host);
        else snprintf(hostbuf, sizeof hostbuf, "%s", host);
    }
    host = hostbuf;
    if (!host[0]) return false;
    char url[700];
    int port = p->port > 0 ? p->port : defport;
    bool show_port = p->protocol != PLEX_PROTO_SERIAL && port > 0 && port != defport;
    if (p->username[0]) {
        if (show_port) snprintf(url, sizeof url, "%s://%s@%s:%d", scheme, p->username, host, port);
        else snprintf(url, sizeof url, "%s://%s@%s", scheme, p->username, host);
    } else {
        if (show_port) snprintf(url, sizeof url, "%s://%s:%d", scheme, host, port);
        else snprintf(url, sizeof url, "%s://%s", scheme, host);
    }
    wchar_t *w = utf8_to_wide(url);
    if (!w) return false;
    wcsncpy(out, w, cap - 1);
    out[cap - 1] = 0;
    free(w);
    return out[0] != 0;
}

static const Profile *tab_profile(Group *g, int idx) {
    if (!g || idx < 0 || idx >= g->tab_count) return NULL;
    Tab *tab = g->tabs[idx];
    if (!tab || !tab->active) return NULL;
    Pane *p = tab->active;
    return p->has_profile ? &p->profile : NULL;
}

static void tabbar_sync_tips(Group *g, HWND hwnd) {
    if (!g || !g->tab_tip) return;
    for (int i = 0; i < PLEX_MAX_TABS; i++) {
        bool want = false;
        if (i < g->tab_count && !IsRectEmpty(&g->geom.rc[i])) {
            wchar_t url[704];
            const Profile *pr = tab_profile(g, i);
            if (pr && profile_conn_url(pr, url, sizeof url / sizeof url[0])) want = true;
        }
        if (want) {
            if (!g->tab_tip_added[i]) {
                TOOLINFOW ti;
                memset(&ti, 0, sizeof ti);
                ti.cbSize = sizeof ti;
                ti.uFlags = TTF_SUBCLASS;
                ti.hwnd = hwnd;
                ti.uId = (UINT_PTR)(i + 1);
                ti.rect = g->geom.rc[i];
                ti.lpszText = LPSTR_TEXTCALLBACKW;
                if (SendMessageW(g->tab_tip, TTM_ADDTOOLW, 0, (LPARAM)&ti)) {
                    g->tab_tip_added[i] = true;
                    g->tab_tip_rc[i] = g->geom.rc[i];
                }
            } else if (!EqualRect(&g->tab_tip_rc[i], &g->geom.rc[i])) {
                TOOLINFOW ti;
                memset(&ti, 0, sizeof ti);
                ti.cbSize = sizeof ti;
                ti.hwnd = hwnd;
                ti.uId = (UINT_PTR)(i + 1);
                ti.rect = g->geom.rc[i];
                SendMessageW(g->tab_tip, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
                g->tab_tip_rc[i] = g->geom.rc[i];
            }
        } else if (g->tab_tip_added[i]) {
            TOOLINFOW ti;
            memset(&ti, 0, sizeof ti);
            ti.cbSize = sizeof ti;
            ti.hwnd = hwnd;
            ti.uId = (UINT_PTR)(i + 1);
            SendMessageW(g->tab_tip, TTM_DELTOOLW, 0, (LPARAM)&ti);
            g->tab_tip_added[i] = false;
        }
    }
}

static void tabbar_calc(Group *g, HWND hwnd) {
    if (!g) return;
    TabBarGeom *ggeom = &g->geom;
    memset(ggeom, 0, sizeof *ggeom);
    RECT crc;
    GetClientRect(hwnd, &crc);
    int cw = crc.right - crc.left;
    int ch = crc.bottom - crc.top;
    HDC dc = GetDC(hwnd);
    HFONT old;
    /* Measure with the bold font used by the active tab; measuring with the
       regular font makes the title ellipsize as soon as the tab is selected. */
    select_ui_font(dc, true, &old);
    int widths[PLEX_MAX_TABS];
    int total = 0;
    int dot_extra = MulDiv(14, g_app.dpi, 96);
    for (int i = 0; i < g->tab_count; i++) {
        SIZE sz;
        wchar_t disp[300];
        tab_display_title(g, i, disp, 300);
        GetTextExtentPoint32W(dc, disp, (int)wcslen(disp), &sz);
        int w = sz.cx + 27 + dot_extra;
        if (w < MulDiv(54, g_app.dpi, 96) + dot_extra) w = MulDiv(54, g_app.dpi, 96) + dot_extra;
        if (w > MulDiv(280, g_app.dpi, 96) + dot_extra) w = MulDiv(280, g_app.dpi, 96) + dot_extra;
        widths[i] = w;
        total += w;
    }
    SelectObject(dc, old);
    ReleaseDC(hwnd, dc);
    int plus_w = MulDiv(24, g_app.dpi, 96);
    int content = total + plus_w + 4;
    int arrows = tabbar_arrow_w();
    int avail = cw;
    ggeom->has_overflow = content > cw;
    if (ggeom->has_overflow) {
        avail = cw - arrows * 2;
        if (avail < 50) avail = 50;
    }
    /* Keep the active tab visible. */
    if (g->active_tab >= 0 && g->active_tab < g->tab_count) {
        int left = 4, right = 4;
        for (int i = 0; i < g->tab_count; i++) {
            if (i < g->active_tab) left += widths[i];
            if (i <= g->active_tab) right += widths[i];
        }
        if (left - g->tab_scroll < 0) g->tab_scroll = left;
        if (right - g->tab_scroll > avail) g->tab_scroll = right - avail;
    }
    int maxscroll = content - avail;
    if (maxscroll < 0) maxscroll = 0;
    if (g->tab_scroll > maxscroll) g->tab_scroll = maxscroll;
    if (g->tab_scroll < 0) g->tab_scroll = 0;
    ggeom->scroll = g->tab_scroll;

    int x = 4 - g->tab_scroll;
    for (int i = 0; i < g->tab_count; i++) {
        RECT rc = {x, MulDiv(2, g_app.dpi, 96), x + widths[i], ch};
        if (rc.right > 0 && rc.left < avail) {
            ggeom->rc[i] = rc;
            ggeom->vis_index[ggeom->visible_count++] = i;
            int cw_close = MulDiv(14, g_app.dpi, 96);
            int cr = MulDiv(1, g_app.dpi, 96);
            RECT cl = {rc.right - cw_close - cr, rc.top + (rc.bottom - rc.top - cw_close) / 2, rc.right - cr,
                       rc.top + (rc.bottom - rc.top - cw_close) / 2 + cw_close};
            ggeom->close_rc[i] = cl;
        } else {
            SetRectEmpty(&ggeom->rc[i]);
            SetRectEmpty(&ggeom->close_rc[i]);
        }
        x += widths[i];
    }
    int plus_x = 4 + total - g->tab_scroll;
    if (!ggeom->has_overflow && plus_x + plus_w > cw) plus_x = cw - plus_w;
    if (plus_x >= 0 && plus_x + plus_w <= avail) {
        ggeom->plus_rc.left = plus_x;
        ggeom->plus_rc.right = plus_x + plus_w;
        ggeom->plus_rc.top = MulDiv(3, g_app.dpi, 96);
        ggeom->plus_rc.bottom = ch - MulDiv(2, g_app.dpi, 96);
    } else {
        SetRectEmpty(&ggeom->plus_rc);
    }
    if (ggeom->has_overflow) {
        ggeom->left_rc.left = cw - arrows * 2;
        ggeom->left_rc.right = cw - arrows;
        ggeom->left_rc.top = 2;
        ggeom->left_rc.bottom = ch - 1;
        ggeom->right_rc.left = cw - arrows;
        ggeom->right_rc.right = cw;
        ggeom->right_rc.top = 2;
        ggeom->right_rc.bottom = ch - 1;
    }
    tabbar_sync_tips(g, hwnd);
}

static void draw_tab_notify_badge(HDC dc, int cx, int cy, int d, int dpi) {
    (void)dpi;
    fill_circle(dc, cx, cy, d, RGB(45, 156, 235));
    int bar_w = d / 4;
    if (bar_w < 1) bar_w = 1;
    int bar_h = d * 4 / 10;
    if (bar_h < 2) bar_h = 2;
    fill_col(dc, cx - bar_w / 2, cy - d * 3 / 8, bar_w, bar_h, RGB(255, 255, 255));
    int dot_s = bar_w;
    if (dot_s < 1) dot_s = 1;
    fill_col(dc, cx - dot_s / 2, cy + d * 3 / 10, dot_s, dot_s, RGB(255, 255, 255));
}

static Group *g_tab_drop_edge_group = NULL;
static HWND g_drag_preview = NULL;

static LRESULT CALLBACK dragpreview_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    (void)wp;
    (void)lp;
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            HBRUSH bg = CreateSolidBrush(RGB(20, 122, 205));
            FillRect(dc, &rc, bg);
            DeleteObject(bg);
            HPEN pen = CreatePen(PS_SOLID, MulDiv(2, g_app.dpi, 96), RGB(255, 255, 255));
            if (pen) {
                HGDIOBJ old_pen = SelectObject(dc, pen);
                HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
                int b = MulDiv(1, g_app.dpi, 96);
                Rectangle(dc, b, b, rc.right - b, rc.bottom - b);
                SelectObject(dc, old_brush);
                SelectObject(dc, old_pen);
                DeleteObject(pen);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static void drag_preview_hide(void) {
    if (g_drag_preview) ShowWindow(g_drag_preview, SW_HIDE);
}

static void drag_preview_show(const RECT *screen_rc) {
    if (!screen_rc || screen_rc->right <= screen_rc->left || screen_rc->bottom <= screen_rc->top) {
        drag_preview_hide();
        return;
    }
    if (!g_drag_preview) {
        g_drag_preview = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
                                         DRAGPREVIEW_CLASS, L"", WS_POPUP, 0, 0, 10, 10, g_app.main, NULL, g_app.inst,
                                         NULL);
        if (!g_drag_preview) return;
        SetLayeredWindowAttributes(g_drag_preview, 0, 115, LWA_ALPHA);
    }
    SetWindowPos(g_drag_preview, HWND_TOPMOST, screen_rc->left, screen_rc->top, screen_rc->right - screen_rc->left,
                 screen_rc->bottom - screen_rc->top, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_drag_preview, NULL, FALSE);
    UpdateWindow(g_drag_preview);
}

static void tabbar_invalidate_all(void) {
    for (int i = 0; i < g_app.group_count; i++) {
        Group *g = g_app.groups[i];
        if (g && g->tabbar) InvalidateRect(g->tabbar, NULL, FALSE);
    }
}

static void tabbar_update_drop_feedback(POINT screen_pt) {
    if (!g_tab_drag_tab || !g_app.group_root) {
        g_tab_drop_group = NULL;
        g_tab_drop_index = -1;
        g_tab_drop_edge = -1;
        g_tab_drop_edge_group = NULL;
        drag_preview_hide();
        return;
    }
    TabDropTarget t;
    if (!App_TabDropTarget(screen_pt, &t)) {
        g_tab_drop_group = NULL;
        g_tab_drop_index = -1;
        g_tab_drop_edge = -1;
        g_tab_drop_edge_group = NULL;
        drag_preview_hide();
        return;
    }
    if (t.edge >= 0) {
        g_tab_drop_group = NULL;
        g_tab_drop_index = -1;
        g_tab_drop_edge = t.edge;
        g_tab_drop_edge_group = t.group;
    } else {
        g_tab_drop_group = t.group;
        g_tab_drop_index = t.index;
        g_tab_drop_edge = -1;
        g_tab_drop_edge_group = NULL;
    }
    /* Preview the exact area the tab will occupy (split half or target pane). */
    POINT tl = {t.preview.left, t.preview.top};
    POINT br = {t.preview.right, t.preview.bottom};
    ClientToScreen(g_app.main, &tl);
    ClientToScreen(g_app.main, &br);
    RECT sr = {tl.x, tl.y, br.x, br.y};
    drag_preview_show(&sr);
}

static void tabbar_reset_drag(void) {
    g_tab_drag_pending = false;
    g_tab_drag_active = false;
    g_tab_drag_group = NULL;
    g_tab_drag_tab = NULL;
    g_tab_drop_group = NULL;
    g_tab_drop_index = -1;
    g_tab_drop_edge = -1;
    g_tab_drop_edge_group = NULL;
    drag_preview_hide();
}

static LRESULT CALLBACK tabbar_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Group *g = (Group *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_CREATE) {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
        g = (Group *)cs->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)g);
        if (g) {
            memset(g->tab_tip_added, 0, sizeof g->tab_tip_added);
            g->tab_tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL,
                                         WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
                                         CW_USEDEFAULT, CW_USEDEFAULT, hwnd, NULL, g_app.inst, NULL);
            if (g->tab_tip) SendMessageW(g->tab_tip, TTM_SETDELAYTIME, TTDT_INITIAL, MAKELPARAM(300, 0));
        }
        return 0;
    }
    if (!g) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
        case WM_DESTROY:
            if (g->tab_tip) {
                if (IsWindow(g->tab_tip)) DestroyWindow(g->tab_tip);
                g->tab_tip = NULL;
            }
            memset(g->tab_tip_added, 0, sizeof g->tab_tip_added);
            return 0;
        case WM_NOTIFY: {
            NMHDR *hdr = (NMHDR *)lp;
            if (hdr && hdr->code == TTN_GETDISPINFOW) {
                NMTTDISPINFOW *nm = (NMTTDISPINFOW *)lp;
                int idx = (int)nm->hdr.idFrom - 1;
                g_tip_text[0] = 0;
                const Profile *pr = tab_profile(g, idx);
                if (pr) profile_conn_url(pr, g_tip_text, sizeof g_tip_text / sizeof g_tip_text[0]);
                nm->lpszText = g_tip_text;
                return 0;
            }
            return 0;
        }
        case WM_SIZE:
            tabbar_calc(g, hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HBITMAP bmp;
            HGDIOBJ old;
            int w, h;
            HDC dc = begin_buffer(hwnd, &ps, &bmp, &old, &w, &h);
            tabbar_calc(g, hwnd);
            HBRUSH bg = CreateSolidBrush(RGB(214, 214, 214));
            RECT all = {0, 0, w, h};
            FillRect(dc, &all, bg);
            DeleteObject(bg);
            fill_col(dc, 0, 0, w, 1, RGB(250, 250, 250));
            fill_col(dc, 0, h - 1, w, 1, RGB(140, 140, 140));
            HFONT f_old;
            select_ui_font(dc, false, &f_old);
            int dot_d = MulDiv(9, g_app.dpi, 96);
            int dot_gap = MulDiv(5, g_app.dpi, 96);
            bool group_active = (g == App_ActiveGroup());
            for (int vi = 0; vi < g->geom.visible_count; vi++) {
                int i = g->geom.vis_index[vi];
                RECT rc = g->geom.rc[i];
                bool active = i == g->active_tab;
                COLORREF bgc = active ? RGB(255, 255, 255)
                                      : (g->tab_hover == i ? CLR_TAB_HOVER : CLR_TAB_INACTIVE);
                fill_col(dc, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, bgc);
                if (active) {
                    fill_col(dc, rc.left, rc.top, rc.right - rc.left, 2, group_active ? CLR_ACCENT : RGB(150, 150, 150));
                } else {
                    fill_col(dc, rc.left, rc.top, 1, rc.bottom - rc.top, RGB(190, 190, 190));
                }
                fill_col(dc, rc.right - 1, rc.top, 1, rc.bottom - rc.top, RGB(190, 190, 190));
                int dot_x = rc.left + MulDiv(8, g_app.dpi, 96);
                int dot_cx = dot_x + dot_d / 2;
                int dot_cy = (rc.top + rc.bottom) / 2;
                Tab *tabp = (i >= 0 && i < g->tab_count) ? g->tabs[i] : NULL;
                if (!active && tabp && tabp->unread_output) {
                    draw_tab_notify_badge(dc, dot_cx, dot_cy, dot_d + MulDiv(2, g_app.dpi, 96), g_app.dpi);
                } else {
                    fill_circle(dc, dot_cx, dot_cy, dot_d, tab_status_color(g, i));
                }
                RECT tr = {dot_x + dot_d + dot_gap, rc.top, rc.right - MulDiv(17, g_app.dpi, 96), rc.bottom};
                HFONT f = active && g_app.font_bold ? g_app.font_bold : g_app.font;
                HFONT of = (HFONT)SelectObject(dc, f ? f : (HFONT)GetStockObject(DEFAULT_GUI_FONT));
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, active ? RGB(20, 20, 20) : RGB(70, 70, 70));
                wchar_t disp[300];
                tab_display_title(g, i, disp, 300);
                DrawTextW(dc, disp, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
                SelectObject(dc, of);
                RECT cl = g->geom.close_rc[i];
                bool hov_close = g->tab_hover_close == i;
                int cx = (cl.left + cl.right) / 2, cy = (cl.top + cl.bottom) / 2;
                int d = MulDiv(4, g_app.dpi, 96);
                if (hov_close) fill_col(dc, cl.left, cl.top, cl.right - cl.left, cl.bottom - cl.top, RGB(210, 90, 80));
                COLORREF xc = hov_close ? RGB(255, 255, 255) : RGB(90, 90, 90);
                line_col(dc, cx - d, cy - d, cx + d, cy + d, xc, 1);
                line_col(dc, cx + d, cy - d, cx - d, cy + d, xc, 1);
            }
            SelectObject(dc, f_old);
            if (g_tab_drag_active && g_tab_drop_group == g && g_tab_drop_index >= 0) {
                int ix = 0;
                bool found = false;
                if (g_tab_drop_index < g->tab_count) {
                    for (int i = g_tab_drop_index; i < g->tab_count; i++) {
                        if (!IsRectEmpty(&g->geom.rc[i])) {
                            ix = g->geom.rc[i].left;
                            found = true;
                            break;
                        }
                    }
                }
                if (!found) {
                    for (int i = g->tab_count - 1; i >= 0; i--) {
                        if (!IsRectEmpty(&g->geom.rc[i])) {
                            ix = g->geom.rc[i].right;
                            found = true;
                            break;
                        }
                    }
                }
                if (found) fill_col(dc, ix - 1, MulDiv(2, g_app.dpi, 96), 3, h - MulDiv(4, g_app.dpi, 96), CLR_ACCENT);
            }
            if (g_tab_drag_active && g_tab_drop_edge >= 0 && g_tab_drop_edge_group == g) {
                COLORREF ec = CLR_ACCENT;
                if (g_tab_drop_edge == 0) fill_col(dc, 0, 0, 4, h, ec);
                else if (g_tab_drop_edge == 1) fill_col(dc, w - 4, 0, 4, h, ec);
                else if (g_tab_drop_edge == 2) fill_col(dc, 0, 0, w, 4, ec);
                else fill_col(dc, 0, h - 4, w, 4, ec);
            }
            if (!IsRectEmpty(&g->geom.plus_rc)) {
                RECT pr = g->geom.plus_rc;
                if (g->tab_hover_plus) fill_col(dc, pr.left, pr.top, pr.right - pr.left, pr.bottom - pr.top, CLR_HOVER_BG);
                int cx = (pr.left + pr.right) / 2, cy = (pr.top + pr.bottom) / 2;
                int r = MulDiv(6, g_app.dpi, 96);
                COLORREF pc = g->tab_hover_plus ? CLR_ACCENT : RGB(70, 70, 70);
                line_col(dc, cx - r, cy, cx + r, cy, pc, 2);
                line_col(dc, cx, cy - r, cx, cy + r, pc, 2);
            }
            if (g->geom.has_overflow) {
                int arrows = tabbar_arrow_w();
                bool left_h = g->tab_hover_left, right_h = g->tab_hover_right;
                if (left_h)
                    fill_col(dc, g->geom.left_rc.left, g->geom.left_rc.top, arrows,
                             g->geom.left_rc.bottom - g->geom.left_rc.top, CLR_HOVER_BG);
                if (right_h)
                    fill_col(dc, g->geom.right_rc.left, g->geom.right_rc.top, arrows,
                             g->geom.right_rc.bottom - g->geom.right_rc.top, CLR_HOVER_BG);
                int lx = (g->geom.left_rc.left + g->geom.left_rc.right) / 2, ly = h / 2;
                int rx = (g->geom.right_rc.left + g->geom.right_rc.right) / 2;
                line_col(dc, lx + 3, ly - 4, lx - 3, ly, RGB(70, 70, 70), 2);
                line_col(dc, lx - 3, ly, lx + 3, ly + 4, RGB(70, 70, 70), 2);
                line_col(dc, rx - 3, ly - 4, rx + 3, ly, RGB(70, 70, 70), 2);
                line_col(dc, rx + 3, ly, rx - 3, ly + 4, RGB(70, 70, 70), 2);
            }
            end_buffer(hwnd, &ps, dc, bmp, old, w, h);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!g->tab_tracking) {
                TRACKMOUSEEVENT tme = {sizeof tme, TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                g->tab_tracking = true;
            }
            if (g_tab_drag_pending && g_tab_drag_tab) {
                POINT sp;
                GetCursorPos(&sp);
                if (!g_tab_drag_active) {
                    int ddx = sp.x - g_tab_drag_start.x;
                    int ddy = sp.y - g_tab_drag_start.y;
                    if (ddx < 0) ddx = -ddx;
                    if (ddy < 0) ddy = -ddy;
                    if (ddx > GetSystemMetrics(SM_CXDRAG) || ddy > GetSystemMetrics(SM_CYDRAG)) g_tab_drag_active = true;
                }
                if (g_tab_drag_active) {
                    tabbar_calc(g, hwnd);
                    tabbar_update_drop_feedback(sp);
                    tabbar_invalidate_all();
                    return 0;
                }
            }
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            tabbar_calc(g, hwnd);
            int nh = -1, nclose = -1;
            bool nplus = false, nleft = false, nright = false;
            for (int i = 0; i < g->tab_count; i++) {
                if (PtInRect(&g->geom.close_rc[i], pt)) {
                    nh = i;
                    nclose = i;
                    break;
                }
                if (PtInRect(&g->geom.rc[i], pt)) {
                    nh = i;
                    break;
                }
            }
            if (nh < 0) {
                if (PtInRect(&g->geom.plus_rc, pt)) nplus = true;
                if (g->geom.has_overflow && PtInRect(&g->geom.left_rc, pt)) nleft = true;
                if (g->geom.has_overflow && PtInRect(&g->geom.right_rc, pt)) nright = true;
            }
            if (nh != g->tab_hover || nclose != g->tab_hover_close || nplus != g->tab_hover_plus ||
                nleft != g->tab_hover_left || nright != g->tab_hover_right) {
                g->tab_hover = nh;
                g->tab_hover_close = nclose;
                g->tab_hover_plus = nplus;
                g->tab_hover_left = nleft;
                g->tab_hover_right = nright;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            g->tab_tracking = false;
            g->tab_hover = -1;
            g->tab_hover_close = -1;
            g->tab_hover_plus = g->tab_hover_left = g->tab_hover_right = false;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_LBUTTONDOWN: {
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            tabbar_calc(g, hwnd);
            for (int i = 0; i < g->tab_count; i++) {
                if (PtInRect(&g->geom.close_rc[i], pt)) {
                    App_CloseTab(g->tabs[i], true);
                    return 0;
                }
                if (PtInRect(&g->geom.rc[i], pt)) {
                    App_SetActiveTabInGroup(g, i);
                    g_tab_drag_group = g;
                    g_tab_drag_tab = g->tabs[i];
                    g_tab_drag_pending = g_tab_drag_tab != NULL;
                    g_tab_drag_active = false;
                    GetCursorPos(&g_tab_drag_start);
                    SetCapture(hwnd);
                    return 0;
                }
            }
            if (PtInRect(&g->geom.plus_rc, pt)) {
                App_NewEmptyTabInGroup(g);
                return 0;
            }
            if (g->geom.has_overflow && PtInRect(&g->geom.left_rc, pt)) {
                g->tab_scroll -= MulDiv(140, g_app.dpi, 96);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (g->geom.has_overflow && PtInRect(&g->geom.right_rc, pt)) {
                g->tab_scroll += MulDiv(140, g_app.dpi, 96);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            Tab *tab = g_tab_drag_tab;
            bool had = g_tab_drag_pending && tab != NULL;
            bool active = g_tab_drag_active;
            if (had) tabbar_reset_drag();
            if (GetCapture() == hwnd) ReleaseCapture();
            if (had && active) {
                POINT sp;
                GetCursorPos(&sp);
                App_DropTabAt(tab, sp);
            }
            tabbar_invalidate_all();
            return 0;
        }
        case WM_CAPTURECHANGED:
            if (g_tab_drag_pending) {
                tabbar_reset_drag();
                tabbar_invalidate_all();
            }
            return 0;
        case WM_LBUTTONDBLCLK: {
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            tabbar_calc(g, hwnd);
            int hit = -1;
            for (int i = 0; i < g->tab_count; i++) {
                if (PtInRect(&g->geom.close_rc[i], pt)) return 0;
                if (PtInRect(&g->geom.rc[i], pt)) {
                    hit = i;
                    break;
                }
            }
            if (hit >= 0) {
                App_SetActiveTabInGroup(g, hit);
                App_DuplicateActiveTab(true);
                return 0;
            }
            if (!PtInRect(&g->geom.plus_rc, pt)) {
                App_NewEmptyTabInGroup(g);
            }
            return 0;
        }
        case WM_RBUTTONUP: {
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            tabbar_calc(g, hwnd);
            int hit = -1;
            for (int i = 0; i < g->tab_count; i++) {
                if (PtInRect(&g->geom.rc[i], pt)) {
                    hit = i;
                    break;
                }
            }
            if (hit < 0) return 0;
            App_SetActiveTabInGroup(g, hit);
            Pane *p = App_ActivePane();
            bool can_dup = p && p->has_profile;
            bool can_chan = p && p->session && session_can_share(p->session);
            HMENU m = CreatePopupMenu();
            AppendMenuW(m, MF_STRING | (can_dup ? 0 : MF_GRAYED), IDM_TAB_DUPLICATE, L"复制(&D)");
            AppendMenuW(m, MF_STRING | (can_chan ? 0 : MF_GRAYED), IDM_TAB_DUPLICATE_CHANNEL, L"复制 SSH Channel(&H)");
            AppendMenuW(m, MF_SEPARATOR, 0, NULL);
            bool can_notify = p && p->session && session_connected(p->session);
            AppendMenuW(m, MF_STRING | ((can_notify || (p && p->cmd_notify_armed)) ? 0 : MF_GRAYED) |
                               (p && p->cmd_notify_armed ? MF_CHECKED : 0),
                        IDM_TOOLS_NOTIFY_DONE, L"命令执行完成后提醒(&N)");
            bool can_xftp = p && p->has_profile && p->profile.protocol == PLEX_PROTO_SSH && p->profile.host[0];
            AppendMenuW(m, MF_STRING | (can_xftp ? 0 : MF_GRAYED), IDM_TOOLS_XFTP, L"用 Xftp 打开(&X)");
            POINT sp = pt;
            ClientToScreen(hwnd, &sp);
            SetForegroundWindow(hwnd);
            int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, sp.x, sp.y, 0,
                                     hwnd, NULL);
            DestroyMenu(m);
            PostMessageW(hwnd, WM_NULL, 0, 0);
            if (cmd) PostMessageW(g_app.main, WM_COMMAND, MAKEWPARAM(cmd, 0), 0);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (delta > 0) {
                g->tab_scroll -= MulDiv(60, g_app.dpi, 96);
                InvalidateRect(hwnd, NULL, FALSE);
            } else if (delta < 0) {
                g->tab_scroll += MulDiv(60, g_app.dpi, 96);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

/* ---------------- Links bar ---------------- */

typedef struct {
    int count;
    int total;
    int profile[PLEX_MAX_PROFILES];
    int all_profile[PLEX_MAX_PROFILES];
    RECT rc[PLEX_MAX_PROFILES];
    RECT add_rc;
    RECT more_rc;
    bool has_more;
} LinkBarGeom;

static LinkBarGeom g_linkgeom;
static int g_link_hover = -1;
static bool g_link_hover_add = false;
static bool g_link_hover_more = false;
static bool g_link_tracking = false;
static int g_link_drag = -1;
static bool g_link_dragging = false;
static int g_link_drop = -1;
static int g_link_down_x = 0;
static HWND g_link_tip = NULL;
static int g_link_tip_items = 0;

int chrome_linkbar_height(void) {
    return MulDiv(24, g_app.dpi, 96);
}

static void linkbar_update_tip(HWND hwnd) {
    if (!g_link_tip) return;
    TOOLINFOW ti;
    memset(&ti, 0, sizeof ti);
    ti.cbSize = sizeof ti;
    ti.hwnd = hwnd;
    ti.uId = 1;
    ti.rect = g_linkgeom.add_rc;
    SendMessageW(g_link_tip, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
    int count = g_linkgeom.count;
    while (g_link_tip_items > count) {
        memset(&ti, 0, sizeof ti);
        ti.cbSize = sizeof ti;
        ti.hwnd = hwnd;
        ti.uId = (UINT_PTR)(1 + g_link_tip_items);
        SendMessageW(g_link_tip, TTM_DELTOOLW, 0, (LPARAM)&ti);
        g_link_tip_items--;
    }
    while (g_link_tip_items < count) {
        int i = g_link_tip_items;
        memset(&ti, 0, sizeof ti);
        ti.cbSize = sizeof ti;
        ti.uFlags = TTF_SUBCLASS;
        ti.hwnd = hwnd;
        ti.uId = (UINT_PTR)(i + 2);
        ti.rect = g_linkgeom.rc[i];
        ti.lpszText = LPSTR_TEXTCALLBACKW;
        if (!SendMessageW(g_link_tip, TTM_ADDTOOLW, 0, (LPARAM)&ti)) break;
        g_link_tip_items++;
    }
    for (int i = 0; i < g_link_tip_items; i++) {
        memset(&ti, 0, sizeof ti);
        ti.cbSize = sizeof ti;
        ti.hwnd = hwnd;
        ti.uId = (UINT_PTR)(i + 2);
        ti.rect = g_linkgeom.rc[i];
        SendMessageW(g_link_tip, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
    }
}

static void linkbar_calc(HWND hwnd) {
    memset(&g_linkgeom, 0, sizeof g_linkgeom);
    RECT crc;
    GetClientRect(hwnd, &crc);
    int cw = crc.right - crc.left;
    int ch = crc.bottom - crc.top;
    int dpi = g_app.dpi;
    int add_w = MulDiv(26, dpi, 96);
    SetRect(&g_linkgeom.add_rc, 0, 0, add_w, ch);
    Config *cfg = g_app.cfg;
    if (!cfg) {
        linkbar_update_tip(hwnd);
        return;
    }
    int gap = MulDiv(2, dpi, 96);
    int start_x = add_w + MulDiv(4, dpi, 96);
    int more_w = MulDiv(18, dpi, 96);
    int idxs[PLEX_MAX_PROFILES];
    int widths[PLEX_MAX_PROFILES];
    int n = 0;
    int total_w = 0;

    HDC dc = GetDC(hwnd);
    HFONT old;
    select_ui_font(dc, false, &old);
    for (int i = 0; i < cfg->profile_count && n < PLEX_MAX_PROFILES; i++) {
        if (!str_ieq(cfg->profiles[i].folder, "Links")) continue;
        const char *nm = cfg->profiles[i].name[0] ? cfg->profiles[i].name : "会话";
        wchar_t *wn = utf8_to_wide(nm);
        SIZE sz;
        sz.cx = 0;
        if (wn) GetTextExtentPoint32W(dc, wn, (int)wcslen(wn), &sz);
        free(wn);
        int tw = sz.cx;
        if (tw < MulDiv(24, dpi, 96)) tw = MulDiv(24, dpi, 96);
        if (tw > MulDiv(200, dpi, 96)) tw = MulDiv(200, dpi, 96);
        int iw = MulDiv(11, dpi, 96) + MulDiv(5, dpi, 96) + tw + MulDiv(14, dpi, 96);
        idxs[n] = i;
        widths[n] = iw;
        total_w += iw + gap;
        n++;
    }
    SelectObject(dc, old);
    ReleaseDC(hwnd, dc);
    if (n > 0) total_w -= gap;

    bool overflow = start_x + total_w > cw;
    int limit = overflow ? cw - more_w : cw;
    if (limit < start_x) limit = start_x;
    int x = start_x;
    for (int k = 0; k < n; k++) {
        if (x + widths[k] > limit) break;
        int pos = g_linkgeom.count++;
        g_linkgeom.profile[pos] = idxs[k];
        SetRect(&g_linkgeom.rc[pos], x, MulDiv(1, dpi, 96), x + widths[k], ch - MulDiv(1, dpi, 96));
        x += widths[k] + gap;
    }
    for (int k = 0; k < n; k++) g_linkgeom.all_profile[k] = idxs[k];
    g_linkgeom.total = n;
    if (g_linkgeom.count < n) {
        g_linkgeom.has_more = true;
        SetRect(&g_linkgeom.more_rc, cw - more_w, MulDiv(1, dpi, 96), cw - MulDiv(2, dpi, 96),
                ch - MulDiv(1, dpi, 96));
    }
    linkbar_update_tip(hwnd);
}

static int linkbar_hit(int x, int y) {
    POINT pt = {x, y};
    for (int i = 0; i < g_linkgeom.count; i++) {
        if (PtInRect(&g_linkgeom.rc[i], pt)) return i;
    }
    return -1;
}

static int linkbar_drop_at(int x) {
    for (int i = 0; i < g_linkgeom.count; i++) {
        int center = (g_linkgeom.rc[i].left + g_linkgeom.rc[i].right) / 2;
        if (x < center) return i;
    }
    return g_linkgeom.count;
}

#define LB_MENU_OPEN_TAB 1
#define LB_MENU_OPEN_WIN 2
#define LB_MENU_DELETE   3
#define LB_MENU_PROPS    4

static void linkbar_more_menu(HWND hwnd) {
    if (!g_app.cfg || !g_linkgeom.has_more || g_linkgeom.count >= g_linkgeom.total) return;
    int hidden_pi[PLEX_MAX_PROFILES];
    int hn = 0;
    for (int k = g_linkgeom.count; k < g_linkgeom.total && hn < PLEX_MAX_PROFILES; k++) {
        hidden_pi[hn++] = g_linkgeom.all_profile[k];
    }
    if (hn == 0) return;
    HMENU m = CreatePopupMenu();
    if (!m) return;
    for (int k = 0; k < hn; k++) {
        int pi = hidden_pi[k];
        const char *nm = (pi >= 0 && pi < g_app.cfg->profile_count && g_app.cfg->profiles[pi].name[0])
                             ? g_app.cfg->profiles[pi].name
                             : "会话";
        wchar_t *wn = utf8_to_wide(nm);
        wchar_t safe[300];
        size_t j = 0;
        if (wn) {
            for (const wchar_t *q = wn; *q && j + 2 < 300; q++) {
                if (*q == L'&') safe[j++] = L'&';
                safe[j++] = *q;
            }
            free(wn);
        }
        safe[j] = 0;
        AppendMenuW(m, MF_STRING, (UINT)(k + 1), safe);
    }
    RECT mr = g_linkgeom.more_rc;
    POINT pt = {mr.left, mr.bottom};
    ClientToScreen(hwnd, &pt);
    SetForegroundWindow(g_app.main);
    int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, 0,
                                  hwnd, NULL);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);
    if (cmd > 0 && cmd <= hn && g_app.cfg) {
        int pi = hidden_pi[cmd - 1];
        if (pi >= 0 && pi < g_app.cfg->profile_count) App_NewTabWithProfile(&g_app.cfg->profiles[pi], true);
    }
    if (IsWindow(hwnd)) InvalidateRect(hwnd, NULL, FALSE);
}

static void linkbar_open_new_window(int pi) {
    if (!g_app.cfg || pi < 0 || pi >= g_app.cfg->profile_count) return;
    const Profile *pr = &g_app.cfg->profiles[pi];
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    wchar_t *wid = utf8_to_wide(pr->id[0] ? pr->id : pr->name);
    if (!wid) return;
    wchar_t args[192];
    _snwprintf(args, 192, L"-profile \"%ls\"", wid);
    args[191] = 0;
    ShellExecuteW(NULL, L"open", exe, args, NULL, SW_SHOWNORMAL);
    free(wid);
}

static void linkbar_profile_menu(HWND hwnd, int pi, int x, int y) {
    if (!g_app.cfg || pi < 0 || pi >= g_app.cfg->profile_count) return;
    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING, LB_MENU_OPEN_TAB, L"在新选项卡中打开(&T)");
    AppendMenuW(m, MF_STRING, LB_MENU_OPEN_WIN, L"在新窗口中打开(&W)");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, LB_MENU_DELETE, L"删除(&D)");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, LB_MENU_PROPS, L"属性(&P)...");
    POINT pt = {x, y};
    ClientToScreen(hwnd, &pt);
    SetForegroundWindow(g_app.main);
    int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, 0,
                                  hwnd, NULL);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);
    if (!g_app.cfg || pi < 0 || pi >= g_app.cfg->profile_count) return;
    if (cmd == LB_MENU_OPEN_TAB) {
        App_NewTabWithProfile(&g_app.cfg->profiles[pi], true);
    } else if (cmd == LB_MENU_OPEN_WIN) {
        linkbar_open_new_window(pi);
    } else if (cmd == LB_MENU_DELETE) {
        App_DeleteProfile(pi);
    } else if (cmd == LB_MENU_PROPS) {
        App_ShowSessionDialog(pi);
    }
    if (IsWindow(hwnd)) InvalidateRect(hwnd, NULL, FALSE);
}

static void linkbar_draw_bookmark(HDC dc, int x, int y, int dpi, COLORREF col) {
    int w = MulDiv(11, dpi, 96);
    int h = MulDiv(14, dpi, 96);
    if (w < 8) w = 8;
    if (h < 10) h = 10;
    int notch = h * 4 / 10;
    int penw = MulDiv(2, dpi, 96);
    if (penw < 1) penw = 1;
    POINT pts[5] = {
        {x, y},
        {x + w - 1, y},
        {x + w - 1, y + h - 1},
        {x + w / 2, y + h - 1 - notch},
        {x, y + h - 1}
    };
    HPEN pen = CreatePen(PS_SOLID, penw, col);
    HGDIOBJ op = SelectObject(dc, pen);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Polygon(dc, pts, 5);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(pen);
}

/* Xshell-style "add to links bar" icon: a small page/window frame with a right arrow. */
static void linkbar_draw_add_icon(HDC dc, RECT ar, COLORREF col, int dpi) {
    int cx = (ar.left + ar.right) / 2;
    int cy = (ar.top + ar.bottom) / 2;
    int box_w = MulDiv(10, dpi, 96);
    int box_h = MulDiv(12, dpi, 96);
    int th = MulDiv(2, dpi, 96);
    if (box_w < 7) box_w = 7;
    if (box_h < 9) box_h = 9;
    if (th < 1) th = 1;
    int x0 = cx - MulDiv(8, dpi, 96);
    if (x0 < ar.left + 2) x0 = ar.left + 2;
    int y0 = cy - box_h / 2;
    /* Frame open at the lower-right where the arrow emerges. */
    fill_col(dc, x0, y0, box_w, th, col);
    fill_col(dc, x0, y0, th, box_h, col);
    fill_col(dc, x0 + box_w - th, y0, th, box_h / 2, col);
    fill_col(dc, x0, y0 + box_h - th, box_w / 2, th, col);
    /* Chunky solid right-pointing arrow overlapping the frame's lower-right. */
    int ax = x0 + box_w - th;
    int ay = y0 + box_h * 13 / 24;
    int shaft_h = MulDiv(3, dpi, 96);
    if (shaft_h < 2) shaft_h = 2;
    int arrow_len = MulDiv(5, dpi, 96);
    if (arrow_len < 4) arrow_len = 4;
    int head_w = MulDiv(4, dpi, 96);
    if (head_w < 3) head_w = 3;
    int head_h = MulDiv(8, dpi, 96);
    if (head_h < 6) head_h = 6;
    fill_col(dc, ax, ay - shaft_h / 2, arrow_len, shaft_h, col);
    POINT tri[3];
    tri[0].x = ax + arrow_len - 1;
    tri[0].y = ay - head_h / 2;
    tri[1].x = ax + arrow_len + head_w;
    tri[1].y = ay;
    tri[2].x = ax + arrow_len - 1;
    tri[2].y = ay + head_h / 2;
    HBRUSH br = CreateSolidBrush(col);
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
    Polygon(dc, tri, 3);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(br);
}

static LRESULT CALLBACK linkbar_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_link_tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL,
                                         WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                                         CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                         hwnd, NULL, g_app.inst, NULL);
            if (g_link_tip) {
                TOOLINFOW ti;
                memset(&ti, 0, sizeof ti);
                ti.cbSize = sizeof ti;
                ti.uFlags = TTF_SUBCLASS;
                ti.hwnd = hwnd;
                ti.uId = 1;
                ti.lpszText = L"添加到链接栏";
                GetClientRect(hwnd, &ti.rect);
                ti.rect.right = MulDiv(26, g_app.dpi, 96);
                SendMessageW(g_link_tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
                SendMessageW(g_link_tip, TTM_SETDELAYTIME, TTDT_INITIAL, MAKELPARAM(300, 0));
            }
            return 0;
        }
        case WM_DESTROY:
            if (g_link_tip) {
                if (IsWindow(g_link_tip)) DestroyWindow(g_link_tip);
                g_link_tip = NULL;
            }
            g_link_tip_items = 0;
            return 0;
        case WM_NOTIFY: {
            NMHDR *hdr = (NMHDR *)lp;
            if (hdr && hdr->code == TTN_GETDISPINFOW) {
                NMTTDISPINFOW *nm = (NMTTDISPINFOW *)lp;
                g_tip_text[0] = 0;
                if (nm->hdr.idFrom >= 2 && g_app.cfg &&
                    nm->hdr.idFrom <= (UINT_PTR)(g_linkgeom.count + 1)) {
                    int pos = (int)nm->hdr.idFrom - 2;
                    int pi = g_linkgeom.profile[pos];
                    if (pi >= 0 && pi < g_app.cfg->profile_count) {
                        const Profile *pr = &g_app.cfg->profiles[pi];
                        if (!profile_conn_url(pr, g_tip_text, sizeof g_tip_text / sizeof g_tip_text[0])) {
                            wchar_t *wn = utf8_to_wide(pr->name);
                            if (wn) {
                                wcsncpy(g_tip_text, wn, sizeof g_tip_text / sizeof g_tip_text[0] - 1);
                                g_tip_text[sizeof g_tip_text / sizeof g_tip_text[0] - 1] = 0;
                                free(wn);
                            }
                        }
                    }
                }
                nm->lpszText = g_tip_text;
                return 0;
            }
            return 0;
        }
        case WM_SIZE:
            linkbar_calc(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HBITMAP bmp;
            HGDIOBJ old;
            int w, h;
            HDC dc = begin_buffer(hwnd, &ps, &bmp, &old, &w, &h);
            linkbar_calc(hwnd);
            fill_col(dc, 0, 0, w, h, CLR_TOOLBAR_BG);
            fill_col(dc, 0, h - 1, w, 1, CLR_BORDER);
            int dpi = g_app.dpi;
            Pane *ap = App_ActivePane();
            bool can_add = ap && ap->has_profile;
            RECT ar = g_linkgeom.add_rc;
            if (g_link_hover_add && can_add) {
                int bx = ar.left + MulDiv(3, dpi, 96);
                int by = ar.top + MulDiv(3, dpi, 96);
                int bw = ar.right - ar.left - MulDiv(6, dpi, 96);
                int bh = ar.bottom - ar.top - MulDiv(6, dpi, 96);
                fill_col(dc, bx, by, bw, bh, CLR_HOVER_BG);
                frame_col(dc, bx, by, bw, bh, CLR_HOVER_BORDER, 1);
            }
            linkbar_draw_add_icon(dc, ar, can_add ? RGB(52, 52, 52) : RGB(170, 170, 170), dpi);
            fill_col(dc, ar.right - 1, MulDiv(5, dpi, 96), 1, h - MulDiv(10, dpi, 96), RGB(205, 205, 205));
            if (g_linkgeom.count == 0 && !g_linkgeom.has_more) {
                RECT hr = {ar.right + MulDiv(8, dpi, 96), 0, w - MulDiv(8, dpi, 96), h};
                draw_text_rect(dc, L"点击左侧按钮将当前会话添加到链接栏", hr, RGB(145, 145, 145),
                               DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX, false);
            }
            HFONT f_old;
            select_ui_font(dc, false, &f_old);
            SetBkMode(dc, TRANSPARENT);
            for (int i = 0; i < g_linkgeom.count; i++) {
                RECT rc = g_linkgeom.rc[i];
                bool hov = g_link_hover == i && !g_link_dragging;
                bool src = g_link_dragging && g_link_drag == i;
                if (hov || src) {
                    fill_col(dc, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
                             src ? RGB(206, 226, 246) : CLR_HOVER_BG);
                    frame_col(dc, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, CLR_HOVER_BORDER, 1);
                }
                int icon_w = MulDiv(11, dpi, 96);
                int icon_h = MulDiv(14, dpi, 96);
                int ix = rc.left + MulDiv(6, dpi, 96);
                int iy = rc.top + (rc.bottom - rc.top - icon_h) / 2;
                linkbar_draw_bookmark(dc, ix, iy, dpi, RGB(72, 72, 72));
                RECT tr = {ix + icon_w + MulDiv(5, dpi, 96), rc.top, rc.right - MulDiv(6, dpi, 96), rc.bottom};
                int pi = g_linkgeom.profile[i];
                const char *nm = "会话";
                if (g_app.cfg && pi >= 0 && pi < g_app.cfg->profile_count && g_app.cfg->profiles[pi].name[0]) {
                    nm = g_app.cfg->profiles[pi].name;
                }
                wchar_t *wn = utf8_to_wide(nm);
                SetTextColor(dc, CLR_TEXT);
                DrawTextW(dc, wn ? wn : L"会话", -1, &tr,
                          DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
                free(wn);
            }
            if (g_linkgeom.has_more) {
                RECT mr = g_linkgeom.more_rc;
                if (g_link_hover_more) {
                    fill_col(dc, mr.left, mr.top, mr.right - mr.left, mr.bottom - mr.top, CLR_HOVER_BG);
                    frame_col(dc, mr.left, mr.top, mr.right - mr.left, mr.bottom - mr.top, CLR_HOVER_BORDER, 1);
                }
                int mx = (mr.left + mr.right) / 2;
                int my = (mr.top + mr.bottom) / 2;
                int d = MulDiv(4, dpi, 96);
                if (d < 3) d = 3;
                COLORREF mc = g_link_hover_more ? CLR_ACCENT : RGB(70, 70, 70);
                line_col(dc, mx - d, my - d / 2, mx, my + d / 2, mc, 2);
                line_col(dc, mx, my + d / 2, mx + d, my - d / 2, mc, 2);
            }
            if (g_link_dragging && g_link_drop >= 0) {
                int lx;
                if (g_link_drop < g_linkgeom.count) lx = g_linkgeom.rc[g_link_drop].left - 2;
                else if (g_linkgeom.count > 0) lx = g_linkgeom.rc[g_linkgeom.count - 1].right + 1;
                else lx = ar.right + 4;
                if (lx < ar.right) lx = ar.right + 1;
                if (lx > w - 2) lx = w - 2;
                fill_col(dc, lx, MulDiv(4, dpi, 96), 2, h - MulDiv(8, dpi, 96), CLR_ACCENT);
            }
            SelectObject(dc, f_old);
            end_buffer(hwnd, &ps, dc, bmp, old, w, h);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!g_link_tracking) {
                TRACKMOUSEEVENT tme = {sizeof tme, TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                g_link_tracking = true;
            }
            int x = GET_X_LPARAM(lp);
            int y = GET_Y_LPARAM(lp);
            if (g_link_drag >= 0) {
                if (!g_link_dragging && abs(x - g_link_down_x) >= MulDiv(4, g_app.dpi, 96)) g_link_dragging = true;
                if (g_link_dragging) {
                    int nd = linkbar_drop_at(x);
                    if (nd != g_link_drop) g_link_drop = nd;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return 0;
            }
            POINT pt = {x, y};
            bool hova = PtInRect(&g_linkgeom.add_rc, pt) != 0;
            bool hovm = g_linkgeom.has_more && PtInRect(&g_linkgeom.more_rc, pt) != 0;
            int nh = (hova || hovm) ? -1 : linkbar_hit(x, y);
            if (hova != g_link_hover_add || hovm != g_link_hover_more || nh != g_link_hover) {
                g_link_hover_add = hova;
                g_link_hover_more = hovm;
                g_link_hover = nh;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            g_link_tracking = false;
            if (g_link_drag < 0) {
                g_link_hover = -1;
                g_link_hover_add = false;
                g_link_hover_more = false;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN: {
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            linkbar_calc(hwnd);
            if (PtInRect(&g_linkgeom.add_rc, pt)) {
                App_AddActiveSessionToLinks();
                return 0;
            }
            if (g_linkgeom.has_more && PtInRect(&g_linkgeom.more_rc, pt)) {
                linkbar_more_menu(hwnd);
                return 0;
            }
            int hit = linkbar_hit(pt.x, pt.y);
            if (hit >= 0) {
                g_link_drag = hit;
                g_link_dragging = false;
                g_link_drop = hit;
                g_link_down_x = pt.x;
                SetCapture(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (g_link_drag >= 0) {
                int pos = g_link_drag;
                bool dragged = g_link_dragging;
                int drop = g_link_drop;
                g_link_drag = -1;
                g_link_dragging = false;
                g_link_drop = -1;
                if (GetCapture() == hwnd) ReleaseCapture();
                if (dragged) {
                    int target = drop > pos ? drop - 1 : drop;
                    if (target < 0) target = 0;
                    if (target >= g_linkgeom.count) target = g_linkgeom.count - 1;
                    if (target != pos && pos < g_linkgeom.count && target >= 0) App_MoveLinkSession(pos, target);
                } else if (pos < g_linkgeom.count) {
                    int pi = g_linkgeom.profile[pos];
                    if (g_app.cfg && pi >= 0 && pi < g_app.cfg->profile_count) {
                        App_ConnectInActivePaneOrNewTab(&g_app.cfg->profiles[pi], true);
                    }
                }
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_RBUTTONUP: {
            linkbar_calc(hwnd);
            int hit = linkbar_hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (hit >= 0 && hit < g_linkgeom.count) {
                int pi = g_linkgeom.profile[hit];
                if (g_app.cfg && pi >= 0 && pi < g_app.cfg->profile_count) {
                    linkbar_profile_menu(hwnd, pi, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
                }
            }
            return 0;
        }
        case WM_CAPTURECHANGED:
            if (g_link_drag >= 0) {
                g_link_drag = -1;
                g_link_dragging = false;
                g_link_drop = -1;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

/* ---------------- Session manager panel ---------------- */

static RECT g_panel_btn_rc[4];
static int g_panel_hover_btn = -1;
static int g_panel_content_h = 0;
static bool g_panel_tracking = false;

int chrome_panel_width(void) {
    return 0;
}

static int panel_header_h(void) { return MulDiv(24, g_app.dpi, 96); }
static int panel_footer_h(void) { return MulDiv(28, g_app.dpi, 96); }
static int panel_row_header_h(void) { return MulDiv(20, g_app.dpi, 96); }
static int panel_row_session_h(void) { return MulDiv(22, g_app.dpi, 96); }

static void panel_calc_buttons(HWND hwnd, int w, int h) {
    int fh = panel_footer_h();
    int top = h - fh + 4;
    int bh = fh - 8;
    const int gap = 3;
    int bw = (w - 8 - gap * 3) / 4;
    for (int i = 0; i < 4; i++) {
        g_panel_btn_rc[i].left = 4 + i * (bw + gap);
        g_panel_btn_rc[i].right = g_panel_btn_rc[i].left + bw;
        g_panel_btn_rc[i].top = top;
        g_panel_btn_rc[i].bottom = top + bh;
    }
}

static void panel_draw_icon(HDC dc, bool folder, int x, int y, COLORREF c) {
    if (folder) {
        fill_col(dc, x, y + 2, 12, 9, RGB(240, 200, 90));
        fill_col(dc, x, y + 1, 5, 3, RGB(214, 170, 60));
        fill_col(dc, x + 1, y + 4, 10, 1, RGB(255, 230, 150));
    } else {
        frame_col(dc, x, y + 1, 13, 9, c, 1);
        fill_col(dc, x + 2, y + 3, 9, 6, RGB(235, 244, 255));
        fill_col(dc, x + 5, y + 10, 3, 2, c);
        fill_col(dc, x + 2, y + 12, 9, 1, c);
    }
}

static void panel_context_menu(HWND hwnd, int profile_index, int sx, int sy) {
    if (profile_index < 0 || profile_index >= g_app.cfg->profile_count) return;
    g_app.panel_selected = profile_index;
    InvalidateRect(hwnd, NULL, FALSE);
    bool in_links = str_ieq(g_app.cfg->profiles[profile_index].folder, "Links");
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, L"连接");
    AppendMenuW(m, MF_STRING, 2, L"编辑");
    AppendMenuW(m, MF_STRING, 3, L"复制");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    if (!in_links) AppendMenuW(m, MF_STRING, 5, L"添加到链接栏");
    AppendMenuW(m, MF_STRING, 6, L"移动到文件夹(&M)...");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 4, L"删除");
    Pane *ap = App_ActivePane();
    HWND owner = ap && ap->hwnd ? ap->hwnd : g_app.main;
    SetForegroundWindow(owner);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, sx, sy, 0, owner, NULL);
    DestroyMenu(m);
    PostMessageW(g_app.main, WM_NULL, 0, 0);
    if (cmd == 1) {
        App_ConnectInActivePaneOrNewTab(&g_app.cfg->profiles[profile_index], true);
    } else if (cmd == 2) {
        dialogs_show_session(g_app.main, profile_index);
    } else if (cmd == 3) {
        PostMessageW(g_app.main, WM_COMMAND, MAKEWPARAM(IDC_PANEL_DUPLICATE_INTERNAL, 0), 0);
    } else if (cmd == 4) {
        PostMessageW(g_app.main, WM_COMMAND, MAKEWPARAM(IDC_PANEL_DELETE_INTERNAL, 0), 0);
    } else if (cmd == 5) {
        App_AddProfileToLinks(profile_index);
    } else if (cmd == 6) {
        dialogs_move_profile_to_folder(g_app.main, profile_index);
    }
}

static void panel_folder_menu(HWND hwnd, const char *folder, int sx, int sy) {
    (void)hwnd;
    bool is_default = !folder || !folder[0];
    bool is_links = folder && str_ieq(folder, "Links");
    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING, 1, L"新建会话...");
    AppendMenuW(m, MF_STRING, 2, is_default ? L"新建文件夹..." : L"新建子文件夹...");
    if (!is_default && !is_links) {
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        AppendMenuW(m, MF_STRING, 3, L"重命名文件夹...");
        AppendMenuW(m, MF_STRING, 4, L"删除文件夹");
    }
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 5, L"刷新");
    SetForegroundWindow(g_app.main);
    int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, sx, sy, 0,
                                  g_app.main, NULL);
    DestroyMenu(m);
    PostMessageW(g_app.main, WM_NULL, 0, 0);
    if (cmd == 1) {
        dialogs_show_session_in_folder(g_app.main, -1, is_default ? "" : folder);
    } else if (cmd == 2) {
        dialogs_create_folder(g_app.main, is_default ? "" : folder);
    } else if (cmd == 3) {
        dialogs_rename_folder(g_app.main, folder);
    } else if (cmd == 4) {
        dialogs_delete_folder(g_app.main, folder);
    } else if (cmd == 5) {
        App_PanelRebuild();
    }
}

static void panel_blank_menu(int sx, int sy) {
    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING, 1, L"新建文件夹...");
    AppendMenuW(m, MF_STRING, 2, L"刷新");
    SetForegroundWindow(g_app.main);
    int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, sx, sy, 0,
                                  g_app.main, NULL);
    DestroyMenu(m);
    PostMessageW(g_app.main, WM_NULL, 0, 0);
    if (cmd == 1) {
        dialogs_create_folder(g_app.main, "");
    } else if (cmd == 2) {
        App_PanelRebuild();
    }
}

static LRESULT CALLBACK panel_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HBITMAP bmp;
            HGDIOBJ old;
            int w, h;
            HDC dc = begin_buffer(hwnd, &ps, &bmp, &old, &w, &h);
            HBRUSH bg = CreateSolidBrush(CLR_PANEL_BG);
            RECT all = {0, 0, w, h};
            FillRect(dc, &all, bg);
            DeleteObject(bg);
            fill_col(dc, w - 1, 0, 1, h, RGB(190, 190, 190));
            int hh = panel_header_h();
            fill_col(dc, 0, 0, w - 1, hh, CLR_HEADER_BG);
            fill_col(dc, 0, hh - 1, w - 1, 1, RGB(185, 195, 208));
            RECT hr = {MulDiv(10, g_app.dpi, 96), 0, w - 8, hh};
            draw_text_rect(dc, L"会话管理器", hr, RGB(35, 55, 80), DT_SINGLELINE | DT_VCENTER | DT_LEFT, true);

            int fh = panel_footer_h();
            int list_top = hh;
            int list_bottom = h - fh;
            HRGN clip = CreateRectRgn(0, list_top, w, list_bottom);
            SelectClipRgn(dc, clip);
            int y = list_top - g_app.panel_scroll;
            HFONT ofont;
            select_ui_font(dc, false, &ofont);
            SetBkMode(dc, TRANSPARENT);
            int rh = panel_row_header_h();
            int rs = panel_row_session_h();
            int dpi = g_app.dpi;
            if (g_app.cfg->profile_count == 0) {
                RECT er = {12, list_top + 30, w - 12, list_top + 90};
                SetTextColor(dc, RGB(140, 140, 140));
                DrawTextW(dc, L"暂无会话\n点击下方“新建”创建 SSH 会话", -1, &er, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
            }
            for (int i = 0; i < g_app.panel_row_count; i++) {
                PanelRow *row = &g_app.panel_rows[i];
                int row_h = row->header ? rh : rs;
                if (y + row_h >= list_top && y <= list_bottom) {
                    if (row->header) {
                        fill_col(dc, 4, y, w - 10, row_h, RGB(246, 247, 249));
                        panel_draw_icon(dc, true, MulDiv(10, dpi, 96), y + (row_h - 14) / 2, RGB(200, 160, 60));
                        int count = 0;
                        for (int j = i + 1; j < g_app.panel_row_count && !g_app.panel_rows[j].header; j++) count++;
                        wchar_t label[160], cnt[32];
                        wchar_t *wf = utf8_to_wide(row->folder[0] ? row->folder : "默认");
                        _snwprintf(label, 160, L"%ls", wf);
                        free(wf);
                        _snwprintf(cnt, 32, L"(%d)", count);
                        RECT rr = {MulDiv(28, dpi, 96), y, w - 40, y + row_h};
                        SetTextColor(dc, RGB(60, 75, 95));
                        HFONT fo = (HFONT)SelectObject(dc, g_app.font_bold ? g_app.font_bold : g_app.font);
                        DrawTextW(dc, label, -1, &rr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
                        SelectObject(dc, fo);
                        SIZE csz;
                        GetTextExtentPoint32W(dc, cnt, (int)wcslen(cnt), &csz);
                        RECT cr = {w - csz.cx - 14, y, w - 8, y + row_h};
                        SetTextColor(dc, RGB(140, 150, 165));
                        DrawTextW(dc, cnt, -1, &cr, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
                    } else {
                        int pi = row->profile;
                        bool selected = pi == g_app.panel_selected;
                        if (selected) fill_col(dc, 4, y, w - 10, row_h, CLR_SELECTION);
                        panel_draw_icon(dc, false, MulDiv(24, dpi, 96), y + (row_h - 14) / 2, selected ? CLR_ACCENT : RGB(80, 110, 145));
                        wchar_t *wn = utf8_to_wide(g_app.cfg->profiles[pi].name);
                        RECT rr = {MulDiv(44, dpi, 96), y, w - 12, y + row_h};
                        SetTextColor(dc, RGB(25, 25, 25));
                        DrawTextW(dc, wn, -1, &rr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
                        free(wn);
                    }
                }
                y += row_h;
            }
            SelectObject(dc, ofont);
            g_panel_content_h = (y + g_app.panel_scroll) - list_top;
            SelectClipRgn(dc, NULL);
            DeleteObject(clip);
            /* Scrollbar */
            if (g_panel_content_h > list_bottom - list_top) {
                int track = list_bottom - list_top;
                int maxs = g_panel_content_h - track;
                int thumb = track * track / g_panel_content_h;
                if (thumb < 24) thumb = 24;
                int ty = list_top + (track - thumb) * g_app.panel_scroll / (maxs > 0 ? maxs : 1);
                fill_col(dc, w - 7, ty, 5, thumb, RGB(170, 180, 190));
            }
            /* Footer buttons */
            panel_calc_buttons(hwnd, w, h);
            const wchar_t *labels[4] = {L"新建", L"编辑", L"复制", L"删除"};
            bool sel = g_app.panel_selected >= 0 && g_app.panel_selected < g_app.cfg->profile_count;
            fill_col(dc, 0, h - fh, w - 1, fh, RGB(244, 244, 244));
            fill_col(dc, 0, h - fh, w - 1, 1, RGB(210, 210, 210));
            for (int i = 0; i < 4; i++) {
                RECT r = g_panel_btn_rc[i];
                bool en = i == 0 || sel;
                if (g_panel_hover_btn == i && en) fill_col(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, CLR_HOVER_BG);
                frame_col(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, en ? RGB(190, 195, 200) : RGB(222, 222, 222), 1);
                draw_text_rect(dc, labels[i], r, en ? RGB(40, 40, 40) : CLR_TEXT_DIS, DT_SINGLELINE | DT_VCENTER | DT_CENTER, false);
            }
            end_buffer(hwnd, &ps, dc, bmp, old, w, h);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!g_panel_tracking) {
                TRACKMOUSEEVENT tme = {sizeof tme, TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                g_panel_tracking = true;
            }
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            int hb = -1;
            for (int i = 0; i < 4; i++) {
                if (PtInRect(&g_panel_btn_rc[i], pt)) hb = i;
            }
            if (hb != g_panel_hover_btn) {
                g_panel_hover_btn = hb;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            g_panel_tracking = false;
            g_panel_hover_btn = -1;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_LBUTTONDOWN: {
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            SetFocus(g_app.main);
            RECT crc;
            GetClientRect(hwnd, &crc);
            panel_calc_buttons(hwnd, crc.right, crc.bottom);
            for (int i = 0; i < 4; i++) {
                if (PtInRect(&g_panel_btn_rc[i], pt)) {
                    bool sel = g_app.panel_selected >= 0 && g_app.panel_selected < g_app.cfg->profile_count;
                    if (i == 0) dialogs_show_session(g_app.main, -1);
                    else if (i == 1 && sel) dialogs_show_session(g_app.main, g_app.panel_selected);
                    else if (i == 2 && sel) PostMessageW(g_app.main, WM_COMMAND, MAKEWPARAM(IDC_PANEL_DUPLICATE_INTERNAL, 0), 0);
                    else if (i == 3 && sel) PostMessageW(g_app.main, WM_COMMAND, MAKEWPARAM(IDC_PANEL_DELETE_INTERNAL, 0), 0);
                    return 0;
                }
            }
            int hh = panel_header_h();
            int fh = panel_footer_h();
            if (pt.y >= hh && pt.y < crc.bottom - fh) {
                int y = hh - g_app.panel_scroll;
                for (int i = 0; i < g_app.panel_row_count; i++) {
                    PanelRow *row = &g_app.panel_rows[i];
                    int row_h = row->header ? panel_row_header_h() : panel_row_session_h();
                    if (pt.y >= y && pt.y < y + row_h) {
                        if (!row->header) {
                            g_app.panel_selected = row->profile;
                            InvalidateRect(hwnd, NULL, FALSE);
                        }
                        break;
                    }
                    y += row_h;
                }
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            int hh = panel_header_h();
            RECT crc;
            GetClientRect(hwnd, &crc);
            int fh = panel_footer_h();
            if (pt.y >= hh && pt.y < crc.bottom - fh) {
                int y = hh - g_app.panel_scroll;
                for (int i = 0; i < g_app.panel_row_count; i++) {
                    PanelRow *row = &g_app.panel_rows[i];
                    int row_h = row->header ? panel_row_header_h() : panel_row_session_h();
                    if (pt.y >= y && pt.y < y + row_h) {
                        if (!row->header) {
                            g_app.panel_selected = row->profile;
                            App_ConnectInActivePaneOrNewTab(&g_app.cfg->profiles[row->profile], true);
                        }
                        break;
                    }
                    y += row_h;
                }
            }
            return 0;
        }
        case WM_RBUTTONUP: {
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            RECT crc;
            GetClientRect(hwnd, &crc);
            int hh = panel_header_h();
            int fh = panel_footer_h();
            POINT sp = pt;
            ClientToScreen(hwnd, &sp);
            if (pt.y >= hh && pt.y < crc.bottom - fh) {
                int y = hh - g_app.panel_scroll;
                bool hit = false;
                for (int i = 0; i < g_app.panel_row_count; i++) {
                    PanelRow *row = &g_app.panel_rows[i];
                    int row_h = row->header ? panel_row_header_h() : panel_row_session_h();
                    if (pt.y >= y && pt.y < y + row_h) {
                        hit = true;
                        if (row->header) {
                            panel_folder_menu(hwnd, row->folder, sp.x, sp.y);
                        } else {
                            panel_context_menu(hwnd, row->profile, sp.x, sp.y);
                        }
                        break;
                    }
                    y += row_h;
                }
                if (!hit) panel_blank_menu(sp.x, sp.y);
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            chrome_scroll_panel(&g_app, delta > 0 ? -60 : 60);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void chrome_scroll_panel(App *app, int delta) {
    (void)app;
    RECT crc;
    if (!g_app.panel) return;
    GetClientRect(g_app.panel, &crc);
    int track = (crc.bottom - crc.top) - panel_header_h() - panel_footer_h();
    int maxs = g_panel_content_h - track;
    if (maxs < 0) maxs = 0;
    g_app.panel_scroll += delta;
    if (g_app.panel_scroll < 0) g_app.panel_scroll = 0;
    if (g_app.panel_scroll > maxs) g_app.panel_scroll = maxs;
    InvalidateRect(g_app.panel, NULL, FALSE);
}

void chrome_panel_click_profile(int profile_index, bool dbl) {
    if (profile_index < 0 || profile_index >= g_app.cfg->profile_count) return;
    g_app.panel_selected = profile_index;
    if (dbl) App_ConnectInActivePaneOrNewTab(&g_app.cfg->profiles[profile_index], true);
}

/* ---------------- Status bar ---------------- */

int chrome_status_height(void) {
    return g_app.show_statusbar ? MulDiv(22, g_app.dpi, 96) : 0;
}

static const wchar_t *state_label(int st) {
    switch (st) {
        case SS_CONNECTING: return L"正在连接";
        case SS_HANDSHAKING: return L"正在握手";
        case SS_HOSTKEY: return L"确认主机密钥";
        case SS_AUTHENTICATING: return L"正在认证";
        case SS_OPENING: return L"正在打开会话";
        case SS_CONNECTED: return L"已连接";
        case SS_DISCONNECTED: return L"已断开";
        case SS_FAILED: return L"连接失败";
        default: return L"未连接";
    }
}

static LRESULT CALLBACK status_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_LBUTTONDBLCLK:
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HBITMAP bmp;
            HGDIOBJ old;
            int w, h;
            HDC dc = begin_buffer(hwnd, &ps, &bmp, &old, &w, &h);
            HBRUSH bg = CreateSolidBrush(RGB(240, 240, 240));
            RECT all = {0, 0, w, h};
            FillRect(dc, &all, bg);
            DeleteObject(bg);
            fill_col(dc, 0, 0, w, 1, RGB(200, 200, 200));
            Pane *p = App_ActivePane();
            int dpi = g_app.dpi;
            int pad = MulDiv(8, dpi, 96);
            int seg1 = MulDiv(320, dpi, 96);
            int seg2 = MulDiv(110, dpi, 96);
            int seg3 = MulDiv(190, dpi, 96);
            fill_col(dc, seg1, 4, 1, h - 8, RGB(200, 200, 200));
            fill_col(dc, seg1 + seg2, 4, 1, h - 8, RGB(200, 200, 200));
            fill_col(dc, seg1 + seg2 + seg3, 4, 1, h - 8, RGB(200, 200, 200));
            wchar_t text[512];
            COLORREF dot = RGB(140, 140, 140);
            if (!p) {
                _snwprintf(text, 512, L"就绪");
            } else if (!p->session) {
                _snwprintf(text, 512, L"就绪");
            } else {
                int st = p->state;
                wchar_t wuser[128], whost[256];
                utf8_to_wide_buf(p->profile.username, wuser, 128);
                utf8_to_wide_buf(p->profile.host, whost, 256);
                if (!wuser[0]) wcscpy(wuser, L"?");
                if (!whost[0]) wcscpy(whost, L"?");
                if (st == SS_CONNECTING || st == SS_HANDSHAKING) dot = RGB(230, 150, 30);
                else if (st == SS_HOSTKEY || st == SS_AUTHENTICATING || st == SS_OPENING) dot = RGB(60, 130, 210);
                else if (st == SS_CONNECTED) dot = RGB(40, 170, 80);
                else if (st == SS_FAILED) dot = RGB(210, 60, 50);
                if (p->profile.protocol == PLEX_PROTO_SERIAL) {
                    wchar_t wport[128];
                    utf8_to_wide_buf(p->profile.serial_port[0] ? p->profile.serial_port : "COM1", wport, 128);
                    static const wchar_t parity_ch[5] = {L'N', L'O', L'E', L'M', L'S'};
                    int pai = (p->profile.serial_parity >= 0 && p->profile.serial_parity <= 4)
                                  ? p->profile.serial_parity
                                  : 0;
                    int bits = (p->profile.serial_data_bits >= 5 && p->profile.serial_data_bits <= 8)
                                   ? p->profile.serial_data_bits
                                   : 8;
                    const wchar_t *stops = p->profile.serial_stop_bits == 1   ? L"1.5"
                                           : p->profile.serial_stop_bits == 2 ? L"2"
                                                                              : L"1";
                    wchar_t cfg[48];
                    _snwprintf(cfg, 48, L"%d %d%ls%ls", p->profile.serial_baud > 0 ? p->profile.serial_baud : 9600,
                               bits, &parity_ch[pai], stops);
                    cfg[47] = 0;
                    if (st == SS_FAILED) {
                        wchar_t *wm = utf8_to_wide(p->state_text[0] ? p->state_text : "连接失败");
                        wchar_t brief[160];
                        _snwprintf(brief, 160, L"%ls", wm);
                        free(wm);
                        for (wchar_t *q = brief; *q; q++) {
                            if (*q == L'\n' || *q == L'\r') {
                                *q = 0;
                                break;
                            }
                        }
                        _snwprintf(text, 512, L"SERIAL %ls  %ls  %ls", wport, cfg, brief);
                    } else {
                        _snwprintf(text, 512, L"SERIAL %ls  %ls  %ls", wport, cfg, state_label(st));
                    }
                } else if (p->profile.protocol == PLEX_PROTO_TELNET) {
                    if (st == SS_FAILED) {
                        wchar_t *wm = utf8_to_wide(p->state_text[0] ? p->state_text : "连接失败");
                        wchar_t brief[160];
                        _snwprintf(brief, 160, L"%ls", wm);
                        free(wm);
                        for (wchar_t *q = brief; *q; q++) {
                            if (*q == L'\n' || *q == L'\r') {
                                *q = 0;
                                break;
                            }
                        }
                        _snwprintf(text, 512, L"TELNET %ls:%d  %ls", whost, p->profile.port, brief);
                    } else {
                        _snwprintf(text, 512, L"TELNET %ls:%d  %ls", whost, p->profile.port, state_label(st));
                    }
                } else if (st == SS_FAILED) {
                    wchar_t *wm = utf8_to_wide(p->state_text[0] ? p->state_text : "连接失败");
                    wchar_t brief[160];
                    _snwprintf(brief, 160, L"%ls", wm);
                    free(wm);
                    for (wchar_t *q = brief; *q; q++) {
                        if (*q == L'\n' || *q == L'\r') {
                            *q = 0;
                            break;
                        }
                    }
                    _snwprintf(text, 512, L"SSH2 %ls@%ls:%d  %ls", wuser, whost, p->profile.port, brief);
                } else {
                    _snwprintf(text, 512, L"SSH2  %ls@%ls:%d  %ls", wuser, whost, p->profile.port, state_label(st));
                }
                text[511] = 0;
            }
            int dot_x = pad, dot_y = (h - MulDiv(8, dpi, 96)) / 2;
            fill_col(dc, dot_x, dot_y, MulDiv(8, dpi, 96), MulDiv(8, dpi, 96), dot);
            RECT r1 = {dot_x + MulDiv(16, dpi, 96), 0, seg1 - 6, h};
            draw_text_rect(dc, text, r1, RGB(40, 40, 40), DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX, false);

            wchar_t sztext[64] = L"尺寸: -";
            if (p) _snwprintf(sztext, 64, L"尺寸: %dx%d", p->cols, p->rows);
            RECT r2 = {seg1 + pad, 0, seg1 + seg2 - 6, h};
            draw_text_rect(dc, sztext, r2, RGB(60, 60, 60), DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX, false);

            const wchar_t *logtext = L"日志: 关闭";
            COLORREF logcol = RGB(110, 110, 110);
            if (p && p->logging && session_log_active(p->session)) {
                logtext = L"日志: 记录中";
                logcol = RGB(30, 140, 70);
            }
            RECT r3 = {seg1 + seg2 + pad, 0, seg1 + seg2 + seg3 - 6, h};
            draw_text_rect(dc, logtext, r3, logcol, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX, false);

            const wchar_t *hint = L"PlexShell 0.1";
            COLORREF hintcol = RGB(130, 130, 130);
            if (p && p->cmd_notify_armed) {
                hint = p->cmd_running ? L"命令执行中，完成后提醒" : L"已启用命令完成提醒，等待命令执行";
                hintcol = RGB(30, 110, 200);
            } else if (p && p->zmodem_status[0]) {
                hint = p->zmodem_status;
                if (p->zmodem_active) hintcol = RGB(30, 110, 200);
                else if (wcsstr(p->zmodem_status, L"完成")) hintcol = RGB(30, 140, 70);
                else hintcol = RGB(190, 80, 40);
            }
            RECT r4 = {seg1 + seg2 + seg3 + pad, 0, w - pad, h};
            draw_text_rect(dc, hint, r4, hintcol, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX, false);
            end_buffer(hwnd, &ps, dc, bmp, old, w, h);
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

/* ---------------- Quick command bar ---------------- */

typedef struct {
    int count;
    int index[PLEX_MAX_QUICK_CMDS];
    RECT rc[PLEX_MAX_QUICK_CMDS];
} QuickBarGeom;

static QuickBarGeom g_qbgeom;
static int g_qb_hover = -1;
static bool g_qb_tracking = false;
static HWND g_qb_tip = NULL;
static bool g_qb_tips_dirty = false;
static int g_qb_tip_count = 0;
static wchar_t g_qb_tip_texts[PLEX_MAX_QUICK_CMDS][640];

int chrome_quickbar_height(void) {
    return g_app.show_quickcmd ? MulDiv(24, g_app.dpi, 96) : 0;
}

static void quickbar_label(const QuickCmd *qc, int index, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!qc) return;
    size_t n = 0;
    if (index >= 0) {
        _snwprintf(out, cap, L"%d. ", index + 1);
        out[cap - 1] = 0;
        n = wcslen(out);
    }
    const char *src = qc->name[0] ? qc->name : qc->text;
    wchar_t *w = utf8_to_wide(src ? src : "");
    if (!w) return;
    for (const wchar_t *q = w; *q && n + 1 < cap; q++) {
        wchar_t ch = *q;
        if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
        out[n++] = ch;
    }
    out[n] = 0;
    free(w);
}

static void quickbar_calc(HWND hwnd) {
    memset(&g_qbgeom, 0, sizeof g_qbgeom);
    if (!g_app.cfg) return;
    RECT crc;
    GetClientRect(hwnd, &crc);
    int ch = crc.bottom - crc.top;
    int dpi = g_app.dpi;
    int x = MulDiv(4, dpi, 96);
    HDC dc = GetDC(hwnd);
    HFONT old;
    select_ui_font(dc, false, &old);
    for (int i = 0; i < g_app.cfg->quick_cmd_count && i < PLEX_MAX_QUICK_CMDS && g_qbgeom.count < PLEX_MAX_QUICK_CMDS; i++) {
        const QuickCmd *qc = &g_app.cfg->quick_cmds[i];
        if (!qc->text[0]) continue;
        wchar_t label[576];
        quickbar_label(qc, i, label, sizeof label / sizeof label[0]);
        SIZE sz;
        sz.cx = 0;
        sz.cy = 0;
        GetTextExtentPoint32W(dc, label, (int)wcslen(label), &sz);
        int tw = sz.cx;
        if (tw < MulDiv(12, dpi, 96)) tw = MulDiv(12, dpi, 96);
        if (tw > MulDiv(220, dpi, 96)) tw = MulDiv(220, dpi, 96);
        int iw = tw + MulDiv(11, dpi, 96);
        int pos = g_qbgeom.count++;
        g_qbgeom.index[pos] = i;
        SetRect(&g_qbgeom.rc[pos], x, MulDiv(2, dpi, 96), x + iw, ch - MulDiv(2, dpi, 96));
        x += iw + MulDiv(4, dpi, 96);
    }
    SelectObject(dc, old);
    ReleaseDC(hwnd, dc);
}

static void quickbar_tip_text(const QuickCmd *qc, int index, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!qc) return;
    wchar_t *w = utf8_to_wide(qc->text);
    size_t n = 0;
    if (w) {
        for (const wchar_t *q = w; *q && n + 16 < cap; q++) {
            wchar_t ch = *q;
            if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
            out[n++] = ch;
        }
        free(w);
    }
    out[n] = 0;
    if (index >= 0 && index < PLEX_MAX_QUICK_CMDS) {
        _snwprintf(out + n, cap - n, L"(Ctrl+F%d)", index + 1);
        out[cap - 1] = 0;
    }
}

static void quickbar_sync_tips(HWND hwnd) {
    if (!g_qb_tip || !g_app.cfg) return;
    for (int i = 1; i <= g_qb_tip_count; i++) {
        TOOLINFOW ti;
        memset(&ti, 0, sizeof ti);
        ti.cbSize = sizeof ti;
        ti.hwnd = hwnd;
        ti.uId = (UINT_PTR)i;
        SendMessageW(g_qb_tip, TTM_DELTOOLW, 0, (LPARAM)&ti);
    }
    g_qb_tip_count = 0;
    for (int i = 0; i < g_qbgeom.count && g_qb_tip_count < PLEX_MAX_QUICK_CMDS; i++) {
        int qi = g_qbgeom.index[i];
        if (qi < 0 || qi >= g_app.cfg->quick_cmd_count) continue;
        wchar_t *tip = g_qb_tip_texts[g_qb_tip_count];
        quickbar_tip_text(&g_app.cfg->quick_cmds[qi], qi, tip, 640);
        TOOLINFOW ti;
        memset(&ti, 0, sizeof ti);
        ti.cbSize = sizeof ti;
        ti.uFlags = TTF_SUBCLASS;
        ti.hwnd = hwnd;
        ti.uId = (UINT_PTR)(g_qb_tip_count + 1);
        ti.rect = g_qbgeom.rc[i];
        ti.lpszText = tip;
        SendMessageW(g_qb_tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
        g_qb_tip_count++;
    }
}

static int quickbar_hit(int x, int y) {
    POINT pt = {x, y};
    for (int i = 0; i < g_qbgeom.count; i++) {
        if (PtInRect(&g_qbgeom.rc[i], pt)) return i;
    }
    return -1;
}

static void quickbar_focus_pane(void) {
    Pane *ap = App_ActivePane();
    if (ap && ap->hwnd) SetFocus(ap->hwnd);
}

static void quickbar_add(HWND hwnd) {
    if (!g_app.cfg) return;
    if (g_app.cfg->quick_cmd_count >= PLEX_MAX_QUICK_CMDS) {
        MessageBoxW(g_app.main, L"快速命令数量已达上限（12 条）。", L"快速命令", MB_OK | MB_ICONINFORMATION);
        return;
    }
    QuickCmd qc;
    memset(&qc, 0, sizeof qc);
    qc.enter = true;
    if (dialogs_show_quickcmd(g_app.main, false, &qc)) {
        if (g_app.cfg->quick_cmd_count < PLEX_MAX_QUICK_CMDS) {
            g_app.cfg->quick_cmds[g_app.cfg->quick_cmd_count++] = qc;
            g_qb_tips_dirty = true;
            App_SaveConfig();
            InvalidateRect(hwnd, NULL, FALSE);
        }
    }
    quickbar_focus_pane();
}

static void quickbar_edit(HWND hwnd, int index) {
    if (!g_app.cfg || index < 0 || index >= g_app.cfg->quick_cmd_count) return;
    QuickCmd qc = g_app.cfg->quick_cmds[index];
    if (dialogs_show_quickcmd(g_app.main, true, &qc)) {
        g_app.cfg->quick_cmds[index] = qc;
        g_qb_tips_dirty = true;
        App_SaveConfig();
        InvalidateRect(hwnd, NULL, FALSE);
    }
    quickbar_focus_pane();
}

static void quickbar_delete(HWND hwnd, int index) {
    if (!g_app.cfg || index < 0 || index >= g_app.cfg->quick_cmd_count) return;
    const QuickCmd *qc = &g_app.cfg->quick_cmds[index];
    const char *label = qc->name[0] ? qc->name : qc->text;
    wchar_t *wl = utf8_to_wide(label ? label : "");
    wchar_t msg[512];
    _snwprintf(msg, 512, L"确定要删除快速命令 \"%ls\" 吗？", wl ? wl : L"");
    msg[511] = 0;
    free(wl);
    if (MessageBoxW(g_app.main, msg, L"删除快速命令", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    for (int i = index; i < g_app.cfg->quick_cmd_count - 1; i++) {
        g_app.cfg->quick_cmds[i] = g_app.cfg->quick_cmds[i + 1];
    }
    g_app.cfg->quick_cmd_count--;
    g_qb_tips_dirty = true;
    App_SaveConfig();
    InvalidateRect(hwnd, NULL, FALSE);
    quickbar_focus_pane();
}

static LRESULT CALLBACK quickbar_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            g_qb_tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL,
                                       WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                                       CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                       hwnd, NULL, g_app.inst, NULL);
            if (g_qb_tip) {
                SendMessageW(g_qb_tip, TTM_SETDELAYTIME, TTDT_INITIAL, MAKELPARAM(350, 0));
            }
            g_qb_tips_dirty = true;
            return 0;
        case WM_DESTROY:
            if (g_qb_tip) {
                if (IsWindow(g_qb_tip)) DestroyWindow(g_qb_tip);
                g_qb_tip = NULL;
            }
            g_qb_tip_count = 0;
            return 0;
        case WM_SIZE:
            g_qb_tips_dirty = true;
            quickbar_calc(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HBITMAP bmp;
            HGDIOBJ old;
            int w, h;
            HDC dc = begin_buffer(hwnd, &ps, &bmp, &old, &w, &h);
            quickbar_calc(hwnd);
            if (g_qb_tips_dirty) {
                quickbar_sync_tips(hwnd);
                g_qb_tips_dirty = false;
            }
            fill_col(dc, 0, 0, w, h, CLR_TOOLBAR_BG);
            fill_col(dc, 0, 0, w, 1, CLR_BORDER);
            int dpi = g_app.dpi;
            HFONT f_old;
            select_ui_font(dc, false, &f_old);
            SetBkMode(dc, TRANSPARENT);
            if (g_qbgeom.count == 0) {
                RECT hr = {MulDiv(8, dpi, 96), 0, w - MulDiv(8, dpi, 96), h};
                draw_text_rect(dc, L"双击空白处添加快速命令（快捷键 Ctrl+F1 起）", hr, RGB(145, 145, 145),
                               DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX, false);
            }
            Config *cfg = g_app.cfg;
            for (int i = 0; i < g_qbgeom.count; i++) {
                RECT rc = g_qbgeom.rc[i];
                bool hov = g_qb_hover == i;
                if (hov) {
                    fill_col(dc, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, CLR_HOVER_BG);
                    frame_col(dc, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, CLR_HOVER_BORDER, 1);
                } else {
                    fill_col(dc, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, RGB(250, 250, 250));
                    frame_col(dc, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, RGB(190, 190, 190), 1);
                }
                int qi = g_qbgeom.index[i];
                if (cfg && qi >= 0 && qi < cfg->quick_cmd_count) {
                    wchar_t label[576];
                    quickbar_label(&cfg->quick_cmds[qi], qi, label, sizeof label / sizeof label[0]);
                    RECT tr = rc;
                    tr.left += MulDiv(4, dpi, 96);
                    tr.right -= MulDiv(4, dpi, 96);
                    SetTextColor(dc, CLR_TEXT);
                    DrawTextW(dc, label, -1, &tr,
                              DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
                }
            }
            SelectObject(dc, f_old);
            end_buffer(hwnd, &ps, dc, bmp, old, w, h);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!g_qb_tracking) {
                TRACKMOUSEEVENT tme = {sizeof tme, TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                g_qb_tracking = true;
            }
            int nh = quickbar_hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (nh != g_qb_hover) {
                g_qb_hover = nh;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            g_qb_tracking = false;
            if (g_qb_hover != -1) {
                g_qb_hover = -1;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN: {
            quickbar_calc(hwnd);
            int hit = quickbar_hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (hit >= 0 && g_qbgeom.index[hit] >= 0) {
                int qi = g_qbgeom.index[hit];
                if (g_app.cfg && qi < g_app.cfg->quick_cmd_count) {
                    if (g_app.cfg->quick_cmds[qi].text[0]) App_TriggerQuickCommand(qi);
                }
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            quickbar_calc(hwnd);
            int hit = quickbar_hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (hit < 0) quickbar_add(hwnd);
            return 0;
        }
        case WM_RBUTTONUP: {
            quickbar_calc(hwnd);
            int hit = quickbar_hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (hit >= 0 && g_app.cfg) {
                int qi = g_qbgeom.index[hit];
                if (qi < 0 || qi >= g_app.cfg->quick_cmd_count) return 0;
                HMENU m = CreatePopupMenu();
                AppendMenuW(m, MF_STRING, 1, L"编辑(&E)...");
                AppendMenuW(m, MF_STRING, 2, L"删除(&D)");
                POINT pt;
                GetCursorPos(&pt);
                SetForegroundWindow(g_app.main);
                int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, pt.x, pt.y,
                                         0, hwnd, NULL);
                DestroyMenu(m);
                PostMessageW(hwnd, WM_NULL, 0, 0);
                if (cmd == 1) quickbar_edit(hwnd, qi);
                else if (cmd == 2) quickbar_delete(hwnd, qi);
            }
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

/* ---------------- Tab view and splitter ---------------- */

static void node_layout(SplitNode *n, int x, int y, int w, int h) {
    if (!n) return;
    n->rect.left = x;
    n->rect.top = y;
    n->rect.right = x + w;
    n->rect.bottom = y + h;
    if (n->leaf) {
        if (n->pane && n->pane->hwnd) {
            MoveWindow(n->pane->hwnd, x, y, w, h, TRUE);
        }
        return;
    }
    int gap = MulDiv(6, g_app.dpi, 96);
    if (x + w <= 0 || y + h <= 0) return;
    if (n->dir == 0) {
        int avail = w - gap;
        if (avail < 2) avail = 2;
        int wa = (int)(avail * n->ratio);
        if (wa < 1) wa = 1;
        int wb = avail - wa;
        if (wb < 1) wb = 1;
        node_layout(n->a, x, y, wa, h);
        if (n->splitter) MoveWindow(n->splitter, x + wa, y, gap, h, TRUE);
        node_layout(n->b, x + wa + gap, y, wb, h);
    } else {
        int avail = h - gap;
        if (avail < 2) avail = 2;
        int ha = (int)(avail * n->ratio);
        if (ha < 1) ha = 1;
        int hb = avail - ha;
        if (hb < 1) hb = 1;
        node_layout(n->a, x, y, w, ha);
        if (n->splitter) MoveWindow(n->splitter, x, y + ha, w, gap, TRUE);
        node_layout(n->b, x, y + ha + gap, w, hb);
    }
}

void tabview_layout(Tab *tab) {
    if (!tab || !tab->view || !tab->root) return;
    RECT rc;
    GetClientRect(tab->view, &rc);
    node_layout(tab->root, 0, 0, rc.right - rc.left, rc.bottom - rc.top);
}

static LRESULT CALLBACK tabview_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Tab *tab = (Tab *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return 0;
        }
        case WM_SIZE:
            if (tab) tabview_layout(tab);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            HBRUSH bg = CreateSolidBrush(RGB(40, 40, 40));
            FillRect(dc, &ps.rcPaint, bg);
            DeleteObject(bg);
            EndPaint(hwnd, &ps);
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

HWND tabview_create(Tab *tab) {
    return CreateWindowExW(0, TABVIEW_CLASS, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 10, 10, g_app.main,
                           NULL, g_app.inst, tab);
}

void tabview_destroy(Tab *tab) {
    if (tab && tab->view) {
        DestroyWindow(tab->view);
        tab->view = NULL;
    }
}

static LRESULT CALLBACK splitter_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    GroupNode *node = (GroupNode *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            HBRUSH bg = CreateSolidBrush(RGB(224, 224, 224));
            FillRect(dc, &rc, bg);
            DeleteObject(bg);
            if (node) {
                if (node->dir == 0) {
                    int cx = (rc.left + rc.right) / 2;
                    fill_col(dc, cx, 0, 1, rc.bottom, RGB(160, 160, 160));
                    fill_col(dc, cx + 1, 0, 1, rc.bottom, RGB(250, 250, 250));
                } else {
                    int cy = (rc.top + rc.bottom) / 2;
                    fill_col(dc, 0, cy, rc.right, 1, RGB(160, 160, 160));
                    fill_col(dc, 0, cy + 1, rc.right, 1, RGB(250, 250, 250));
                }
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_SETCURSOR:
            if (node) {
                SetCursor(LoadCursorW(NULL, node->dir == 0 ? IDC_SIZEWE : IDC_SIZENS));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN:
            if (node) {
                SetCapture(hwnd);
                return 0;
            }
            break;
        case WM_MOUSEMOVE:
            if (node && GetCapture() == hwnd) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(g_app.main, &pt);
                int w = node->rect.right - node->rect.left;
                int h = node->rect.bottom - node->rect.top;
                float ratio;
                if (node->dir == 0) ratio = w > 0 ? (float)(pt.x - node->rect.left) / (float)w : 0.5f;
                else ratio = h > 0 ? (float)(pt.y - node->rect.top) / (float)h : 0.5f;
                if (ratio < 0.08f) ratio = 0.08f;
                if (ratio > 0.92f) ratio = 0.92f;
                node->ratio = ratio;
                App_Layout();
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            break;
        case WM_LBUTTONUP:
            if (GetCapture() == hwnd) ReleaseCapture();
            return 0;
        case WM_LBUTTONDBLCLK:
            if (node) {
                node->ratio = 0.5f;
                App_Layout();
                return 0;
            }
            break;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND group_tabbar_create(Group *g) {
    return CreateWindowExW(0, TABBAR_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 100, 24, g_app.main,
                           NULL, g_app.inst, g);
}

void group_tabbar_destroy(Group *g) {
    if (g && g->tabbar) {
        DestroyWindow(g->tabbar);
        g->tabbar = NULL;
    }
}

static bool register_one(const wchar_t *name, WNDPROC proc, UINT style, LPCWSTR cursor_id, HBRUSH brush) {
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = style;
    wc.lpfnWndProc = proc;
    wc.hInstance = g_app.inst;
    wc.hCursor = LoadCursorW(NULL, cursor_id);
    wc.hbrBackground = brush;
    wc.lpszClassName = name;
    if (RegisterClassExW(&wc)) return true;
    return GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

bool chrome_register_classes(HINSTANCE inst) {
    (void)inst;
    bool ok = true;
    ok &= register_one(TOOLBAR_CLASS, toolbar_proc, CS_HREDRAW | CS_VREDRAW, IDC_ARROW, NULL);
    ok &= register_one(LINKBAR_CLASS, linkbar_proc, CS_HREDRAW | CS_VREDRAW, IDC_ARROW, NULL);
    ok &= register_one(TABBAR_CLASS, tabbar_proc, CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS, IDC_ARROW, NULL);
    ok &= register_one(PANEL_CLASS, panel_proc, CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS, IDC_ARROW, NULL);
    ok &= register_one(STATUS_CLASS, status_proc, CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS, IDC_ARROW, NULL);
    ok &= register_one(QUICKBAR_CLASS, quickbar_proc, CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS, IDC_ARROW, NULL);
    ok &= register_one(TABVIEW_CLASS, tabview_proc, CS_HREDRAW | CS_VREDRAW, IDC_ARROW, NULL);
    ok &= register_one(SPLITTER_CLASS, splitter_proc, CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS, IDC_ARROW, NULL);
    ok &= register_one(DRAGPREVIEW_CLASS, dragpreview_proc, CS_HREDRAW | CS_VREDRAW, IDC_ARROW, NULL);
    return ok;
}

void chrome_create(App *app) {
    app->toolbar = CreateWindowExW(0, TOOLBAR_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 100, 40, app->main,
                                   NULL, app->inst, NULL);
    app->linkbar = CreateWindowExW(0, LINKBAR_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 100, 28, app->main,
                                   NULL, app->inst, NULL);
    app->panel = CreateWindowExW(0, PANEL_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 214, 200, app->main,
                                 NULL, app->inst, NULL);
    app->status = CreateWindowExW(0, STATUS_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 100, 24, app->main,
                                  NULL, app->inst, NULL);
    app->quickbar = CreateWindowExW(0, QUICKBAR_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 100, 28,
                                    app->main, NULL, app->inst, NULL);
    app->filepanel = filebrowser_create(app->main);
}

void chrome_refresh(App *app) {
    (void)app;
    if (g_app.toolbar) InvalidateRect(g_app.toolbar, NULL, FALSE);
    if (g_app.linkbar) InvalidateRect(g_app.linkbar, NULL, FALSE);
    for (int i = 0; i < g_app.group_count; i++) {
        Group *g = g_app.groups[i];
        if (g && g->tabbar) InvalidateRect(g->tabbar, NULL, FALSE);
    }
    if (g_app.panel) InvalidateRect(g_app.panel, NULL, FALSE);
    if (g_app.status) InvalidateRect(g_app.status, NULL, FALSE);
    if (g_app.quickbar) InvalidateRect(g_app.quickbar, NULL, FALSE);
    if (g_app.main) DrawMenuBar(g_app.main);
}

void chrome_apply_fonts(App *app) {
    (void)app;
    /* Fonts are owned by app.c; repaint everything after a DPI change. */
    if (g_app.toolbar) InvalidateRect(g_app.toolbar, NULL, FALSE);
    if (g_app.linkbar) InvalidateRect(g_app.linkbar, NULL, FALSE);
    for (int i = 0; i < g_app.group_count; i++) {
        Group *g = g_app.groups[i];
        if (g && g->tabbar) InvalidateRect(g->tabbar, NULL, FALSE);
    }
    if (g_app.panel) InvalidateRect(g_app.panel, NULL, FALSE);
    filebrowser_apply_fonts();
    if (g_app.status) InvalidateRect(g_app.status, NULL, FALSE);
    if (g_app.quickbar) InvalidateRect(g_app.quickbar, NULL, FALSE);
}

static void group_layout(GroupNode *n, int x, int y, int w, int h) {
    if (!n) return;
    n->rect.left = x;
    n->rect.top = y;
    n->rect.right = x + w;
    n->rect.bottom = y + h;
    if (n->leaf) {
        Group *g = n->group;
        if (!g) return;
        g->rect = n->rect;
        int tb = chrome_tabbar_height();
        if (g->tabbar) {
            if (tb) {
                MoveWindow(g->tabbar, x, y, w, tb, TRUE);
                ShowWindow(g->tabbar, SW_SHOW);
            } else {
                ShowWindow(g->tabbar, SW_HIDE);
            }
        }
        int vy = y + tb;
        int vh2 = h - tb;
        if (vh2 < 1) vh2 = 1;
        for (int ti = 0; ti < g->tab_count; ti++) {
            Tab *t = g->tabs[ti];
            if (!t || !t->view) continue;
            MoveWindow(t->view, x, vy, w, vh2, TRUE);
            tabview_layout(t);
            ShowWindow(t->view, ti == g->active_tab ? SW_SHOW : SW_HIDE);
        }
        return;
    }
    int gap = MulDiv(6, g_app.dpi, 96);
    if (w <= 0 || h <= 0) {
        if (n->splitter) ShowWindow(n->splitter, SW_HIDE);
        return;
    }
    if (n->dir == 0) {
        int avail = w - gap;
        if (avail < 2) avail = 2;
        int wa = (int)(avail * n->ratio);
        if (wa < 1) wa = 1;
        int wb = avail - wa;
        if (wb < 1) wb = 1;
        group_layout(n->a, x, y, wa, h);
        if (n->splitter) {
            MoveWindow(n->splitter, x + wa, y, gap, h, TRUE);
            ShowWindow(n->splitter, SW_SHOW);
        }
        group_layout(n->b, x + wa + gap, y, wb, h);
    } else {
        int avail = h - gap;
        if (avail < 2) avail = 2;
        int ha = (int)(avail * n->ratio);
        if (ha < 1) ha = 1;
        int hb = avail - ha;
        if (hb < 1) hb = 1;
        group_layout(n->a, x, y, w, ha);
        if (n->splitter) {
            MoveWindow(n->splitter, x, y + ha, w, gap, TRUE);
            ShowWindow(n->splitter, SW_SHOW);
        }
        group_layout(n->b, x, y + ha + gap, w, hb);
    }
}

void chrome_layout(App *app) {
    RECT rc;
    GetClientRect(app->main, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int y = 0;
    int th = chrome_toolbar_height();
    if (th) {
        MoveWindow(app->toolbar, 0, y, w, th, TRUE);
        ShowWindow(app->toolbar, SW_SHOW);
        y += th;
    } else {
        ShowWindow(app->toolbar, SW_HIDE);
    }
    int lh = chrome_linkbar_height();
    if (lh) {
        MoveWindow(app->linkbar, 0, y, w, lh, TRUE);
        ShowWindow(app->linkbar, SW_SHOW);
        y += lh;
    } else {
        ShowWindow(app->linkbar, SW_HIDE);
    }
    int sh = chrome_status_height();
    int qh = chrome_quickbar_height();
    if (sh) {
        MoveWindow(app->status, 0, h - sh, w, sh, TRUE);
        ShowWindow(app->status, SW_SHOW);
    } else {
        ShowWindow(app->status, SW_HIDE);
    }
    if (qh) {
        MoveWindow(app->quickbar, 0, h - sh - qh, w, qh, TRUE);
        ShowWindow(app->quickbar, SW_SHOW);
    } else {
        ShowWindow(app->quickbar, SW_HIDE);
    }
    int bottom = h - sh - qh;
    int pw = chrome_panel_width();
    if (pw) {
        MoveWindow(app->panel, 0, y, pw, bottom - y, TRUE);
        ShowWindow(app->panel, SW_SHOW);
    } else {
        ShowWindow(app->panel, SW_HIDE);
    }
    int fw = filebrowser_width();
    if (fw > 0 && w - pw - fw < 80) fw = w - pw - 80;
    if (fw < 0) fw = 0;
    if (fw > 0 && app->filepanel) {
        MoveWindow(app->filepanel, w - fw, y, fw, bottom - y, TRUE);
        ShowWindow(app->filepanel, SW_SHOW);
    } else if (app->filepanel) {
        ShowWindow(app->filepanel, SW_HIDE);
    }
    int vx = pw, vy = y, vw = w - pw - fw, vh = bottom - y;
    if (vw < 10) vw = 10;
    if (vh < 10) vh = 10;
    group_layout(app->group_root, vx, vy, vw, vh);
}

void chrome_update_menu_checks(App *app) {
    if (app->menu_view) {
        CheckMenuItem(app->menu_view, IDM_VIEW_PANEL, MF_BYCOMMAND | (app->show_panel ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(app->menu_view, IDM_VIEW_FILEPANEL,
                      MF_BYCOMMAND | (app->show_filepanel ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(app->menu_view, IDM_VIEW_TOOLBAR, MF_BYCOMMAND | (app->show_toolbar ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(app->menu_view, IDM_VIEW_TABBAR, MF_BYCOMMAND | (app->show_tabbar ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(app->menu_view, IDM_VIEW_STATUSBAR, MF_BYCOMMAND | (app->show_statusbar ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(app->menu_view, IDM_VIEW_QUICKCMD, MF_BYCOMMAND | (app->show_quickcmd ? MF_CHECKED : MF_UNCHECKED));
    }
    if (app->menu_tools) {
        Pane *p = App_ActivePane();
        bool la = p && p->logging && session_log_active(p->session);
        CheckMenuItem(app->menu_tools, IDM_TOOLS_LOG, MF_BYCOMMAND | (la ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(app->menu_tools, IDM_TOOLS_NOTIFY_DONE,
                      MF_BYCOMMAND | (p && p->cmd_notify_armed ? MF_CHECKED : MF_UNCHECKED));
        bool conn = p && p->session && session_connected(p->session);
        EnableMenuItem(app->menu_tools, IDM_TOOLS_NOTIFY_DONE,
                       MF_BYCOMMAND | ((conn || (p && p->cmd_notify_armed)) ? MF_ENABLED : MF_GRAYED));
        bool xftp_ok = p && p->has_profile && p->profile.protocol == PLEX_PROTO_SSH && p->profile.host[0];
        EnableMenuItem(app->menu_tools, IDM_TOOLS_XFTP, MF_BYCOMMAND | (xftp_ok ? MF_ENABLED : MF_GRAYED));
    }
}
