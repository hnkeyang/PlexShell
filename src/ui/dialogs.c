#include "ui/app.h"
#include "core/config.h"
#include "core/keymap.h"
#include "core/logger.h"
#include "core/util.h"
#include "core/xsh.h"
#include "ui/resource.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>
#include <ctype.h>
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
    char prefill_folder[128];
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

static void session_read_appearance(HWND dlg, Profile *np) {
    int scount = 0;
    const PlexTheme *presets = plex_theme_presets(&scount);
    int si = (int)SendMessageW(session_ctl(dlg, IDC_SESS_SCHEME), CB_GETCURSEL, 0, 0);
    if (si < 0 || si >= scount) si = 0;
    str_copy(np->color_scheme, sizeof np->color_scheme, presets[si].id);
    HWND fh = session_ctl(dlg, IDC_SESS_FONT);
    wchar_t fam[64] = L"";
    int fi = (int)SendMessageW(fh, CB_GETCURSEL, 0, 0);
    if (fi >= 0) SendMessageW(fh, CB_GETLBTEXT, (WPARAM)fi, (LPARAM)fam);
    fam[63] = 0;
    char *fu = wide_to_utf8(fam);
    str_copy(np->font_family, sizeof np->font_family, fu && fu[0] ? fu : "Consolas");
    free(fu);
    np->font_size = read_size_combo(session_ctl(dlg, IDC_SESS_SIZE));
    int ci = (int)SendMessageW(session_ctl(dlg, IDC_SESS_CURSOR), CB_GETCURSEL, 0, 0);
    np->cursor_style = (ci < 0 || ci > 2) ? 0 : ci;
}

static void session_preview_appearance(HWND dlg) {
    SessionDlg *d = (SessionDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    if (!d || d->index < 0 || !d->p.id[0]) return;
    Profile pv = d->p;
    session_read_appearance(dlg, &pv);
    App_PreviewProfileAppearance(&pv);
}

static void session_restore_appearance(HWND dlg) {
    SessionDlg *d = (SessionDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    if (!d || d->index < 0 || !d->p.id[0]) return;
    App_PreviewProfileAppearance(&d->p);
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
            session_set_text(dlg, IDC_FOLDER, d->index < 0 && d->prefill_folder[0] ? d->prefill_folder : d->p.folder);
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
            fill_size_combo(session_ctl(dlg, IDC_SESS_SIZE), d->p.font_size > 0 ? d->p.font_size : 9);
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
            if ((id == IDC_SESS_SCHEME || id == IDC_SESS_FONT || id == IDC_SESS_SIZE ||
                 id == IDC_SESS_CURSOR) && code == CBN_SELCHANGE) {
                session_preview_appearance(dlg);
                return TRUE;
            }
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
                session_get_text(dlg, IDC_FOLDER, np.folder, sizeof np.folder);
                session_get_text(dlg, IDC_HOST, np.host, sizeof np.host);
                session_get_text(dlg, IDC_DESC, np.description, sizeof np.description);
                session_get_text(dlg, IDC_USER, np.username, sizeof np.username);
                trim_inplace(np.name);
                trim_inplace(np.folder);
                trim_inplace(np.host);
                trim_inplace(np.description);
                trim_inplace(np.username);
                xsh_normalize_folder(np.folder, sizeof np.folder);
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

                session_read_appearance(dlg, &np);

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
                    xsh_name_is_valid(np.name, &err);
                }
                if (err.len == 0) {
                    xsh_folder_is_valid(np.folder, &err);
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
                        int ni = config_find_profile_by_id(g_app.cfg, np.id);
                        if (ni >= 0) g_app.panel_selected = ni;
                        App_PanelRebuild();
                        App_OnProfileUpdated(&np);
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
                session_restore_appearance(dlg);
                EndDialog(dlg, 0);
                return TRUE;
            }
            break;
        }
        case WM_CLOSE:
            session_restore_appearance(dlg);
            EndDialog(dlg, 0);
            return TRUE;
        default:
            break;
    }
    return FALSE;
}

