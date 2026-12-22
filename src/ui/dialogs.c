#include "ui/app.h"
#include "core/config.h"
#include "core/logger.h"
#include "core/util.h"
#include "ui/resource.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void center_dialog(HWND dlg) {
    HWND parent = GetParent(dlg);
    RECT dr, pr;
    GetWindowRect(dlg, &dr);
    if (!parent) parent = GetDesktopWindow();
    GetWindowRect(parent, &pr);
    int w = dr.right - dr.left, h = dr.bottom - dr.top;
    int x = pr.left + ((pr.right - pr.left) - w) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - h) / 2;
    SetWindowPos(dlg, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static void get_utf8_text(HWND dlg, int id, char *out, size_t cap) {
    wchar_t buf[1024];
    buf[0] = 0;
    GetDlgItemTextW(dlg, id, buf, (int)(sizeof buf / sizeof buf[0]));
    char *u = wide_to_utf8(buf);
    str_copy(out, cap, u);
    free(u);
}

static void trim_inplace(char *s) {
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = 0;
}

/* ---------------- font combo helpers ---------------- */

typedef struct {
    HWND combo;
} FontEnumCtx;

static int CALLBACK appearance_enum_font(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD type, LPARAM lp) {
    (void)tm;
    (void)type;
    if (!lf || !lf->lfFaceName[0] || lf->lfFaceName[0] == L'@') return 1;
    FontEnumCtx *ctx = (FontEnumCtx *)lp;
    if (SendMessageW(ctx->combo, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)lf->lfFaceName) == CB_ERR) {
        SendMessageW(ctx->combo, CB_ADDSTRING, 0, (LPARAM)lf->lfFaceName);
    }
    return 1;
}

static void appearance_add_font_item(HWND combo, const wchar_t *name) {
    if (!name || !name[0]) return;
    if (SendMessageW(combo, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)name) == CB_ERR) {
        SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)name);
    }
}

static void appearance_select_text(HWND combo, const wchar_t *text) {
    LRESULT idx = SendMessageW(combo, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)text);
    if (idx == CB_ERR) idx = 0;
    SendMessageW(combo, CB_SETCURSEL, (WPARAM)idx, 0);
}

static void fill_font_combo(HWND dlg, HWND combo, const char *cur_family) {
    HDC dc = GetDC(dlg);
    if (dc) {
        LOGFONTW lf;
        memset(&lf, 0, sizeof lf);
        lf.lfCharSet = DEFAULT_CHARSET;
        lf.lfPitchAndFamily = FIXED_PITCH;
        FontEnumCtx ctx;
        ctx.combo = combo;
        EnumFontFamiliesExW(dc, &lf, appearance_enum_font, (LPARAM)&ctx, 0);
        ReleaseDC(dlg, dc);
    }
    const char *fam = cur_family && cur_family[0] ? cur_family : "Consolas";
    wchar_t *curw = utf8_to_wide(fam);
    appearance_add_font_item(combo, curw);
    appearance_add_font_item(combo, L"Consolas");
    appearance_add_font_item(combo, L"Cascadia Mono");
    appearance_select_text(combo, curw);
    free(curw);
}

static void fill_size_combo(HWND combo, int cur_size) {
    if (cur_size < 8) cur_size = 8;
    if (cur_size > 28) cur_size = 28;
    int size_sel = 0;
    for (int s = 8; s <= 28; s++) {
        wchar_t num[8];
        _snwprintf(num, 8, L"%d", s);
        num[7] = 0;
        LRESULT idx = SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)num);
        SendMessageW(combo, CB_SETITEMDATA, (WPARAM)idx, (LPARAM)s);
        if (s == cur_size) size_sel = s - 8;
    }
    SendMessageW(combo, CB_SETCURSEL, (WPARAM)size_sel, 0);
}

static int read_size_combo(HWND combo) {
    int sz = (int)SendMessageW(combo, CB_GETCURSEL, 0, 0);
    int val = sz >= 0 ? (int)SendMessageW(combo, CB_GETITEMDATA, (WPARAM)sz, 0) : 12;
    if (val < 8 || val > 28) val = 12;
    return val;
}

static void fill_cursor_combo(HWND combo, int cursor_style) {
    SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)L"块状");
    SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)L"下划线");
    SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)L"竖线");
    if (cursor_style < 0 || cursor_style > 2) cursor_style = 0;
    SendMessageW(combo, CB_SETCURSEL, (WPARAM)cursor_style, 0);
}

static void fill_scheme_combo(HWND combo, const char *scheme_id) {
    int count = 0;
    const PlexTheme *presets = plex_theme_presets(&count);
    for (int i = 0; i < count; i++) {
        SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)(presets[i].name ? presets[i].name : L""));
    }
    int si = plex_theme_find(scheme_id);
    if (si < 0) si = 0;
    SendMessageW(combo, CB_SETCURSEL, (WPARAM)si, 0);
}

/* ---------------- session properties dialog ---------------- */

#define SESSION_PAGE_COUNT 5
#define SESSION_PAGE_CONN  0
#define SESSION_PAGE_AUTH  1
#define SESSION_PAGE_TERM  2
#define SESSION_PAGE_APPEAR 3
#define SESSION_PAGE_LOG   4

#define SESSION_RIGHT_X 120
#define SESSION_RIGHT_Y 8
#define SESSION_RIGHT_W 202
#define SESSION_RIGHT_H 130

typedef struct {
    int index;
    Profile p;
    char password[512];
    char passphrase[512];
    HWND pages[SESSION_PAGE_COUNT];
    int cur_page;
} SessionDlg;

