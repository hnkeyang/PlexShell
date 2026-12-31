#include "ui/app.h"
#include "ui/notify.h"
#include "ui/filebrowser.h"
#include "core/config.h"
#include "core/keymap.h"
#include "core/xftp.h"
#include "core/util.h"

#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <windowsx.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static const wchar_t *MAIN_CLASS = L"PlexShellMainWindow";

/* ---------------- command line ---------------- */

typedef struct {
    bool have_target;
    int protocol;
    char host[256];
    int port;
    char user[128];
    bool has_user;
    char title[128];
    bool have_profile;
    char profile_id[64];
    wchar_t error[512];
} CliOptions;

static CliOptions g_cli;

#define PLEX_INSTANCE_MUTEX L"Local\\PlexShell.Instance"
#define PLEX_CLI_COPYDATA 0x504C5843u
#define PLEX_CLI_FORWARD_OK 1

static HANDLE g_instance_mutex = NULL;

static bool cli_span_copy(char *dst, size_t cap, const char *s, const char *e) {
    size_t n = (size_t)(e - s);
    if (n == 0 || n >= cap) return false;
    memcpy(dst, s, n);
    dst[n] = 0;
    return true;
}

static bool cli_span_port(const char *s, const char *e, int *out) {
    if (s >= e) return false;
    long v = 0;
    for (const char *p = s; p < e; p++) {
        if (*p < '0' || *p > '9') return false;
        v = v * 10 + (*p - '0');
        if (v > 65535) return false;
    }
    if (v < 1) return false;
    *out = (int)v;
    return true;
}

static void cli_set_error(CliOptions *o, const wchar_t *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(o->error, sizeof o->error / sizeof o->error[0], fmt, ap);
    va_end(ap);
    o->error[sizeof o->error / sizeof o->error[0] - 1] = 0;
}

static void cli_parse_url(CliOptions *o, const wchar_t *wurl) {
    char *u8 = wide_to_utf8(wurl ? wurl : L"");
    if (!u8) return;
    char *url = u8;
    while (*url == ' ' || *url == '\t') url++;
    size_t len = strlen(url);
    while (len > 0 && (url[len - 1] == ' ' || url[len - 1] == '\t' || url[len - 1] == '\r' || url[len - 1] == '\n')) {
        url[--len] = 0;
    }
    const char *sep = strstr(url, "://");
    if (!sep) {
        cli_set_error(o, L"无法解析连接地址（应为 telnet://host:port 或 ssh://[user@]host[:port]）：%ls", wurl);
        free(u8);
        return;
    }
    int proto = -1;
    size_t slen = (size_t)(sep - url);
    if (slen == 6 && _strnicmp(url, "telnet", 6) == 0) proto = PLEX_PROTO_TELNET;
    else if (slen == 3 && _strnicmp(url, "ssh", 3) == 0) proto = PLEX_PROTO_SSH;
    if (proto < 0) {
        cli_set_error(o, L"不支持的协议（仅支持 telnet:// 与 ssh://）：%ls", wurl);
        free(u8);
        return;
    }
    int defport = proto == PLEX_PROTO_TELNET ? 23 : 22;
    const char *a = sep + 3;
    const char *end = a;
    while (*end && *end != '/' && *end != '?' && *end != '#') end++;
    const char *at = NULL;
    for (const char *q = a; q < end; q++) {
        if (*q == '@') at = q;
    }
    const char *hs = a;
    char user[128] = "";
    bool has_user = false;
    if (at) {
        if (!cli_span_copy(user, sizeof user, a, at)) {
            cli_set_error(o, L"连接地址中的用户名无效：%ls", wurl);
            free(u8);
            return;
        }
        has_user = true;
        hs = at + 1;
    }
    char host[256] = "";
    int port = defport;
    if (hs < end && *hs == '[') {
        const char *rb = memchr(hs + 1, ']', (size_t)(end - hs - 1));
        if (!rb || !cli_span_copy(host, sizeof host, hs + 1, rb)) {
            cli_set_error(o, L"连接地址中的主机名无效：%ls", wurl);
            free(u8);
            return;
        }
        if (rb + 1 < end) {
            if (rb[1] != ':' || !cli_span_port(rb + 2, end, &port)) {
                cli_set_error(o, L"连接地址中的端口无效：%ls", wurl);
                free(u8);
                return;
            }
        }
    } else {
        const char *colon = NULL;
        int colons = 0;
        for (const char *q = hs; q < end; q++) {
            if (*q == ':') {
                colon = q;
                colons++;
            }
        }
        const char *he = end;
        if (colons == 1) {
            he = colon;
            if (!cli_span_port(colon + 1, end, &port)) {
                cli_set_error(o, L"连接地址中的端口无效：%ls", wurl);
                free(u8);
                return;
            }
        }
        if (!cli_span_copy(host, sizeof host, hs, he)) {
            cli_set_error(o, L"连接地址中的主机名无效：%ls", wurl);
            free(u8);
            return;
        }
    }
    o->have_target = true;
    o->protocol = proto;
    str_copy(o->host, sizeof o->host, host);
    o->port = port;
    o->has_user = has_user;
    if (has_user) str_copy(o->user, sizeof o->user, user);
    else o->user[0] = 0;
    free(u8);
}