void dialogs_show_session_in_folder(HWND parent, int profile_index, const char *folder) {
    SessionDlg *d = xcalloc(1, sizeof *d);
    d->index = profile_index;
    if (profile_index >= 0 && profile_index < g_app.cfg->profile_count) {
        d->p = g_app.cfg->profiles[profile_index];
        profile_get_password(&d->p, d->password, sizeof d->password);
        profile_get_passphrase(&d->p, d->passphrase, sizeof d->passphrase);
    } else {
        profile_init_defaults(&d->p);
        if (folder && folder[0]) str_copy(d->prefill_folder, sizeof d->prefill_folder, folder);
        if (g_app.cfg) {
            str_copy(d->p.color_scheme, sizeof d->p.color_scheme, g_app.cfg->color_scheme);
            str_copy(d->p.font_family, sizeof d->p.font_family, g_app.cfg->font_family);
            /* New sessions keep the default terminal font size (9pt). */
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

void dialogs_show_session(HWND parent, int profile_index) {
    dialogs_show_session_in_folder(parent, profile_index, NULL);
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
                    StrBuf verr;
                    sb_init(&verr);
                    if (!xsh_name_is_valid(d->name, &verr)) {
                        str_copy(errbuf, sizeof errbuf, verr.data ? verr.data : "会话名称无效。");
                    } else if (config_find_profile_by_name_in_folder(g_app.cfg, d->name, "") >= 0) {
                        snprintf(errbuf, sizeof errbuf, "已存在名为“%s”的会话，请换一个名称。", d->name);
                    }
                    sb_free(&verr);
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
                int ni = config_find_profile_by_id(g_app.cfg, d->p.id);
                if (ni >= 0) g_app.panel_selected = ni;
                App_PanelRebuild();
                App_RefreshChrome();
            } else if (err.data) {
                wchar_t *we = utf8_to_wide(err.data);
                MessageBoxW(parent, we, L"快速连接", MB_OK | MB_ICONWARNING);
                free(we);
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
    const wchar_t *initial;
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
                SetDlgItemTextW(dlg, IDC_PROMPT_EDIT, d->initial ? d->initial : L"");
                if (d->initial) SendDlgItemMessageW(dlg, IDC_PROMPT_EDIT, EM_SETSEL, 0, -1);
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

bool dialogs_ask_prompt_init(HWND parent, const wchar_t *title, const wchar_t *text, const wchar_t *initial,
                             bool echo, wchar_t *out, size_t cap) {
    if (out && cap) out[0] = 0;
    PromptDlg d;
    memset(&d, 0, sizeof d);
    d.title = title;
    d.text = text;
    d.initial = initial;
    d.echo = echo;
    d.out = out;
    d.cap = cap;
    INT_PTR r = DialogBoxParamW(g_app.inst, MAKEINTRESOURCEW(IDD_PROMPT), parent, prompt_proc, (LPARAM)&d);
    return r == 1;
}

bool dialogs_ask_prompt(HWND parent, const wchar_t *title, const wchar_t *text, bool echo, wchar_t *out, size_t cap) {
    return dialogs_ask_prompt_init(parent, title, text, NULL, echo, out, cap);
}

/* ---------------- session folder operations ---------------- */

static void show_err_box(HWND parent, const wchar_t *title, const StrBuf *err, const wchar_t *def) {
    const char *msg = err && err->data && err->data[0] ? err->data : NULL;
    wchar_t *w = msg ? utf8_to_wide(msg) : NULL;
    MessageBoxW(parent, w ? w : def, title, MB_OK | MB_ICONWARNING);
    free(w);
}

void dialogs_create_folder(HWND parent, const char *parent_folder) {
    if (!g_app.cfg) return;
    wchar_t wname[512];
    wname[0] = 0;
    if (!dialogs_ask_prompt(parent, L"新建文件夹", L"请输入文件夹名称：", true, wname, 512)) return;
    char *name = wide_to_utf8(wname);
    if (!name) return;
    trim_inplace(name);
    if (!name[0]) {
        free(name);
        return;
    }
    char rel[128 * 2];
    if (parent_folder && parent_folder[0]) snprintf(rel, sizeof rel, "%s/%s", parent_folder, name);
    else snprintf(rel, sizeof rel, "%s", name);
    free(name);
    StrBuf err;
    sb_init(&err);
    if (!sessions_create_folder(g_app.cfg, rel, &err)) {
        show_err_box(parent, L"新建文件夹", &err, L"无法创建文件夹。");
    } else {
        App_PanelRebuild();
        App_RefreshChrome();
    }
    sb_free(&err);
}

void dialogs_rename_folder(HWND parent, const char *rel) {
    if (!g_app.cfg || !rel || !rel[0]) return;
    const char *leaf = strrchr(rel, '/');
    leaf = leaf ? leaf + 1 : rel;
    wchar_t *winit = utf8_to_wide(leaf);
    wchar_t wname[512];
    wname[0] = 0;
    bool ok = dialogs_ask_prompt_init(parent, L"重命名文件夹", L"请输入新的文件夹名称：", winit, true, wname, 512);
    free(winit);
    if (!ok) return;
    char *name = wide_to_utf8(wname);
    if (!name) return;
    trim_inplace(name);
    StrBuf err;
    sb_init(&err);
    if (!sessions_rename_folder(g_app.cfg, rel, name, &err)) {
        show_err_box(parent, L"重命名文件夹", &err, L"无法重命名文件夹。");
    } else {
        App_PanelRebuild();
        App_RefreshChrome();
    }
    sb_free(&err);
    free(name);
}

void dialogs_delete_folder(HWND parent, const char *rel) {
    if (!g_app.cfg || !rel || !rel[0]) return;
    wchar_t *wrel = utf8_to_wide(rel);
    wchar_t msg[512];
    _snwprintf(msg, 512, L"确定要删除文件夹 \"%ls\" 吗？", wrel ? wrel : L"");
    msg[511] = 0;
    free(wrel);
    if (MessageBoxW(parent, msg, L"删除文件夹", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    StrBuf err;
    sb_init(&err);
    if (!sessions_delete_folder(g_app.cfg, rel, &err)) {
        show_err_box(parent, L"删除文件夹", &err, L"无法删除文件夹。");
    } else {
        App_PanelRebuild();
        App_RefreshChrome();
    }
    sb_free(&err);
}

void dialogs_move_profile_to_folder(HWND parent, int profile_index) {
    Config *cfg = g_app.cfg;
    if (!cfg || profile_index < 0 || profile_index >= cfg->profile_count) return;
    const Profile *pr = &cfg->profiles[profile_index];
    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING, 1, L"默认（根目录）");
    if (str_ieq(pr->folder, "")) CheckMenuItem(m, 1, MF_BYCOMMAND | MF_CHECKED);
    for (int i = 0; i < cfg->session_folder_count; i++) {
        const char *f = cfg->session_folders[i];
        if (!f[0]) continue;
        wchar_t *wf = utf8_to_wide(f);
        UINT flags = MF_STRING;
        if (str_ieq(pr->folder, f)) flags |= MF_CHECKED;
        AppendMenuW(m, flags, (UINT)(i + 2), wf ? wf : L"");
        free(wf);
    }
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(parent);
    int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, 0,
                                  parent, NULL);
    DestroyMenu(m);
    PostMessageW(parent, WM_NULL, 0, 0);
    if (cmd <= 0) return;
    char target[128] = "";
    if (cmd >= 2) {
        int fi = cmd - 2;
        if (fi < 0 || fi >= cfg->session_folder_count) return;
        str_copy(target, sizeof target, cfg->session_folders[fi]);
    }
    if (str_ieq(pr->folder, target)) return;
    char id[PLEX_PROFILE_ID_LEN];
    str_copy(id, sizeof id, pr->id);
    StrBuf err;
    sb_init(&err);
    if (!sessions_move_profile(cfg, profile_index, target, &err)) {
        show_err_box(parent, L"移动到文件夹", &err, L"无法移动会话。");
    } else {
        int ni = config_find_profile_by_id(cfg, id);
        if (ni >= 0) {
            g_app.panel_selected = ni;
            App_OnProfileUpdated(&cfg->profiles[ni]);
        }
        App_PanelRebuild();
        App_RefreshChrome();
    }
    sb_free(&err);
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

/* ---------------- options dialogs ---------------- */

static void utf8_buf_w(const char *s, wchar_t *out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = 0;
    if (!s) return;
    wchar_t *w = utf8_to_wide(s);
    if (w) {
        wcsncpy(out, w, (size_t)cap - 1);
        out[cap - 1] = 0;
        free(w);
    }
}

static void hwnd_set_utf8(HWND h, const char *text) {
    if (!h) return;
    wchar_t *w = utf8_to_wide(text ? text : "");
    SetWindowTextW(h, w ? w : L"");
    free(w);
}

static void hwnd_get_utf8(HWND h, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!h) return;
    wchar_t buf[1024];
    buf[0] = 0;
    GetWindowTextW(h, buf, (int)(sizeof buf / sizeof buf[0]));
    char *u = wide_to_utf8(buf);
    str_copy(out, cap, u ? u : "");
    free(u);
}

static bool text_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nl) return true;
    }
    return false;
}

static bool pick_startup_profile(HWND parent, const Config *cfg, const char (*existing)[PLEX_PROFILE_ID_LEN],
                                 int existing_count, char *out, size_t cap);
static bool show_keymap_dialog(HWND parent, KeyBinding *list, int *count);

#define OPT_PAGE_GEN 0
#define OPT_PAGE_KEYS 1
#define OPT_PAGE_COUNT 2

typedef struct {
    HWND pages[OPT_PAGE_COUNT];
    int cur_page;
    char startup[PLEX_MAX_STARTUP_SESSIONS][PLEX_PROFILE_ID_LEN];
    int startup_count;
    KeyBinding keybinds[PLEX_MAX_KEYBINDS];
    int keybind_count;
} OptionsDlg;

static HWND opt_ctl(OptionsDlg *d, HWND dlg, int id) {
    HWND h = GetDlgItem(dlg, id);
    if (h) return h;
    if (d) {
        for (int i = 0; i < OPT_PAGE_COUNT; i++) {
            if (!d->pages[i]) continue;
            h = GetDlgItem(d->pages[i], id);
            if (h) return h;
        }
    }
    return NULL;
}

static void opt_show_page(HWND dlg, int page) {
    OptionsDlg *d = (OptionsDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    if (!d || page < 0 || page >= OPT_PAGE_COUNT) return;
    for (int i = 0; i < OPT_PAGE_COUNT; i++) {
        if (d->pages[i]) ShowWindow(d->pages[i], i == page ? SW_SHOW : SW_HIDE);
    }
    /* The tab control is created before the child pages and sits above them in
       z-order; raise the active page so it is drawn over the tab body. */
    if (d->pages[page]) SetWindowPos(d->pages[page], HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    d->cur_page = page;
}

static void opt_fill_startup_list(OptionsDlg *d, HWND dlg) {
    HWND lb = opt_ctl(d, dlg, IDC_OPT_STARTUP_LIST);
    if (!lb) return;
    SendMessageW(lb, LB_RESETCONTENT, 0, 0);
    for (int i = 0; i < d->startup_count; i++) {
        char label[320];
        int idx = g_app.cfg ? config_find_profile_by_id(g_app.cfg, d->startup[i]) : -1;
        if (idx >= 0) {
            snprintf(label, sizeof label, "%s  (%s:%d)", g_app.cfg->profiles[idx].name, g_app.cfg->profiles[idx].host,
                     g_app.cfg->profiles[idx].port);
        } else {
            snprintf(label, sizeof label, "(已删除) %s", d->startup[i]);
        }
        label[sizeof(label) - 1] = 0;
        wchar_t *w = utf8_to_wide(label);
        SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)(w ? w : L""));
        free(w);
    }
}

static INT_PTR CALLBACK opt_page_proc(HWND page, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INITDIALOG) return FALSE;
    if (msg == WM_COMMAND || msg == WM_NOTIFY) {
        return (INT_PTR)SendMessageW(GetParent(page), msg, wp, lp);
    }
    return FALSE;
}