static HWND session_ctl(HWND dlg, int id) {
    HWND h = GetDlgItem(dlg, id);
    if (h) return h;
    SessionDlg *d = (SessionDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    if (d) {
        for (int i = 0; i < SESSION_PAGE_COUNT; i++) {
            if (!d->pages[i]) continue;
            h = GetDlgItem(d->pages[i], id);
            if (h) return h;
        }
    }
    return NULL;
}

static void session_set_text(HWND dlg, int id, const char *text) {
    wchar_t *w = utf8_to_wide(text ? text : "");
    HWND h = session_ctl(dlg, id);
    if (h) SetWindowTextW(h, w);
    free(w);
}

static void session_get_text(HWND dlg, int id, char *out, size_t cap) {
    wchar_t buf[1024];
    buf[0] = 0;
    HWND h = session_ctl(dlg, id);
    if (h) GetWindowTextW(h, buf, (int)(sizeof buf / sizeof buf[0]));
    char *u = wide_to_utf8(buf);
    str_copy(out, cap, u);
    free(u);
}

static BOOL session_is_checked(HWND dlg, int id) {
    HWND h = session_ctl(dlg, id);
    return h && SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

static void session_set_checked(HWND dlg, int id, bool on) {
    HWND h = session_ctl(dlg, id);
    if (h) SendMessageW(h, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
}

static void session_choose_default_name(char *out, size_t cap) {
    for (int n = 1; n < 10000; n++) {
        char cand[128];
        if (n == 1) snprintf(cand, sizeof cand, "新建会话");
        else snprintf(cand, sizeof cand, "新建会话 %d", n);
        bool exists = false;
        for (int i = 0; i < g_app.cfg->profile_count; i++) {
            if (str_ieq(g_app.cfg->profiles[i].name, cand)) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            str_copy(out, cap, cand);
            return;
        }
    }
    str_copy(out, cap, "新建会话");
}

static void session_update_auth_controls(HWND dlg, int method) {
    BOOL pw = method == PLEX_AUTH_PASSWORD;
    BOOL key = method == PLEX_AUTH_PUBLICKEY;
    EnableWindow(session_ctl(dlg, IDC_PASSWORD), pw);
    EnableWindow(session_ctl(dlg, IDC_REMEMBER), pw);
    EnableWindow(session_ctl(dlg, IDC_KEYFILE), key);
    EnableWindow(session_ctl(dlg, IDC_BROWSE_KEY), key);
    EnableWindow(session_ctl(dlg, IDC_PASSPHRASE), key);
    EnableWindow(session_ctl(dlg, IDC_REMEMBER_PASS), key);
}

static void session_show_page(HWND dlg, int page) {
    SessionDlg *d = (SessionDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    if (!d || page < 0 || page >= SESSION_PAGE_COUNT) return;
    for (int i = 0; i < SESSION_PAGE_COUNT; i++) {
        if (d->pages[i]) ShowWindow(d->pages[i], i == page ? SW_SHOW : SW_HIDE);
    }
    d->cur_page = page;
}

static HTREEITEM session_tree_add(HWND tree, HTREEITEM parent, const wchar_t *text, LPARAM lp) {
    TVINSERTSTRUCTW tvs;
    memset(&tvs, 0, sizeof tvs);
    tvs.hParent = parent ? parent : TVI_ROOT;
    tvs.hInsertAfter = TVI_LAST;
    tvs.item.mask = TVIF_TEXT | TVIF_PARAM;
    tvs.item.pszText = (LPWSTR)text;
    tvs.item.lParam = lp;
    return (HTREEITEM)SendMessageW(tree, TVM_INSERTITEMW, 0, (LPARAM)&tvs);
}

static INT_PTR CALLBACK session_page_proc(HWND page, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INITDIALOG) return FALSE;
    if (msg == WM_COMMAND || msg == WM_NOTIFY) {
        return (INT_PTR)SendMessageW(GetParent(page), msg, wp, lp);
    }
    return FALSE;
}

static INT_PTR CALLBACK session_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    SessionDlg *d = (SessionDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
        case WM_INITDIALOG: {
            d = (SessionDlg *)lp;
            SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)d);
            center_dialog(dlg);
            SetWindowTextW(dlg, d->index < 0 ? L"新建会话属性" : L"会话属性");

            RECT pr = { SESSION_RIGHT_X, SESSION_RIGHT_Y,
                        SESSION_RIGHT_X + SESSION_RIGHT_W, SESSION_RIGHT_Y + SESSION_RIGHT_H };
            MapDialogRect(dlg, &pr);
            static const int page_res[SESSION_PAGE_COUNT] = {
                IDD_PAGE_CONN, IDD_PAGE_AUTH, IDD_PAGE_TERM, IDD_PAGE_APPEAR, IDD_PAGE_LOG
            };
            for (int i = 0; i < SESSION_PAGE_COUNT; i++) {
                d->pages[i] = CreateDialogParamW(g_app.inst, MAKEINTRESOURCEW(page_res[i]),
                                                 dlg, session_page_proc, 0);
                if (d->pages[i]) {
                    MoveWindow(d->pages[i], pr.left, pr.top,
                               pr.right - pr.left, pr.bottom - pr.top, TRUE);
                }
            }
            d->cur_page = -1;

            if (d->index < 0 && !d->p.name[0]) {
                session_choose_default_name(d->p.name, sizeof d->p.name);
            }

            session_set_text(dlg, IDC_NAME, d->p.name);
            session_set_text(dlg, IDC_HOST, d->p.host);
            char num[16];
            snprintf(num, sizeof num, "%d", d->p.port > 0 ? d->p.port : 22);
            session_set_text(dlg, IDC_PORT, num);
            session_set_text(dlg, IDC_DESC, d->p.description);
            HWND spin = session_ctl(dlg, IDC_PORT_SPIN);
            if (spin) {
                SendMessageW(spin, UDM_SETBUDDY, (WPARAM)session_ctl(dlg, IDC_PORT), 0);
                SendMessageW(spin, UDM_SETRANGE, 0, (LPARAM)MAKELONG(65535, 1));
            }
            snprintf(num, sizeof num, "%d", d->p.cols > 0 ? d->p.cols : 120);
            session_set_text(dlg, IDC_COLS, num);
            snprintf(num, sizeof num, "%d", d->p.rows > 0 ? d->p.rows : 32);
            session_set_text(dlg, IDC_ROWS, num);

            HWND proto = session_ctl(dlg, IDC_PROTO);
            SendMessageW(proto, CB_ADDSTRING, 0, (LPARAM)L"SSH");
            SendMessageW(proto, CB_ADDSTRING, 0, (LPARAM)L"Telnet");
            SendMessageW(proto, CB_SETCURSEL, (WPARAM)(d->p.protocol == PLEX_PROTO_TELNET ? 1 : 0), 0);

            session_set_text(dlg, IDC_USER, d->p.username);
            HWND auth = session_ctl(dlg, IDC_AUTH);
            SendMessageW(auth, CB_ADDSTRING, 0, (LPARAM)L"密码");
            SendMessageW(auth, CB_ADDSTRING, 0, (LPARAM)L"公钥");
            SendMessageW(auth, CB_ADDSTRING, 0, (LPARAM)L"键盘交互");
            int am = d->p.auth_method;
            if (am < 0 || am > 2) am = 0;
            SendMessageW(auth, CB_SETCURSEL, (WPARAM)am, 0);

            session_set_text(dlg, IDC_PASSWORD, d->password);
            session_set_checked(dlg, IDC_REMEMBER, d->p.remember_password);
            session_set_text(dlg, IDC_KEYFILE, d->p.key_path);
            session_set_text(dlg, IDC_PASSPHRASE, d->passphrase);
            session_set_checked(dlg, IDC_REMEMBER_PASS, d->p.remember_passphrase);

            session_set_checked(dlg, IDC_LOG_AUTO, d->p.log_auto);
            session_set_text(dlg, IDC_LOG_TEMPLATE,
                             d->p.log_template[0] ? d->p.log_template : PLEX_LOG_DEFAULT_TEMPLATE);
            session_set_checked(dlg, IDC_LOG_OVERWRITE, d->p.log_overwrite);
            session_set_checked(dlg, IDC_LOG_PROMPT, d->p.log_prompt_path);
            session_set_checked(dlg, IDC_LOG_TS, d->p.log_timestamps);
            session_set_checked(dlg, IDC_LOG_RAW, d->p.log_raw);
            EnableWindow(session_ctl(dlg, IDC_LOG_PROMPT), d->p.log_auto ? TRUE : FALSE);

            session_update_auth_controls(dlg, am);

            fill_scheme_combo(session_ctl(dlg, IDC_SESS_SCHEME),
                              d->p.color_scheme[0] ? d->p.color_scheme : "classic");
            fill_font_combo(dlg, session_ctl(dlg, IDC_SESS_FONT), d->p.font_family);
            fill_size_combo(session_ctl(dlg, IDC_SESS_SIZE), d->p.font_size > 0 ? d->p.font_size : 12);
            fill_cursor_combo(session_ctl(dlg, IDC_SESS_CURSOR), d->p.cursor_style);

            HWND tree = GetDlgItem(dlg, IDC_CAT_TREE);
            HTREEITEM hConn = session_tree_add(tree, NULL, L"连接", SESSION_PAGE_CONN);
            session_tree_add(tree, hConn, L"用户身份验证", SESSION_PAGE_AUTH);
            session_tree_add(tree, NULL, L"终端", SESSION_PAGE_TERM);
            session_tree_add(tree, NULL, L"外观", SESSION_PAGE_APPEAR);
            session_tree_add(tree, NULL, L"日志记录", SESSION_PAGE_LOG);
            SendMessageW(tree, TVM_EXPAND, TVE_EXPAND, (LPARAM)hConn);
            SendMessageW(tree, TVM_SELECTITEM, TVGN_CARET, (LPARAM)hConn);
            session_show_page(dlg, SESSION_PAGE_CONN);

            SendMessageW(session_ctl(dlg, IDC_NAME), EM_SETSEL, 0, -1);
            SetFocus(session_ctl(dlg, IDC_NAME));
            return FALSE;
        }
        case WM_NOTIFY: {
            NMHDR *nm = (NMHDR *)lp;
            if (nm->idFrom == IDC_CAT_TREE && nm->code == TVN_SELCHANGEDW) {
                NMTREEVIEWW *ntv = (NMTREEVIEWW *)lp;
                session_show_page(dlg, (int)ntv->itemNew.lParam);
            }
            return FALSE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id == IDC_AUTH && code == CBN_SELCHANGE) {
                int sel = (int)SendMessageW(session_ctl(dlg, IDC_AUTH), CB_GETCURSEL, 0, 0);
                session_update_auth_controls(dlg, sel);
                return TRUE;
            }
            if (id == IDC_BROWSE_KEY && code == BN_CLICKED) {
                wchar_t path[MAX_PATH];
                HWND h = session_ctl(dlg, IDC_KEYFILE);
                path[0] = 0;
                GetWindowTextW(h, path, MAX_PATH);
                if (dialogs_browse_key(dlg, path, MAX_PATH)) SetWindowTextW(h, path);
                return TRUE;
            }
            if (id == IDC_BROWSE_LOG && code == BN_CLICKED) {
                Profile tmp = d->p;
                char tmpl[256] = "";
                session_get_text(dlg, IDC_LOG_TEMPLATE, tmpl, sizeof tmpl);
                trim_inplace(tmpl);
                if (tmpl[0]) str_copy(tmp.log_template, sizeof tmp.log_template, tmpl);
                wchar_t defpath[1024];
                App_LogDefaultPath(&tmp, d->p.name, defpath, 1024);
                wchar_t chosen[1024];
                wcscpy(chosen, defpath);
                if (dialogs_browse_logfile(dlg, chosen, chosen, 1024)) {
                    char *u = wide_to_utf8(chosen);
                    session_set_text(dlg, IDC_LOG_TEMPLATE, u);
                    free(u);
                }
                return TRUE;
            }
            if (id == IDC_LOG_AUTO && code == BN_CLICKED) {
                EnableWindow(session_ctl(dlg, IDC_LOG_PROMPT),
                             session_is_checked(dlg, IDC_LOG_AUTO) ? TRUE : FALSE);
                return TRUE;
            }
            if (id == IDOK) {
                Profile np = d->p;
                session_get_text(dlg, IDC_NAME, np.name, sizeof np.name);
                session_get_text(dlg, IDC_HOST, np.host, sizeof np.host);
                session_get_text(dlg, IDC_DESC, np.description, sizeof np.description);
                session_get_text(dlg, IDC_USER, np.username, sizeof np.username);
                trim_inplace(np.name);
                trim_inplace(np.host);
                trim_inplace(np.description);
                trim_inplace(np.username);
                BOOL ok = FALSE;
                unsigned port = GetDlgItemInt(d->pages[SESSION_PAGE_CONN], IDC_PORT, &ok, FALSE);
                np.port = ok ? (int)port : 0;
                int pi = (int)SendMessageW(session_ctl(dlg, IDC_PROTO), CB_GETCURSEL, 0, 0);
                np.protocol = (pi == 1) ? PLEX_PROTO_TELNET : PLEX_PROTO_SSH;
                BOOL okc = FALSE, okr = FALSE;
                unsigned cols = GetDlgItemInt(d->pages[SESSION_PAGE_TERM], IDC_COLS, &okc, FALSE);
                unsigned rows = GetDlgItemInt(d->pages[SESSION_PAGE_TERM], IDC_ROWS, &okr, FALSE);
                np.cols = okc ? (int)cols : 0;
                np.rows = okr ? (int)rows : 0;
                int am = (int)SendMessageW(session_ctl(dlg, IDC_AUTH), CB_GETCURSEL, 0, 0);
                np.auth_method = am < 0 ? 0 : am;
                session_get_text(dlg, IDC_KEYFILE, np.key_path, sizeof np.key_path);
                trim_inplace(np.key_path);
                np.log_auto = session_is_checked(dlg, IDC_LOG_AUTO) != 0;
                np.log_overwrite = session_is_checked(dlg, IDC_LOG_OVERWRITE) != 0;
                np.log_prompt_path = session_is_checked(dlg, IDC_LOG_PROMPT) != 0;
                np.log_timestamps = session_is_checked(dlg, IDC_LOG_TS) != 0;
                np.log_raw = session_is_checked(dlg, IDC_LOG_RAW) != 0;
                session_get_text(dlg, IDC_LOG_TEMPLATE, np.log_template, sizeof np.log_template);
                trim_inplace(np.log_template);
                if (!np.log_template[0]) str_copy(np.log_template, sizeof np.log_template, PLEX_LOG_DEFAULT_TEMPLATE);
                np.log_format = logger_format_from_path(np.log_template);
                np.log_dir[0] = 0;

                {
                    int scount = 0;
                    const PlexTheme *presets = plex_theme_presets(&scount);
                    int si = (int)SendMessageW(session_ctl(dlg, IDC_SESS_SCHEME), CB_GETCURSEL, 0, 0);
                    if (si < 0 || si >= scount) si = 0;
                    str_copy(np.color_scheme, sizeof np.color_scheme, presets[si].id);
                    HWND fh = session_ctl(dlg, IDC_SESS_FONT);
                    wchar_t fam[64] = L"";
                    int fi = (int)SendMessageW(fh, CB_GETCURSEL, 0, 0);
                    if (fi >= 0) SendMessageW(fh, CB_GETLBTEXT, (WPARAM)fi, (LPARAM)fam);
                    fam[63] = 0;
                    char *fu = wide_to_utf8(fam);
                    str_copy(np.font_family, sizeof np.font_family, fu && fu[0] ? fu : "Consolas");
                    free(fu);
                    np.font_size = read_size_combo(session_ctl(dlg, IDC_SESS_SIZE));
                    int ci = (int)SendMessageW(session_ctl(dlg, IDC_SESS_CURSOR), CB_GETCURSEL, 0, 0);
                    np.cursor_style = (ci < 0 || ci > 2) ? 0 : ci;
                }

                StrBuf err;
                sb_init(&err);
                if (!np.name[0]) sb_append_str(&err, "会话名称不能为空。");
                else if (!np.host[0]) sb_append_str(&err, "主机地址不能为空。");
                else if (np.protocol != PLEX_PROTO_TELNET && !np.username[0]) sb_append_str(&err, "用户名不能为空。");
                else if (!ok || port < 1 || port > 65535) sb_append_str(&err, "端口必须是 1-65535 之间的数字。");
                else if (np.protocol != PLEX_PROTO_TELNET && np.auth_method == PLEX_AUTH_PUBLICKEY && !np.key_path[0]) sb_append_str(&err, "公钥认证需要选择私钥文件。");
                else if (!okc || cols < 20 || cols > 1000) sb_append_str(&err, "终端列数必须是 20-1000 之间的数字。");
                else if (!okr || rows < 5 || rows > 300) sb_append_str(&err, "终端行数必须是 5-300 之间的数字。");

                if (err.len == 0) {
                    for (int i = 0; i < g_app.cfg->profile_count; i++) {
                        if (i == d->index) continue;
                        if (str_ieq(g_app.cfg->profiles[i].name, np.name)) {
                            sb_appendf(&err, "已存在名为“%s”的会话，请换一个名称。", np.name);
                            break;
                        }
                    }
                }

                if (err.len == 0) {
                    char pw[512] = "", pp[512] = "";
                    session_get_text(dlg, IDC_PASSWORD, pw, sizeof pw);
                    session_get_text(dlg, IDC_PASSPHRASE, pp, sizeof pp);
                    bool rem = session_is_checked(dlg, IDC_REMEMBER) != 0;
                    bool remp = session_is_checked(dlg, IDC_REMEMBER_PASS) != 0;
                    profile_set_password(&np, pw, rem && np.protocol != PLEX_PROTO_TELNET && np.auth_method == PLEX_AUTH_PASSWORD);
                    profile_set_passphrase(&np, pp, remp && np.protocol != PLEX_PROTO_TELNET && np.auth_method == PLEX_AUTH_PUBLICKEY);
                    SecureZeroMemory(pw, sizeof pw);
                    SecureZeroMemory(pp, sizeof pp);
                    bool saved;
                    if (d->index < 0) saved = profile_add(g_app.cfg, &np, &err);
                    else saved = profile_update(g_app.cfg, d->index, &np, &err);
                    if (saved) {
                        App_SaveConfig();
                        App_PanelRebuild();
                        App_OnProfileUpdated(&np);
                        if (d->index < 0) g_app.panel_selected = g_app.cfg->profile_count - 1;
                        App_RefreshChrome();
                        EndDialog(dlg, 1);
                        sb_free(&err);
                        return TRUE;
                    }
                }
                wchar_t *wmsg = utf8_to_wide(err.data ? err.data : "保存失败");
                MessageBoxW(dlg, wmsg, d->index < 0 ? L"新建会话属性" : L"会话属性", MB_OK | MB_ICONWARNING);
                free(wmsg);
                sb_free(&err);
                return TRUE;
            }
            if (id == IDCANCEL) {
                EndDialog(dlg, 0);
                return TRUE;
            }
            break;
        }
        default:
            break;
    }
    return FALSE;
}