static bool cli_flag_match(const wchar_t *arg, const wchar_t *name, const wchar_t **value) {
    if (!arg || (arg[0] != L'-' && arg[0] != L'/')) return false;
    arg++;
    size_t n = wcslen(name);
    if (_wcsnicmp(arg, name, n) != 0) return false;
    if (arg[n] == 0) {
        *value = NULL;
        return true;
    }
    if (arg[n] == L'=') {
        *value = arg + n + 1;
        return true;
    }
    return false;
}

/* Xshell-compatible subset: -url <telnet://host:port | ssh://[user@]host[:port]>
   and -newtab <title> (used by GNS3 console commands). */
static void cli_parse_line(const wchar_t *cmdline, CliOptions *o) {
    memset(o, 0, sizeof *o);
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(cmdline && cmdline[0] ? cmdline : L"", &argc);
    if (!argv) return;
    for (int i = 1; i < argc; i++) {
        const wchar_t *arg = argv[i];
        const wchar_t *val = NULL;
        if (cli_flag_match(arg, L"url", &val)) {
            if (!val) {
                if (i + 1 < argc) {
                    val = argv[++i];
                } else {
                    cli_set_error(o, L"缺少 -url 参数值（应为 telnet://host:port 或 ssh://[user@]host[:port]）。");
                    continue;
                }
            }
            cli_parse_url(o, val);
        } else if (cli_flag_match(arg, L"newtab", &val) || cli_flag_match(arg, L"new-tab", &val)) {
            if (!val) {
                if (i + 1 >= argc) continue;
                val = argv[++i];
            }
            char *t = wide_to_utf8(val);
            if (t) {
                str_copy(o->title, sizeof o->title, t);
                free(t);
            }
        } else if (cli_flag_match(arg, L"profile", &val)) {
            if (!val) {
                if (i + 1 >= argc) continue;
                val = argv[++i];
            }
            char *p = wide_to_utf8(val);
            if (p) {
                str_copy(o->profile_id, sizeof o->profile_id, p);
                free(p);
            }
            if (o->profile_id[0]) o->have_profile = true;
        } else if (_wcsnicmp(arg, L"telnet://", 9) == 0 || _wcsnicmp(arg, L"ssh://", 6) == 0) {
            cli_parse_url(o, arg);
        }
    }
    LocalFree(argv);
}

static void cli_parse_args(void) {
    cli_parse_line(GetCommandLineW(), &g_cli);
}

static void cli_default_appearance(Profile *prof) {
    if (!g_app.cfg) return;
    str_copy(prof->color_scheme, sizeof prof->color_scheme, g_app.cfg->color_scheme);
    str_copy(prof->font_family, sizeof prof->font_family, g_app.cfg->font_family);
    prof->cursor_style = g_app.cfg->cursor_style;
}

static void cli_build_profile(const CliOptions *o, Profile *prof) {
    if (o->protocol == PLEX_PROTO_SSH) {
        int def_idx = g_app.cfg ? config_find_profile_by_name(g_app.cfg, "default") : -1;
        if (def_idx >= 0) {
            profile_copy(prof, &g_app.cfg->profiles[def_idx]);
            prof->id[0] = 0;
            prof->folder[0] = 0;
        } else {
            profile_init_defaults(prof);
            cli_default_appearance(prof);
            wchar_t wu[128];
            DWORD wsz = (DWORD)(sizeof wu / sizeof wu[0]);
            if (GetEnvironmentVariableW(L"USERNAME", wu, wsz) > 0 && wu[0]) {
                char *u = wide_to_utf8(wu);
                if (u) {
                    str_copy(prof->username, sizeof prof->username, u);
                    free(u);
                }
            }
            if (!prof->username[0]) str_copy(prof->username, sizeof prof->username, "root");
            prof->auth_method = PLEX_AUTH_PASSWORD;
            prof->remember_password = false;
        }
        str_copy(prof->host, sizeof prof->host, o->host);
        prof->port = o->port;
        prof->protocol = PLEX_PROTO_SSH;
        if (o->has_user) str_copy(prof->username, sizeof prof->username, o->user);
    } else {
        profile_init_defaults(prof);
        cli_default_appearance(prof);
        prof->protocol = PLEX_PROTO_TELNET;
        str_copy(prof->host, sizeof prof->host, o->host);
        prof->port = o->port;
    }
    if (o->title[0]) {
        str_copy(prof->name, sizeof prof->name, o->title);
    } else {
        _snprintf(prof->name, sizeof prof->name, "%s:%d", o->host, o->port);
        prof->name[sizeof(prof->name) - 1] = 0;
    }
}

