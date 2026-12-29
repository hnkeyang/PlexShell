#include "ui/notify.h"
#include "core/util.h"

#include <windows.h>
#include <windowsx.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define PLEX_TOAST_CLASS L"PlexToast"
#define PLEX_TOAST_MAX 8
#define PLEX_TOAST_DEFAULT_SEC 8

static int toast_auto_close_ms(void) {
    if (!g_app.cfg || !g_app.cfg->notify_auto_close) return 0;
    int sec = g_app.cfg->notify_timeout_sec;
    if (sec < 1) sec = PLEX_TOAST_DEFAULT_SEC;
    if (sec > 300) sec = 300;
    return sec * 1000;
}

typedef struct Toast Toast;
struct Toast {
    Toast *prev;
    Toast *next;
    Pane *pane;
    HWND hwnd;
    wchar_t title[256];
    wchar_t detail[256];
    int exit_code;
    int dpi;
    bool hovered;
    bool close_hovered;
    bool tracking;
};

static Toast *g_toast_head = NULL;
static Toast *g_toast_tail = NULL;
static int g_toast_count = 0;
static bool g_toast_class_registered = false;

static void toast_reflow(void) {
    if (!g_toast_head) return;
    MONITORINFO mi;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    HMONITOR mon = NULL;
    if (g_app.main && IsWindow(g_app.main)) mon = MonitorFromWindow(g_app.main, MONITOR_DEFAULTTONEAREST);
    if (!mon) {
        POINT zero = {0, 0};
        mon = MonitorFromPoint(zero, MONITOR_DEFAULTTOPRIMARY);
    }
    RECT wa;
    if (mon && GetMonitorInfoW(mon, &mi)) {
        wa = mi.rcWork;
    } else {
        wa.left = 0;
        wa.top = 0;
        wa.right = GetSystemMetrics(SM_CXSCREEN);
        wa.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    int dpi = App_GetDpi(g_app.main);
    int w = MulDiv(360, dpi, 96);
    int h = MulDiv(82, dpi, 96);
    int margin = MulDiv(12, dpi, 96);
    int gap = MulDiv(8, dpi, 96);
    int bottom = wa.bottom - margin;
    /* Newest toast sits at the bottom; older ones stack above it. */
    for (Toast *t = g_toast_tail; t; t = t->prev) {
        int top = bottom - h;
        if (t->hwnd && IsWindow(t->hwnd)) {
            SetWindowPos(t->hwnd, HWND_TOPMOST, wa.right - margin - w, top, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
        bottom = top - gap;
    }
}

static void toast_format_duration(uint64_t ms, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return;
    if (ms < 1000) {
        wcscpy(out, L"不到 1 秒");
    } else if (ms < 60000) {
        _snwprintf(out, cap, L"%.1f 秒", (double)ms / 1000.0);
        out[cap - 1] = 0;
    } else {
        uint64_t sec = ms / 1000;
        _snwprintf(out, cap, L"%llu 分 %llu 秒", (unsigned long long)(sec / 60), (unsigned long long)(sec % 60));
        out[cap - 1] = 0;
    }
}

static RECT toast_close_rect(const Toast *t, int width) {
    int size = MulDiv(28, t->dpi, 96);
    RECT rc;
    rc.left = width - size;
    rc.top = 0;
    rc.right = width;
    rc.bottom = size;
    return rc;
}

static void toast_paint(Toast *t, HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int dpi = t->dpi > 0 ? t->dpi : 96;

    COLORREF bg = t->hovered ? RGB(246, 250, 255) : RGB(250, 250, 250);
    HBRUSH br = CreateSolidBrush(bg);
    FillRect(dc, &rc, br);
    DeleteObject(br);

    COLORREF border = t->hovered ? RGB(120, 170, 225) : RGB(160, 160, 160);
    HBRUSH bbr = CreateSolidBrush(border);
    FrameRect(dc, &rc, bbr);
    DeleteObject(bbr);

    COLORREF accent = t->exit_code == 0 ? RGB(40, 160, 80)
                     : (t->exit_code > 0 ? RGB(205, 70, 55) : RGB(60, 130, 210));
    RECT ar = {0, 0, MulDiv(5, dpi, 96), h};
    HBRUSH abr = CreateSolidBrush(accent);
    FillRect(dc, &ar, abr);
    DeleteObject(abr);

    int pad = MulDiv(11, dpi, 96);
    int close_w = MulDiv(26, dpi, 96);
    int left = pad + MulDiv(3, dpi, 96);
    int right = w - close_w;

    SetBkMode(dc, TRANSPARENT);
    HFONT old = (HFONT)SelectObject(dc, g_app.font_bold ? g_app.font_bold : (g_app.font ? g_app.font : (HFONT)GetStockObject(DEFAULT_GUI_FONT)));

    RECT tr = {left, MulDiv(7, dpi, 96), right, MulDiv(28, dpi, 96)};
    SetTextColor(dc, RGB(30, 30, 30));
    DrawTextW(dc, t->title[0] ? t->title : L"终端", -1, &tr,
              DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);

    SelectObject(dc, g_app.font ? g_app.font : (HFONT)GetStockObject(DEFAULT_GUI_FONT));
    RECT dr = {left, MulDiv(28, dpi, 96), right, MulDiv(47, dpi, 96)};
    SetTextColor(dc, t->exit_code > 0 ? RGB(190, 60, 45) : RGB(50, 60, 70));
    DrawTextW(dc, t->detail, -1, &dr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);

    RECT hr = {left, MulDiv(49, dpi, 96), right, MulDiv(67, dpi, 96)};
    SetTextColor(dc, RGB(130, 130, 130));
    DrawTextW(dc, L"点击切换到该终端", -1, &hr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
    SelectObject(dc, old);

    /* Close button. */
    RECT cr = toast_close_rect(t, w);
    if (t->hovered) {
        COLORREF cb = t->close_hovered ? RGB(210, 90, 80) : RGB(230, 235, 240);
        HBRUSH cbr = CreateSolidBrush(cb);
        FillRect(dc, &cr, cbr);
        DeleteObject(cbr);
    }
    int cx = (cr.left + cr.right) / 2;
    int cy = (cr.top + cr.bottom) / 2;
    int d = MulDiv(4, dpi, 96);
    if (d < 3) d = 3;
    COLORREF xc = t->close_hovered ? RGB(255, 255, 255) : RGB(95, 95, 95);
    HPEN pen = CreatePen(PS_SOLID, MulDiv(1, dpi, 96) < 1 ? 1 : MulDiv(1, dpi, 96), xc);
    HGDIOBJ op = SelectObject(dc, pen);
    MoveToEx(dc, cx - d, cy - d, NULL);
    LineTo(dc, cx + d, cy + d);
    MoveToEx(dc, cx + d, cy - d, NULL);
    LineTo(dc, cx - d, cy + d);
    SelectObject(dc, op);
    DeleteObject(pen);
    EndPaint(hwnd, &ps);
}

static void toast_destroy(Toast *t) {
    if (!t) return;
    if (t->prev) t->prev->next = t->next;
    else g_toast_head = t->next;
    if (t->next) t->next->prev = t->prev;
    else g_toast_tail = t->prev;
    t->prev = NULL;
    t->next = NULL;
    HWND hwnd = t->hwnd;
    t->hwnd = NULL;
    if (hwnd && IsWindow(hwnd)) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        DestroyWindow(hwnd);
    }
    g_toast_count--;
    if (g_toast_count < 0) g_toast_count = 0;
    free(t);
    toast_reflow();
}

static LRESULT CALLBACK toast_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Toast *t = (Toast *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (t) toast_paint(t, hwnd);
            else {
                PAINTSTRUCT ps;
                HDC dc = BeginPaint(hwnd, &ps);
                EndPaint(hwnd, &ps);
                (void)dc;
            }
            return 0;
        case WM_TIMER:
            if (t && wp == 1) toast_destroy(t);
            return 0;
        case WM_MOUSEMOVE: {
            if (!t) return 0;
            if (!t->tracking) {
                TRACKMOUSEEVENT tme = {sizeof tme, TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                t->tracking = true;
                t->hovered = true;
                KillTimer(hwnd, 1);
                InvalidateRect(hwnd, NULL, FALSE);            }
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            RECT crc;
            GetClientRect(hwnd, &crc);
            RECT cr = toast_close_rect(t, crc.right - crc.left);
            bool ch = PtInRect(&cr, pt) != 0;
            if (ch != t->close_hovered) {
                t->close_hovered = ch;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (t) {
                t->tracking = false;
                t->hovered = false;
                t->close_hovered = false;
                int auto_ms = toast_auto_close_ms();
                if (auto_ms > 0) SetTimer(hwnd, 1, (UINT)auto_ms, NULL);
                else KillTimer(hwnd, 1);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(NULL, IDC_HAND));
            return TRUE;
        case WM_LBUTTONUP: {
            if (!t) return 0;
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            RECT crc;
            GetClientRect(hwnd, &crc);
            RECT cr = toast_close_rect(t, crc.right - crc.left);
            Pane *pane = t->pane;
            bool close = PtInRect(&cr, pt) != 0;
            toast_destroy(t);
            if (!close && pane) App_ActivatePane(pane);
            return 0;
        }
        case WM_DESTROY:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static void toast_ensure_class(void) {
    if (g_toast_class_registered) return;
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = toast_proc;
    wc.hInstance = g_app.inst ? g_app.inst : GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_HAND);
    wc.lpszClassName = PLEX_TOAST_CLASS;
    if (RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) g_toast_class_registered = true;
}

void notify_command_done(Pane *pane, const wchar_t *title, int exit_code, uint64_t duration_ms) {
    if (!pane) return;
    toast_ensure_class();
    if (!g_toast_class_registered) return;

    while (g_toast_count >= PLEX_TOAST_MAX && g_toast_head) toast_destroy(g_toast_head);

    Toast *t = xcalloc(1, sizeof *t);
    if (!t) return;
    t->pane = pane;
    t->exit_code = exit_code;
    t->dpi = App_GetDpi(g_app.main);
    if (title && title[0]) {
        wcsncpy(t->title, title, 255);
        t->title[255] = 0;
    } else {
        wcscpy(t->title, L"终端");
    }
    wchar_t dur[64];
    toast_format_duration(duration_ms, dur, sizeof dur / sizeof dur[0]);
    if (exit_code >= 0) {
        _snwprintf(t->detail, 256, L"命令已完成 · 退出码 %d · 耗时 %ls", exit_code, dur);
    } else {
        _snwprintf(t->detail, 256, L"命令已完成 · 耗时 %ls", dur);
    }
    t->detail[255] = 0;

    t->prev = g_toast_tail;
    if (g_toast_tail) g_toast_tail->next = t;
    else g_toast_head = t;
    g_toast_tail = t;
    g_toast_count++;

    int w = MulDiv(360, t->dpi, 96);
    int h = MulDiv(82, t->dpi, 96);
    t->hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, PLEX_TOAST_CLASS, L"",
                              WS_POPUP, 0, 0, w, h, g_app.main, NULL,
                              g_app.inst ? g_app.inst : GetModuleHandleW(NULL), t);
    if (!t->hwnd) {
        toast_destroy(t);
        return;
    }
    int auto_ms = toast_auto_close_ms();
    if (auto_ms > 0) SetTimer(t->hwnd, 1, (UINT)auto_ms, NULL);
    toast_reflow();
}

void notify_pane_destroyed(Pane *pane) {
    if (!pane) return;
    Toast *t = g_toast_head;
    while (t) {
        Toast *next = t->next;
        if (t->pane == pane) toast_destroy(t);
        t = next;
    }
}

void notify_shutdown(void) {
    while (g_toast_head) toast_destroy(g_toast_head);
}