void dialogs_show_session(HWND parent, int profile_index) {
    SessionDlg *d = xcalloc(1, sizeof *d);
    d->index = profile_index;
    if (profile_index >= 0 && profile_index < g_app.cfg->profile_count) {
        d->p = g_app.cfg->profiles[profile_index];
        profile_get_password(&d->p, d->password, sizeof d->password);
        profile_get_passphrase(&d->p, d->passphrase, sizeof d->passphrase);
    } else {
        profile_init_defaults(&d->p);
        if (g_app.cfg) {
            str_copy(d->p.color_scheme, sizeof d->p.color_scheme, g_app.cfg->color_scheme);
            str_copy(d->p.font_family, sizeof d->p.font_family, g_app.cfg->font_family);
            d->p.font_size = g_app.cfg->font_size;
            d->p.cursor_style = g_app.cfg->cursor_style;
        }
        d->index = -1;
    }
    INT_PTR r = DialogBoxParamW(g_app.inst, MAKEINTRESOURCEW(IDD_SESSION), parent, session_proc, (LPARAM)d);
    SecureZeroMemory(d->password, sizeof d->password);
    SecureZeroMemory(d->passphrase, sizeof d->passphrase);
    free(d);
    (void)r;
}

/* ---------------- quick connect dialog ---------------- */