static void cli_connect_initial(const CliOptions *o) {
    if (!o->have_target || o->error[0]) return;
    Pane *p = App_ActivePane();
    if (!p) {
        Tab *t = App_NewEmptyTab();
        if (t) p = t->active;
    }
    if (!p) return;
    Profile *prof = xcalloc(1, sizeof *prof);
    if (!prof) return;
    cli_build_profile(o, prof);
    App_ConnectPane(p, prof);
    free(prof);
}

static void cli_connect_saved_profile(const CliOptions *o) {
    if (!o->have_profile || o->error[0] || !g_app.cfg) return;
    int idx = config_find_profile_by_id(g_app.cfg, o->profile_id);
    if (idx < 0) idx = config_find_profile_by_name(g_app.cfg, o->profile_id);
    if (idx < 0) return;
    Pane *p = App_ActivePane();
    if (!p) {
        Tab *t = App_NewEmptyTab();
        if (t) p = t->active;
    }
    if (!p) return;
    App_ConnectPane(p, &g_app.cfg->profiles[idx]);
}

static bool cli_open_new_tab(const CliOptions *o) {
    if (!o->have_target || o->error[0]) return false;
    Profile *prof = xcalloc(1, sizeof *prof);
    if (!prof) return false;
    cli_build_profile(o, prof);
    Tab *t = App_NewTabWithProfile(prof, true);
    free(prof);
    return t != NULL;
}

/* Hand the CLI target to an already running PlexShell window via WM_COPYDATA
   so it opens a new tab there instead of spawning another window. */
static bool cli_forward_existing(const CliOptions *o) {
    if (!o->have_target || o->error[0]) return false;
    HWND existing = NULL;
    for (int i = 0; i < 40; i++) {
        existing = FindWindowW(MAIN_CLASS, NULL);
        if (existing) break;
        Sleep(100);
    }
    if (!existing) return false;
    const wchar_t *cmdline = GetCommandLineW();
    COPYDATASTRUCT cds;
    memset(&cds, 0, sizeof cds);
    cds.dwData = PLEX_CLI_COPYDATA;
    cds.cbData = (DWORD)((wcslen(cmdline) + 1) * sizeof(wchar_t));
    cds.lpData = (void *)cmdline;
    DWORD_PTR result = 0;
    LRESULT sent = SendMessageTimeoutW(existing, WM_COPYDATA, 0, (LPARAM)&cds, SMTO_ABORTIFHUNG | SMTO_BLOCK, 5000,
                                       &result);
    return sent != 0 && result == PLEX_CLI_FORWARD_OK;
}

/* ---------------- menus ---------------- */

/* Dispatch an Alt+<key> shortcut from the configured keybindings while focus may be
   on the menu bar, panel, toolbar or any other child window, not just a terminal pane. */
static bool dispatch_alt_binding(WPARAM vk, bool shift) {
    if (!g_app.cfg) return false;
    for (int i = 0; i < g_app.cfg->keybind_count && i < PLEX_MAX_KEYBINDS; i++) {
        const KeyBinding *kb = &g_app.cfg->keybinds[i];
        if (kb->type != PLEX_KB_TYPE_MENU) continue;
        if (!keymap_match(kb->combo, (int)vk, false, shift, true)) continue;
        if (kb->action == IDM_TAB_GOTO) {
            int n = atoi(kb->param);
            if (n >= 1 && n <= App_ActiveTabCount()) App_SetActiveTab(n - 1);
        } else {
            PostMessageW(g_app.main, WM_COMMAND, (WPARAM)kb->action, 0);
        }
        return true;
    }
    return false;
}