static INT_PTR CALLBACK options_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    OptionsDlg *d = (OptionsDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
        case WM_INITDIALOG: {
            d = (OptionsDlg *)lp;
            SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)d);
            center_dialog(dlg);
            RECT pr = {12, 24, 12 + 278, 24 + 232};
            MapDialogRect(dlg, &pr);
            static const int page_res[OPT_PAGE_COUNT] = {IDD_PAGE_OPT_GEN, IDD_PAGE_OPT_KEYS};
            for (int i = 0; i < OPT_PAGE_COUNT; i++) {
                d->pages[i] = CreateDialogParamW(g_app.inst, MAKEINTRESOURCEW(page_res[i]), dlg, opt_page_proc, 0);
                if (d->pages[i]) {
                    MoveWindow(d->pages[i], pr.left, pr.top, pr.right - pr.left, pr.bottom - pr.top, TRUE);
                    SetWindowPos(d->pages[i], HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                }
            }
            d->cur_page = -1;
            HWND tab = GetDlgItem(dlg, IDC_OPT_TAB);
            TCITEMW ti;
            memset(&ti, 0, sizeof ti);
            ti.mask = TCIF_TEXT;
            ti.pszText = (LPWSTR)L"常规";
            SendMessageW(tab, TCM_INSERTITEMW, 0, (LPARAM)&ti);
            ti.pszText = (LPWSTR)L"键盘和鼠标";
            SendMessageW(tab, TCM_INSERTITEMW, 1, (LPARAM)&ti);
            SendMessageW(tab, TCM_SETCURSEL, 0, 0);
            opt_show_page(dlg, OPT_PAGE_GEN);

            char dir[512];
            config_effective_session_dir(g_app.cfg, dir, sizeof dir);
            hwnd_set_utf8(opt_ctl(d, dlg, IDC_OPT_DIR), dir);
            opt_fill_startup_list(d, dlg);

            char zdir[512];
            config_effective_zmodem_dir(g_app.cfg, zdir, sizeof zdir);
            hwnd_set_utf8(opt_ctl(d, dlg, IDC_OPT_ZMODEM_DIR), zdir);
            HWND zchk = opt_ctl(d, dlg, IDC_OPT_ZMODEM_ENABLE);
            if (zchk) {
                bool ze = !g_app.cfg || g_app.cfg->zmodem_enabled;
                SendMessageW(zchk, BM_SETCHECK, ze ? BST_CHECKED : BST_UNCHECKED, 0);
            }

            HWND mid = opt_ctl(d, dlg, IDC_OPT_MOUSE_MID);
            HWND right = opt_ctl(d, dlg, IDC_OPT_MOUSE_RIGHT);
            static const wchar_t *mouse_items[3] = {L"不执行任何操作", L"打开弹出菜单", L"粘贴剪贴板内容"};
            for (int i = 0; i < 3; i++) {
                SendMessageW(mid, CB_ADDSTRING, 0, (LPARAM)mouse_items[i]);
                SendMessageW(right, CB_ADDSTRING, 0, (LPARAM)mouse_items[i]);
            }
            int mm = g_app.cfg ? g_app.cfg->mouse_middle : 0;
            int mr = g_app.cfg ? g_app.cfg->mouse_right : 1;
            if (mm < 0 || mm > 2) mm = 0;
            if (mr < 0 || mr > 2) mr = 1;
            SendMessageW(mid, CB_SETCURSEL, (WPARAM)mm, 0);
            SendMessageW(right, CB_SETCURSEL, (WPARAM)mr, 0);

            HWND cps = opt_ctl(d, dlg, IDC_OPT_COPY_SELECT);
            if (cps) SendMessageW(cps, BM_SETCHECK, (g_app.cfg && g_app.cfg->copy_on_select) ? BST_CHECKED : BST_UNCHECKED, 0);
            hwnd_set_utf8(opt_ctl(d, dlg, IDC_OPT_WORD_DELIM), g_app.cfg ? g_app.cfg->word_delimiters : PLEX_WORD_DELIM_DEFAULT);
            return FALSE;
        }
        case WM_NOTIFY: {
            NMHDR *nm = (NMHDR *)lp;
            if (nm && nm->idFrom == IDC_OPT_TAB && nm->code == TCN_SELCHANGE) {
                int sel = (int)SendMessageW(GetDlgItem(dlg, IDC_OPT_TAB), TCM_GETCURSEL, 0, 0);
                opt_show_page(dlg, sel);
                return TRUE;
            }
            return FALSE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == IDC_OPT_DIR_BROWSE) {
                HWND h = opt_ctl(d, dlg, IDC_OPT_DIR);
                wchar_t path[MAX_PATH];
                path[0] = 0;
                if (h) GetWindowTextW(h, path, MAX_PATH);
                if (dialogs_browse_folder_titled(dlg, L"选择会话文件夹", path, MAX_PATH)) SetWindowTextW(h, path);
                return TRUE;
            }
            if (id == IDC_OPT_DIR_RESET) {
                char def[512];
                config_default_session_dir(def, sizeof def);
                hwnd_set_utf8(opt_ctl(d, dlg, IDC_OPT_DIR), def);
                return TRUE;
            }
            if (id == IDC_OPT_ZMODEM_BROWSE) {
                HWND h = opt_ctl(d, dlg, IDC_OPT_ZMODEM_DIR);
                wchar_t path[MAX_PATH];
                path[0] = 0;
                wchar_t init[MAX_PATH];
                init[0] = 0;
                if (h) GetWindowTextW(h, init, MAX_PATH);
                if (dialogs_browse_folder_initial(dlg, L"选择 ZMODEM 下载目录", init[0] ? init : NULL, path, MAX_PATH))
                    SetWindowTextW(h, path);
                return TRUE;
            }
            if (id == IDC_OPT_STARTUP_ADD) {
                char pid[PLEX_PROFILE_ID_LEN];
                if (pick_startup_profile(dlg, g_app.cfg, d->startup, d->startup_count, pid, sizeof pid)) {
                    bool exists = false;
                    for (int i = 0; i < d->startup_count; i++) {
                        if (strcmp(d->startup[i], pid) == 0) exists = true;
                    }
                    if (!exists && d->startup_count < PLEX_MAX_STARTUP_SESSIONS) {
                        str_copy(d->startup[d->startup_count], PLEX_PROFILE_ID_LEN, pid);
                        d->startup_count++;
                    }
                    opt_fill_startup_list(d, dlg);
                    HWND lb = opt_ctl(d, dlg, IDC_OPT_STARTUP_LIST);
                    if (lb && d->startup_count > 0) {
                        SendMessageW(lb, LB_SETCURSEL, (WPARAM)(d->startup_count - 1), 0);
                    }
                }
                return TRUE;
            }
            if (id == IDC_OPT_STARTUP_DEL) {
                HWND lb = opt_ctl(d, dlg, IDC_OPT_STARTUP_LIST);
                int sel = lb ? (int)SendMessageW(lb, LB_GETCURSEL, 0, 0) : -1;
                if (sel >= 0 && sel < d->startup_count) {
                    if (sel < d->startup_count - 1) {
                        memmove(d->startup[sel], d->startup[sel + 1],
                                (size_t)(d->startup_count - sel - 1) * PLEX_PROFILE_ID_LEN);
                    }
                    d->startup_count--;
                    memset(d->startup[d->startup_count], 0, PLEX_PROFILE_ID_LEN);
                    opt_fill_startup_list(d, dlg);
                    if (d->startup_count > 0) {
                        int ns = sel < d->startup_count ? sel : d->startup_count - 1;
                        SendMessageW(lb, LB_SETCURSEL, (WPARAM)ns, 0);
                    }
                }
                return TRUE;
            }
            if (id == IDC_OPT_KEY_EDIT) {
                show_keymap_dialog(dlg, d->keybinds, &d->keybind_count);
                return TRUE;
            }
            if (id == IDC_OPT_DELIM_RESET) {
                hwnd_set_utf8(opt_ctl(d, dlg, IDC_OPT_WORD_DELIM), PLEX_WORD_DELIM_DEFAULT);
                return TRUE;
            }
            if (id == IDOK) {
                Config *cfg = g_app.cfg;
                if (!cfg) {
                    EndDialog(dlg, 0);
                    return TRUE;
                }
                char typed[512] = "";
                char defdir[512] = "";
                hwnd_get_utf8(opt_ctl(d, dlg, IDC_OPT_DIR), typed, sizeof typed);
                trim_inplace(typed);
                config_default_session_dir(defdir, sizeof defdir);
                char newdir[512] = "";
                if (typed[0] && !str_ieq(typed, defdir)) str_copy(newdir, sizeof newdir, typed);

                char oldeff[512] = "";
                config_effective_session_dir(cfg, oldeff, sizeof oldeff);
                char neweff[512] = "";
                if (newdir[0]) str_copy(neweff, sizeof neweff, newdir);
                else config_default_session_dir(neweff, sizeof neweff);
                bool dir_changed = !str_ieq(oldeff, neweff);
                if (dir_changed) {
                    char sel_id[PLEX_PROFILE_ID_LEN] = "";
                    if (g_app.panel_selected >= 0 && g_app.panel_selected < cfg->profile_count) {
                        str_copy(sel_id, sizeof sel_id, cfg->profiles[g_app.panel_selected].id);
                    }
                    if (config_load_sessions_from_dir(cfg, newdir[0] ? newdir : NULL)) {
                        int ni = sel_id[0] ? config_find_profile_by_id(cfg, sel_id) : -1;
                        g_app.panel_selected = ni >= 0 ? ni : (cfg->profile_count > 0 ? 0 : -1);
                    }
                }
                str_copy(cfg->session_dir, sizeof cfg->session_dir, newdir);

                HWND mid = opt_ctl(d, dlg, IDC_OPT_MOUSE_MID);
                HWND right = opt_ctl(d, dlg, IDC_OPT_MOUSE_RIGHT);
                int mm = mid ? (int)SendMessageW(mid, CB_GETCURSEL, 0, 0) : 0;
                int mr = right ? (int)SendMessageW(right, CB_GETCURSEL, 0, 0) : 1;
                if (mm < 0 || mm > 2) mm = 0;
                if (mr < 0 || mr > 2) mr = 1;
                cfg->mouse_middle = mm;
                cfg->mouse_right = mr;
                HWND cps = opt_ctl(d, dlg, IDC_OPT_COPY_SELECT);
                cfg->copy_on_select = cps && SendMessageW(cps, BM_GETCHECK, 0, 0) == BST_CHECKED;
                char delims[128] = "";
                hwnd_get_utf8(opt_ctl(d, dlg, IDC_OPT_WORD_DELIM), delims, sizeof delims);
                str_copy(cfg->word_delimiters, sizeof cfg->word_delimiters, delims);

                HWND zchk2 = opt_ctl(d, dlg, IDC_OPT_ZMODEM_ENABLE);
                cfg->zmodem_enabled = zchk2 && SendMessageW(zchk2, BM_GETCHECK, 0, 0) == BST_CHECKED;
                char ztyped[512] = "";
                char zdef[512] = "";
                hwnd_get_utf8(opt_ctl(d, dlg, IDC_OPT_ZMODEM_DIR), ztyped, sizeof ztyped);
                trim_inplace(ztyped);
                config_default_zmodem_dir(zdef, sizeof zdef);
                if (ztyped[0] && !str_ieq(ztyped, zdef)) str_copy(cfg->zmodem_dir, sizeof cfg->zmodem_dir, ztyped);
                else cfg->zmodem_dir[0] = 0;

                cfg->startup_count = 0;
                for (int i = 0; i < d->startup_count && i < PLEX_MAX_STARTUP_SESSIONS; i++) {
                    if (!d->startup[i][0]) continue;
                    str_copy(cfg->startup_sessions[cfg->startup_count], PLEX_PROFILE_ID_LEN, d->startup[i]);
                    cfg->startup_count++;
                }
                cfg->keybind_count = 0;
                for (int i = 0; i < d->keybind_count && i < PLEX_MAX_KEYBINDS; i++) {
                    cfg->keybinds[cfg->keybind_count++] = d->keybinds[i];
                }
                App_SaveConfig();
                App_PanelRebuild();
                App_RefreshChrome();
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
            EndDialog(dlg, 0);
            return TRUE;
        default:
            break;
    }
    return FALSE;
}