typedef struct {
    Profile p;
    char name[128];
} QuickDlg;

static INT_PTR CALLBACK quick_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    QuickDlg *d = (QuickDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
        case WM_INITDIALOG: {
            d = (QuickDlg *)lp;
            SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)d);
            center_dialog(dlg);
            SetDlgItemTextW(dlg, IDC_Q_PORT, L"22");
            HWND auth = GetDlgItem(dlg, IDC_Q_AUTH);
            SendMessageW(auth, CB_ADDSTRING, 0, (LPARAM)L"密码 (password)");
            SendMessageW(auth, CB_ADDSTRING, 0, (LPARAM)L"键盘交互 (keyboard-interactive)");
            SendMessageW(auth, CB_SETCURSEL, 0, 0);
            EnableWindow(GetDlgItem(dlg, IDC_Q_NAME), FALSE);
            SetFocus(GetDlgItem(dlg, IDC_Q_HOST));
            return FALSE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id == IDC_Q_SAVE && code == BN_CLICKED) {
                BOOL on = IsDlgButtonChecked(dlg, IDC_Q_SAVE) == BST_CHECKED;
                EnableWindow(GetDlgItem(dlg, IDC_Q_NAME), on);
                if (on) SetFocus(GetDlgItem(dlg, IDC_Q_NAME));
                return TRUE;
            }
            if (id == IDC_Q_AUTH && code == CBN_SELCHANGE) {
                int sel = (int)SendDlgItemMessageW(dlg, IDC_Q_AUTH, CB_GETCURSEL, 0, 0);
                BOOL pw = sel == 0;
                EnableWindow(GetDlgItem(dlg, IDC_Q_PASSWORD), pw);
                EnableWindow(GetDlgItem(dlg, IDC_Q_REMEMBER), pw);
                return TRUE;
            }
            if (id == IDOK) {
                Profile np;
                profile_init_defaults(&np);
                if (g_app.cfg) {
                    str_copy(np.color_scheme, sizeof np.color_scheme, g_app.cfg->color_scheme);
                    str_copy(np.font_family, sizeof np.font_family, g_app.cfg->font_family);
                    np.font_size = g_app.cfg->font_size;
                    np.cursor_style = g_app.cfg->cursor_style;
                }
                get_utf8_text(dlg, IDC_Q_HOST, np.host, sizeof np.host);
                get_utf8_text(dlg, IDC_Q_USER, np.username, sizeof np.username);
                BOOL ok = FALSE;
                unsigned port = GetDlgItemInt(dlg, IDC_Q_PORT, &ok, FALSE);
                np.port = ok ? (int)port : 0;
                trim_inplace(np.host);
                trim_inplace(np.username);
                int sel = (int)SendDlgItemMessageW(dlg, IDC_Q_AUTH, CB_GETCURSEL, 0, 0);
                np.auth_method = sel == 1 ? PLEX_AUTH_KBDINT : PLEX_AUTH_PASSWORD;
                bool save = IsDlgButtonChecked(dlg, IDC_Q_SAVE) == BST_CHECKED;
                get_utf8_text(dlg, IDC_Q_NAME, d->name, sizeof d->name);
                trim_inplace(d->name);
                char errbuf[512] = "";
                if (!np.host[0]) str_copy(errbuf, sizeof errbuf, "主机地址不能为空。");
                else if (!np.username[0]) str_copy(errbuf, sizeof errbuf, "用户名不能为空。");
                else if (!ok || port < 1 || port > 65535) str_copy(errbuf, sizeof errbuf, "端口必须是 1-65535 之间的数字。");
                else if (save && !d->name[0]) str_copy(errbuf, sizeof errbuf, "勾选“保存为会话”时必须填写会话名称。");
                else if (save) {
                    for (int i = 0; i < g_app.cfg->profile_count; i++) {
                        if (str_ieq(g_app.cfg->profiles[i].name, d->name)) {
                            snprintf(errbuf, sizeof errbuf, "已存在名为“%s”的会话，请换一个名称。", d->name);
                            break;
                        }
                    }
                }
                if (!errbuf[0]) {
                    char pw[512] = "";
                    get_utf8_text(dlg, IDC_Q_PASSWORD, pw, sizeof pw);
                    if (np.auth_method == PLEX_AUTH_PASSWORD) {
                        profile_set_password(&np, pw, IsDlgButtonChecked(dlg, IDC_Q_REMEMBER) == BST_CHECKED);
                    }
                    SecureZeroMemory(pw, sizeof pw);
                    if (d->name[0]) str_copy(np.name, sizeof np.name, d->name);
                    else snprintf(np.name, sizeof np.name, "%.48s@%.64s", np.username, np.host);
                    config_effective_log_dir(g_app.cfg, &np, np.log_dir, sizeof np.log_dir);
                    d->p = np;
                    EndDialog(dlg, save ? 2 : 1);
                    return TRUE;
                }
                wchar_t *wm = utf8_to_wide(errbuf);
                MessageBoxW(dlg, wm, L"快速连接", MB_OK | MB_ICONWARNING);
                free(wm);
                return TRUE;
            }
            if (id == IDCANCEL) {
                EndDialog(dlg, 0);
                return TRUE;
            }
            break;
        }
        default:
            break;
    }
    return FALSE;
}