static HMENU build_menu(void) {
    HMENU bar = CreateMenu();
    HMENU file = CreatePopupMenu();
    HMENU edit = CreatePopupMenu();
    HMENU view = CreatePopupMenu();
    HMENU tools = CreatePopupMenu();
    HMENU tabs = CreatePopupMenu();
    HMENU help = CreatePopupMenu();

    AppendMenuW(file, MF_STRING, IDM_FILE_NEW_SESSION, L"新建会话(&N)...\tAlt+N");
    AppendMenuW(file, MF_STRING, IDM_FILE_QUICK_CONNECT, L"快速连接(&Q)...\tAlt+Q");
    AppendMenuW(file, MF_STRING, IDM_FILE_PROPERTIES, L"会话属性(&P)...\tAlt+P");
    AppendMenuW(file, MF_SEPARATOR, 0, NULL);
    AppendMenuW(file, MF_STRING, IDM_FILE_EXIT, L"退出(&X)\tAlt+X");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)file, L"文件(&F)");

    AppendMenuW(edit, MF_STRING, IDM_EDIT_COPY, L"复制(&C)\tCtrl+Insert / Ctrl+Shift+C");
    AppendMenuW(edit, MF_STRING, IDM_EDIT_PASTE, L"粘贴(&P)\tShift+Insert / Ctrl+V");
    AppendMenuW(edit, MF_STRING, IDM_EDIT_SELECT_ALL, L"全选(&A)\tCtrl+Shift+A");
    AppendMenuW(edit, MF_SEPARATOR, 0, NULL);
    AppendMenuW(edit, MF_STRING, IDM_EDIT_FIND, L"查找(&F)...\tCtrl+F");
    AppendMenuW(edit, MF_STRING, IDM_EDIT_FIND_NEXT, L"查找下一个(&N)\tF3");
    AppendMenuW(edit, MF_STRING, IDM_EDIT_FIND_PREV, L"向上查找(&P)\tShift+F3");
    AppendMenuW(edit, MF_STRING, IDM_EDIT_FIND_CLEAR, L"清除查找标记(&L)");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)edit, L"编辑(&E)");

    AppendMenuW(view, MF_STRING, IDM_VIEW_PANEL, L"会话(&O)...\tAlt+O");
    AppendMenuW(view, MF_STRING, IDM_VIEW_FILEPANEL, L"文件浏览(&F)");
    AppendMenuW(view, MF_STRING, IDM_VIEW_TOOLBAR, L"工具栏(&T)\tAlt+T");
    AppendMenuW(view, MF_STRING, IDM_VIEW_TABBAR, L"标签栏(&B)\tAlt+B");
    AppendMenuW(view, MF_STRING, IDM_VIEW_STATUSBAR, L"状态栏(&U)\tAlt+U");
    AppendMenuW(view, MF_STRING, IDM_VIEW_QUICKCMD, L"快速命令栏(&K)\tAlt+K");
    AppendMenuW(view, MF_SEPARATOR, 0, NULL);
    AppendMenuW(view, MF_STRING, IDM_VIEW_SPLIT_H, L"左右分屏(&H)\tAlt+H");
    AppendMenuW(view, MF_STRING, IDM_VIEW_SPLIT_V, L"上下分屏(&V)\tAlt+V");
    AppendMenuW(view, MF_STRING, IDM_VIEW_CLOSE_PANE, L"关闭窗格(&W)\tAlt+W");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)view, L"查看(&V)");

    AppendMenuW(tools, MF_STRING, IDM_TOOLS_LOG, L"日志记录(&L)\tAlt+L");
    AppendMenuW(tools, MF_STRING, IDM_TOOLS_NOTIFY_DONE, L"命令执行完成后提醒(&N)");
    AppendMenuW(tools, MF_STRING, IDM_TOOLS_DISCONNECT, L"断开连接(&D)\tAlt+D");
    AppendMenuW(tools, MF_STRING, IDM_TOOLS_RECONNECT, L"重新连接(&R)\tAlt+R");
    AppendMenuW(tools, MF_STRING, IDM_TOOLS_XFTP, L"用 Xftp 打开(&X)");
    AppendMenuW(tools, MF_SEPARATOR, 0, NULL);
    AppendMenuW(tools, MF_STRING, IDM_TOOLS_OPTIONS, L"选项(&O)...");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)tools, L"工具(&T)");

    AppendMenuW(tabs, MF_STRING, IDM_TAB_NEW, L"新建标签页(&N)\tCtrl+T");
    AppendMenuW(tabs, MF_STRING, IDM_TAB_CLOSE, L"关闭标签页(&C)\tCtrl+Shift+F4");
    AppendMenuW(tabs, MF_STRING, IDM_TAB_DUPLICATE, L"复制当前终端(&D)");
    AppendMenuW(tabs, MF_STRING, IDM_TAB_DUPLICATE_CHANNEL, L"复制 SSH Channel(&H)");
    AppendMenuW(tabs, MF_SEPARATOR, 0, NULL);
    AppendMenuW(tabs, MF_STRING, IDM_TAB_NEXT, L"下一个标签页\tCtrl+Tab");
    AppendMenuW(tabs, MF_STRING, IDM_TAB_PREV, L"上一个标签页\tCtrl+Shift+Tab");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)tabs, L"标签页(&W)");

    AppendMenuW(help, MF_STRING, IDM_HELP_ABOUT, L"关于 PlexShell(&A)\tAlt+A");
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
        if (config_find_profile_by_name_in_folder(g_app.cfg, name, np.folder) < 0) break;
    }
    str_copy(np.name, sizeof np.name, name);
    np.id[0] = 0;
    StrBuf err;
    sb_init(&err);
    if (profile_add(g_app.cfg, &np, &err)) {
        int ni = config_find_profile_by_id(g_app.cfg, np.id);
        if (ni >= 0) g_app.panel_selected = ni;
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
    App_DeleteProfile(g_app.panel_selected);
}

static void focus_active_pane(void) {
    Pane *p = App_ActivePane();
    if (p && p->hwnd) SetFocus(p->hwnd);
}