void dialogs_show_options(HWND parent) {
    if (!g_app.cfg) return;
    OptionsDlg *d = xcalloc(1, sizeof *d);
    if (!d) return;
    d->startup_count = g_app.cfg->startup_count;
    if (d->startup_count > PLEX_MAX_STARTUP_SESSIONS) d->startup_count = PLEX_MAX_STARTUP_SESSIONS;
    for (int i = 0; i < d->startup_count; i++) {
        str_copy(d->startup[i], PLEX_PROFILE_ID_LEN, g_app.cfg->startup_sessions[i]);
    }
    d->keybind_count = g_app.cfg->keybind_count;
    if (d->keybind_count > PLEX_MAX_KEYBINDS) d->keybind_count = PLEX_MAX_KEYBINDS;
    for (int i = 0; i < d->keybind_count; i++) d->keybinds[i] = g_app.cfg->keybinds[i];
    DialogBoxParamW(g_app.inst, MAKEINTRESOURCEW(IDD_OPTIONS), parent, options_proc, (LPARAM)d);
    free(d);
}

/* ---------------- startup session picker ---------------- */

typedef struct {
    const Config *cfg;
    const char (*existing)[PLEX_PROFILE_ID_LEN];
    int existing_count;
    int map[PLEX_MAX_PROFILES];
    int map_count;
} StartupPickDlg;

static INT_PTR CALLBACK startup_pick_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    StartupPickDlg *d = (StartupPickDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
        case WM_INITDIALOG: {
            d = (StartupPickDlg *)lp;
            SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)d);
            center_dialog(dlg);
            HWND lb = GetDlgItem(dlg, IDC_SP_LIST);
            d->map_count = 0;
            for (int i = 0; i < d->cfg->profile_count; i++) {
                const char *pid = d->cfg->profiles[i].id;
                bool used = false;
                for (int j = 0; j < d->existing_count; j++) {
                    if (strcmp(d->existing[j], pid) == 0) {
                        used = true;
                        break;
                    }
                }
                if (used) continue;
                wchar_t *w = utf8_to_wide(d->cfg->profiles[i].name);
                SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)(w ? w : L""));
                free(w);
                d->map[d->map_count++] = i;
            }
            if (d->map_count > 0) SendMessageW(lb, LB_SETCURSEL, 0, 0);
            SetFocus(lb);
            return FALSE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == IDOK) {
                HWND lb = GetDlgItem(dlg, IDC_SP_LIST);
                int sel = (int)SendMessageW(lb, LB_GETCURSEL, 0, 0);
                if (sel < 0 || sel >= d->map_count) {
                    MessageBoxW(dlg, L"请选择要添加的会话。", L"添加启动会话", MB_OK | MB_ICONWARNING);
                    return TRUE;
                }
                EndDialog(dlg, sel + 1);
                return TRUE;
            }
            if (id == IDCANCEL) {
                EndDialog(dlg, 0);
                return TRUE;
            }
            break;
        }
        case WM_CLOSE:
            EndDialog(dlg, 0);
            return TRUE;
        default:
            break;
    }
    return FALSE;
}

static bool pick_startup_profile(HWND parent, const Config *cfg, const char (*existing)[PLEX_PROFILE_ID_LEN],
                                 int existing_count, char *out, size_t cap) {
    if (!cfg || !out || cap == 0) return false;
    int avail = 0;
    for (int i = 0; i < cfg->profile_count; i++) {
        bool used = false;
        for (int j = 0; j < existing_count; j++) {
            if (strcmp(existing[j], cfg->profiles[i].id) == 0) {
                used = true;
                break;
            }
        }
        if (!used) avail++;
    }
    if (avail == 0) {
        MessageBoxW(parent, L"没有可添加的会话（所有会话都已在启动列表中）。", L"添加启动会话",
                    MB_OK | MB_ICONINFORMATION);
        return false;
    }
    StartupPickDlg *d = xcalloc(1, sizeof *d);
    if (!d) return false;
    d->cfg = cfg;
    d->existing = existing;
    d->existing_count = existing_count;
    INT_PTR r = DialogBoxParamW(g_app.inst, MAKEINTRESOURCEW(IDD_STARTUP_PICK), parent, startup_pick_proc, (LPARAM)d);
    bool ok = false;
    if (r > 0) {
        int idx = (int)r - 1;
        if (idx >= 0 && idx < d->map_count) {
            int pi = d->map[idx];
            if (pi >= 0 && pi < cfg->profile_count) {
                str_copy(out, cap, cfg->profiles[pi].id);
                ok = true;
            }
        }
    }
    free(d);
    return ok;
}

/* ---------------- custom key bindings ---------------- */

typedef struct {
    KeyBinding items[PLEX_MAX_KEYBINDS];
    int count;
} KeymapDlg;

typedef struct {
    KeyBinding kb;
    const KeyBinding *existing;
    int existing_count;
    int edit_index;
    WNDPROC combo_prev;
} KeyEditDlg;

static void km_action_display(int cmd, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (cmd == 0) return;
    const KeymapAction *a = keymap_find_action(cmd);
    if (a) snprintf(out, cap, "[%s] %s", a->category, a->name);
    else snprintf(out, cap, "命令 %d", cmd);
    out[cap - 1] = 0;
}

static void km_select_row(HWND list, int idx) {
    LVITEMW st;
    memset(&st, 0, sizeof st);
    st.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
    st.state = 0;
    SendMessageW(list, LVM_SETITEMSTATE, (WPARAM)-1, (LPARAM)&st);
    if (idx >= 0) {
        st.state = LVIS_SELECTED | LVIS_FOCUSED;
        SendMessageW(list, LVM_SETITEMSTATE, (WPARAM)idx, (LPARAM)&st);
        SendMessageW(list, LVM_ENSUREVISIBLE, (WPARAM)idx, FALSE);
    }
}