void dialogs_show_quick(HWND parent) {
    QuickDlg *d = xcalloc(1, sizeof *d);
    INT_PTR r = DialogBoxParamW(g_app.inst, MAKEINTRESOURCEW(IDD_QUICK), parent, quick_proc, (LPARAM)d);
    if (r == 1 || r == 2) {
        if (r == 2) {
            StrBuf err;
            sb_init(&err);
            if (profile_add(g_app.cfg, &d->p, &err)) {
                App_SaveConfig();
                App_PanelRebuild();
            }
            sb_free(&err);
        }
        Profile prof = d->p;
        App_ConnectInActivePaneOrNewTab(&prof, true);
    }
    free(d);
}

/* ---------------- prompt dialog ---------------- */

typedef struct {
    const wchar_t *title;
    const wchar_t *text;
    bool echo;
    bool confirm_only;
    wchar_t *out;
    size_t cap;
} PromptDlg;

static INT_PTR CALLBACK prompt_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    PromptDlg *d = (PromptDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
        case WM_INITDIALOG: {
            d = (PromptDlg *)lp;
            SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)d);
            center_dialog(dlg);
            SetWindowTextW(dlg, d->title ? d->title : L"PlexShell");
            SetDlgItemTextW(dlg, IDC_PROMPT_TEXT, d->text ? d->text : L"");
            if (d->confirm_only) {
                /* No input needed: hide the edit box, move buttons up and shrink the dialog. */
                ShowWindow(GetDlgItem(dlg, IDC_PROMPT_EDIT), SW_HIDE);
                RECT unit = {0, 0, 0, 18};
                MapDialogRect(dlg, &unit);
                int dy = unit.bottom;
                HWND okh = GetDlgItem(dlg, IDOK);
                HWND cah = GetDlgItem(dlg, IDCANCEL);
                RECT r;
                if (okh && GetWindowRect(okh, &r)) {
                    MapWindowPoints(NULL, dlg, (POINT *)&r, 2);
                    MoveWindow(okh, r.left, r.top - dy, r.right - r.left, r.bottom - r.top, TRUE);
                }
                if (cah && GetWindowRect(cah, &r)) {
                    MapWindowPoints(NULL, dlg, (POINT *)&r, 2);
                    MoveWindow(cah, r.left, r.top - dy, r.right - r.left, r.bottom - r.top, TRUE);
                }
                RECT dr;
                if (GetWindowRect(dlg, &dr)) {
                    SetWindowPos(dlg, NULL, 0, 0, dr.right - dr.left, dr.bottom - dr.top - dy,
                                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
                }
                SetFocus(okh ? okh : GetDlgItem(dlg, IDOK));
            } else {
                if (!d->echo) SendDlgItemMessageW(dlg, IDC_PROMPT_EDIT, EM_SETPASSWORDCHAR, (WPARAM)L'\u25CF', 0);
                SetFocus(GetDlgItem(dlg, IDC_PROMPT_EDIT));
            }
            return FALSE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == IDOK) {
                if (d && d->out && d->cap) {
                    if (d->confirm_only) d->out[0] = 0;
                    else GetDlgItemTextW(dlg, IDC_PROMPT_EDIT, d->out, (int)d->cap);
                }
                EndDialog(dlg, 1);
                return TRUE;
            }
            if (id == IDCANCEL) {
                if (d && d->out && d->cap) d->out[0] = 0;
                EndDialog(dlg, 0);
                return TRUE;
            }
            break;
        }
        default:
            break;
    }
    return FALSE;
}

