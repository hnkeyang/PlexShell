#include "ui/app.h"
#include "core/config.h"
#include "core/util.h"

#include <commctrl.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static const wchar_t *MAIN_CLASS = L"PlexShellMainWindow";

/* ---------------- menus ---------------- */

static HMENU build_menu(void) {
    HMENU bar = CreateMenu();
    HMENU file = CreatePopupMenu();
    HMENU edit = CreatePopupMenu();
    HMENU view = CreatePopupMenu();
    HMENU tools = CreatePopupMenu();
    HMENU tabs = CreatePopupMenu();
    HMENU help = CreatePopupMenu();

    AppendMenuW(file, MF_STRING, IDM_FILE_NEW_SESSION, L"新建会话(&N)...");
    AppendMenuW(file, MF_STRING, IDM_FILE_QUICK_CONNECT, L"快速连接(&Q)...");
    AppendMenuW(file, MF_SEPARATOR, 0, NULL);
    AppendMenuW(file, MF_STRING, IDM_FILE_EXIT, L"退出(&X)");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)file, L"文件(&F)");

    AppendMenuW(edit, MF_STRING, IDM_EDIT_COPY, L"复制(&C)\tCtrl+Insert / Ctrl+C");
    AppendMenuW(edit, MF_STRING, IDM_EDIT_PASTE, L"粘贴(&P)\tShift+Insert / Ctrl+V");
    AppendMenuW(edit, MF_STRING, IDM_EDIT_SELECT_ALL, L"全选(&A)\tCtrl+A");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)edit, L"编辑(&E)");

    AppendMenuW(view, MF_STRING, IDM_VIEW_PANEL, L"会话管理器(&S)");
    AppendMenuW(view, MF_STRING, IDM_VIEW_TOOLBAR, L"工具栏(&T)");
    AppendMenuW(view, MF_STRING, IDM_VIEW_TABBAR, L"标签栏(&B)");
    AppendMenuW(view, MF_STRING, IDM_VIEW_STATUSBAR, L"状态栏(&U)");
    AppendMenuW(view, MF_SEPARATOR, 0, NULL);
    AppendMenuW(view, MF_STRING, IDM_VIEW_SPLIT_H, L"左右分屏(&H)");
    AppendMenuW(view, MF_STRING, IDM_VIEW_SPLIT_V, L"上下分屏(&V)");
    AppendMenuW(view, MF_STRING, IDM_VIEW_CLOSE_PANE, L"关闭窗格(&W)");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)view, L"查看(&V)");

    AppendMenuW(tools, MF_STRING, IDM_TOOLS_LOG, L"日志记录(&L)");
    AppendMenuW(tools, MF_STRING, IDM_TOOLS_DISCONNECT, L"断开连接(&D)");
    AppendMenuW(tools, MF_STRING, IDM_TOOLS_RECONNECT, L"重新连接(&R)");
    AppendMenuW(tools, MF_SEPARATOR, 0, NULL);
    AppendMenuW(tools, MF_STRING, IDM_TOOLS_APPEARANCE, L"外观(&A)...");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)tools, L"工具(&T)");

    AppendMenuW(tabs, MF_STRING, IDM_TAB_NEW, L"新建标签页(&N)\tCtrl+T");
    AppendMenuW(tabs, MF_STRING, IDM_TAB_CLOSE, L"关闭标签页(&C)\tCtrl+W");
    AppendMenuW(tabs, MF_SEPARATOR, 0, NULL);
    AppendMenuW(tabs, MF_STRING, IDM_TAB_NEXT, L"下一个标签页\tCtrl+Tab");
    AppendMenuW(tabs, MF_STRING, IDM_TAB_PREV, L"上一个标签页\tCtrl+Shift+Tab");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)tabs, L"标签页(&W)");

    AppendMenuW(help, MF_STRING, IDM_HELP_ABOUT, L"关于 PlexShell(&A)");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)help, L"帮助(&H)");

    g_app.menu_view = view;
    g_app.menu_tools = tools;
    return bar;
}

/* ---------------- profile actions from the session manager ---------------- */