static void km_refresh_list(KeymapDlg *d, HWND list) {
    SendMessageW(list, LVM_DELETEALLITEMS, 0, 0);
    for (int i = 0; i < d->count; i++) {
        const KeyBinding *kb = &d->items[i];
        wchar_t w0[128], w1[32], w2[256], w3[256];
        char act[256];
        km_action_display(kb->action, act, sizeof act);
        utf8_buf_w(kb->combo, w0, 128);
        utf8_buf_w(kb->type == PLEX_KB_TYPE_STRING ? "字符串" : "菜单", w1, 32);
        utf8_buf_w(kb->type == PLEX_KB_TYPE_STRING ? "发送字符串" : act, w2, 256);
        utf8_buf_w(kb->param, w3, 256);
        LVITEMW it;
        memset(&it, 0, sizeof it);
        it.mask = LVIF_TEXT;
        it.iItem = i;
        it.pszText = w0;
        SendMessageW(list, LVM_INSERTITEMW, 0, (LPARAM)&it);
        LVITEMW sub;
        memset(&sub, 0, sizeof sub);
        sub.mask = LVIF_TEXT;
        sub.iSubItem = 1;
        sub.pszText = w1;
        SendMessageW(list, LVM_SETITEMW, (WPARAM)i, (LPARAM)&sub);
        sub.iSubItem = 2;
        sub.pszText = w2;
        SendMessageW(list, LVM_SETITEMW, (WPARAM)i, (LPARAM)&sub);
        sub.iSubItem = 3;
        sub.pszText = w3;
        SendMessageW(list, LVM_SETITEMW, (WPARAM)i, (LPARAM)&sub);
    }
}

static LRESULT CALLBACK km_combo_subclass(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    KeyEditDlg *d = (KeyEditDlg *)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (!d) return DefWindowProcW(h, msg, wp, lp);
    switch (msg) {
        case WM_GETDLGCODE:
            return DLGC_WANTALLKEYS | DLGC_WANTCHARS;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            int vk = (int)wp;
            if (vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN ||
                vk == VK_CAPITAL || vk == VK_NUMLOCK) {
                return 0;
            }
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0 || (msg == WM_SYSKEYDOWN && (lp & (1 << 29)) != 0);
            if (msg == WM_KEYDOWN && vk == VK_RETURN && !ctrl && !shift && !alt) {
                return CallWindowProcW(d->combo_prev, h, msg, wp, lp);
            }
            char combo[64] = "";
            keymap_format_combo(vk, ctrl, shift, alt, combo, sizeof combo);
            if (combo[0]) {
                wchar_t *w = utf8_to_wide(combo);
                SetWindowTextW(h, w ? w : L"");
                free(w);
                SendMessageW(h, EM_SETSEL, 0, -1);
            }
            return 0;
        }
        case WM_CHAR:
        case WM_SYSCHAR:
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(h, GWLP_USERDATA, 0);
            break;
        default:
            break;
    }
    return CallWindowProcW(d->combo_prev, h, msg, wp, lp);
}

static void km_edit_update_controls(HWND dlg) {
    HWND type = GetDlgItem(dlg, IDC_KM_TYPE);
    int sel = (int)SendMessageW(type, CB_GETCURSEL, 0, 0);
    BOOL is_str = sel == 1;
    EnableWindow(GetDlgItem(dlg, IDC_KM_ACTION), !is_str);
    EnableWindow(GetDlgItem(dlg, IDC_KM_ACTION_LABEL), !is_str);
    SetDlgItemTextW(dlg, IDC_KM_HINT,
                    is_str ? L"发送字符串：在“参数”中填写要发送到当前终端的文本。"
                           : L"菜单操作：选择要执行的菜单功能；“转到标签页”参数填 1-32，其他操作参数可留空。");
}

static INT_PTR CALLBACK keymap_edit_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    KeyEditDlg *d = (KeyEditDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
        case WM_INITDIALOG: {
            d = (KeyEditDlg *)lp;
            SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)d);
            center_dialog(dlg);
            SetWindowTextW(dlg, d->edit_index < 0 ? L"新建按键对应" : L"编辑按键对应");
            hwnd_set_utf8(GetDlgItem(dlg, IDC_KM_COMBO), d->kb.combo);
            HWND tc = GetDlgItem(dlg, IDC_KM_TYPE);
            SendMessageW(tc, CB_ADDSTRING, 0, (LPARAM)L"菜单");
            SendMessageW(tc, CB_ADDSTRING, 0, (LPARAM)L"字符串");
            SendMessageW(tc, CB_SETCURSEL, (WPARAM)(d->kb.type == PLEX_KB_TYPE_STRING ? 1 : 0), 0);
            HWND ac = GetDlgItem(dlg, IDC_KM_ACTION);
            int acount = 0;
            const KeymapAction *actions = keymap_actions(&acount);
            int asel = 0;
            for (int i = 0; i < acount; i++) {
                char label[160];
                snprintf(label, sizeof label, "[%s] %s", actions[i].category, actions[i].name);
                label[sizeof(label) - 1] = 0;
                wchar_t *w = utf8_to_wide(label);
                LRESULT idx = SendMessageW(ac, CB_ADDSTRING, 0, (LPARAM)(w ? w : L""));
                free(w);
                SendMessageW(ac, CB_SETITEMDATA, (WPARAM)idx, (LPARAM)actions[i].cmd);
                if (d->kb.action == actions[i].cmd) asel = i;
            }
            SendMessageW(ac, CB_SETCURSEL, (WPARAM)asel, 0);
            hwnd_set_utf8(GetDlgItem(dlg, IDC_KM_PARAM), d->kb.param);
            HWND ce = GetDlgItem(dlg, IDC_KM_COMBO);
            SetWindowLongPtrW(ce, GWLP_USERDATA, (LONG_PTR)d);
            d->combo_prev = (WNDPROC)SetWindowLongPtrW(ce, GWLP_WNDPROC, (LONG_PTR)km_combo_subclass);
            km_edit_update_controls(dlg);
            SetFocus(ce);
            return FALSE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id == IDC_KM_TYPE && code == CBN_SELCHANGE) {
                km_edit_update_controls(dlg);
                return TRUE;
            }
            if (id == IDOK) {
                char combo[64] = "";
                get_utf8_text(dlg, IDC_KM_COMBO, combo, sizeof combo);
                trim_inplace(combo);
                int vk = 0;
                bool ctrl = false, shift = false, alt = false;
                if (!combo[0] || !keymap_parse_combo(combo, &vk, &ctrl, &shift, &alt)) {
                    MessageBoxW(dlg, L"请先在“组合键”框中按下有效的组合键，例如 Ctrl+Shift+C。", L"按键对应",
                                MB_OK | MB_ICONWARNING);
                    SetFocus(GetDlgItem(dlg, IDC_KM_COMBO));
                    return TRUE;
                }
                for (int i = 0; i < d->existing_count; i++) {
                    if (i == d->edit_index) continue;
                    if (str_ieq(d->existing[i].combo, combo)) {
                        MessageBoxW(dlg, L"该组合键已被使用，请更换其他组合键。", L"按键对应", MB_OK | MB_ICONWARNING);
                        SetFocus(GetDlgItem(dlg, IDC_KM_COMBO));
                        return TRUE;
                    }
                }
                KeyBinding kb;
                memset(&kb, 0, sizeof kb);
                str_copy(kb.combo, sizeof kb.combo, combo);
                int type = (int)SendMessageW(GetDlgItem(dlg, IDC_KM_TYPE), CB_GETCURSEL, 0, 0);
                kb.type = type == 1 ? PLEX_KB_TYPE_STRING : PLEX_KB_TYPE_MENU;
                char param[256] = "";
                get_utf8_text(dlg, IDC_KM_PARAM, param, sizeof param);
                if (kb.type == PLEX_KB_TYPE_MENU) {
                    HWND ac = GetDlgItem(dlg, IDC_KM_ACTION);
                    int sel = (int)SendMessageW(ac, CB_GETCURSEL, 0, 0);
                    if (sel < 0) {
                        MessageBoxW(dlg, L"请选择要执行的菜单操作。", L"按键对应", MB_OK | MB_ICONWARNING);
                        return TRUE;
                    }
                    kb.action = (int)SendMessageW(ac, CB_GETITEMDATA, (WPARAM)sel, 0);
                    trim_inplace(param);
                    if (kb.action == IDM_TAB_GOTO) {
                        if (!param[0]) str_copy(param, sizeof param, "1");
                        int n = atoi(param);
                        if (n < 1 || n > 32) {
                            MessageBoxW(dlg, L"“转到标签页”的参数必须是 1-32 之间的数字。", L"按键对应",
                                        MB_OK | MB_ICONWARNING);
                            return TRUE;
                        }
                        snprintf(param, sizeof param, "%d", n);
                    }
                    str_copy(kb.param, sizeof kb.param, param);
                } else {
                    if (!param[0]) {
                        MessageBoxW(dlg, L"请输入要发送的字符串。", L"按键对应", MB_OK | MB_ICONWARNING);
                        return TRUE;
                    }
                    kb.action = 0;
                    str_copy(kb.param, sizeof kb.param, param);
                }
                d->kb = kb;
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
            EndDialog(dlg, 0);
            return TRUE;
        default:
            break;
    }
    return FALSE;
}