bool dialogs_ask_prompt(HWND parent, const wchar_t *title, const wchar_t *text, bool echo, wchar_t *out, size_t cap) {
    if (out && cap) out[0] = 0;
    PromptDlg d;
    d.title = title;
    d.text = text;
    d.echo = echo;
    d.confirm_only = false;
    d.out = out;
    d.cap = cap;
    INT_PTR r = DialogBoxParamW(g_app.inst, MAKEINTRESOURCEW(IDD_PROMPT), parent, prompt_proc, (LPARAM)&d);
    return r == 1;
}

bool dialogs_ask_confirm(HWND parent, const wchar_t *title, const wchar_t *text) {
    PromptDlg d;
    memset(&d, 0, sizeof d);
    d.title = title;
    d.text = text;
    d.confirm_only = true;
    INT_PTR r = DialogBoxParamW(g_app.inst, MAKEINTRESOURCEW(IDD_PROMPT), parent, prompt_proc, (LPARAM)&d);
    return r == 1;
}

/* ---------------- appearance dialog ---------------- */

typedef struct {
    Config orig;
    int scheme;
    char font_family[64];
    int font_size;
    int cursor_style;
} AppearanceDlg;

static void appearance_read(HWND dlg, AppearanceDlg *d) {
    int si = (int)SendDlgItemMessageW(dlg, IDC_APP_SCHEME, CB_GETCURSEL, 0, 0);
    d->scheme = si < 0 ? 0 : si;

    HWND font = GetDlgItem(dlg, IDC_APP_FONT);
    wchar_t fam[64] = L"";
    int fi = (int)SendMessageW(font, CB_GETCURSEL, 0, 0);
    if (fi >= 0) SendMessageW(font, CB_GETLBTEXT, (WPARAM)fi, (LPARAM)fam);
    fam[63] = 0;
    char *fu = wide_to_utf8(fam);
    str_copy(d->font_family, sizeof d->font_family, fu && fu[0] ? fu : "Consolas");
    free(fu);

    int sz = (int)SendDlgItemMessageW(dlg, IDC_APP_SIZE, CB_GETCURSEL, 0, 0);
    int szval = sz >= 0 ? (int)SendDlgItemMessageW(dlg, IDC_APP_SIZE, CB_GETITEMDATA, (WPARAM)sz, 0) : 12;
    if (szval < 8 || szval > 28) szval = 12;
    d->font_size = szval;

    int ci = (int)SendDlgItemMessageW(dlg, IDC_APP_CURSOR, CB_GETCURSEL, 0, 0);
    d->cursor_style = (ci < 0 || ci > 2) ? 0 : ci;
}