static void panel_duplicate_selected(void) {
    int idx = g_app.panel_selected;
    if (!g_app.cfg || idx < 0 || idx >= g_app.cfg->profile_count) return;
    Profile np = g_app.cfg->profiles[idx];
    char base[128];
    str_copy(base, sizeof base, np.name);
    char name[128];
    for (int n = 1; n < 1000; n++) {
        if (n == 1) snprintf(name, sizeof name, "%.100s - 副本", base);
        else snprintf(name, sizeof name, "%.100s - 副本 (%d)", base, n);
        if (config_find_profile_by_name(g_app.cfg, name) < 0) break;
    }
    str_copy(np.name, sizeof np.name, name);
    np.id[0] = 0;
    StrBuf err;
    sb_init(&err);
    if (profile_add(g_app.cfg, &np, &err)) {
        App_SaveConfig();
        g_app.panel_selected = g_app.cfg->profile_count - 1;
        App_PanelRebuild();
        App_RefreshChrome();
    } else {
        wchar_t *we = utf8_to_wide(err.data ? err.data : "无法复制会话。");
        MessageBoxW(g_app.main, we, L"复制会话", MB_OK | MB_ICONWARNING);
        free(we);
    }
    sb_free(&err);
}

static void panel_delete_selected(void) {
    int idx = g_app.panel_selected;
    if (!g_app.cfg || idx < 0 || idx >= g_app.cfg->profile_count) return;
    wchar_t *wn = utf8_to_wide(g_app.cfg->profiles[idx].name);
    wchar_t msg[512];
    _snwprintf(msg, 512, L"确定要删除会话 \"%ls\" 吗？", wn);
    msg[511] = 0;
    free(wn);
    if (MessageBoxW(g_app.main, msg, L"删除会话", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    profile_delete(g_app.cfg, idx);
    if (g_app.panel_selected >= g_app.cfg->profile_count) g_app.panel_selected = g_app.cfg->profile_count - 1;
    App_SaveConfig();
    App_PanelRebuild();
    App_RefreshChrome();
}

static void focus_active_pane(void) {
    Pane *p = App_ActivePane();
    if (p && p->hwnd) SetFocus(p->hwnd);
}

static void show_about(void) {
    MessageBoxW(g_app.main,
                L"PlexShell 0.1\n"
                L"仿 Xshell 5 的 SSH 终端（第一阶段）\n\n"
                L"功能：\n"
                L"  - 会话管理器（新建 / 编辑 / 复制 / 删除）\n"
                L"  - 快速连接、密码 / 公钥 / 键盘交互认证\n"
                L"  - 主机密钥校验（known_hosts）\n"
                L"  - 多标签页、左右 / 上下分屏\n"
                L"  - 复制粘贴、全选、鼠标上报\n"
                L"  - 日志记录（TXT / HTML）\n\n"
                L"终端内核：libvterm + Direct2D 渲染",
                L"关于 PlexShell", MB_OK | MB_ICONINFORMATION);
}

/* ---------------- window procedure ---------------- */

static LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_app.main = hwnd;
            g_app.dpi = App_GetDpi(hwnd);
            chrome_create(&g_app);
            App_ApplyDpi(g_app.dpi);
            g_app.menu = build_menu();
            SetMenu(hwnd, g_app.menu);
            App_PanelRebuild();
            App_UpdateMenuChecks();
            App_NewEmptyTab();
            return 0;
        }
        case WM_GETMINMAXINFO: {
            MINMAXINFO *mmi = (MINMAXINFO *)lp;
            int dpi = g_app.dpi > 0 ? g_app.dpi : 96;
            mmi->ptMinTrackSize.x = MulDiv(640, dpi, 96);
            mmi->ptMinTrackSize.y = MulDiv(420, dpi, 96);
            return 0;
        }
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED && g_app.main) App_Layout();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            HBRUSH bg = CreateSolidBrush(RGB(240, 240, 240));
            FillRect(dc, &ps.rcPaint, bg);
            DeleteObject(bg);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_SETFOCUS:
            focus_active_pane();
            return 0;
        case WM_DPICHANGED: {
            int ndpi = HIWORD(wp);
            RECT *sugg = (RECT *)lp;
            if (sugg) {
                SetWindowPos(hwnd, NULL, sugg->left, sugg->top, sugg->right - sugg->left, sugg->bottom - sugg->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            App_ApplyDpi(ndpi);
            App_Layout();
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            Pane *p = App_ActivePane();
            switch (id) {
                case IDM_FILE_NEW_SESSION:
                    App_ShowSessionDialog(-1);
                    break;
                case IDM_FILE_QUICK_CONNECT:
                    App_ShowQuickConnectDialog();
                    break;
                case IDM_FILE_EXIT:
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    break;
                case IDM_EDIT_COPY:
                    if (p) pane_copy(p);
                    break;
                case IDM_EDIT_PASTE:
                    if (p) pane_paste(p);
                    break;
                case IDM_EDIT_SELECT_ALL:
                    if (p) pane_select_all(p);
                    break;
                case IDM_VIEW_PANEL:
                    g_app.show_panel = !g_app.show_panel;
                    App_Layout();
                    App_UpdateMenuChecks();
                    App_RefreshChrome();
                    focus_active_pane();
                    break;
                case IDM_VIEW_TOOLBAR:
                    g_app.show_toolbar = !g_app.show_toolbar;
                    App_Layout();
                    App_UpdateMenuChecks();
                    App_RefreshChrome();
                    focus_active_pane();
                    break;
                case IDM_VIEW_TABBAR:
                    g_app.show_tabbar = !g_app.show_tabbar;
                    App_Layout();
                    App_UpdateMenuChecks();
                    App_RefreshChrome();
                    focus_active_pane();
                    break;
                case IDM_VIEW_STATUSBAR:
                    g_app.show_statusbar = !g_app.show_statusbar;
                    App_Layout();
                    App_UpdateMenuChecks();
                    App_RefreshChrome();
                    focus_active_pane();
                    break;
                case IDM_VIEW_SPLIT_H:
                    App_SplitActive(0);
                    break;
                case IDM_VIEW_SPLIT_V:
                    App_SplitActive(1);
                    break;
                case IDM_VIEW_CLOSE_PANE:
                    if (p) App_ClosePane(p);
                    break;
                case IDM_TOOLS_LOG:
                    if (p) App_ToggleLog(p, true);
                    break;
                case IDM_TOOLS_DISCONNECT:
                    if (p) App_DisconnectPane(p);
                    focus_active_pane();
                    break;
                case IDM_TOOLS_RECONNECT:
                    if (p) App_ReconnectPane(p);
                    focus_active_pane();
                    break;
                case IDM_TOOLS_APPEARANCE:
                    App_ShowAppearanceDialog();
                    focus_active_pane();
                    break;
                case IDM_TAB_NEW:
                    App_NewEmptyTab();
                    focus_active_pane();
                    break;
                case IDM_TAB_CLOSE:
                    App_CloseTabByIndex(g_app.active_tab, true);
                    break;
                case IDM_TAB_NEXT:
                    if (g_app.tab_count > 1 && g_app.active_tab >= 0) {
                        App_SetActiveTab((g_app.active_tab + 1) % g_app.tab_count);
                    }
                    break;
                case IDM_TAB_PREV:
                    if (g_app.tab_count > 1 && g_app.active_tab >= 0) {
                        App_SetActiveTab((g_app.active_tab + g_app.tab_count - 1) % g_app.tab_count);
                    }
                    break;
                case IDM_HELP_ABOUT:
                    show_about();
                    break;
                case IDC_PANEL_DUPLICATE_INTERNAL:
                    panel_duplicate_selected();
                    break;
                case IDC_PANEL_DELETE_INTERNAL:
                    panel_delete_selected();
                    break;
                default:
                    break;
            }
            return 0;
        }
        case WM_NOTIFY:
            return 0;
        case WM_CLOSE:
            if (!g_app.closing) {
                if (App_AnySessionConnected()) {
                    if (MessageBoxW(hwnd, L"仍有会话处于连接状态，确定要退出 PlexShell 吗？", L"退出 PlexShell",
                                    MB_OKCANCEL | MB_ICONQUESTION) != IDOK) {
                        return 0;
                    }
                }
                g_app.closing = true;
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            g_app.closing = true;
            while (g_app.tab_count > 0) {
                Tab *tab = g_app.tabs[g_app.tab_count - 1];
                if (!tab) {
                    g_app.tab_count--;
                    continue;
                }
                App_CloseTab(tab, false);
            }
            App_SaveConfig();
            if (g_app.font) {
                DeleteObject(g_app.font);
                g_app.font = NULL;
            }
            if (g_app.font_bold) {
                DeleteObject(g_app.font_bold);
                g_app.font_bold = NULL;
            }
            if (g_app.menu) {
                DestroyMenu(g_app.menu);
                g_app.menu = NULL;
                g_app.menu_view = NULL;
                g_app.menu_tools = NULL;
            }
            if (g_app.cfg) {
                free(g_app.cfg);
                g_app.cfg = NULL;
            }
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---------------- entry point ---------------- */

static void enable_dpi_awareness(void) {
    HMODULE user = GetModuleHandleW(L"user32.dll");
    if (!user) return;
    typedef BOOL(WINAPI * SetDpiCtxFn)(HANDLE);
    SetDpiCtxFn set_ctx = (SetDpiCtxFn)(void *)GetProcAddress(user, "SetProcessDpiAwarenessContext");
    if (set_ctx) {
        if (set_ctx((HANDLE)-4)) return; /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */
    }
    typedef BOOL(WINAPI * SetDpiAwareFn)(void);
    SetDpiAwareFn set_aware = (SetDpiAwareFn)(void *)GetProcAddress(user, "SetProcessDPIAware");
    if (set_aware) set_aware();
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show) {
    (void)prev;
    (void)cmd;
    enable_dpi_awareness();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof icc;
    icc.dwICC = ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES;
    InitCommonControlsEx(&icc);

    memset(&g_app, 0, sizeof g_app);
    g_app.inst = inst;
    g_app.cfg = xcalloc(1, sizeof(Config));
    config_load(g_app.cfg);
    plex_theme_set(g_app.cfg->color_scheme);
    g_app.show_panel = false;
    g_app.show_toolbar = true;
    g_app.show_tabbar = true;
    g_app.show_statusbar = true;
    g_app.panel_selected = g_app.cfg->profile_count > 0 ? 0 : -1;
    g_app.active_tab = -1;
    g_app.dpi = 96;
    g_app.icon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    HICON icon_small = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                         GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    if (!g_app.icon) g_app.icon = LoadIconW(NULL, IDI_APPLICATION);
    if (!icon_small) icon_small = g_app.icon;

    if (!pane_register_class(inst) || !chrome_register_classes(inst)) {
        MessageBoxW(NULL, L"无法注册窗口类。", L"PlexShell", MB_OK | MB_ICONERROR);
        return 1;
    }

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = main_proc;
    wc.hInstance = inst;
    wc.hIcon = g_app.icon;
    wc.hIconSm = icon_small;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = MAIN_CLASS;
    if (!RegisterClassExW(&wc)) {
        MessageBoxW(NULL, L"无法注册主窗口类。", L"PlexShell", MB_OK | MB_ICONERROR);
        return 1;
    }

    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    int ww = 1120, wh = 720;
    if (ww > sw - 80) ww = sw - 80;
    if (wh > sh - 100) wh = sh - 100;
    if (ww < 800) ww = 800;
    if (wh < 560) wh = 560;
    HWND hwnd = CreateWindowExW(0, MAIN_CLASS, L"PlexShell", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, (sw - ww) / 2,
                                (sh - wh) / 2, ww, wh, NULL, NULL, inst, NULL);
    if (!hwnd) {
        MessageBoxW(NULL, L"无法创建主窗口。", L"PlexShell", MB_OK | MB_ICONERROR);
        return 1;
    }
    ShowWindow(hwnd, show == SW_HIDE ? SW_SHOW : show);
    UpdateWindow(hwnd);
    focus_active_pane();

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    return (int)msg.wParam;
}