static bool edit_key_binding(HWND parent, KeyBinding *kb, const KeyBinding *existing, int existing_count, int edit_index) {
    KeyEditDlg *d = xcalloc(1, sizeof *d);
    if (!d) return false;
    d->kb = *kb;
    d->existing = existing;
    d->existing_count = existing_count;
    d->edit_index = edit_index;
    INT_PTR r = DialogBoxParamW(g_app.inst, MAKEINTRESOURCEW(IDD_KEYMAP_EDIT), parent, keymap_edit_proc, (LPARAM)d);
    bool ok = r == 1;
    if (ok) *kb = d->kb;
    free(d);
    return ok;
}

static INT_PTR CALLBACK keymap_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    KeymapDlg *d = (KeymapDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
        case WM_INITDIALOG: {
            d = (KeymapDlg *)lp;
            SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)d);
            center_dialog(dlg);
            HWND list = GetDlgItem(dlg, IDC_KM_LIST);
            SendMessageW(list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0,
                         (LPARAM)(LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES));
            static const struct {
                const wchar_t *text;
                int width;
            } cols[4] = {{L"组合键", 92}, {L"类型", 44}, {L"操作", 158}, {L"参数", 62}};
            for (int i = 0; i < 4; i++) {
                LVCOLUMNW col;
                memset(&col, 0, sizeof col);
                col.mask = LVCF_TEXT | LVCF_WIDTH;
                col.pszText = (LPWSTR)cols[i].text;
                col.cx = cols[i].width;
                SendMessageW(list, LVM_INSERTCOLUMNW, (WPARAM)i, (LPARAM)&col);
            }
            km_refresh_list(d, list);
            if (d->count > 0) km_select_row(list, 0);
            return FALSE;
        }
        case WM_NOTIFY: {
            NMHDR *nm = (NMHDR *)lp;
            if (nm && nm->idFrom == IDC_KM_LIST && nm->code == NM_DBLCLK) {
                SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDC_KM_EDIT, 0), 0);
                return TRUE;
            }
            return FALSE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            HWND list = GetDlgItem(dlg, IDC_KM_LIST);
            if (id == IDC_KM_NEW) {
                if (d->count >= PLEX_MAX_KEYBINDS) {
                    MessageBoxW(dlg, L"按键对应数量已达上限。", L"自定义按键对应", MB_OK | MB_ICONINFORMATION);
                    return TRUE;
                }
                KeyBinding kb;
                memset(&kb, 0, sizeof kb);
                kb.type = PLEX_KB_TYPE_MENU;
                kb.action = IDM_EDIT_COPY;
                if (edit_key_binding(dlg, &kb, d->items, d->count, -1)) {
                    d->items[d->count++] = kb;
                    km_refresh_list(d, list);
                    km_select_row(list, d->count - 1);
                }
                return TRUE;
            }
            if (id == IDC_KM_EDIT) {
                int sel = (int)SendMessageW(list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
                if (sel < 0 || sel >= d->count) return TRUE;
                KeyBinding kb = d->items[sel];
                if (edit_key_binding(dlg, &kb, d->items, d->count, sel)) {
                    d->items[sel] = kb;
                    km_refresh_list(d, list);
                    km_select_row(list, sel);
                }
                return TRUE;
            }
            if (id == IDC_KM_DELETE) {
                int sel = (int)SendMessageW(list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
                if (sel < 0 || sel >= d->count) return TRUE;
                if (sel < d->count - 1) {
                    memmove(&d->items[sel], &d->items[sel + 1], (size_t)(d->count - sel - 1) * sizeof(KeyBinding));
                }
                d->count--;
                memset(&d->items[d->count], 0, sizeof(KeyBinding));
                km_refresh_list(d, list);
                if (d->count > 0) km_select_row(list, sel < d->count ? sel : d->count - 1);
                return TRUE;
            }
            if (id == IDC_KM_RESET) {
                if (MessageBoxW(dlg, L"是否恢复所有默认按键对应？", L"自定义按键对应", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                    keymap_set_defaults(d->items, &d->count);
                    km_refresh_list(d, list);
                    if (d->count > 0) km_select_row(list, 0);
                }
                return TRUE;
            }
            if (id == IDC_KM_FIND) {
                wchar_t wq[256] = L"";
                if (dialogs_ask_prompt(dlg, L"查找按键", L"输入要查找的组合键或操作关键字：", true, wq, 256)) {
                    char *needle = wide_to_utf8(wq);
                    trim_inplace(needle ? needle : "");
                    if (needle && needle[0]) {
                        int cur = (int)SendMessageW(list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
                        int found = -1;
                        for (int step = 1; step <= d->count; step++) {
                            int i = (cur < 0 ? 0 : cur + step) % d->count;
                            char act[256];
                            km_action_display(d->items[i].action, act, sizeof act);
                            if (text_contains_ci(d->items[i].combo, needle)) {
                                found = i;
                                break;
                            }
                            if (text_contains_ci(act, needle) || text_contains_ci(d->items[i].param, needle)) {
                                found = i;
                                break;
                            }
                        }
                        if (found >= 0) km_select_row(list, found);
                        else MessageBoxW(dlg, L"未找到匹配的按键对应。", L"查找按键", MB_OK | MB_ICONINFORMATION);
                    }
                    free(needle);
                }
                return TRUE;
            }
            if (id == IDOK) {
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
            EndDialog(dlg, 0);
            return TRUE;
        default:
            break;
    }
    return FALSE;
}

static bool show_keymap_dialog(HWND parent, KeyBinding *list, int *count) {
    if (!list || !count) return false;
    KeymapDlg *d = xcalloc(1, sizeof *d);
    if (!d) return false;
    d->count = *count;
    if (d->count < 0) d->count = 0;
    if (d->count > PLEX_MAX_KEYBINDS) d->count = PLEX_MAX_KEYBINDS;
    for (int i = 0; i < d->count; i++) d->items[i] = list[i];
    INT_PTR r = DialogBoxParamW(g_app.inst, MAKEINTRESOURCEW(IDD_KEYMAP), parent, keymap_proc, (LPARAM)d);
    bool ok = r == 1;
    if (ok) {
        *count = d->count;
        for (int i = 0; i < d->count; i++) list[i] = d->items[i];
    }
    free(d);
    return ok;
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

static int CALLBACK browse_init_cb(HWND hwnd, UINT msg, LPARAM lp, LPARAM data) {
    (void)lp;
    if (msg == BFFM_INITIALIZED && data) {
        SendMessageW(hwnd, BFFM_SETSELECTIONW, TRUE, data);
    }
    return 0;
}

bool dialogs_browse_folder_initial(HWND parent, const wchar_t *title, const wchar_t *initial, wchar_t *path,
                                   size_t cap) {
    BROWSEINFOW bi;
    memset(&bi, 0, sizeof bi);
    bi.hwndOwner = parent;
    bi.lpszTitle = title ? title : L"选择文件夹";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_EDITBOX;
    if (initial && initial[0]) {
        bi.lpfn = browse_init_cb;
        bi.lParam = (LPARAM)initial;
    }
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

bool dialogs_browse_folder_titled(HWND parent, const wchar_t *title, wchar_t *path, size_t cap) {
    return dialogs_browse_folder_initial(parent, title, NULL, path, cap);
}

bool dialogs_browse_folder(HWND parent, wchar_t *path, size_t cap) {
    return dialogs_browse_folder_titled(parent, L"选择日志目录", path, cap);
}

bool dialogs_browse_files_initial(HWND parent, const wchar_t *title, const wchar_t *initial_dir, wchar_t ***paths_out,
                                  int *count_out) {
    if (!paths_out || !count_out) return false;
    *paths_out = NULL;
    *count_out = 0;
    const size_t cap = 65536;
    wchar_t *buf = xcalloc(cap, sizeof(wchar_t));
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = parent;
    ofn.lpstrFilter = L"所有文件 (*.*)\0*.*\0\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = (DWORD)cap;
    ofn.lpstrTitle = title ? title : L"选择文件";
    ofn.lpstrInitialDir = (initial_dir && initial_dir[0]) ? initial_dir : NULL;
    ofn.Flags = OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (!GetOpenFileNameW(&ofn)) {
        free(buf);
        return false;
    }
    wchar_t **list = NULL;
    int n = 0;
    size_t first = wcslen(buf);
    if (first + 1 >= cap || buf[first + 1] == 0) {
        list = xcalloc(1, sizeof(wchar_t *));
        list[0] = _wcsdup(buf);
        n = 1;
    } else {
        const wchar_t *dir = buf;
        const wchar_t *p = buf + first + 1;
        while (*p) {
            size_t fl = wcslen(p);
            bool need_sep = first > 0 && dir[first - 1] != L'\\' && dir[first - 1] != L'/';
            size_t total = first + (need_sep ? 1 : 0) + fl + 1;
            wchar_t *full = xcalloc(total, sizeof(wchar_t));
            wcscpy(full, dir);
            if (need_sep) wcscat(full, L"\\");
            wcscat(full, p);
            wchar_t **nl = xrealloc(list, (size_t)(n + 1) * sizeof(wchar_t *));
            list = nl;
            list[n++] = full;
            p += fl + 1;
            if ((size_t)(p - buf) >= cap) break;
        }
    }
    free(buf);
    if (n == 0) {
        free(list);
        return false;
    }
    *paths_out = list;
    *count_out = n;
    return true;
}

/* ---------------- ZMODEM transfer progress window ---------------- */

static const wchar_t *ZMODEM_DLG_CLASS = L"PlexZmodemDlg";
static bool g_zm_class_registered = false;

static int zm_scale(int v) {
    int dpi = g_app.dpi > 0 ? g_app.dpi : 96;
    return MulDiv(v, dpi, 96);
}

static void zm_format_bytes(uint64_t bytes, wchar_t *out, size_t cap) {
    if (bytes >= 1073741824ULL) _snwprintf(out, cap, L"%.2f GB", (double)bytes / 1073741824.0);
    else if (bytes >= 1048576ULL) _snwprintf(out, cap, L"%.2f MB", (double)bytes / 1048576.0);
    else if (bytes >= 1024ULL) _snwprintf(out, cap, L"%.1f KB", (double)bytes / 1024.0);
    else _snwprintf(out, cap, L"%llu B", (unsigned long long)bytes);
    if (cap) out[cap - 1] = 0;
}

static void zm_format_speed_w(uint64_t bps, wchar_t *out, size_t cap) {
    if (bps >= 1048576ULL) _snwprintf(out, cap, L"%.2f MB/s", (double)bps / 1048576.0);
    else if (bps >= 1024ULL) _snwprintf(out, cap, L"%.2f KB/s", (double)bps / 1024.0);
    else _snwprintf(out, cap, L"%llu B/s", (unsigned long long)bps);
    if (cap) out[cap - 1] = 0;
}

static void zm_wcopy(wchar_t *dst, size_t cap, const wchar_t *src) {
    if (!dst || cap == 0) return;
    if (!src) src = L"";
    wcsncpy(dst, src, cap - 1);
    dst[cap - 1] = 0;
}

static void zm_ellipsize_path(const wchar_t *path, wchar_t *out, size_t cap, size_t max_chars) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!path) return;
    size_t n = wcslen(path);
    if (n <= max_chars || max_chars < 8) {
        zm_wcopy(out, cap, path);
        return;
    }
    size_t head = (max_chars - 3) / 2;
    size_t tail = max_chars - 3 - head;
    size_t o = 0;
    for (size_t i = 0; i < head && o + 1 < cap; i++) out[o++] = path[i];
    for (int i = 0; i < 3 && o + 1 < cap; i++) out[o++] = L'.';
    for (size_t i = n - tail; i < n && o + 1 < cap; i++) out[o++] = path[i];
    out[o] = 0;
}

static void zm_open_folder(HWND owner, const wchar_t *dir) {
    if (!dir || !dir[0]) return;
    wchar_t args[1200];
    _snwprintf(args, 1200, L"\"%ls\"", dir);
    args[1199] = 0;
    INT_PTR r = (INT_PTR)ShellExecuteW(owner, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL);
    if (r <= 32) ShellExecuteW(owner, L"open", dir, NULL, NULL, SW_SHOWNORMAL);
}

static void zm_dlg_refresh(Pane *p, HWND hwnd) {
    if (!p || !hwnd) return;
    HWND st = GetDlgItem(hwnd, IDC_ZM_TITLE);
    HWND pb = GetDlgItem(hwnd, IDC_ZM_PROGRESS);
    HWND dt = GetDlgItem(hwnd, IDC_ZM_DETAIL);
    HWND openb = GetDlgItem(hwnd, IDC_ZM_OPEN);
    HWND cancelb = GetDlgItem(hwnd, IDC_ZM_CANCEL);
    wchar_t buf[512];
    if (st) {
        if (p->zmodem_dlg_finished) {
            buf[0] = 0;
            zm_wcopy(buf, 512, p->zmodem_dlg_status[0] ? p->zmodem_dlg_status : L"ZMODEM 传输结束");
        } else if (p->zmodem_dlg_name[0]) {
            _snwprintf(buf, 512, L"ZMODEM %ls：%ls", p->zmodem_dlg_receiving ? L"下载" : L"上传",
                       p->zmodem_dlg_name);
            buf[511] = 0;
        } else {
            buf[0] = 0;
            zm_wcopy(buf, 512, p->zmodem_dlg_status[0] ? p->zmodem_dlg_status : L"ZMODEM 传输");
        }
        SetWindowTextW(st, buf);
    }
    if (pb) {
        if (p->zmodem_dlg_finished) {
            SendMessageW(pb, PBM_SETPOS, p->zmodem_dlg_success ? 1000 : 0, 0);
        } else if (p->zmodem_dlg_total > 0) {
            uint64_t pos = p->zmodem_dlg_done * 1000ULL / p->zmodem_dlg_total;
            if (pos > 1000) pos = 1000;
            SendMessageW(pb, PBM_SETPOS, (WPARAM)pos, 0);
        } else {
            SendMessageW(pb, PBM_SETPOS, 0, 0);
        }
    }
    if (dt) {
        if (p->zmodem_dlg_finished) {
            if (p->zmodem_dlg_success && p->zmodem_dlg_receiving && p->zmodem_dlg_dir[0]) {
                wchar_t shown[128];
                zm_ellipsize_path(p->zmodem_dlg_dir, shown, 128, 46);
                _snwprintf(buf, 512, L"保存位置：%ls", shown);
                buf[511] = 0;
            } else {
                buf[0] = 0;
            }
        } else {
            wchar_t speed[48] = L"";
            if (p->zmodem_dlg_speed > 0) zm_format_speed_w(p->zmodem_dlg_speed, speed, 48);
            if (p->zmodem_dlg_total > 0) {
                wchar_t donebuf[48], totbuf[48];
                zm_format_bytes(p->zmodem_dlg_done, donebuf, 48);
                zm_format_bytes(p->zmodem_dlg_total, totbuf, 48);
                uint64_t pct = p->zmodem_dlg_done * 100ULL / p->zmodem_dlg_total;
                if (pct > 100) pct = 100;
                _snwprintf(buf, 512, L"%ls / %ls  (%llu%%)  %ls", donebuf, totbuf, (unsigned long long)pct, speed);
            } else if (p->zmodem_dlg_done > 0) {
                wchar_t donebuf[48];
                zm_format_bytes(p->zmodem_dlg_done, donebuf, 48);
                _snwprintf(buf, 512, L"已传输 %ls  %ls", donebuf, speed);
            } else {
                _snwprintf(buf, 512, L"正在准备传输...  %ls", speed);
            }
            buf[511] = 0;
        }
        SetWindowTextW(dt, buf);
    }
    if (openb) {
        bool show = p->zmodem_dlg_receiving && p->zmodem_dlg_dir[0] != 0;
        ShowWindow(openb, show ? SW_SHOW : SW_HIDE);
        EnableWindow(openb, show);
    }
    if (cancelb) {
        SetWindowTextW(cancelb, p->zmodem_dlg_finished ? L"关闭" : L"取消");
        EnableWindow(cancelb, TRUE);
    }
}

static LRESULT CALLBACK zmodem_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Pane *p = (Pane *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
            p = (Pane *)cs->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)p);
            HINSTANCE inst = g_app.inst ? g_app.inst : cs->hInstance;
            int pad = zm_scale(14);
            int cw = zm_scale(396);
            HWND st = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, pad,
                                      zm_scale(10), cw, zm_scale(22), hwnd, (HMENU)(INT_PTR)IDC_ZM_TITLE, inst, NULL);
            HWND pb = CreateWindowExW(0, PROGRESS_CLASSW, L"",
                                      WS_CHILD | WS_VISIBLE | PBS_SMOOTH, pad, zm_scale(38), cw, zm_scale(20), hwnd,
                                      (HMENU)(INT_PTR)IDC_ZM_PROGRESS, inst, NULL);
            HWND dt = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, pad,
                                      zm_scale(66), cw, zm_scale(22), hwnd, (HMENU)(INT_PTR)IDC_ZM_DETAIL, inst, NULL);
            HWND autob = CreateWindowExW(0, L"BUTTON", L"传输完成后自动关闭此窗口(C)",
                                         WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP, pad, zm_scale(92), cw,
                                         zm_scale(16), hwnd, (HMENU)(INT_PTR)IDC_ZM_AUTOCLOSE, inst, NULL);
            if (autob) {
                bool zc = g_app.cfg && g_app.cfg->zmodem_close_on_done;
                SendMessageW(autob, BM_SETCHECK, zc ? BST_CHECKED : BST_UNCHECKED, 0);
            }
            HWND openb = CreateWindowExW(0, L"BUTTON", L"打开所在文件夹",
                                         WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP, pad, zm_scale(124),
                                         zm_scale(124), zm_scale(28), hwnd, (HMENU)(INT_PTR)IDC_ZM_OPEN, inst, NULL);
            HWND cancelb = CreateWindowExW(0, L"BUTTON", L"取消",
                                           WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
                                           pad + cw - zm_scale(88), zm_scale(124), zm_scale(88), zm_scale(28), hwnd,
                                           (HMENU)(INT_PTR)IDC_ZM_CANCEL, inst, NULL);
            HWND ctrls[6] = {st, pb, dt, autob, openb, cancelb};
            if (g_app.font) {
                for (int i = 0; i < 6; i++) {
                    if (ctrls[i]) SendMessageW(ctrls[i], WM_SETFONT, (WPARAM)g_app.font, TRUE);
                }
            }
            if (pb) SendMessageW(pb, PBM_SETRANGE32, 0, 1000);
            if (p) zm_dlg_refresh(p, hwnd);
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC dc = (HDC)wp;
            SetBkMode(dc, TRANSPARENT);
            return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == IDC_ZM_AUTOCLOSE && HIWORD(wp) == BN_CLICKED) {
                HWND cb = GetDlgItem(hwnd, IDC_ZM_AUTOCLOSE);
                if (cb && g_app.cfg) {
                    g_app.cfg->zmodem_close_on_done =
                        SendMessageW(cb, BM_GETCHECK, 0, 0) == BST_CHECKED;
                    App_SaveConfig();
                }
                return 0;
            }
            if (id == IDC_ZM_OPEN && p) {
                if (p->zmodem_dlg_dir[0]) zm_open_folder(hwnd, p->zmodem_dlg_dir);
                return 0;
            }
            if (id == IDC_ZM_CANCEL && p) {
                if (p->zmodem_dlg_finished) {
                    DestroyWindow(hwnd);
                } else if (p->session) {
                    session_send(p->session, "\x03", 1);
                    HWND st = GetDlgItem(hwnd, IDC_ZM_TITLE);
                    if (st) SetWindowTextW(st, L"正在取消 ZMODEM 传输...");
                    HWND cb = GetDlgItem(hwnd, IDC_ZM_CANCEL);
                    if (cb) EnableWindow(cb, FALSE);
                }
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (p && p->zmodem_dlg == hwnd) p->zmodem_dlg = NULL;
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool zm_dlg_ensure_class(void) {
    if (g_zm_class_registered) return true;
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = zmodem_dlg_proc;
    wc.hInstance = g_app.inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = ZMODEM_DLG_CLASS;
    if (RegisterClassExW(&wc)) g_zm_class_registered = true;
    else if (GetLastError() == ERROR_CLASS_ALREADY_EXISTS) g_zm_class_registered = true;
    return g_zm_class_registered;
}

void dialogs_zmodem_start(Pane *p, bool receiving, const wchar_t *status, const wchar_t *dir) {
    if (!p) return;
    dialogs_zmodem_close(p);
    p->zmodem_dlg_receiving = receiving;
    p->zmodem_dlg_finished = false;
    p->zmodem_dlg_success = false;
    zm_wcopy(p->zmodem_dlg_status, sizeof p->zmodem_dlg_status / sizeof p->zmodem_dlg_status[0],
             status ? status : (receiving ? L"ZMODEM 下载中..." : L"ZMODEM 上传中..."));
    p->zmodem_dlg_name[0] = 0;
    p->zmodem_dlg_dir[0] = 0;
    if (dir) zm_wcopy(p->zmodem_dlg_dir, sizeof p->zmodem_dlg_dir / sizeof p->zmodem_dlg_dir[0], dir);
    p->zmodem_dlg_done = 0;
    p->zmodem_dlg_total = 0;
    p->zmodem_dlg_speed = 0;
    if (!zm_dlg_ensure_class()) return;

    RECT pr;
    if (!g_app.main || !GetWindowRect(g_app.main, &pr)) {
        pr.left = 0;
        pr.top = 0;
        pr.right = 960;
        pr.bottom = 640;
    }
    int cw = zm_scale(424), ch = zm_scale(166);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    RECT rc = {0, 0, cw, ch};
    AdjustWindowRectEx(&rc, style, FALSE, 0);
    int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
    int x = pr.left + ((pr.right - pr.left) - ww) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - wh) / 2;
    wchar_t title[64];
    zm_wcopy(title, 64, receiving ? L"ZMODEM 下载" : L"ZMODEM 上传");
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, ZMODEM_DLG_CLASS, title, style, x, y, ww, wh, g_app.main, NULL,
                               g_app.inst, p);
    if (!dlg) return;
    p->zmodem_dlg = dlg;
    ShowWindow(dlg, SW_SHOWNOACTIVATE);
    UpdateWindow(dlg);
}