static void appearance_apply_to_cfg(HWND dlg, AppearanceDlg *d, bool save) {
    if (!g_app.cfg) return;
    appearance_read(dlg, d);
    int count = 0;
    const PlexTheme *presets = plex_theme_presets(&count);
    int si = d->scheme;
    if (si < 0 || si >= count) si = 0;
    str_copy(g_app.cfg->color_scheme, sizeof g_app.cfg->color_scheme, presets[si].id);
    str_copy(g_app.cfg->font_family, sizeof g_app.cfg->font_family, d->font_family);
    g_app.cfg->font_size = d->font_size;
    g_app.cfg->cursor_style = d->cursor_style;
    App_ApplyAppearance();
    if (save) App_SaveConfig();
}

static INT_PTR CALLBACK appearance_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    AppearanceDlg *d = (AppearanceDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
        case WM_INITDIALOG: {
            d = (AppearanceDlg *)lp;
            SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)d);
            center_dialog(dlg);
            int count = 0;
            const PlexTheme *presets = plex_theme_presets(&count);
            HWND scheme = GetDlgItem(dlg, IDC_APP_SCHEME);
            for (int i = 0; i < count; i++) {
                SendMessageW(scheme, CB_ADDSTRING, 0, (LPARAM)(presets[i].name ? presets[i].name : L""));
            }
            int si = plex_theme_find(g_app.cfg ? g_app.cfg->color_scheme : "classic");
            if (si < 0) si = 0;
            SendMessageW(scheme, CB_SETCURSEL, (WPARAM)si, 0);

            HWND font = GetDlgItem(dlg, IDC_APP_FONT);
            HDC dc = GetDC(dlg);
            if (dc) {
                LOGFONTW lf;
                memset(&lf, 0, sizeof lf);
                lf.lfCharSet = DEFAULT_CHARSET;
                lf.lfPitchAndFamily = FIXED_PITCH;
                FontEnumCtx ctx;
                ctx.combo = font;
                EnumFontFamiliesExW(dc, &lf, appearance_enum_font, (LPARAM)&ctx, 0);
                ReleaseDC(dlg, dc);
            }
            const char *cur_family = g_app.cfg && g_app.cfg->font_family[0] ? g_app.cfg->font_family : "Consolas";
            wchar_t *curw = utf8_to_wide(cur_family);
            appearance_add_font_item(font, curw);
            appearance_add_font_item(font, L"Consolas");
            appearance_add_font_item(font, L"Cascadia Mono");
            appearance_select_text(font, curw);
            free(curw);

            HWND size = GetDlgItem(dlg, IDC_APP_SIZE);
            int cur_size = g_app.cfg ? g_app.cfg->font_size : 12;
            if (cur_size < 8) cur_size = 8;
            if (cur_size > 28) cur_size = 28;
            int size_sel = 0;
            for (int s = 8; s <= 28; s++) {
                wchar_t num[8];
                _snwprintf(num, 8, L"%d", s);
                num[7] = 0;
                LRESULT idx = SendMessageW(size, CB_ADDSTRING, 0, (LPARAM)num);
                SendMessageW(size, CB_SETITEMDATA, (WPARAM)idx, (LPARAM)s);
                if (s == cur_size) size_sel = s - 8;
            }
            SendMessageW(size, CB_SETCURSEL, (WPARAM)size_sel, 0);

            HWND cursor = GetDlgItem(dlg, IDC_APP_CURSOR);
            SendMessageW(cursor, CB_ADDSTRING, 0, (LPARAM)L"块状");
            SendMessageW(cursor, CB_ADDSTRING, 0, (LPARAM)L"下划线");
            SendMessageW(cursor, CB_ADDSTRING, 0, (LPARAM)L"竖线");
            int cs = g_app.cfg ? g_app.cfg->cursor_style : 0;
            if (cs < 0 || cs > 2) cs = 0;
            SendMessageW(cursor, CB_SETCURSEL, (WPARAM)cs, 0);
            return FALSE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if ((id == IDC_APP_SCHEME || id == IDC_APP_FONT || id == IDC_APP_SIZE || id == IDC_APP_CURSOR) &&
                code == CBN_SELCHANGE) {
                if (d) appearance_apply_to_cfg(dlg, d, false);
                return TRUE;
            }
            if (id == IDOK) {
                if (d) appearance_apply_to_cfg(dlg, d, true);
                EndDialog(dlg, 1);
                return TRUE;
            }
            if (id == IDCANCEL) {
                EndDialog(dlg, 0);
                return TRUE;
            }
            break;
        }
        case WM_CLOSE:
            SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
            return TRUE;
        default:
            break;
    }
    return FALSE;
}