/* Windows delivers WM_MOUSEWHEEL to the focus window. When the focus is not a
   Pane (main window, panel, quick command bar, etc.), forward the wheel to the
   Pane under the cursor so scrolling history works wherever the mouse points. */
static void route_wheel_to_pane(WPARAM wp, LPARAM lp) {
    if (!g_app.main) return;
    POINT pt;
    pt.x = GET_X_LPARAM(lp);
    pt.y = GET_Y_LPARAM(lp);
    HWND h = WindowFromPoint(pt);
    if (!h) return;
    if (h != g_app.main && !IsChild(g_app.main, h)) return;
    while (h && h != g_app.main) {
        wchar_t cls[64];
        if (GetClassNameW(h, cls, 64) > 0 && wcscmp(cls, L"PlexPane") == 0) {
            Pane *p = (Pane *)GetWindowLongPtrW(h, GWLP_USERDATA);
            if (p) pane_handle_wheel(p, wp, lp);
            return;
        }
        h = GetParent(h);
    }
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

static void collect_restore_session(Pane *p, void *ctx) {
    (void)ctx;
    if (!g_app.cfg || !p || !p->session || !p->has_profile) return;
    if (p->state == SS_IDLE || p->state == SS_DISCONNECTED || p->state == SS_FAILED) return;
    if (g_app.cfg->restore_count >= PLEX_MAX_RESTORE_SESSIONS) return;
    RestoreSession *rs = &g_app.cfg->restore_sessions[g_app.cfg->restore_count++];
    memset(rs, 0, sizeof *rs);
    str_copy(rs->id, sizeof rs->id, p->profile.id);
    str_copy(rs->name, sizeof rs->name, p->profile.name);
    str_copy(rs->host, sizeof rs->host, p->profile.host);
    rs->port = p->profile.port > 0 ? p->profile.port : (p->profile.protocol == PLEX_PROTO_TELNET ? 23 : 22);
    rs->protocol = p->profile.protocol;
    str_copy(rs->username, sizeof rs->username, p->profile.username);
}

static void wstr_append(wchar_t *dst, size_t cap, const wchar_t *src) {
    size_t dl = wcslen(dst);
    if (dl + 1 >= cap) return;
    wcsncpy(dst + dl, src, cap - dl - 1);
    dst[cap - 1] = 0;
}

static void maybe_restore_sessions(void) {
    Config *cfg = g_app.cfg;
    if (!cfg || cfg->restore_count <= 0) return;
    int n = cfg->restore_count;
    if (n > PLEX_MAX_RESTORE_SESSIONS) n = PLEX_MAX_RESTORE_SESSIONS;
    wchar_t msg[2048];
    wchar_t line[512];
    msg[0] = 0;
    _snwprintf(line, 512, L"上次退出时存在 %d 个处于连接状态的会话：\n", n);
    line[511] = 0;
    wstr_append(msg, 2048, line);
    int shown = 0;
    for (int i = 0; i < n && shown < 12; i++) {
        const RestoreSession *rs = &cfg->restore_sessions[i];
        wchar_t *wn = utf8_to_wide(rs->name[0] ? rs->name : rs->host);
        wchar_t *wh = utf8_to_wide(rs->host);
        _snwprintf(line, 512, L"  - %ls (%ls)\n", wn ? wn : L"", wh ? wh : L"");
        line[511] = 0;
        free(wn);
        free(wh);
        if (wcslen(msg) + wcslen(line) + 64 >= 2048) break;
        wstr_append(msg, 2048, line);
        shown++;
    }
    if (n > shown && wcslen(msg) + 96 < 2048) {
        _snwprintf(line, 512, L"  …… 以及另外 %d 个\n", n - shown);
        line[511] = 0;
        wstr_append(msg, 2048, line);
    }
    wstr_append(msg, 2048, L"\n是否恢复这些会话？");
    bool restore = MessageBoxW(g_app.main, msg, L"恢复会话", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON1) == IDYES;
    /* Clear the snapshot before acting so a crash during restore cannot loop the prompt. */
    RestoreSession saved[PLEX_MAX_RESTORE_SESSIONS];
    int sc = n;
    memcpy(saved, cfg->restore_sessions, (size_t)sc * sizeof saved[0]);
    cfg->restore_count = 0;
    App_SaveConfig();
    if (!restore) return;
    bool used_initial = false;
    for (int i = 0; i < sc; i++) {
        const RestoreSession *rs = &saved[i];
        int idx = -1;
        if (rs->id[0]) idx = config_find_profile_by_id(cfg, rs->id);
        if (idx < 0 && rs->name[0]) idx = config_find_profile_by_name(cfg, rs->name);
        Profile *prof = xcalloc(1, sizeof *prof);
        if (!prof) continue;
        if (idx >= 0) {
            profile_copy(prof, &cfg->profiles[idx]);
        } else {
            profile_init_defaults(prof);
            str_copy(prof->name, sizeof prof->name, rs->name[0] ? rs->name : rs->host);
            str_copy(prof->host, sizeof prof->host, rs->host);
            prof->port = rs->port > 0 ? rs->port : (rs->protocol == PLEX_PROTO_TELNET ? 23 : 22);
            prof->protocol = rs->protocol;
            str_copy(prof->username, sizeof prof->username, rs->username);
        }
        /* Reuse the initial empty local-shell tab for the first restored session. */
        if (!used_initial) {
            App_ConnectInActivePaneOrNewTab(prof, true);
            used_initial = true;
        } else {
            App_NewTabWithProfile(prof, true);
        }
        free(prof);
    }
    focus_active_pane();
}

typedef struct {
    const char *id;
    bool found;
} OpenCheck;

static void check_open_profile(Pane *p, void *ctx) {
    OpenCheck *c = (OpenCheck *)ctx;
    if (!c || c->found || !p || !p->has_profile || !p->session) return;
    if (p->state == SS_IDLE || p->state == SS_DISCONNECTED || p->state == SS_FAILED) return;
    if (strcmp(p->profile.id, c->id) == 0) c->found = true;
}

static bool profile_is_open(const char *id) {
    if (!id || !id[0]) return false;
    OpenCheck c;
    c.id = id;
    c.found = false;
    App_ForEachPaneAll(check_open_profile, &c);
    return c.found;
}

static void open_startup_sessions(void) {
    Config *cfg = g_app.cfg;
    if (!cfg || cfg->startup_count <= 0) return;
    bool used_initial = false;
    for (int i = 0; i < cfg->startup_count && i < PLEX_MAX_STARTUP_SESSIONS; i++) {
        const char *id = cfg->startup_sessions[i];
        if (!id[0]) continue;
        int idx = config_find_profile_by_id(cfg, id);
        if (idx < 0) continue;
        if (profile_is_open(cfg->profiles[idx].id)) continue;
        Profile prof;
        profile_copy(&prof, &cfg->profiles[idx]);
        if (!used_initial) {
            App_ConnectInActivePaneOrNewTab(&prof, true);
            used_initial = true;
        } else {
            App_NewTabWithProfile(&prof, true);
        }
    }
    if (used_initial) focus_active_pane();
}

/* ---------------- window procedure ---------------- */

typedef struct {
    HWND hwnd;
    Pane *pane;
} FindPaneCtx;

static void find_pane_by_hwnd_cb(Pane *p, void *ctx) {
    FindPaneCtx *fc = (FindPaneCtx *)ctx;
    if (!fc->pane && p && p->hwnd == fc->hwnd) fc->pane = p;
}

#define PLEX_TIMER_XFTP_CLEANUP 0x51
#define XFTP_CLEANUP_DELAY_MS 12000
#define XFTP_CLEANUP_MAX 8

static wchar_t g_xftp_cleanup[XFTP_CLEANUP_MAX][MAX_PATH];
static int g_xftp_cleanup_count = 0;

static void xftp_cleanup_queue_add(HWND hwnd, const wchar_t *dir) {
    if (!dir || !dir[0]) return;
    if (g_xftp_cleanup_count >= XFTP_CLEANUP_MAX) {
        xftp_remove_temp_dir(g_xftp_cleanup[0]);
        memmove(g_xftp_cleanup[0], g_xftp_cleanup[1], sizeof g_xftp_cleanup[0] * (XFTP_CLEANUP_MAX - 1));
        g_xftp_cleanup_count--;
    }
    wcsncpy(g_xftp_cleanup[g_xftp_cleanup_count], dir, MAX_PATH - 1);
    g_xftp_cleanup[g_xftp_cleanup_count][MAX_PATH - 1] = 0;
    g_xftp_cleanup_count++;
    SetTimer(hwnd, PLEX_TIMER_XFTP_CLEANUP, XFTP_CLEANUP_DELAY_MS, NULL);
}

static void xftp_cleanup_queue_drain(void) {
    for (int i = 0; i < g_xftp_cleanup_count; i++) xftp_remove_temp_dir(g_xftp_cleanup[i]);
    g_xftp_cleanup_count = 0;
}

static LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_app.main = hwnd;
            g_app.dpi = App_GetDpi(hwnd);
            xftp_cleanup_stale();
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
        case WM_MOUSEWHEEL:
            route_wheel_to_pane(wp, lp);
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
                case IDM_FILE_PROPERTIES: {
                    int idx = -1;
                    if (p && p->has_profile && g_app.cfg) {
                        if (p->profile.id[0]) idx = config_find_profile_by_id(g_app.cfg, p->profile.id);
                        if (idx < 0) idx = config_find_profile_by_name(g_app.cfg, p->profile.name);
                    }
                    if (idx >= 0) App_ShowSessionDialog(idx);
                    else MessageBeep(MB_ICONWARNING);
                    break;
                }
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
                case IDM_EDIT_FIND:
                    if (p) dialogs_show_find(hwnd, p);
                    break;
                case IDM_EDIT_FIND_NEXT:
                case IDM_EDIT_FIND_PREV:
                    if (p) {
                        if (p->find_query[0]) {
                            if (!pane_find_repeat(p, id == IDM_EDIT_FIND_PREV)) MessageBeep(MB_ICONASTERISK);
                            focus_active_pane();
                        } else {
                            dialogs_show_find(hwnd, p);
                        }
                    }
                    break;
                case IDM_EDIT_FIND_CLEAR:
                    if (p) pane_find_clear(p);
                    break;
                case IDM_VIEW_PANEL:
                    dialogs_show_sessions(hwnd);
                    focus_active_pane();
                    break;
                case IDM_VIEW_FILEPANEL:
                    filebrowser_toggle();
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
                    if (g_app.cfg) g_app.cfg->show_statusbar = g_app.show_statusbar;
                    App_SaveConfig();
                    App_Layout();
                    App_UpdateMenuChecks();
                    App_RefreshChrome();
                    focus_active_pane();
                    break;
                case IDM_VIEW_QUICKCMD:
                    g_app.show_quickcmd = !g_app.show_quickcmd;
                    if (g_app.cfg) g_app.cfg->show_quick_cmd = g_app.show_quickcmd;
                    App_SaveConfig();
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
                case IDM_TOOLS_NOTIFY_DONE:
                    if (p && p->session && session_connected(p->session)) {
                        p->cmd_notify_armed = !p->cmd_notify_armed;
                        App_UpdateMenuChecks();
                        App_ToolbarRefresh();
                        App_StatusRefresh();
                    } else {
                        MessageBeep(MB_ICONWARNING);
                    }
                    focus_active_pane();
                    break;
                case IDM_TOOLS_DISCONNECT:
                    if (p) App_DisconnectPane(p);
                    focus_active_pane();
                    break;
                case IDM_TOOLS_RECONNECT:
                    if (p) App_ReconnectPane(p);
                    focus_active_pane();
                    break;
                case IDM_TOOLS_XFTP: {
                    wchar_t cdir[MAX_PATH];
                    if (App_OpenInXftp(p, cdir, MAX_PATH)) xftp_cleanup_queue_add(hwnd, cdir);
                    focus_active_pane();
                    break;
                }
                case IDM_TOOLS_OPTIONS:
                    dialogs_show_options(hwnd);
                    focus_active_pane();
                    break;
                case IDM_VIEW_ZOOM_IN:
                    App_ZoomFont(1);
                    break;
                case IDM_VIEW_ZOOM_OUT:
                    App_ZoomFont(-1);
                    break;
                case IDM_VIEW_ZOOM_RESET:
                    App_ZoomFont(0);
                    break;
                case IDM_TAB_NEW:
                    App_NewEmptyTab();
                    focus_active_pane();
                    break;
                case IDM_TAB_CLOSE: {
                    Group *ag = App_ActiveGroup();
                    if (ag) App_CloseTabByIndex(ag->active_tab, true);
                    break;
                }
                case IDM_TAB_DUPLICATE:
                    App_DuplicateActiveTab(false);
                    break;
                case IDM_TAB_DUPLICATE_CHANNEL:
                    App_DuplicateActiveTab(true);
                    break;
                case IDM_TAB_NEXT: {
                    Group *ag = App_ActiveGroup();
                    if (ag && ag->tab_count > 1 && ag->active_tab >= 0) {
                        App_SetActiveTab((ag->active_tab + 1) % ag->tab_count);
                    }
                    break;
                }
                case IDM_TAB_PREV: {
                    Group *ag = App_ActiveGroup();
                    if (ag && ag->tab_count > 1 && ag->active_tab >= 0) {
                        App_SetActiveTab((ag->active_tab + ag->tab_count - 1) % ag->tab_count);
                    }
                    break;
                }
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
                    if (id >= IDM_QUICKCMD_BASE && id < IDM_QUICKCMD_BASE + PLEX_MAX_QUICK_CMDS) {
                        App_TriggerQuickCommand(id - IDM_QUICKCMD_BASE);
                    }
                    break;
            }
            return 0;
        }
        case PLEX_WM_LOCAL_EXIT: {
            FindPaneCtx fc = {(HWND)wp, NULL};
            App_ForEachPaneAll(find_pane_by_hwnd_cb, &fc);
            if (fc.pane) App_LocalExit(fc.pane);
            return 0;
        }
        case WM_DROPFILES: {
            Pane *ap = App_ActivePane();
            if (ap) pane_handle_drop_files(ap, (HDROP)wp);
            else DragFinish((HDROP)wp);
            return 0;
        }
        case WM_NOTIFY:
            return 0;
        case WM_COPYDATA: {
            COPYDATASTRUCT *cds = (COPYDATASTRUCT *)lp;
            if (!cds || cds->dwData != PLEX_CLI_COPYDATA || !cds->lpData || cds->cbData < sizeof(wchar_t)) return 0;
            CliOptions opts;
            cli_parse_line((const wchar_t *)cds->lpData, &opts);
            if (opts.error[0]) {
                MessageBoxW(hwnd, opts.error, L"PlexShell 命令行", MB_OK | MB_ICONWARNING);
                return 0;
            }
            if (!cli_open_new_tab(&opts)) return 0;
            if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
            return PLEX_CLI_FORWARD_OK;
        }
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
        case WM_TIMER:
            if (wp == PLEX_TIMER_XFTP_CLEANUP) {
                KillTimer(hwnd, PLEX_TIMER_XFTP_CLEANUP);
                xftp_cleanup_queue_drain();
                return 0;
            }
            break;
        case WM_DESTROY:
            g_app.closing = true;
            KillTimer(hwnd, PLEX_TIMER_XFTP_CLEANUP);
            xftp_cleanup_queue_drain();
            notify_shutdown();
            dialogs_find_close();
            if (g_app.cfg) {
                g_app.cfg->restore_count = 0;
                App_ForEachPaneAll(collect_restore_session, NULL);
            }
            App_CloseAllTabsForExit();
            filebrowser_shutdown();
            {
                WINDOWPLACEMENT wpl;
                memset(&wpl, 0, sizeof wpl);
                wpl.length = sizeof wpl;
                if (g_app.cfg && GetWindowPlacement(hwnd, &wpl)) {
                    bool maximized = wpl.showCmd == SW_SHOWMAXIMIZED ||
                                     (wpl.showCmd == SW_SHOWMINIMIZED && (wpl.flags & WPF_RESTORETOMAXIMIZED) != 0);
                    g_app.cfg->window_maximized = maximized;
                }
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
    g_instance_mutex = CreateMutexW(NULL, FALSE, PLEX_INSTANCE_MUTEX);
    bool instance_exists = g_instance_mutex != NULL && GetLastError() == ERROR_ALREADY_EXISTS;
    cli_parse_args();
    if (instance_exists && cli_forward_existing(&g_cli)) {
        if (g_instance_mutex) CloseHandle(g_instance_mutex);
        return 0;
    }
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
    g_app.show_filepanel = g_app.cfg->show_filepanel;
    g_app.show_toolbar = true;
    g_app.show_tabbar = true;
    g_app.show_statusbar = g_app.cfg->show_statusbar;
    g_app.show_quickcmd = g_app.cfg->show_quick_cmd;
    g_app.panel_selected = g_app.cfg->profile_count > 0 ? 0 : -1;
    g_app.active_group = -1;
    g_app.dpi = 96;
    g_app.icon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    HICON icon_small = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                         GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    if (!g_app.icon) g_app.icon = LoadIconW(NULL, IDI_APPLICATION);
    if (!icon_small) icon_small = g_app.icon;

    if (!pane_register_class(inst) || !chrome_register_classes(inst) || !filebrowser_register_class(inst)) {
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
    DragAcceptFiles(hwnd, TRUE);
    int nshow = show == SW_HIDE ? SW_SHOW : show;
    if (g_app.cfg && nshow != SW_SHOWMINIMIZED) {
        nshow = g_app.cfg->window_maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
    }
    ShowWindow(hwnd, nshow);
    UpdateWindow(hwnd);
    if (g_cli.error[0]) {
        MessageBoxW(hwnd, g_cli.error, L"PlexShell 命令行", MB_OK | MB_ICONWARNING);
    } else if (g_cli.have_profile) {
        cli_connect_saved_profile(&g_cli);
    } else {
        cli_connect_initial(&g_cli);
    }
    focus_active_pane();
    maybe_restore_sessions();
    open_startup_sessions();
    if (g_app.cfg && g_app.cfg->sessions_show_on_startup && !g_cli.error[0] && !g_cli.have_target &&
        !g_cli.have_profile) {
        dialogs_show_sessions(hwnd);
        focus_active_pane();
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (dialogs_find_handle_msg(&msg)) continue;
        if ((msg.message == WM_SYSKEYDOWN || msg.message == WM_KEYDOWN) && g_app.main &&
            IsWindow(g_app.main) && (msg.hwnd == g_app.main || IsChild(g_app.main, msg.hwnd))) {
            bool alt = (msg.lParam & (1 << 29)) != 0 || (GetKeyState(VK_MENU) & 0x8000) != 0;
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            if (!ctrl && alt && msg.wParam != VK_F4 && msg.wParam != VK_SPACE && msg.wParam != VK_TAB &&
                msg.wParam != VK_ESCAPE && msg.wParam != VK_MENU) {
                if (dispatch_alt_binding(msg.wParam, shift)) continue;
            }
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    if (g_instance_mutex) {
        CloseHandle(g_instance_mutex);
        g_instance_mutex = NULL;
    }
    return (int)msg.wParam;
}