void dialogs_zmodem_update(Pane *p, bool receiving, const wchar_t *name, uint64_t done, uint64_t total,
                           uint64_t speed, const wchar_t *dir) {
    if (!p) return;
    p->zmodem_dlg_receiving = receiving;
    if (name) zm_wcopy(p->zmodem_dlg_name, sizeof p->zmodem_dlg_name / sizeof p->zmodem_dlg_name[0], name);
    p->zmodem_dlg_done = done;
    p->zmodem_dlg_total = total;
    p->zmodem_dlg_speed = speed;
    if (dir && dir[0]) zm_wcopy(p->zmodem_dlg_dir, sizeof p->zmodem_dlg_dir / sizeof p->zmodem_dlg_dir[0], dir);
    if (p->zmodem_dlg) zm_dlg_refresh(p, p->zmodem_dlg);
}

void dialogs_zmodem_done(Pane *p, bool success, const wchar_t *status, const wchar_t *dir) {
    if (!p) return;
    bool had_active = p->zmodem_dlg && !p->zmodem_dlg_finished;
    p->zmodem_dlg_finished = true;
    p->zmodem_dlg_success = success;
    if (status && status[0]) {
        zm_wcopy(p->zmodem_dlg_status, sizeof p->zmodem_dlg_status / sizeof p->zmodem_dlg_status[0], status);
    }
    if (dir && dir[0]) zm_wcopy(p->zmodem_dlg_dir, sizeof p->zmodem_dlg_dir / sizeof p->zmodem_dlg_dir[0], dir);
    if (!p->zmodem_dlg) return;
    if (had_active && g_app.cfg && g_app.cfg->zmodem_close_on_done) {
        dialogs_zmodem_close(p);
        return;
    }
    zm_dlg_refresh(p, p->zmodem_dlg);
}

void dialogs_zmodem_close(Pane *p) {
    if (!p || !p->zmodem_dlg) return;
    HWND h = p->zmodem_dlg;
    p->zmodem_dlg = NULL;
    DestroyWindow(h);
}