void dialogs_show_appearance(HWND parent) {
    if (!g_app.cfg) return;
    AppearanceDlg *d = xcalloc(1, sizeof *d);
    d->orig = *g_app.cfg;
    INT_PTR r = DialogBoxParamW(g_app.inst, MAKEINTRESOURCEW(IDD_APPEARANCE), parent, appearance_proc, (LPARAM)d);
    if (r != 1 && g_app.cfg) {
        str_copy(g_app.cfg->color_scheme, sizeof g_app.cfg->color_scheme, d->orig.color_scheme);
        str_copy(g_app.cfg->font_family, sizeof g_app.cfg->font_family, d->orig.font_family);
        g_app.cfg->font_size = d->orig.font_size;
        g_app.cfg->cursor_style = d->orig.cursor_style;
        App_ApplyAppearance();
    }
    free(d);
}

/* ---------------- quick command dialog ---------------- */

typedef struct {
    QuickCmd *cmd;
    bool edit;
} QuickCmdDlg;

static INT_PTR CALLBACK quickcmd_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    QuickCmdDlg *d = (QuickCmdDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
        case WM_INITDIALOG: {
            d = (QuickCmdDlg *)lp;
            SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)d);
            center_dialog(dlg);
            SetWindowTextW(dlg, d && d->edit ? L"编辑快速命令" : L"添加快速命令");
            if (d && d->cmd) {
                wchar_t *wn = utf8_to_wide(d->cmd->name);
                wchar_t *wt = utf8_to_wide(d->cmd->text);
                SetDlgItemTextW(dlg, IDC_QC_NAME, wn ? wn : L"");
                SetDlgItemTextW(dlg, IDC_QC_TEXT, wt ? wt : L"");
                free(wn);
                free(wt);
                CheckDlgButton(dlg, IDC_QC_ENTER, d->cmd->enter ? BST_CHECKED : BST_UNCHECKED);
            }
            SetFocus(GetDlgItem(dlg, d && d->edit ? IDC_QC_TEXT : IDC_QC_NAME));
            return FALSE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == IDOK) {
                char name[64] = "";
                char text[512] = "";
                get_utf8_text(dlg, IDC_QC_NAME, name, sizeof name);
                get_utf8_text(dlg, IDC_QC_TEXT, text, sizeof text);
                trim_inplace(name);
                trim_inplace(text);
                if (!text[0]) {
                    MessageBoxW(dlg, L"请输入要发送的命令文本。", L"快速命令", MB_OK | MB_ICONWARNING);
                    SetFocus(GetDlgItem(dlg, IDC_QC_TEXT));
                    return TRUE;
                }
                if (d && d->cmd) {
                    str_copy(d->cmd->name, sizeof d->cmd->name, name);
                    str_copy(d->cmd->text, sizeof d->cmd->text, text);
                    d->cmd->enter = IsDlgButtonChecked(dlg, IDC_QC_ENTER) == BST_CHECKED;
                }
                EndDialog(dlg, 1);
                return TRUE;
            }
            if (id == IDCANCEL) {
                EndDialog(dlg, 0);
                return TRUE;
            }
            break;
        }
        case WM_CLOSE:
            SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
            return TRUE;
        default:
            break;
    }
    return FALSE;
}

bool dialogs_show_quickcmd(HWND parent, bool edit, QuickCmd *cmd) {
    if (!cmd) return false;
    QuickCmd work = *cmd;
    if (!edit) {
        memset(&work, 0, sizeof work);
        work.enter = true;
    }
    QuickCmdDlg d;
    d.cmd = &work;
    d.edit = edit;
    INT_PTR r = DialogBoxParamW(g_app.inst, MAKEINTRESOURCEW(IDD_QUICKCMD), parent, quickcmd_proc, (LPARAM)&d);
    if (r == 1) {
        *cmd = work;
        return true;
    }
    return false;
}

/* ---------------- shell pickers ---------------- */

bool dialogs_browse_key(HWND parent, wchar_t *path, size_t cap) {
    wchar_t file[MAX_PATH];
    file[0] = 0;
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = parent;
    ofn.lpstrFilter = L"私钥文件 (*.pem;*.key;*.ppk)\0*.pem;*.key;*.ppk\0所有文件 (*.*)\0*.*\0\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = L"选择私钥文件";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    ofn.lpstrDefExt = L"pem";
    if (!GetOpenFileNameW(&ofn)) return false;
    wcsncpy(path, file, cap - 1);
    path[cap - 1] = 0;
    return true;
}

bool dialogs_browse_logfile(HWND parent, const wchar_t *initial, wchar_t *out, size_t cap) {
    wchar_t file[1024];
    file[0] = 0;
    if (initial && initial[0]) wcsncpy(file, initial, 1023);
    file[1023] = 0;
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = parent;
    ofn.lpstrFilter = L"日志文件 (*.log;*.txt)\0*.log;*.txt\0HTML 文件 (*.html;*.htm)\0*.html;*.htm\0所有文件 (*.*)\0*.*\0\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = 1024;
    ofn.lpstrTitle = L"选择日志文件";
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    ofn.lpstrDefExt = L"log";
    if (!GetSaveFileNameW(&ofn)) return false;
    wcsncpy(out, file, cap - 1);
    out[cap - 1] = 0;
    return true;
}

bool dialogs_browse_folder(HWND parent, wchar_t *path, size_t cap) {
    BROWSEINFOW bi;
    memset(&bi, 0, sizeof bi);
    bi.hwndOwner = parent;
    bi.lpszTitle = L"选择日志目录";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_EDITBOX;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return false;
    wchar_t buf[MAX_PATH];
    bool ok = SHGetPathFromIDListW(pidl, buf) != FALSE;
    CoTaskMemFree(pidl);
    if (!ok) return false;
    wcsncpy(path, buf, cap - 1);
    path[cap - 1] = 0;
    return true;
}
