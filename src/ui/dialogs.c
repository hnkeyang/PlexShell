#include "ui/app.h"
#include "core/config.h"
#include "core/keymap.h"
#include "core/logger.h"
#include "core/util.h"
#include "core/x11.h"
#include "core/xsh.h"
#include "ui/resource.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>
#include <ctype.h>
#include <math.h>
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
    if (cur_size < PLEX_FONT_SIZE_MIN) cur_size = PLEX_FONT_SIZE_DEFAULT;
    if (cur_size > PLEX_FONT_SIZE_MAX) cur_size = PLEX_FONT_SIZE_MAX;
    int presets[32];
    int n = plex_font_size_presets(presets, 32);
    int sel = -1;
    for (int i = 0; i < n; i++) {
        wchar_t num[8];
        _snwprintf(num, 8, L"%d", presets[i]);
        num[7] = 0;
        LRESULT idx = SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)num);
        SendMessageW(combo, CB_SETITEMDATA, (WPARAM)idx, (LPARAM)presets[i]);
        if (presets[i] == cur_size) sel = i;
    }
    if (sel >= 0) {
        SendMessageW(combo, CB_SETCURSEL, (WPARAM)sel, 0);
    } else {
        wchar_t cur[16];
        _snwprintf(cur, 16, L"%d", cur_size);
        cur[15] = 0;
        SendMessageW(combo, CB_SETCURSEL, (WPARAM)-1, 0);
        SetWindowTextW(combo, cur);
    }
}

static int read_size_combo(HWND combo) {
    wchar_t buf[32] = L"";
    GetWindowTextW(combo, buf, 31);
    buf[31] = 0;
    wchar_t *end = NULL;
    long v = wcstol(buf, &end, 10);
    bool ok = end != buf;
    if (ok) {
        while (*end == L' ' || *end == L'\t' || *end == L'\r' || *end == L'\n') end++;
        if (*end) ok = false;
    }
    if (!ok || v < PLEX_FONT_SIZE_MIN || v > PLEX_FONT_SIZE_MAX) {
        int sel = (int)SendMessageW(combo, CB_GETCURSEL, 0, 0);
        v = sel >= 0 ? (int)SendMessageW(combo, CB_GETITEMDATA, (WPARAM)sel, 0) : PLEX_FONT_SIZE_DEFAULT;
        if (v < PLEX_FONT_SIZE_MIN || v > PLEX_FONT_SIZE_MAX) v = PLEX_FONT_SIZE_DEFAULT;
    }
    return (int)v;
}

/* ---------------- font chooser popup (toolbar font dropdown) ---------------- */

typedef struct {
    HWND hwnd;
    int x, y;
    bool active;
    char family[64];
    int size;
} FontChooserDlg;

static FontChooserDlg g_font_chooser;

static void font_popup_apply_font(HWND dlg) {
    HWND fh = GetDlgItem(dlg, IDC_FC_FONT);
    wchar_t fam[64] = L"";
    int fi = (int)SendMessageW(fh, CB_GETCURSEL, 0, 0);
    if (fi < 0) return;
    SendMessageW(fh, CB_GETLBTEXT, (WPARAM)fi, (LPARAM)fam);
    fam[63] = 0;
    char *fu = wide_to_utf8(fam);
    if (fu && fu[0] && !str_ieq(App_ActiveFontFamily(), fu)) App_SetFontFamily(fu);
    free(fu);
}

static void font_popup_apply_size(HWND dlg) {
    wchar_t buf[32] = L"";
    GetWindowTextW(GetDlgItem(dlg, IDC_FC_SIZE), buf, 31);
    buf[31] = 0;
    wchar_t *end = NULL;
    long v = wcstol(buf, &end, 10);
    if (end == buf) return;
    while (*end == L' ' || *end == L'\t' || *end == L'\r' || *end == L'\n') end++;
    if (*end) return;
    if (v < PLEX_FONT_SIZE_MIN || v > PLEX_FONT_SIZE_MAX) return;
    if ((int)v != App_ActiveFontSize()) App_SetFontSize((int)v);
}

static INT_PTR CALLBACK font_chooser_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    FontChooserDlg *d = (FontChooserDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
        case WM_INITDIALOG: {
            d = (FontChooserDlg *)lp;
            SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)d);
            d->hwnd = dlg;
            fill_font_combo(dlg, GetDlgItem(dlg, IDC_FC_FONT), d->family);
            HWND size = GetDlgItem(dlg, IDC_FC_SIZE);
            fill_size_combo(size, d->size);
            RECT wr;
            GetWindowRect(dlg, &wr);
            int w = wr.right - wr.left, h = wr.bottom - wr.top;
            int nx = d->x, ny = d->y;
            MONITORINFO mi;
            memset(&mi, 0, sizeof mi);
            mi.cbSize = sizeof mi;
            POINT pt = {d->x, d->y};
            HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
            if (mon && GetMonitorInfoW(mon, &mi)) {
                if (nx + w > mi.rcWork.right) nx = mi.rcWork.right - w;
                if (nx < mi.rcWork.left) nx = mi.rcWork.left;
                if (ny + h > mi.rcWork.bottom) ny = mi.rcWork.bottom - h;
                if (ny < mi.rcWork.top) ny = mi.rcWork.top;
            }
            SetWindowPos(dlg, HWND_TOPMOST, nx, ny, w, h, SWP_NOACTIVATE);
            ShowWindow(dlg, SW_SHOWNORMAL);
            SetForegroundWindow(dlg);
            SetFocus(size);
            HWND edit = GetWindow(size, GW_CHILD);
            if (edit) SendMessageW(edit, EM_SETSEL, 0, -1);
            return FALSE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id == IDC_FC_FONT && code == CBN_SELCHANGE) {
                font_popup_apply_font(dlg);
                return TRUE;
            }
            if (id == IDC_FC_SIZE && (code == CBN_SELCHANGE || code == CBN_EDITCHANGE)) {
                font_popup_apply_size(dlg);
                return TRUE;
            }
            if (id == IDOK || id == IDCANCEL) {
                DestroyWindow(dlg);
                return TRUE;
            }
            break;
        }
        case WM_ACTIVATE:
            if (d) {
                if (LOWORD(wp) == WA_INACTIVE) {
                    if (d->active && d->hwnd) {
                        d->active = false;
                        DestroyWindow(dlg);
                        return TRUE;
                    }
                } else {
                    d->active = true;
                }
            }
            break;
        case WM_CLOSE:
            DestroyWindow(dlg);
            return TRUE;
        case WM_DESTROY:
            if (d) d->hwnd = NULL;
            {
                Pane *ap = App_ActivePane();
                if (ap && ap->hwnd) SetFocus(ap->hwnd);
            }
            return TRUE;
        default:
            break;
    }
    return FALSE;
}

void dialogs_show_font_popup(HWND owner, int screen_x, int screen_y) {
    if (g_font_chooser.hwnd && IsWindow(g_font_chooser.hwnd)) {
        SetForegroundWindow(g_font_chooser.hwnd);
        return;
    }
    memset(&g_font_chooser, 0, sizeof g_font_chooser);
    str_copy(g_font_chooser.family, sizeof g_font_chooser.family, App_ActiveFontFamily());
    int size = App_ActiveFontSize();
    if (size < PLEX_FONT_SIZE_MIN) size = PLEX_FONT_SIZE_DEFAULT;
    if (size > PLEX_FONT_SIZE_MAX) size = PLEX_FONT_SIZE_MAX;
    g_font_chooser.size = size;
    g_font_chooser.x = screen_x;
    g_font_chooser.y = screen_y;
    if (!owner) owner = g_app.main;
    CreateDialogParamW(g_app.inst, MAKEINTRESOURCEW(IDD_FONT_CHOOSER), owner, font_chooser_proc,
                       (LPARAM)&g_font_chooser);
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

#define SESSION_PAGE_COUNT 9
#define SESSION_PAGE_CONN  0
#define SESSION_PAGE_AUTH  1
#define SESSION_PAGE_TERM  2
#define SESSION_PAGE_APPEAR 3
#define SESSION_PAGE_LOG   4
#define SESSION_PAGE_SERIAL 5
#define SESSION_PAGE_SSH_TUNNEL 6
#define SESSION_PAGE_SSH_PROXY 7
#define SESSION_PAGE_LOGIN_SCRIPT 8

#define SESSION_RIGHT_X 120
#define SESSION_RIGHT_Y 8
#define SESSION_RIGHT_W 202
#define SESSION_RIGHT_H 158

typedef struct {
    int index;
    Profile p;
    char password[512];
    char passphrase[512];
    char proxy_pass[512];
    char prefill_folder[128];
    HWND pages[SESSION_PAGE_COUNT];
    int cur_page;
    ForwardRule fwd[PLEX_MAX_FWD_RULES];
    int fwd_count;
    ExpectSendRule expect_send[PLEX_MAX_EXPECT_SEND];
    int expect_send_count;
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

static void session_choose_default_name(char *out, size_t cap, const char *folder) {
    for (int n = 1; n < 10000; n++) {
        char cand[128];
        if (n == 1) snprintf(cand, sizeof cand, "新建会话");
        else snprintf(cand, sizeof cand, "新建会话 %d", n);
        if (config_find_profile_by_name_in_folder(g_app.cfg, cand, folder ? folder : "") < 0) {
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

static void session_update_x11_controls(HWND dlg) {
    BOOL on = session_is_checked(dlg, IDC_X11_FORWARD);
    EnableWindow(session_ctl(dlg, IDC_X11_DISPLAY_RADIO), on);
    EnableWindow(session_ctl(dlg, IDC_X11_DISPLAY), on);
    EnableWindow(session_ctl(dlg, IDC_X11_XMANAGER), FALSE);
}

static void session_update_proxy_controls(HWND dlg) {
    BOOL on = session_is_checked(dlg, IDC_PROXY_ENABLE);
    EnableWindow(session_ctl(dlg, IDC_PROXY_TYPE), on);
    EnableWindow(session_ctl(dlg, IDC_PROXY_HOST), on);
    EnableWindow(session_ctl(dlg, IDC_PROXY_PORT), on);
    EnableWindow(session_ctl(dlg, IDC_PROXY_USER), on);
    EnableWindow(session_ctl(dlg, IDC_PROXY_PASS), on);
}

/* ---------------- TCP/IP forwarding rules (Xshell-style tunnel page) ---------------- */

typedef struct {
    ForwardRule rule;
    bool is_new;
} FwdRuleEditDlg;

static const wchar_t *fwd_type_combo_text(int type) {
    if (type == PLEX_FWD_REMOTE) return L"远程(把本地目标映射到远程)";
    if (type == PLEX_FWD_DYNAMIC) return L"动态(SOCKS5)";
    return L"本地(把远程目标映射到本地)";
}

static const wchar_t *fwd_type_list_text(int type) {
    if (type == PLEX_FWD_REMOTE) return L"远程";
    if (type == PLEX_FWD_DYNAMIC) return L"动态";
    return L"本地";
}

static void fwd_edit_update_controls(HWND dlg) {
    HWND tc = GetDlgItem(dlg, IDC_FR_TYPE);
    int sel = (int)SendMessageW(tc, CB_GETCURSEL, 0, 0);
    BOOL dynamic = sel == PLEX_FWD_DYNAMIC;
    EnableWindow(GetDlgItem(dlg, IDC_FR_HOST), !dynamic);
    EnableWindow(GetDlgItem(dlg, IDC_FR_HOST_LABEL), !dynamic);
    EnableWindow(GetDlgItem(dlg, IDC_FR_TARGETPORT), !dynamic);
    EnableWindow(GetDlgItem(dlg, IDC_FR_TARGETPORT_LABEL), !dynamic);
}

static void fwd_edit_set_text(HWND dlg, int id, const char *text) {
    wchar_t w[512];
    utf8_to_wide_buf(text ? text : "", w, 512);
    SetDlgItemTextW(dlg, id, w);
}

static INT_PTR CALLBACK fwd_rule_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    FwdRuleEditDlg *d = (FwdRuleEditDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
        case WM_INITDIALOG: {
            d = (FwdRuleEditDlg *)lp;
            SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)d);
            center_dialog(dlg);
            HWND tc = GetDlgItem(dlg, IDC_FR_TYPE);
            for (int i = 0; i < 3; i++) {
                SendMessageW(tc, CB_ADDSTRING, 0, (LPARAM)fwd_type_combo_text(i));
            }
            int type = d->rule.type;
            if (type < 0 || type > 2) type = PLEX_FWD_LOCAL;
            SendMessageW(tc, CB_SETCURSEL, (WPARAM)type, 0);
            fwd_edit_set_text(dlg, IDC_FR_SOURCE, d->rule.source);
            fwd_edit_set_text(dlg, IDC_FR_HOST, d->rule.host);
            fwd_edit_set_text(dlg, IDC_FR_DESC, d->rule.description);
            char num[16] = "";
            if (d->rule.port > 0) snprintf(num, sizeof num, "%d", d->rule.port);
            fwd_edit_set_text(dlg, IDC_FR_PORT, num);
            num[0] = 0;
            if (d->rule.target_port > 0) snprintf(num, sizeof num, "%d", d->rule.target_port);
            fwd_edit_set_text(dlg, IDC_FR_TARGETPORT, num);
            CheckDlgButton(dlg, IDC_FR_LOCALONLY, d->rule.local_only ? BST_CHECKED : BST_UNCHECKED);
            fwd_edit_update_controls(dlg);
            SetFocus(GetDlgItem(dlg, IDC_FR_TYPE));
            return FALSE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id == IDC_FR_TYPE && code == CBN_SELCHANGE) {
                int sel = (int)SendMessageW(GetDlgItem(dlg, IDC_FR_TYPE), CB_GETCURSEL, 0, 0);
                if (sel == PLEX_FWD_DYNAMIC) {
                    char pbuf[32] = "";
                    get_utf8_text(dlg, IDC_FR_PORT, pbuf, sizeof pbuf);
                    trim_inplace(pbuf);
                    if (!pbuf[0]) fwd_edit_set_text(dlg, IDC_FR_PORT, "1080");
                }
                fwd_edit_update_controls(dlg);
                return TRUE;
            }
            if (id == IDOK) {
                ForwardRule r;
                memset(&r, 0, sizeof r);
                HWND tc = GetDlgItem(dlg, IDC_FR_TYPE);
                r.type = (int)SendMessageW(tc, CB_GETCURSEL, 0, 0);
                if (r.type < 0 || r.type > 2) r.type = PLEX_FWD_LOCAL;
                char buf[256] = "";
                get_utf8_text(dlg, IDC_FR_SOURCE, buf, sizeof buf);
                trim_inplace(buf);
                str_copy(r.source, sizeof r.source, buf);
                BOOL ok = FALSE;
                unsigned port = GetDlgItemInt(dlg, IDC_FR_PORT, &ok, FALSE);
                if (!ok || port < 1 || port > 65535) {
                    MessageBoxW(dlg, L"侦听端口必须是 1-65535 之间的数字。", L"转移规则", MB_OK | MB_ICONWARNING);
                    SetFocus(GetDlgItem(dlg, IDC_FR_PORT));
                    return TRUE;
                }
                r.port = (int)port;
                r.local_only = IsDlgButtonChecked(dlg, IDC_FR_LOCALONLY) == BST_CHECKED;
                get_utf8_text(dlg, IDC_FR_HOST, buf, sizeof buf);
                trim_inplace(buf);
                str_copy(r.host, sizeof r.host, buf);
                if (r.type != PLEX_FWD_DYNAMIC) {
                    if (!r.host[0]) {
                        MessageBoxW(dlg, L"目标主机不能为空。", L"转移规则", MB_OK | MB_ICONWARNING);
                        SetFocus(GetDlgItem(dlg, IDC_FR_HOST));
                        return TRUE;
                    }
                    BOOL ok2 = FALSE;
                    unsigned p2 = GetDlgItemInt(dlg, IDC_FR_TARGETPORT, &ok2, FALSE);
                    if (!ok2 || p2 < 1 || p2 > 65535) {
                        MessageBoxW(dlg, L"目标端口必须是 1-65535 之间的数字。", L"转移规则",
                                    MB_OK | MB_ICONWARNING);
                        SetFocus(GetDlgItem(dlg, IDC_FR_TARGETPORT));
                        return TRUE;
                    }
                    r.target_port = (int)p2;
                } else {
                    r.host[0] = 0;
                    r.target_port = 0;
                }
                get_utf8_text(dlg, IDC_FR_DESC, buf, sizeof buf);
                trim_inplace(buf);
                str_copy(r.description, sizeof r.description, buf);
                d->rule = r;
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

static bool fwd_edit_dialog(HWND parent, ForwardRule *rule, bool is_new) {
    FwdRuleEditDlg d;
    memset(&d, 0, sizeof d);
    d.rule = *rule;
    d.is_new = is_new;
    INT_PTR r = DialogBoxParamW(g_app.inst, MAKEINTRESOURCEW(IDD_FWD_RULE), parent, fwd_rule_proc, (LPARAM)&d);
    if (r == 1) {
        *rule = d.rule;
        return true;
    }
    return false;
}

static int fwd_list_selected(HWND list) {
    return (int)SendMessageW(list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
}

static void fwd_list_select_row(HWND list, int idx) {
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

static void fwd_list_refresh(SessionDlg *d, HWND list) {
    if (!list) return;
    SendMessageW(list, LVM_DELETEALLITEMS, 0, 0);
    for (int i = 0; i < d->fwd_count; i++) {
        const ForwardRule *r = &d->fwd[i];
        wchar_t w1[16], w2[320], w3[256];
        _snwprintf(w1, 16, L"%d", r->port);
        w1[15] = 0;
        if (r->type == PLEX_FWD_DYNAMIC) {
            wcscpy(w2, L"-");
        } else {
            char tgt[320];
            snprintf(tgt, sizeof tgt, "%s:%d", r->host, r->target_port);
            utf8_to_wide_buf(tgt, w2, 320);
        }
        utf8_to_wide_buf(r->description, w3, 256);
        LVITEMW it;
        memset(&it, 0, sizeof it);
        it.mask = LVIF_TEXT;
        it.iItem = i;
        it.iSubItem = 0;
        it.pszText = (LPWSTR)fwd_type_list_text(r->type);
        SendMessageW(list, LVM_INSERTITEMW, 0, (LPARAM)&it);
        const wchar_t *subs[3] = {w1, w2, w3};
        for (int c = 0; c < 3; c++) {
            LVITEMW sub;
            memset(&sub, 0, sizeof sub);
            sub.iItem = i;
            sub.iSubItem = c + 1;
            sub.pszText = (LPWSTR)subs[c];
            SendMessageW(list, LVM_SETITEMTEXTW, (WPARAM)i, (LPARAM)&sub);
        }
    }
}

static void fwd_update_buttons(HWND dlg) {
    SessionDlg *d = (SessionDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    HWND list = session_ctl(dlg, IDC_FWD_LIST);
    int sel = list ? fwd_list_selected(list) : -1;
    EnableWindow(session_ctl(dlg, IDC_FWD_EDIT), sel >= 0);
    EnableWindow(session_ctl(dlg, IDC_FWD_DEL), sel >= 0);
}

/* ---------------- logon script rules (Expect/Send) ---------------- */

typedef struct {
    ExpectSendRule rule;
    bool is_new;
} ExpectRuleEditDlg;

static void expect_rule_set_text(HWND dlg, int id, const char *text) {
    wchar_t w[512];
    utf8_to_wide_buf(text ? text : "", w, 512);
    SetDlgItemTextW(dlg, id, w);
}

static INT_PTR CALLBACK expect_rule_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    ExpectRuleEditDlg *d = (ExpectRuleEditDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
        case WM_INITDIALOG:
            d = (ExpectRuleEditDlg *)lp;
            SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)d);
            center_dialog(dlg);
            SetWindowTextW(dlg, d->is_new ? L"添加等待并发送规则" : L"编辑等待并发送规则");
            expect_rule_set_text(dlg, IDC_ER_EXPECT, d->rule.expect);
            expect_rule_set_text(dlg, IDC_ER_SEND, d->rule.send);
            {
                HWND e = GetDlgItem(dlg, IDC_ER_EXPECT);
                SendMessageW(e, EM_SETSEL, 0, -1);
                SetFocus(e);
            }
            return FALSE;
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id == IDOK) {
                char buf[1024] = "";
                get_utf8_text(dlg, IDC_ER_EXPECT, buf, sizeof buf);
                trim_inplace(buf);
                if (!buf[0]) {
                    MessageBoxW(dlg, L"等待文本不能为空。", L"等待并发送规则", MB_OK | MB_ICONWARNING);
                    SetFocus(GetDlgItem(dlg, IDC_ER_EXPECT));
                    return TRUE;
                }
                if (strlen(buf) >= PLEX_EXPECT_LEN) {
                    MessageBoxW(dlg, L"等待文本过长（最多 127 字节）。", L"等待并发送规则", MB_OK | MB_ICONWARNING);
                    SetFocus(GetDlgItem(dlg, IDC_ER_EXPECT));
                    return TRUE;
                }
                str_copy(d->rule.expect, sizeof d->rule.expect, buf);
                get_utf8_text(dlg, IDC_ER_SEND, buf, sizeof buf);
                trim_inplace(buf);
                if (!buf[0]) {
                    MessageBoxW(dlg, L"发送文本不能为空。", L"等待并发送规则", MB_OK | MB_ICONWARNING);
                    SetFocus(GetDlgItem(dlg, IDC_ER_SEND));
                    return TRUE;
                }
                if (strlen(buf) >= PLEX_SEND_LEN) {
                    MessageBoxW(dlg, L"发送文本过长（最多 255 字节）。", L"等待并发送规则", MB_OK | MB_ICONWARNING);
                    SetFocus(GetDlgItem(dlg, IDC_ER_SEND));
                    return TRUE;
                }
                str_copy(d->rule.send, sizeof d->rule.send, buf);
                EndDialog(dlg, 1);
                return TRUE;
            }
            if (id == IDCANCEL) {
                EndDialog(dlg, 0);
                return TRUE;
            }
            (void)code;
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

static bool expect_rule_dialog(HWND parent, ExpectSendRule *rule, bool is_new) {
    ExpectRuleEditDlg d;
    memset(&d, 0, sizeof d);
    d.rule = *rule;
    d.is_new = is_new;
    INT_PTR r = DialogBoxParamW(g_app.inst, MAKEINTRESOURCEW(IDD_EXPECT_RULE), parent, expect_rule_proc, (LPARAM)&d);
    if (r == 1) {
        *rule = d.rule;
        return true;
    }
    return false;
}

static int es_list_selected(HWND list) {
    return (int)SendMessageW(list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
}

static void es_list_select_row(HWND list, int idx) {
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

static void es_list_refresh(SessionDlg *d, HWND list) {
    if (!list) return;
    SendMessageW(list, LVM_DELETEALLITEMS, 0, 0);
    for (int i = 0; i < d->expect_send_count; i++) {
        const ExpectSendRule *r = &d->expect_send[i];
        wchar_t w1[512], w2[512];
        utf8_to_wide_buf(r->expect, w1, 512);
        utf8_to_wide_buf(r->send, w2, 512);
        LVITEMW it;
        memset(&it, 0, sizeof it);
        it.mask = LVIF_TEXT;
        it.iItem = i;
        it.iSubItem = 0;
        it.pszText = (LPWSTR)w1;
        SendMessageW(list, LVM_INSERTITEMW, 0, (LPARAM)&it);
        LVITEMW sub;
        memset(&sub, 0, sizeof sub);
        sub.iItem = i;
        sub.iSubItem = 1;
        sub.pszText = (LPWSTR)w2;
        SendMessageW(list, LVM_SETITEMTEXTW, (WPARAM)i, (LPARAM)&sub);
    }
}

static void es_update_buttons(HWND dlg) {
    SessionDlg *d = (SessionDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    HWND list = session_ctl(dlg, IDC_ES_LIST);
    int sel = list ? es_list_selected(list) : -1;
    int count = d ? d->expect_send_count : 0;
    EnableWindow(session_ctl(dlg, IDC_ES_EDIT), sel >= 0);
    EnableWindow(session_ctl(dlg, IDC_ES_DEL), sel >= 0);
    EnableWindow(session_ctl(dlg, IDC_ES_UP), sel > 0);
    EnableWindow(session_ctl(dlg, IDC_ES_DOWN), sel >= 0 && sel < count - 1);
}

static void session_update_script_controls(HWND dlg) {
    BOOL on = session_is_checked(dlg, IDC_ES_RUNSCRIPT);
    EnableWindow(session_ctl(dlg, IDC_ES_SCRIPT), on);
    EnableWindow(session_ctl(dlg, IDC_ES_BROWSE), on);
}

static int serial_enum_available(wchar_t ports[][32], int max) {
    int n = 0;
    HKEY key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return 0;
    }
    for (DWORD i = 0; i < 128 && n < max; i++) {
        wchar_t vname[64];
        DWORD vnlen = 64;
        wchar_t data[32];
        DWORD dlen = sizeof data;
        DWORD type = 0;
        LONG r = RegEnumValueW(key, i, vname, &vnlen, NULL, &type, (LPBYTE)data, &dlen);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS || type != REG_SZ || dlen < sizeof(wchar_t)) continue;
        data[31] = 0;
        bool dup = false;
        for (int k = 0; k < n; k++) {
            if (_wcsicmp(ports[k], data) == 0) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            wcsncpy(ports[n], data, 31);
            ports[n][31] = 0;
            n++;
        }
    }
    RegCloseKey(key);
    return n;
}

static void session_update_proto_controls(HWND dlg) {
    int sel = (int)SendMessageW(session_ctl(dlg, IDC_PROTO), CB_GETCURSEL, 0, 0);
    BOOL ser = sel == 2;
    EnableWindow(session_ctl(dlg, IDC_HOST), !ser);
    EnableWindow(session_ctl(dlg, IDC_PORT), !ser);
    EnableWindow(session_ctl(dlg, IDC_PORT_SPIN), !ser);
    EnableWindow(session_ctl(dlg, IDC_USER), !ser);
    EnableWindow(session_ctl(dlg, IDC_AUTH), !ser);
    if (ser) {
        EnableWindow(session_ctl(dlg, IDC_PASSWORD), FALSE);
        EnableWindow(session_ctl(dlg, IDC_REMEMBER), FALSE);
        EnableWindow(session_ctl(dlg, IDC_KEYFILE), FALSE);
        EnableWindow(session_ctl(dlg, IDC_BROWSE_KEY), FALSE);
        EnableWindow(session_ctl(dlg, IDC_PASSPHRASE), FALSE);
        EnableWindow(session_ctl(dlg, IDC_REMEMBER_PASS), FALSE);
    } else {
        int am = (int)SendMessageW(session_ctl(dlg, IDC_AUTH), CB_GETCURSEL, 0, 0);
        if (am < 0 || am > 2) am = 0;
        session_update_auth_controls(dlg, am);
    }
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
                IDD_PAGE_CONN, IDD_PAGE_AUTH, IDD_PAGE_TERM, IDD_PAGE_APPEAR, IDD_PAGE_LOG, IDD_PAGE_SERIAL,
                IDD_PAGE_SSH_TUNNEL, IDD_PAGE_SSH_PROXY, IDD_PAGE_LOGIN_SCRIPT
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
                session_choose_default_name(d->p.name, sizeof d->p.name, d->prefill_folder);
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

            bool osc_detect = d->p.cmd_detect_mode == PLEX_CMD_DETECT_OSC133;
            session_set_checked(dlg, IDC_SESS_CMDMODE_PROMPT, !osc_detect);
            session_set_checked(dlg, IDC_SESS_CMDMODE_OSC, osc_detect);

            HWND proto = session_ctl(dlg, IDC_PROTO);
            SendMessageW(proto, CB_ADDSTRING, 0, (LPARAM)L"SSH");
            SendMessageW(proto, CB_ADDSTRING, 0, (LPARAM)L"Telnet");
            SendMessageW(proto, CB_ADDSTRING, 0, (LPARAM)L"串口 (Serial)");
            int psel = d->p.protocol == PLEX_PROTO_TELNET ? 1 : (d->p.protocol == PLEX_PROTO_SERIAL ? 2 : 0);
            SendMessageW(proto, CB_SETCURSEL, (WPARAM)psel, 0);

            {
                HWND cbPort = session_ctl(dlg, IDC_SERIAL_PORT);
                wchar_t avail[64][32];
                int navail = serial_enum_available(avail, 64);
                for (int i = 0; i < navail; i++) {
                    SendMessageW(cbPort, CB_ADDSTRING, 0, (LPARAM)avail[i]);
                }
                wchar_t wport[128];
                utf8_to_wide_buf(d->p.serial_port[0] ? d->p.serial_port : (navail > 0 ? "" : "COM1"), wport, 128);
                SetWindowTextW(cbPort, wport);

                HWND cbBaud = session_ctl(dlg, IDC_SERIAL_BAUD);
                static const int bauds[] = {110, 300, 600, 1200, 2400, 4800, 9600, 14400, 19200, 38400, 56000,
                                            57600, 115200, 128000, 256000};
                for (int i = 0; i < (int)(sizeof bauds / sizeof bauds[0]); i++) {
                    wchar_t bbuf[16];
                    _snwprintf(bbuf, 16, L"%d", bauds[i]);
                    bbuf[15] = 0;
                    SendMessageW(cbBaud, CB_ADDSTRING, 0, (LPARAM)bbuf);
                }
                {
                    wchar_t bbuf[16];
                    _snwprintf(bbuf, 16, L"%d", d->p.serial_baud > 0 ? d->p.serial_baud : 9600);
                    bbuf[15] = 0;
                    SetWindowTextW(cbBaud, bbuf);
                }

                HWND cbData = session_ctl(dlg, IDC_SERIAL_DATA);
                for (int i = 5; i <= 8; i++) {
                    wchar_t dbuf[8];
                    _snwprintf(dbuf, 8, L"%d", i);
                    dbuf[7] = 0;
                    SendMessageW(cbData, CB_ADDSTRING, 0, (LPARAM)dbuf);
                }
                int di = (d->p.serial_data_bits >= 5 && d->p.serial_data_bits <= 8) ? d->p.serial_data_bits - 5 : 3;
                SendMessageW(cbData, CB_SETCURSEL, (WPARAM)di, 0);

                HWND cbStop = session_ctl(dlg, IDC_SERIAL_STOP);
                SendMessageW(cbStop, CB_ADDSTRING, 0, (LPARAM)L"1");
                SendMessageW(cbStop, CB_ADDSTRING, 0, (LPARAM)L"1.5");
                SendMessageW(cbStop, CB_ADDSTRING, 0, (LPARAM)L"2");
                int si = (d->p.serial_stop_bits >= 0 && d->p.serial_stop_bits <= 2) ? d->p.serial_stop_bits : 0;
                SendMessageW(cbStop, CB_SETCURSEL, (WPARAM)si, 0);

                HWND cbParity = session_ctl(dlg, IDC_SERIAL_PARITY);
                SendMessageW(cbParity, CB_ADDSTRING, 0, (LPARAM)L"无 (None)");
                SendMessageW(cbParity, CB_ADDSTRING, 0, (LPARAM)L"奇校验 (Odd)");
                SendMessageW(cbParity, CB_ADDSTRING, 0, (LPARAM)L"偶校验 (Even)");
                SendMessageW(cbParity, CB_ADDSTRING, 0, (LPARAM)L"标记 (Mark)");
                SendMessageW(cbParity, CB_ADDSTRING, 0, (LPARAM)L"空格 (Space)");
                int pai = (d->p.serial_parity >= 0 && d->p.serial_parity <= 4) ? d->p.serial_parity : 0;
                SendMessageW(cbParity, CB_SETCURSEL, (WPARAM)pai, 0);

                HWND cbFlow = session_ctl(dlg, IDC_SERIAL_FLOW);
                SendMessageW(cbFlow, CB_ADDSTRING, 0, (LPARAM)L"无 (None)");
                SendMessageW(cbFlow, CB_ADDSTRING, 0, (LPARAM)L"RTS/CTS");
                SendMessageW(cbFlow, CB_ADDSTRING, 0, (LPARAM)L"XON/XOFF");
                int fi = (d->p.serial_flow >= 0 && d->p.serial_flow <= 2) ? d->p.serial_flow : 0;
                SendMessageW(cbFlow, CB_SETCURSEL, (WPARAM)fi, 0);
            }

            session_set_text(dlg, IDC_USER, d->p.username);
            HWND auth = session_ctl(dlg, IDC_AUTH);
            SendMessageW(auth, CB_ADDSTRING, 0, (LPARAM)L"密码");
            SendMessageW(auth, CB_ADDSTRING, 0, (LPARAM)L"公钥");
            SendMessageW(auth, CB_ADDSTRING, 0, (LPARAM)L"键盘交互");
            int am = d->p.auth_method;
            if (am < 0 || am > 2) am = 0;
            SendMessageW(auth, CB_SETCURSEL, (WPARAM)am, 0);

            session_set_text(dlg, IDC_PASSWORD, d->password);
            session_set_checked(dlg, IDC_REMEMBER, d->index < 0 ? true : d->p.remember_password);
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

            session_set_checked(dlg, IDC_X11_FORWARD, d->p.forward_x11);
            session_set_text(dlg, IDC_X11_DISPLAY,
                             d->p.x11_display[0] ? d->p.x11_display : PLEX_X11_DISPLAY_DEFAULT);
            session_set_checked(dlg, IDC_X11_DISPLAY_RADIO, true);
            session_update_x11_controls(dlg);

            {
                HWND pt = session_ctl(dlg, IDC_PROXY_TYPE);
                SendMessageW(pt, CB_ADDSTRING, 0, (LPARAM)L"SOCKS5");
                SendMessageW(pt, CB_ADDSTRING, 0, (LPARAM)L"SOCKS4");
                SendMessageW(pt, CB_ADDSTRING, 0, (LPARAM)L"SOCKS4A");
                SendMessageW(pt, CB_ADDSTRING, 0, (LPARAM)L"HTTP 1.1");
                int pty = d->p.proxy_type;
                if (pty < PLEX_PROXY_SOCKS5 || pty > PLEX_PROXY_HTTP) pty = PLEX_PROXY_SOCKS5;
                SendMessageW(pt, CB_SETCURSEL, (WPARAM)pty, 0);
                session_set_checked(dlg, IDC_PROXY_ENABLE, d->p.proxy_enabled);
                session_set_text(dlg, IDC_PROXY_HOST, d->p.proxy_host);
                snprintf(num, sizeof num, "%d", d->p.proxy_port > 0 ? d->p.proxy_port : 1080);
                session_set_text(dlg, IDC_PROXY_PORT, num);
                session_set_text(dlg, IDC_PROXY_USER, d->p.proxy_user);
                session_set_text(dlg, IDC_PROXY_PASS, d->proxy_pass);
                session_update_proxy_controls(dlg);
            }

            d->fwd_count = d->p.fwd_count;
            if (d->fwd_count < 0) d->fwd_count = 0;
            if (d->fwd_count > PLEX_MAX_FWD_RULES) d->fwd_count = PLEX_MAX_FWD_RULES;
            memcpy(d->fwd, d->p.fwd_rules, (size_t)d->fwd_count * sizeof(ForwardRule));
            {
                HWND fwdlist = session_ctl(dlg, IDC_FWD_LIST);
                if (fwdlist) {
                    SendMessageW(fwdlist, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, (LPARAM)LVS_EX_FULLROWSELECT);
                    RECT lr;
                    GetClientRect(fwdlist, &lr);
                    int w = lr.right - lr.left;
                    if (w < 100) w = 240;
                    int cw[4];
                    cw[0] = MulDiv(w, 17, 100);
                    cw[1] = MulDiv(w, 21, 100);
                    cw[2] = MulDiv(w, 35, 100);
                    cw[3] = w - cw[0] - cw[1] - cw[2] - 4;
                    if (cw[3] < 20) cw[3] = 20;
                    static const wchar_t *fcols[4] = {L"类型", L"侦听端口", L"目标", L"说明"};
                    for (int i = 0; i < 4; i++) {
                        LVCOLUMNW col;
                        memset(&col, 0, sizeof col);
                        col.mask = LVCF_TEXT | LVCF_WIDTH;
                        col.pszText = (LPWSTR)fcols[i];
                        col.cx = cw[i];
                        SendMessageW(fwdlist, LVM_INSERTCOLUMNW, (WPARAM)i, (LPARAM)&col);
                    }
                    fwd_list_refresh(d, fwdlist);
                }
            }
            fwd_update_buttons(dlg);

            d->expect_send_count = d->p.expect_send_count;
            if (d->expect_send_count < 0) d->expect_send_count = 0;
            if (d->expect_send_count > PLEX_MAX_EXPECT_SEND) d->expect_send_count = PLEX_MAX_EXPECT_SEND;
            memcpy(d->expect_send, d->p.expect_send, (size_t)d->expect_send_count * sizeof(ExpectSendRule));
            {
                HWND eslist = session_ctl(dlg, IDC_ES_LIST);
                if (eslist) {
                    SendMessageW(eslist, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, (LPARAM)LVS_EX_FULLROWSELECT);
                    RECT lr;
                    GetClientRect(eslist, &lr);
                    int w = lr.right - lr.left;
                    if (w < 80) w = 180;
                    int cw0 = MulDiv(w, 42, 100);
                    int cw1 = w - cw0 - 4;
                    if (cw1 < 40) cw1 = 40;
                    static const wchar_t *ecols[2] = {L"Expect", L"Send"};
                    int cws[2] = {cw0, cw1};
                    for (int i = 0; i < 2; i++) {
                        LVCOLUMNW col;
                        memset(&col, 0, sizeof col);
                        col.mask = LVCF_TEXT | LVCF_WIDTH;
                        col.pszText = (LPWSTR)ecols[i];
                        col.cx = cws[i];
                        SendMessageW(eslist, LVM_INSERTCOLUMNW, (WPARAM)i, (LPARAM)&col);
                    }
                    es_list_refresh(d, eslist);
                }
            }
            session_set_checked(dlg, IDC_ES_ENABLE, d->p.use_expect_send);
            session_set_checked(dlg, IDC_ES_RUNSCRIPT, d->p.use_init_script);
            session_set_text(dlg, IDC_ES_SCRIPT, d->p.script_path);
            session_update_script_controls(dlg);
            es_update_buttons(dlg);

            session_update_auth_controls(dlg, am);
            session_update_proto_controls(dlg);

            fill_scheme_combo(session_ctl(dlg, IDC_SESS_SCHEME),
                              d->p.color_scheme[0] ? d->p.color_scheme : "classic");
            fill_font_combo(dlg, session_ctl(dlg, IDC_SESS_FONT), d->p.font_family);
            fill_size_combo(session_ctl(dlg, IDC_SESS_SIZE), d->p.font_size > 0 ? d->p.font_size : 9);
            fill_cursor_combo(session_ctl(dlg, IDC_SESS_CURSOR), d->p.cursor_style);

            HWND tree = GetDlgItem(dlg, IDC_CAT_TREE);
            HTREEITEM hConn = session_tree_add(tree, NULL, L"连接", SESSION_PAGE_CONN);
            HTREEITEM hAuth = session_tree_add(tree, hConn, L"用户身份验证", SESSION_PAGE_AUTH);
            session_tree_add(tree, hAuth, L"登录脚本", SESSION_PAGE_LOGIN_SCRIPT);
            session_tree_add(tree, hConn, L"串口", SESSION_PAGE_SERIAL);
            HTREEITEM hSsh = session_tree_add(tree, hConn, L"SSH", SESSION_PAGE_SSH_TUNNEL);
            session_tree_add(tree, hSsh, L"隧道", SESSION_PAGE_SSH_TUNNEL);
            session_tree_add(tree, hSsh, L"代理", SESSION_PAGE_SSH_PROXY);
            session_tree_add(tree, NULL, L"终端", SESSION_PAGE_TERM);
            session_tree_add(tree, NULL, L"外观", SESSION_PAGE_APPEAR);
            session_tree_add(tree, NULL, L"日志记录", SESSION_PAGE_LOG);
            SendMessageW(tree, TVM_EXPAND, TVE_EXPAND, (LPARAM)hConn);
            SendMessageW(tree, TVM_EXPAND, TVE_EXPAND, (LPARAM)hSsh);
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
            if (nm->idFrom == IDC_FWD_LIST) {
                if (nm->code == NM_DBLCLK) {
                    SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDC_FWD_EDIT, BN_CLICKED), 0);
                    return TRUE;
                }
                if (nm->code == LVN_ITEMCHANGED) fwd_update_buttons(dlg);
            }
            if (nm->idFrom == IDC_ES_LIST) {
                if (nm->code == NM_DBLCLK) {
                    SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDC_ES_EDIT, BN_CLICKED), 0);
                    return TRUE;
                }
                if (nm->code == LVN_ITEMCHANGED) es_update_buttons(dlg);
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
            if (id == IDC_SESS_SIZE && code == CBN_EDITCHANGE) {
                session_preview_appearance(dlg);
                return TRUE;
            }
            if (id == IDC_AUTH && code == CBN_SELCHANGE) {
                int sel = (int)SendMessageW(session_ctl(dlg, IDC_AUTH), CB_GETCURSEL, 0, 0);
                session_update_auth_controls(dlg, sel);
                return TRUE;
            }
            if (id == IDC_PROTO && code == CBN_SELCHANGE) {
                session_update_proto_controls(dlg);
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
            if (id == IDC_X11_FORWARD && code == BN_CLICKED) {
                if (session_is_checked(dlg, IDC_X11_FORWARD)) {
                    char disp[128] = "";
                    session_get_text(dlg, IDC_X11_DISPLAY, disp, sizeof disp);
                    trim_inplace(disp);
                    if (!disp[0]) session_set_text(dlg, IDC_X11_DISPLAY, PLEX_X11_DISPLAY_DEFAULT);
                }
                session_update_x11_controls(dlg);
                return TRUE;
            }
            if (id == IDC_X11_DISPLAY_RADIO && code == BN_CLICKED) {
                session_update_x11_controls(dlg);
                return TRUE;
            }
            if (id == IDC_PROXY_ENABLE && code == BN_CLICKED) {
                session_update_proxy_controls(dlg);
                return TRUE;
            }
            if (id == IDC_PROXY_TYPE && code == CBN_SELCHANGE) {
                int sel = (int)SendMessageW(session_ctl(dlg, IDC_PROXY_TYPE), CB_GETCURSEL, 0, 0);
                char pbuf[32] = "";
                session_get_text(dlg, IDC_PROXY_PORT, pbuf, sizeof pbuf);
                trim_inplace(pbuf);
                if (!pbuf[0]) session_set_text(dlg, IDC_PROXY_PORT, sel == PLEX_PROXY_HTTP ? "8080" : "1080");
                return TRUE;
            }
            if (id == IDC_ES_RUNSCRIPT && code == BN_CLICKED) {
                session_update_script_controls(dlg);
                return TRUE;
            }
            if (id == IDC_ES_BROWSE && code == BN_CLICKED) {
                wchar_t path[MAX_PATH];
                HWND h = session_ctl(dlg, IDC_ES_SCRIPT);
                path[0] = 0;
                if (h) GetWindowTextW(h, path, MAX_PATH);
                if (dialogs_browse_script(dlg, path, MAX_PATH) && h) SetWindowTextW(h, path);
                return TRUE;
            }
            if (id == IDC_ES_ADD && code == BN_CLICKED) {
                if (d->expect_send_count >= PLEX_MAX_EXPECT_SEND) {
                    MessageBoxW(dlg, L"等待并发送规则数量已达上限 (32)。", L"登录脚本", MB_OK | MB_ICONINFORMATION);
                    return TRUE;
                }
                ExpectSendRule r;
                memset(&r, 0, sizeof r);
                if (expect_rule_dialog(dlg, &r, true)) {
                    d->expect_send[d->expect_send_count++] = r;
                    HWND list = session_ctl(dlg, IDC_ES_LIST);
                    es_list_refresh(d, list);
                    es_list_select_row(list, d->expect_send_count - 1);
                    es_update_buttons(dlg);
                    if (list) SetFocus(list);
                }
                return TRUE;
            }
            if (id == IDC_ES_EDIT && code == BN_CLICKED) {
                HWND list = session_ctl(dlg, IDC_ES_LIST);
                int sel = list ? es_list_selected(list) : -1;
                if (sel < 0 || sel >= d->expect_send_count) return TRUE;
                ExpectSendRule r = d->expect_send[sel];
                if (expect_rule_dialog(dlg, &r, false)) {
                    d->expect_send[sel] = r;
                    es_list_refresh(d, list);
                    es_list_select_row(list, sel);
                    es_update_buttons(dlg);
                }
                return TRUE;
            }
            if (id == IDC_ES_DEL && code == BN_CLICKED) {
                HWND list = session_ctl(dlg, IDC_ES_LIST);
                int sel = list ? es_list_selected(list) : -1;
                if (sel < 0 || sel >= d->expect_send_count) return TRUE;
                if (sel < d->expect_send_count - 1) {
                    memmove(&d->expect_send[sel], &d->expect_send[sel + 1],
                            (size_t)(d->expect_send_count - sel - 1) * sizeof(ExpectSendRule));
                }
                d->expect_send_count--;
                memset(&d->expect_send[d->expect_send_count], 0, sizeof(ExpectSendRule));
                es_list_refresh(d, list);
                if (d->expect_send_count > 0) {
                    es_list_select_row(list, sel < d->expect_send_count ? sel : d->expect_send_count - 1);
                }
                es_update_buttons(dlg);
                return TRUE;
            }
            if (id == IDC_ES_UP && code == BN_CLICKED) {
                HWND list = session_ctl(dlg, IDC_ES_LIST);
                int sel = list ? es_list_selected(list) : -1;
                if (sel <= 0 || sel >= d->expect_send_count) return TRUE;
                ExpectSendRule tmp = d->expect_send[sel - 1];
                d->expect_send[sel - 1] = d->expect_send[sel];
                d->expect_send[sel] = tmp;
                es_list_refresh(d, list);
                es_list_select_row(list, sel - 1);
                es_update_buttons(dlg);
                return TRUE;
            }
            if (id == IDC_ES_DOWN && code == BN_CLICKED) {
                HWND list = session_ctl(dlg, IDC_ES_LIST);
                int sel = list ? es_list_selected(list) : -1;
                if (sel < 0 || sel >= d->expect_send_count - 1) return TRUE;
                ExpectSendRule tmp = d->expect_send[sel + 1];
                d->expect_send[sel + 1] = d->expect_send[sel];
                d->expect_send[sel] = tmp;
                es_list_refresh(d, list);
                es_list_select_row(list, sel + 1);
                es_update_buttons(dlg);
                return TRUE;
            }
            if (id == IDC_FWD_ADD && code == BN_CLICKED) {
                if (d->fwd_count >= PLEX_MAX_FWD_RULES) {
                    MessageBoxW(dlg, L"转移规则数量已达上限 (32)。", L"TCP/IP转移", MB_OK | MB_ICONINFORMATION);
                    return TRUE;
                }
                ForwardRule r;
                memset(&r, 0, sizeof r);
                r.type = PLEX_FWD_LOCAL;
                r.port = 1080;
                str_copy(r.source, sizeof r.source, "localhost");
                str_copy(r.host, sizeof r.host, "localhost");
                if (fwd_edit_dialog(dlg, &r, true)) {
                    d->fwd[d->fwd_count++] = r;
                    HWND list = session_ctl(dlg, IDC_FWD_LIST);
                    fwd_list_refresh(d, list);
                    fwd_list_select_row(list, d->fwd_count - 1);
                    fwd_update_buttons(dlg);
                    if (list) SetFocus(list);
                }
                return TRUE;
            }
            if (id == IDC_FWD_EDIT && code == BN_CLICKED) {
                HWND list = session_ctl(dlg, IDC_FWD_LIST);
                int sel = list ? fwd_list_selected(list) : -1;
                if (sel < 0 || sel >= d->fwd_count) return TRUE;
                ForwardRule r = d->fwd[sel];
                if (fwd_edit_dialog(dlg, &r, false)) {
                    d->fwd[sel] = r;
                    fwd_list_refresh(d, list);
                    fwd_list_select_row(list, sel);
                    fwd_update_buttons(dlg);
                }
                return TRUE;
            }
            if (id == IDC_FWD_DEL && code == BN_CLICKED) {
                HWND list = session_ctl(dlg, IDC_FWD_LIST);
                int sel = list ? fwd_list_selected(list) : -1;
                if (sel < 0 || sel >= d->fwd_count) return TRUE;
                if (sel < d->fwd_count - 1) {
                    memmove(&d->fwd[sel], &d->fwd[sel + 1], (size_t)(d->fwd_count - sel - 1) * sizeof(ForwardRule));
                }
                d->fwd_count--;
                memset(&d->fwd[d->fwd_count], 0, sizeof(ForwardRule));
                fwd_list_refresh(d, list);
                if (d->fwd_count > 0) fwd_list_select_row(list, sel < d->fwd_count ? sel : d->fwd_count - 1);
                fwd_update_buttons(dlg);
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
                if (d->index < 0) {
                    str_copy(np.folder, sizeof np.folder, d->prefill_folder);
                    trim_inplace(np.folder);
                }
                xsh_normalize_folder(np.folder, sizeof np.folder);
                BOOL ok = FALSE;
                unsigned port = GetDlgItemInt(d->pages[SESSION_PAGE_CONN], IDC_PORT, &ok, FALSE);
                np.port = ok ? (int)port : 0;
                int pi = (int)SendMessageW(session_ctl(dlg, IDC_PROTO), CB_GETCURSEL, 0, 0);
                np.protocol = (pi == 1) ? PLEX_PROTO_TELNET : (pi == 2 ? PLEX_PROTO_SERIAL : PLEX_PROTO_SSH);
                if (np.protocol == PLEX_PROTO_SERIAL) {
                    session_get_text(dlg, IDC_SERIAL_PORT, np.serial_port, sizeof np.serial_port);
                    trim_inplace(np.serial_port);
                    char btxt[32] = "";
                    session_get_text(dlg, IDC_SERIAL_BAUD, btxt, sizeof btxt);
                    trim_inplace(btxt);
                    int bv = atoi(btxt);
                    if (bv < 50) bv = 9600;
                    if (bv > 4000000) bv = 115200;
                    np.serial_baud = bv;
                    int di = (int)SendMessageW(session_ctl(dlg, IDC_SERIAL_DATA), CB_GETCURSEL, 0, 0);
                    np.serial_data_bits = (di >= 0 && di <= 3) ? 5 + di : 8;
                    int si = (int)SendMessageW(session_ctl(dlg, IDC_SERIAL_STOP), CB_GETCURSEL, 0, 0);
                    np.serial_stop_bits = (si >= 0 && si <= 2) ? si : 0;
                    int pai = (int)SendMessageW(session_ctl(dlg, IDC_SERIAL_PARITY), CB_GETCURSEL, 0, 0);
                    np.serial_parity = (pai >= 0 && pai <= 4) ? pai : 0;
                    int fi = (int)SendMessageW(session_ctl(dlg, IDC_SERIAL_FLOW), CB_GETCURSEL, 0, 0);
                    np.serial_flow = (fi >= 0 && fi <= 2) ? fi : 0;
                }
                BOOL okc = FALSE, okr = FALSE;
                unsigned cols = GetDlgItemInt(d->pages[SESSION_PAGE_TERM], IDC_COLS, &okc, FALSE);
                unsigned rows = GetDlgItemInt(d->pages[SESSION_PAGE_TERM], IDC_ROWS, &okr, FALSE);
                np.cols = okc ? (int)cols : 0;
                np.rows = okr ? (int)rows : 0;
                np.cmd_detect_mode =
                    session_is_checked(dlg, IDC_SESS_CMDMODE_OSC) ? PLEX_CMD_DETECT_OSC133 : PLEX_CMD_DETECT_PROMPT;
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

                np.forward_x11 = session_is_checked(dlg, IDC_X11_FORWARD) != 0;
                session_get_text(dlg, IDC_X11_DISPLAY, np.x11_display, sizeof np.x11_display);
                trim_inplace(np.x11_display);
                if (!np.x11_display[0]) str_copy(np.x11_display, sizeof np.x11_display, PLEX_X11_DISPLAY_DEFAULT);

                np.fwd_count = d->fwd_count;
                if (np.fwd_count < 0) np.fwd_count = 0;
                if (np.fwd_count > PLEX_MAX_FWD_RULES) np.fwd_count = PLEX_MAX_FWD_RULES;
                memcpy(np.fwd_rules, d->fwd, (size_t)np.fwd_count * sizeof(ForwardRule));
                if (np.fwd_count < PLEX_MAX_FWD_RULES) {
                    memset(&np.fwd_rules[np.fwd_count], 0,
                           (size_t)(PLEX_MAX_FWD_RULES - np.fwd_count) * sizeof(ForwardRule));
                }

                session_read_appearance(dlg, &np);

                np.use_expect_send = session_is_checked(dlg, IDC_ES_ENABLE) != 0;
                np.expect_send_count = d->expect_send_count;
                if (np.expect_send_count < 0) np.expect_send_count = 0;
                if (np.expect_send_count > PLEX_MAX_EXPECT_SEND) np.expect_send_count = PLEX_MAX_EXPECT_SEND;
                memcpy(np.expect_send, d->expect_send, (size_t)np.expect_send_count * sizeof(ExpectSendRule));
                if (np.expect_send_count < PLEX_MAX_EXPECT_SEND) {
                    memset(&np.expect_send[np.expect_send_count], 0,
                           (size_t)(PLEX_MAX_EXPECT_SEND - np.expect_send_count) * sizeof(ExpectSendRule));
                }
                np.use_init_script = session_is_checked(dlg, IDC_ES_RUNSCRIPT) != 0;
                session_get_text(dlg, IDC_ES_SCRIPT, np.script_path, sizeof np.script_path);
                trim_inplace(np.script_path);

                np.proxy_enabled = session_is_checked(dlg, IDC_PROXY_ENABLE) != 0;
                int pti = (int)SendMessageW(session_ctl(dlg, IDC_PROXY_TYPE), CB_GETCURSEL, 0, 0);
                np.proxy_type = (pti >= PLEX_PROXY_SOCKS5 && pti <= PLEX_PROXY_HTTP) ? pti : PLEX_PROXY_SOCKS5;
                session_get_text(dlg, IDC_PROXY_HOST, np.proxy_host, sizeof np.proxy_host);
                session_get_text(dlg, IDC_PROXY_USER, np.proxy_user, sizeof np.proxy_user);
                trim_inplace(np.proxy_host);
                trim_inplace(np.proxy_user);
                BOOL okp = FALSE;
                unsigned pport = GetDlgItemInt(d->pages[SESSION_PAGE_SSH_PROXY], IDC_PROXY_PORT, &okp, FALSE);
                np.proxy_port = okp ? (int)pport : 0;

                StrBuf err;
                sb_init(&err);
                if (!np.name[0]) sb_append_str(&err, "会话名称不能为空。");
                else if (np.protocol == PLEX_PROTO_SERIAL && !np.serial_port[0]) sb_append_str(&err, "串口端口不能为空。");
                else if (np.protocol != PLEX_PROTO_SERIAL && !np.host[0]) sb_append_str(&err, "主机地址不能为空。");
                else if (np.protocol == PLEX_PROTO_SSH && !np.username[0]) sb_append_str(&err, "用户名不能为空。");
                else if (np.protocol != PLEX_PROTO_SERIAL && (!ok || port < 1 || port > 65535))
                    sb_append_str(&err, "端口必须是 1-65535 之间的数字。");
                else if (np.protocol == PLEX_PROTO_SSH && np.auth_method == PLEX_AUTH_PUBLICKEY && !np.key_path[0])
                    sb_append_str(&err, "公钥认证需要选择私钥文件。");
                else if (!okc || cols < 20 || cols > 1000) sb_append_str(&err, "终端列数必须是 20-1000 之间的数字。");
                else if (!okr || rows < 5 || rows > 300) sb_append_str(&err, "终端行数必须是 5-300 之间的数字。");
                else if (np.protocol == PLEX_PROTO_SSH && np.forward_x11) {
                    X11Display xd;
                    char xerr[128] = "";
                    if (!x11_parse_display(np.x11_display, &xd, xerr, sizeof xerr)) {
                        sb_append_str(&err, xerr[0] ? xerr : "X DISPLAY 格式无效。");
                    }
                } else if (np.protocol != PLEX_PROTO_SERIAL && np.proxy_enabled && !np.proxy_host[0]) {
                    sb_append_str(&err, "连接到代理服务器时必须填写代理主机。");
                } else if (np.protocol != PLEX_PROTO_SERIAL && np.proxy_enabled &&
                           (!okp || pport < 1 || pport > 65535)) {
                    sb_append_str(&err, "代理端口必须是 1-65535 之间的数字。");
                } else if (np.use_init_script && !np.script_path[0]) {
                    sb_append_str(&err, "运行连接脚本时必须填写脚本文件路径。");
                }

                if (err.len == 0) {
                    xsh_name_is_valid(np.name, &err);
                }
                if (err.len == 0) {
                    xsh_folder_is_valid(np.folder, &err);
                }

                if (err.len == 0) {
                    char pw[512] = "", pp[512] = "", pxpw[512] = "";
                    session_get_text(dlg, IDC_PASSWORD, pw, sizeof pw);
                    session_get_text(dlg, IDC_PASSPHRASE, pp, sizeof pp);
                    session_get_text(dlg, IDC_PROXY_PASS, pxpw, sizeof pxpw);
                    bool rem = session_is_checked(dlg, IDC_REMEMBER) != 0;
                    bool remp = session_is_checked(dlg, IDC_REMEMBER_PASS) != 0;
                    profile_set_password(&np, pw, rem && np.protocol == PLEX_PROTO_SSH && np.auth_method == PLEX_AUTH_PASSWORD);
                    profile_set_passphrase(&np, pp, remp && np.protocol == PLEX_PROTO_SSH && np.auth_method == PLEX_AUTH_PUBLICKEY);
                    profile_set_proxy_password(&np, pxpw, pxpw[0] != 0);
                    SecureZeroMemory(pw, sizeof pw);
                    SecureZeroMemory(pp, sizeof pp);
                    SecureZeroMemory(pxpw, sizeof pxpw);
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
        profile_get_proxy_password(&d->p, d->proxy_pass, sizeof d->proxy_pass);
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
    SecureZeroMemory(d->proxy_pass, sizeof d->proxy_pass);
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
    int wlen = GetWindowTextLengthW(h);
    if (wlen <= 0) return;
    wchar_t *buf = xmalloc(((size_t)wlen + 1) * sizeof(wchar_t));
    buf[0] = 0;
    GetWindowTextW(h, buf, wlen + 1);
    char *u = wide_to_utf8(buf);
    str_copy(out, cap, u ? u : "");
    free(u);
    free(buf);
}

static void hwnd_set_utf8_multiline(HWND h, const char *text) {
    if (!h) return;
    StrBuf sb;
    sb_init(&sb);
    for (const char *p = text ? text : ""; *p; p++) {
        if (*p == '\r') continue;
        if (*p == '\n') sb_append_str(&sb, "\r\n");
        else sb_append_c(&sb, *p);
    }
    wchar_t *w = utf8_to_wide(sb.data ? sb.data : "");
    SetWindowTextW(h, w ? w : L"");
    free(w);
    sb_free(&sb);
}

static void hwnd_get_utf8_multiline(HWND h, char *out, size_t cap) {
    if (!out || cap == 0) return;
    hwnd_get_utf8(h, out, cap);
    char *dst = out;
    for (char *src = out; *src; src++) {
        if (*src == '\r') {
            if (src[1] == '\n') continue;
            *dst++ = '\n';
        } else {
            *dst++ = *src;
        }
    }
    *dst = 0;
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
#define OPT_PAGE_NOTIFY 2
#define OPT_PAGE_COUNT 3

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

static void opt_update_notify_controls(OptionsDlg *d, HWND dlg) {
    HWND auto_btn = opt_ctl(d, dlg, IDC_OPT_NOTIFY_AUTO);
    HWND sec = opt_ctl(d, dlg, IDC_OPT_NOTIFY_SECONDS);
    bool auto_close = auto_btn && SendMessageW(auto_btn, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (sec) EnableWindow(sec, auto_close);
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
            static const int page_res[OPT_PAGE_COUNT] = {IDD_PAGE_OPT_GEN, IDD_PAGE_OPT_KEYS, IDD_PAGE_OPT_NOTIFY};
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
            ti.pszText = (LPWSTR)L"通知";
            SendMessageW(tab, TCM_INSERTITEMW, 2, (LPARAM)&ti);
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

            bool notify_auto = !g_app.cfg || g_app.cfg->notify_auto_close;
            int notify_sec = g_app.cfg ? g_app.cfg->notify_timeout_sec : 8;
            if (notify_sec < 1 || notify_sec > 300) notify_sec = 8;
            HWND nauto = opt_ctl(d, dlg, IDC_OPT_NOTIFY_AUTO);
            HWND nman = opt_ctl(d, dlg, IDC_OPT_NOTIFY_MANUAL);
            if (nauto) SendMessageW(nauto, BM_SETCHECK, notify_auto ? BST_CHECKED : BST_UNCHECKED, 0);
            if (nman) SendMessageW(nman, BM_SETCHECK, notify_auto ? BST_UNCHECKED : BST_CHECKED, 0);
            HWND nsec = opt_ctl(d, dlg, IDC_OPT_NOTIFY_SECONDS);
            if (nsec) {
                wchar_t sbuf[16];
                _snwprintf(sbuf, 16, L"%d", notify_sec);
                sbuf[15] = 0;
                SetWindowTextW(nsec, sbuf);
            }
            int prompt_delay = g_app.cfg ? g_app.cfg->notify_prompt_delay_sec : 2;
            if (prompt_delay < 0 || prompt_delay > 30) prompt_delay = 2;
            HWND pdelay = opt_ctl(d, dlg, IDC_OPT_NOTIFY_PROMPT_DELAY);
            if (pdelay) {
                wchar_t dbuf[16];
                _snwprintf(dbuf, 16, L"%d", prompt_delay);
                dbuf[15] = 0;
                SetWindowTextW(pdelay, dbuf);
            }
            hwnd_set_utf8_multiline(opt_ctl(d, dlg, IDC_OPT_NOTIFY_PROMPT_REGEX),
                                    g_app.cfg ? g_app.cfg->prompt_regexes : "");
            opt_update_notify_controls(d, dlg);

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
            if (id == IDC_OPT_NOTIFY_AUTO || id == IDC_OPT_NOTIFY_MANUAL) {
                opt_update_notify_controls(d, dlg);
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
                    /* settings.ini follows the session directory: drop the old copy. */
                    config_delete_settings_in_dir(oldeff);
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

                HWND nauto2 = opt_ctl(d, dlg, IDC_OPT_NOTIFY_AUTO);
                cfg->notify_auto_close = nauto2 && SendMessageW(nauto2, BM_GETCHECK, 0, 0) == BST_CHECKED;
                wchar_t nsecbuf[32] = L"";
                HWND nsec2 = opt_ctl(d, dlg, IDC_OPT_NOTIFY_SECONDS);
                if (nsec2) GetWindowTextW(nsec2, nsecbuf, 32);
                wchar_t *nend = NULL;
                long nval = wcstol(nsecbuf, &nend, 10);
                if (nend == nsecbuf || nval < 1) nval = 8;
                if (nval > 300) nval = 300;
                cfg->notify_timeout_sec = (int)nval;

                wchar_t pdelaybuf[32] = L"";
                HWND pdelay2 = opt_ctl(d, dlg, IDC_OPT_NOTIFY_PROMPT_DELAY);
                if (pdelay2) GetWindowTextW(pdelay2, pdelaybuf, 32);
                wchar_t *pend = NULL;
                long pval = wcstol(pdelaybuf, &pend, 10);
                if (pend == pdelaybuf || pval < 0) pval = 2;
                if (pval > 30) pval = 30;
                cfg->notify_prompt_delay_sec = (int)pval;
                hwnd_get_utf8_multiline(opt_ctl(d, dlg, IDC_OPT_NOTIFY_PROMPT_REGEX), cfg->prompt_regexes,
                                        sizeof cfg->prompt_regexes);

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
        it.iSubItem = 0;
        it.pszText = w0;
        SendMessageW(list, LVM_INSERTITEMW, 0, (LPARAM)&it);
        const wchar_t *subs[3] = {w1, w2, w3};
        for (int c = 0; c < 3; c++) {
            LVITEMW sub;
            memset(&sub, 0, sizeof sub);
            sub.iItem = i;
            sub.iSubItem = c + 1;
            sub.pszText = (LPWSTR)subs[c];
            SendMessageW(list, LVM_SETITEMTEXTW, (WPARAM)i, (LPARAM)&sub);
        }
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

bool dialogs_browse_script(HWND parent, wchar_t *path, size_t cap) {
    wchar_t file[MAX_PATH];
    file[0] = 0;
    if (path && path[0]) {
        wcsncpy(file, path, MAX_PATH - 1);
        file[MAX_PATH - 1] = 0;
    }
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = parent;
    ofn.lpstrFilter = L"命令脚本 (*.txt;*.sh;*.cmd;*.bat)\0*.txt;*.sh;*.cmd;*.bat\0所有文件 (*.*)\0*.*\0\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = L"选择登录脚本";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    ofn.lpstrDefExt = L"txt";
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

/* ---------------- 会话 window ---------------- */

#define SESS_LPARAM_PARENT (-2)
#define SESS_LPARAM_FOLDER_BASE (-1000)
#define SESS_MAX_FOLDERS 256

typedef enum {
    SESS_ICON_FOLDER = 0,
    SESS_ICON_SESSION = 1,
    SESS_ICON_NEW = 2,
    SESS_ICON_UP = 3,
    SESS_ICON_REFRESH = 4,
    SESS_ICON_CUT = 5,
    SESS_ICON_COPY = 6,
    SESS_ICON_PASTE = 7,
    SESS_ICON_DELETE = 8,
    SESS_ICON_PROPS = 9,
    SESS_ICON_COUNT = 10
} SessIconKind;

typedef struct {
    char cwd[128];
    char folders[SESS_MAX_FOLDERS][128];
    int folder_count;
    HIMAGELIST iml;
    HWND tip;
    int hover_id;
    int icon_sz;
    HBITMAP icon_bmp[SESS_ICON_COUNT];
    HBITMAP icon_dis[SESS_ICON_COUNT];
    bool dragging;
    int drag_profile;
    int drag_item;
    int drop_item;
    char clip_id[PLEX_PROFILE_ID_LEN];
    bool clip_cut;
} SessionsDlg;

static void sess_ci_copy(char *dst, size_t cap, const char *src) {
    str_copy(dst, cap, src ? src : "");
}

static int sess_folder_cmp(const void *a, const void *b) {
    const char *fa = (const char *)a;
    const char *fb = (const char *)b;
    return _stricmp(fa, fb);
}

static void sess_parent_folder(const char *folder, char *out, size_t cap) {
    const char *slash = strrchr(folder ? folder : "", '/');
    if (!slash) {
        str_copy(out, cap, "");
        return;
    }
    size_t n = (size_t)(slash - folder);
    if (n >= cap) n = cap - 1;
    memcpy(out, folder, n);
    out[n] = 0;
}

static bool sess_folder_child(const char *f, const char *parent, const char **leaf) {
    if (!f || !f[0]) return false;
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

static int sessions_row_lparam(HWND lv, int row) {
    if (row < 0) return -1;
    LVITEMW it;
    memset(&it, 0, sizeof it);
    it.mask = LVIF_PARAM;
    it.iItem = row;
    if (!SendMessageW(lv, LVM_GETITEMW, 0, (LPARAM)&it)) return -1;
    return (int)it.lParam;
}

static int sessions_selected_profile(HWND dlg) {
    HWND lv = GetDlgItem(dlg, IDC_SESS_LIST);
    int sel = (int)SendMessageW(lv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
    return sessions_row_lparam(lv, sel);
}

static void sessions_update_ok(HWND dlg) {
    int pi = sessions_selected_profile(dlg);
    BOOL can = pi >= 0 && g_app.cfg && pi < g_app.cfg->profile_count;
    EnableWindow(GetDlgItem(dlg, IDOK), can);
    EnableWindow(GetDlgItem(dlg, IDC_SESS_CUT), can);
    EnableWindow(GetDlgItem(dlg, IDC_SESS_COPY), can);
    EnableWindow(GetDlgItem(dlg, IDC_SESS_DELETE), can);
    EnableWindow(GetDlgItem(dlg, IDC_SESS_PROPS), can);
    SessionsDlg *d = (SessionsDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    bool can_paste = d && d->clip_id[0] && g_app.cfg &&
                     config_find_profile_by_id(g_app.cfg, d->clip_id) >= 0;
    EnableWindow(GetDlgItem(dlg, IDC_SESS_PASTE), can_paste ? TRUE : FALSE);
}

static void sessions_select_row(HWND dlg, int row) {
    HWND lv = GetDlgItem(dlg, IDC_SESS_LIST);
    LVITEMW st;
    memset(&st, 0, sizeof st);
    st.state = LVIS_SELECTED | LVIS_FOCUSED;
    st.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
    SendMessageW(lv, LVM_SETITEMSTATE, (WPARAM)-1, (LPARAM)&st);
    SendMessageW(lv, LVM_SETITEMSTATE, (WPARAM)row, (LPARAM)&st);
    SendMessageW(lv, LVM_ENSUREVISIBLE, (WPARAM)row, FALSE);
}

static void sessions_select_profile_row(HWND dlg, int profile_index) {
    if (profile_index < 0) return;
    HWND lv = GetDlgItem(dlg, IDC_SESS_LIST);
    int n = (int)SendMessageW(lv, LVM_GETITEMCOUNT, 0, 0);
    for (int r = 0; r < n; r++) {
        if (sessions_row_lparam(lv, r) == profile_index) {
            sessions_select_row(dlg, r);
            sessions_update_ok(dlg);
            return;
        }
    }
}

static void sessions_save_autoshow(HWND dlg) {
    bool on = SendDlgItemMessageW(dlg, IDC_SESS_AUTOSHOW, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (g_app.cfg && g_app.cfg->sessions_show_on_startup != on) {
        g_app.cfg->sessions_show_on_startup = on;
        App_SaveConfig();
    }
}

static int sessions_list_add(HWND lv, wchar_t *const cols[6], int icon, LPARAM lparam) {
    int row = (int)SendMessageW(lv, LVM_GETITEMCOUNT, 0, 0);
    LVITEMW it;
    memset(&it, 0, sizeof it);
    it.mask = LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM;
    it.iItem = row;
    it.iSubItem = 0;
    it.pszText = cols[0];
    it.iImage = icon;
    it.lParam = lparam;
    SendMessageW(lv, LVM_INSERTITEMW, 0, (LPARAM)&it);
    for (int c = 1; c < 6; c++) {
        LVITEMW sub;
        memset(&sub, 0, sizeof sub);
        sub.iItem = row;
        sub.iSubItem = c;
        sub.pszText = cols[c];
        SendMessageW(lv, LVM_SETITEMTEXTW, (WPARAM)row, (LPARAM)&sub);
    }
    return row;
}

/* SESS_ICON_BEGIN */
#define SESS_PI 3.14159265358979323846

static int sess_px(int S, double v) {
    return (int)(v * (double)S / 16.0 + 0.5);
}

static HPEN sess_make_pen(int S, double width_u, COLORREF c) {
    LOGBRUSH lb;
    lb.lbStyle = BS_SOLID;
    lb.lbColor = c;
    lb.lbHatch = 0;
    int w = sess_px(S, width_u);
    if (w < 1) w = 1;
    return ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND, (DWORD)w, &lb, 0, NULL);
}

static void sess_draw_poly(HDC dc, int S, const double *xy, int n, bool fill, COLORREF fillc,
                           double penw, COLORREF penc) {
    POINT pts[128];
    if (n > 128) n = 128;
    for (int i = 0; i < n; i++) {
        pts[i].x = sess_px(S, xy[i * 2]);
        pts[i].y = sess_px(S, xy[i * 2 + 1]);
    }
    HPEN pen = penw > 0 ? sess_make_pen(S, penw, penc) : NULL;
    HBRUSH br = fill ? CreateSolidBrush(fillc) : NULL;
    HGDIOBJ op = pen ? SelectObject(dc, pen) : NULL;
    HGDIOBJ ob = SelectObject(dc, br ? br : GetStockObject(NULL_BRUSH));
    Polygon(dc, pts, n);
    SelectObject(dc, ob);
    if (pen) SelectObject(dc, op);
    if (br) DeleteObject(br);
    if (pen) DeleteObject(pen);
}

static void sess_draw_line(HDC dc, int S, const double *xy, int n, double penw, COLORREF c) {
    POINT pts[128];
    if (n > 128) n = 128;
    for (int i = 0; i < n; i++) {
        pts[i].x = sess_px(S, xy[i * 2]);
        pts[i].y = sess_px(S, xy[i * 2 + 1]);
    }
    HPEN pen = sess_make_pen(S, penw, c);
    HGDIOBJ op = SelectObject(dc, pen);
    Polyline(dc, pts, n);
    SelectObject(dc, op);
    DeleteObject(pen);
}

static void sess_draw_rr(HDC dc, int S, double x0, double y0, double x1, double y1, double rad,
                         bool fill, COLORREF fillc, double penw, COLORREF penc) {
    double pts[4 * 8 * 2];
    int n = 0;
    if (rad > (x1 - x0) / 2.0) rad = (x1 - x0) / 2.0;
    if (rad > (y1 - y0) / 2.0) rad = (y1 - y0) / 2.0;
    double cx[4] = {x0 + rad, x1 - rad, x1 - rad, x0 + rad};
    double cy[4] = {y0 + rad, y0 + rad, y1 - rad, y1 - rad};
    if (rad <= 0.01) {
        const double rect[] = {x0, y0, x1, y0, x1, y1, x0, y1};
        sess_draw_poly(dc, S, rect, 4, fill, fillc, penw, penc);
        return;
    }
    for (int k = 0; k < 4; k++) {
        double start = 180.0 + 90.0 * k;
        for (int i = 0; i < 8; i++) {
            double a = (start + 90.0 * i / 7.0) * SESS_PI / 180.0;
            pts[n++] = cx[k] + rad * cos(a);
            pts[n++] = cy[k] + rad * sin(a);
        }
    }
    sess_draw_poly(dc, S, pts, n / 2, fill, fillc, penw, penc);
}

static void sess_draw_circle(HDC dc, int S, double cx, double cy, double r, bool fill, COLORREF fillc,
                             double penw, COLORREF penc) {
    double pts[40 * 2];
    for (int i = 0; i < 40; i++) {
        double a = 2.0 * SESS_PI * i / 40.0;
        pts[i * 2] = cx + r * cos(a);
        pts[i * 2 + 1] = cy + r * sin(a);
    }
    sess_draw_poly(dc, S, pts, 40, fill, fillc, penw, penc);
}

static void sess_icon_paint(HDC dc, int S, SessIconKind kind, bool disabled) {
    SetBkMode(dc, TRANSPARENT);
    if (kind == SESS_ICON_FOLDER) {
        const double tab[] = {1.4, 3.4, 6.1, 3.4, 7.5, 5.0, 14.6, 5.0, 14.6, 12.9, 1.4, 12.9};
        sess_draw_poly(dc, S, tab, 6, true, RGB(232, 179, 60), 1.0, RGB(188, 140, 38));
        sess_draw_rr(dc, S, 1.4, 5.5, 14.6, 13.6, 1.3, true, RGB(247, 205, 96), 1.05, RGB(188, 140, 38));
        sess_draw_rr(dc, S, 2.3, 6.4, 13.7, 8.2, 0.5, true, RGB(253, 228, 148), 0, 0);
    } else if (kind == SESS_ICON_SESSION) {
        sess_draw_rr(dc, S, 1.4, 2.4, 14.6, 13.6, 1.6, true, RGB(255, 255, 255), 1.15, RGB(58, 110, 165));
        sess_draw_rr(dc, S, 2.5, 3.5, 13.5, 5.3, 0.5, true, RGB(214, 229, 244), 0, 0);
        const double prompt[] = {4.3, 7.3, 6.6, 9.1, 4.3, 10.9};
        sess_draw_line(dc, S, prompt, 3, 1.55, RGB(46, 158, 91));
        const double under[] = {8.2, 11.2, 11.7, 11.2};
        sess_draw_line(dc, S, under, 2, 1.45, RGB(46, 158, 91));
    } else if (kind == SESS_ICON_NEW) {
        const double page[] = {3.4, 1.5, 9.0, 1.5, 12.1, 4.6, 12.1, 13.2, 3.4, 13.2};
        sess_draw_poly(dc, S, page, 5, true, RGB(255, 255, 255), 1.1, RGB(74, 111, 154));
        const double fold[] = {8.9, 1.8, 8.9, 4.7, 11.9, 4.7};
        sess_draw_line(dc, S, fold, 3, 1.0, RGB(74, 111, 154));
        const double l1[] = {5.4, 6.8, 10.0, 6.8};
        sess_draw_line(dc, S, l1, 2, 0.95, RGB(166, 192, 220));
        const double l2[] = {5.4, 8.7, 8.6, 8.7};
        sess_draw_line(dc, S, l2, 2, 0.95, RGB(166, 192, 220));
        sess_draw_circle(dc, S, 11.8, 11.8, 3.55, true, RGB(255, 255, 255), 0, 0);
        sess_draw_circle(dc, S, 11.8, 11.8, 2.95, true, RGB(46, 158, 91), 0, 0);
        const double ph[] = {10.4, 11.8, 13.2, 11.8};
        const double pv[] = {11.8, 10.4, 11.8, 13.2};
        sess_draw_line(dc, S, ph, 2, 1.35, RGB(255, 255, 255));
        sess_draw_line(dc, S, pv, 2, 1.35, RGB(255, 255, 255));
    } else if (kind == SESS_ICON_UP) {
        COLORREF c = disabled ? RGB(176, 180, 186) : RGB(58, 110, 168);
        const double stem[] = {8.0, 13.2, 8.0, 3.8};
        sess_draw_line(dc, S, stem, 2, 2.0, c);
        const double head[] = {4.0, 7.6, 8.0, 3.7, 12.0, 7.6};
        sess_draw_line(dc, S, head, 3, 2.0, c);
    } else if (kind == SESS_ICON_REFRESH) {
        COLORREF c = disabled ? RGB(176, 180, 186) : RGB(46, 158, 91);
        double arc[41 * 2];
        double cx = 8.0, cy = 8.0, r = 4.8;
        for (int i = 0; i <= 40; i++) {
            double a = (302.0 * (double)i / 40.0) * SESS_PI / 180.0;
            arc[i * 2] = cx + r * cos(a);
            arc[i * 2 + 1] = cy + r * sin(a);
        }
        sess_draw_line(dc, S, arc, 41, 1.85, c);
        double enda = 302.0 * SESS_PI / 180.0;
        double ex = cx + r * cos(enda), ey = cy + r * sin(enda);
        double tx = -sin(enda), ty = cos(enda);
        double nx = -ty, ny = tx;
        double bx = ex - tx * 0.25, by = ey - ty * 0.25;
        const double headp[] = {bx + nx * 1.7, by + ny * 1.7, ex + tx * 2.35, ey + ty * 2.35,
                                bx - nx * 1.7, by - ny * 1.7};
        sess_draw_poly(dc, S, headp, 3, true, c, 0, 0);
    } else if (kind == SESS_ICON_CUT) {
        COLORREF c = disabled ? RGB(180, 184, 190) : RGB(84, 102, 128);
        const double b1[] = {4.3, 2.1, 10.9, 9.9};
        const double b2[] = {11.7, 2.1, 5.1, 9.9};
        sess_draw_line(dc, S, b1, 2, 1.35, c);
        sess_draw_line(dc, S, b2, 2, 1.35, c);
        sess_draw_circle(dc, S, 4.3, 11.5, 1.85, false, 0, 1.35, c);
        sess_draw_circle(dc, S, 11.7, 11.5, 1.85, false, 0, 1.35, c);
        sess_draw_circle(dc, S, 8.0, 6.0, 0.7, true, c, 0, 0);
    } else if (kind == SESS_ICON_COPY) {
        COLORREF bfill = disabled ? RGB(240, 241, 243) : RGB(215, 229, 244);
        COLORREF bline = disabled ? RGB(188, 191, 196) : RGB(86, 124, 168);
        COLORREF ffill = disabled ? RGB(247, 248, 249) : RGB(255, 255, 255);
        COLORREF fline = disabled ? RGB(176, 180, 186) : RGB(58, 110, 165);
        COLORREF tline = disabled ? RGB(214, 216, 220) : RGB(150, 180, 212);
        sess_draw_rr(dc, S, 2.0, 1.5, 10.4, 10.6, 1.2, true, bfill, 1.0, bline);
        sess_draw_rr(dc, S, 5.2, 4.6, 13.9, 14.4, 1.2, true, ffill, 1.05, fline);
        const double l1[] = {7.2, 8.6, 12.0, 8.6};
        const double l2[] = {7.2, 10.5, 11.0, 10.5};
        sess_draw_line(dc, S, l1, 2, 0.95, tline);
        sess_draw_line(dc, S, l2, 2, 0.95, tline);
    } else if (kind == SESS_ICON_PASTE) {
        COLORREF bfill = disabled ? RGB(242, 243, 245) : RGB(244, 231, 196);
        COLORREF bline = disabled ? RGB(190, 193, 198) : RGB(166, 140, 86);
        COLORREF cfill = disabled ? RGB(225, 227, 231) : RGB(202, 213, 227);
        COLORREF cline = disabled ? RGB(176, 180, 186) : RGB(104, 126, 154);
        COLORREF tline = disabled ? RGB(212, 214, 218) : RGB(166, 140, 86);
        sess_draw_rr(dc, S, 3.0, 2.8, 13.0, 14.0, 1.3, true, bfill, 1.05, bline);
        sess_draw_rr(dc, S, 5.7, 1.4, 10.3, 3.9, 0.8, true, cfill, 1.0, cline);
        const double l1[] = {5.4, 8.0, 10.6, 8.0};
        const double l2[] = {5.4, 10.4, 9.4, 10.4};
        sess_draw_line(dc, S, l1, 2, 0.95, tline);
        sess_draw_line(dc, S, l2, 2, 0.95, tline);
    } else if (kind == SESS_ICON_DELETE) {
        COLORREF c = disabled ? RGB(188, 191, 196) : RGB(212, 58, 48);
        const double l1[] = {3.9, 3.9, 12.1, 12.1};
        const double l2[] = {12.1, 3.9, 3.9, 12.1};
        sess_draw_line(dc, S, l1, 2, 2.1, c);
        sess_draw_line(dc, S, l2, 2, 2.1, c);
    } else {
        COLORREF frame = disabled ? RGB(180, 184, 190) : RGB(58, 110, 165);
        COLORREF fill = disabled ? RGB(247, 248, 249) : RGB(255, 255, 255);
        COLORREF bar = disabled ? RGB(226, 228, 232) : RGB(214, 229, 244);
        COLORREF tline = disabled ? RGB(212, 214, 218) : RGB(150, 180, 212);
        COLORREF gc = disabled ? RGB(190, 193, 198) : RGB(226, 166, 46);
        sess_draw_rr(dc, S, 1.5, 2.4, 13.8, 13.4, 1.5, true, fill, 1.1, frame);
        sess_draw_rr(dc, S, 2.6, 3.4, 12.7, 5.1, 0.5, true, bar, 0, 0);
        const double l1[] = {4.2, 7.3, 9.2, 7.3};
        const double l2[] = {4.2, 9.4, 8.0, 9.4};
        sess_draw_line(dc, S, l1, 2, 0.95, tline);
        sess_draw_line(dc, S, l2, 2, 0.95, tline);
        double cx = 11.5, cy = 10.8;
        sess_draw_circle(dc, S, cx, cy, 3.65, true, RGB(255, 255, 255), 0, 0);
        for (int k = 0; k < 6; k++) {
            double a = (double)k * 60.0 * SESS_PI / 180.0;
            double ux = cos(a), uy = sin(a);
            double tx = -uy, ty = ux;
            double r_in = 2.3, r_out = 3.95, wi = 0.95, wo = 0.62;
            double pts[8];
            pts[0] = cx + ux * r_in - tx * wi;
            pts[1] = cy + uy * r_in - ty * wi;
            pts[2] = cx + ux * r_out - tx * wo;
            pts[3] = cy + uy * r_out - ty * wo;
            pts[4] = cx + ux * r_out + tx * wo;
            pts[5] = cy + uy * r_out + ty * wo;
            pts[6] = cx + ux * r_in + tx * wi;
            pts[7] = cy + uy * r_in + ty * wi;
            sess_draw_poly(dc, S, pts, 4, true, gc, 0, 0);
        }
        sess_draw_circle(dc, S, cx, cy, 2.8, true, gc, 0, 0);
        sess_draw_circle(dc, S, cx, cy, 1.05, true, RGB(255, 255, 255), 0, 0);
    }
}

static HBITMAP sess_dib_create(HDC ref, int w, int h, void **bits) {
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof bmi);
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    return CreateDIBSection(ref, &bmi, DIB_RGB_COLORS, bits, NULL, 0);
}

/* Render an icon at 4x with GDI on black and white backgrounds, then
   downsample and derive a premultiplied-alpha bitmap for smooth edges. */
static HBITMAP sess_render_icon(int sz, SessIconKind kind, bool disabled) {
    if (sz < 8) sz = 8;
    const int ss = 4;
    int big = sz * ss;
    HDC screen = GetDC(NULL);
    void *bbits = NULL, *wbits = NULL;
    HBITMAP bbmp = sess_dib_create(screen, big, big, &bbits);
    HBITMAP wbmp = sess_dib_create(screen, big, big, &wbits);
    if (!bbmp || !wbmp || !bbits || !wbits) {
        if (bbmp) DeleteObject(bbmp);
        if (wbmp) DeleteObject(wbmp);
        ReleaseDC(NULL, screen);
        return NULL;
    }
    HDC bdc = CreateCompatibleDC(screen);
    HDC wdc = CreateCompatibleDC(screen);
    HGDIOBJ ob = SelectObject(bdc, bbmp);
    HGDIOBJ ow = SelectObject(wdc, wbmp);
    RECT br = {0, 0, big, big};
    FillRect(bdc, &br, (HBRUSH)GetStockObject(BLACK_BRUSH));
    FillRect(wdc, &br, (HBRUSH)GetStockObject(WHITE_BRUSH));
    sess_icon_paint(bdc, big, kind, disabled);
    sess_icon_paint(wdc, big, kind, disabled);

    void *obits = NULL;
    HBITMAP obmp = sess_dib_create(screen, sz, sz, &obits);
    if (obmp && obits) {
        int area = ss * ss;
        int bigstride = big * 4;
        int outstride = sz * 4;
        for (int y = 0; y < sz; y++) {
            for (int x = 0; x < sz; x++) {
                int brc = 0, bgc = 0, bbc = 0, wrc = 0, wgc = 0, wbc = 0;
                for (int dy = 0; dy < ss; dy++) {
                    const unsigned char *pb = (const unsigned char *)bbits +
                                              (size_t)(y * ss + dy) * bigstride + (size_t)(x * ss) * 4;
                    const unsigned char *pw = (const unsigned char *)wbits +
                                              (size_t)(y * ss + dy) * bigstride + (size_t)(x * ss) * 4;
                    for (int dx = 0; dx < ss; dx++) {
                        bbc += pb[0];
                        bgc += pb[1];
                        brc += pb[2];
                        wbc += pw[0];
                        wgc += pw[1];
                        wrc += pw[2];
                        pb += 4;
                        pw += 4;
                    }
                }
                brc /= area;
                bgc /= area;
                bbc /= area;
                wrc /= area;
                wgc /= area;
                wbc /= area;
                int diff = ((wrc - brc) + (wgc - bgc) + (wbc - bbc)) / 3;
                int a = 255 - diff;
                if (a < 0) a = 0;
                if (a > 255) a = 255;
                if (brc > a) brc = a;
                if (bgc > a) bgc = a;
                if (bbc > a) bbc = a;
                if (a == 0) brc = bgc = bbc = 0;
                unsigned char *po = (unsigned char *)obits + (size_t)y * outstride + (size_t)x * 4;
                po[0] = (unsigned char)bbc;
                po[1] = (unsigned char)bgc;
                po[2] = (unsigned char)brc;
                po[3] = (unsigned char)a;
            }
        }
    }
    SelectObject(bdc, ob);
    SelectObject(wdc, ow);
    DeleteDC(bdc);
    DeleteDC(wdc);
    DeleteObject(bbmp);
    DeleteObject(wbmp);
    ReleaseDC(NULL, screen);
    return obmp;
}

static void sess_draw_bitmap(HDC dc, HBITMAP bmp, int x, int y, int w, int h) {
    if (!bmp) return;
    HDC mem = CreateCompatibleDC(dc);
    if (!mem) return;
    HGDIOBJ old = SelectObject(mem, bmp);
    BLENDFUNCTION bf;
    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    AlphaBlend(dc, x, y, w, h, mem, 0, 0, w, h, bf);
    SelectObject(mem, old);
    DeleteDC(mem);
}
/* SESS_ICON_END */

static HIMAGELIST sess_make_imagelist(int dpi) {
    int sz = MulDiv(16, dpi, 96);
    if (sz < 12) sz = 12;
    HIMAGELIST iml = ImageList_Create(sz, sz, ILC_COLOR32, 2, 1);
    if (!iml) return NULL;
    HBITMAP bf = sess_render_icon(sz, SESS_ICON_FOLDER, false);
    HBITMAP bs = sess_render_icon(sz, SESS_ICON_SESSION, false);
    if (bf) {
        ImageList_Add(iml, bf, NULL);
        DeleteObject(bf);
    }
    if (bs) {
        ImageList_Add(iml, bs, NULL);
        DeleteObject(bs);
    }
    return iml;
}

static void sessions_update_path(SessionsDlg *d, HWND dlg) {
    wchar_t path[256];
    if (!d->cwd[0]) {
        wcscpy(path, L"所有会话");
    } else {
        char shown[128];
        str_copy(shown, sizeof shown, d->cwd);
        for (char *p = shown; *p; p++) {
            if (*p == '/') *p = '\\';
        }
        wchar_t *w = utf8_to_wide(shown);
        _snwprintf(path, 256, L"所有会话\\%ls", w ? w : L"");
        free(w);
    }
    path[255] = 0;
    SetDlgItemTextW(dlg, IDC_SESS_PATH, path);
    EnableWindow(GetDlgItem(dlg, IDC_SESS_UP), d->cwd[0] ? TRUE : FALSE);
}

static bool sessions_folder_known(const char *folder) {
    if (!folder || !folder[0]) return true;
    if (!g_app.cfg) return false;
    for (int i = 0; i < g_app.cfg->session_folder_count; i++) {
        if (str_ieq(g_app.cfg->session_folders[i], folder)) return true;
    }
    for (int i = 0; i < g_app.cfg->profile_count; i++) {
        if (str_ieq(g_app.cfg->profiles[i].folder, folder)) return true;
    }
    return false;
}

static const int g_sess_col_widths[6] = {180, 160, 58, 56, 105, 175};

/* Let the last column absorb the remainder so columns exactly fill the
   list client area: no empty trailing header cell and no horizontal scrollbar. */
static void sessions_fit_columns(HWND lv) {
    if (!lv || !IsWindow(lv)) return;
    RECT rc;
    GetClientRect(lv, &rc);
    int avail = rc.right - rc.left;
    if (avail <= 0) return;
    int dpi = g_app.dpi > 0 ? g_app.dpi : 96;
    int widths[6];
    int used = 0;
    for (int i = 0; i < 5; i++) {
        widths[i] = MulDiv(g_sess_col_widths[i], dpi, 96);
        used += widths[i];
    }
    int last = avail - used;
    if (last < 24) last = 24;
    widths[5] = last;
    for (int i = 0; i < 6; i++) {
        SendMessageW(lv, LVM_SETCOLUMNWIDTH, (WPARAM)i, MAKELPARAM(widths[i], 0));
    }
}

static void sessions_list_fill(SessionsDlg *d, HWND dlg) {
    HWND lv = GetDlgItem(dlg, IDC_SESS_LIST);
    int keep = sessions_selected_profile(dlg);
    char keep_id[PLEX_PROFILE_ID_LEN] = "";
    if (g_app.cfg && keep >= 0 && keep < g_app.cfg->profile_count) {
        str_copy(keep_id, sizeof keep_id, g_app.cfg->profiles[keep].id);
    }
    SendMessageW(lv, LVM_DELETEALLITEMS, 0, 0);
    d->folder_count = 0;
    if (!g_app.cfg) {
        sessions_update_ok(dlg);
        return;
    }
    App_PanelRebuild();
    if (d->cwd[0] && !sessions_folder_known(d->cwd)) d->cwd[0] = 0;
    /* collect direct child folders of cwd */
    char (*tmp)[128] = xcalloc(SESS_MAX_FOLDERS, 128);
    int ntmp = 0;
    if (tmp) {
        for (int i = 0; i < g_app.cfg->session_folder_count; i++) {
            const char *f = g_app.cfg->session_folders[i];
            if (!sess_folder_child(f, d->cwd, NULL)) continue;
            bool dup = false;
            for (int j = 0; j < ntmp; j++) {
                if (str_ieq(tmp[j], f)) {
                    dup = true;
                    break;
                }
            }
            if (!dup && ntmp < SESS_MAX_FOLDERS) sess_ci_copy(tmp[ntmp++], 128, f);
        }
        for (int i = 0; i < g_app.cfg->profile_count; i++) {
            const char *f = g_app.cfg->profiles[i].folder;
            if (!sess_folder_child(f, d->cwd, NULL)) continue;
            bool dup = false;
            for (int j = 0; j < ntmp; j++) {
                if (str_ieq(tmp[j], f)) {
                    dup = true;
                    break;
                }
            }
            if (!dup && ntmp < SESS_MAX_FOLDERS) sess_ci_copy(tmp[ntmp++], 128, f);
        }
        if (ntmp > 1) qsort(tmp, (size_t)ntmp, 128, sess_folder_cmp);
        for (int i = 0; i < ntmp; i++) sess_ci_copy(d->folders[d->folder_count++], 128, tmp[i]);
        free(tmp);
    }
    int select_row = -1;
    if (d->cwd[0]) {
        wchar_t *cols[6] = {L"..", L"", L"", L"", L"", L""};
        sessions_list_add(lv, cols, 0, SESS_LPARAM_PARENT);
    }
    for (int i = 0; i < d->folder_count; i++) {
        const char *leaf = NULL;
        sess_folder_child(d->folders[i], d->cwd, &leaf);
        wchar_t *wf = utf8_to_wide(leaf ? leaf : d->folders[i]);
        wchar_t *cols[6] = {wf, L"", L"", L"", L"", L""};
        sessions_list_add(lv, cols, 0, SESS_LPARAM_FOLDER_BASE - i);
        free(wf);
    }
    for (int pi = 0; pi < g_app.cfg->profile_count; pi++) {
        const Profile *p = &g_app.cfg->profiles[pi];
        if (!str_ieq(p->folder, d->cwd)) continue;
        wchar_t *wn = utf8_to_wide(p->name);
        int is_serial = p->protocol == PLEX_PROTO_SERIAL;
        wchar_t *wh = utf8_to_wide(is_serial ? p->serial_port : p->host);
        wchar_t *wu = utf8_to_wide(p->username);
        wchar_t *wd = utf8_to_wide(p->description);
        wchar_t wport[16], wproto[16];
        if (is_serial) wport[0] = 0;
        else _snwprintf(wport, 16, L"%d", p->port);
        wport[15] = 0;
        wcscpy(wproto, p->protocol == PLEX_PROTO_TELNET ? L"Telnet" : (is_serial ? L"Serial" : L"SSH"));
        wchar_t *cols[6] = {wn, wh, wport, wproto, wu, wd};
        int r = sessions_list_add(lv, cols, 1, (LPARAM)pi);
        if (keep_id[0] && str_ieq(p->id, keep_id)) select_row = r;
        free(wn);
        free(wh);
        free(wu);
        free(wd);
    }
    if (select_row >= 0) sessions_select_row(dlg, select_row);
    sessions_fit_columns(lv);
    sessions_update_path(d, dlg);
    sessions_update_ok(dlg);
}

static void sessions_navigate(SessionsDlg *d, HWND dlg, const char *folder) {
    str_copy(d->cwd, sizeof d->cwd, folder ? folder : "");
    sessions_list_fill(d, dlg);
}

static void sessions_open_folder_disk(SessionsDlg *d, HWND dlg) {
    char eff[512] = "";
    config_effective_session_dir(g_app.cfg, eff, sizeof eff);
    char full[1024];
    if (d->cwd[0]) snprintf(full, sizeof full, "%s\\%s", eff, d->cwd);
    else str_copy(full, sizeof full, eff);
    for (char *p = full; *p; p++) {
        if (*p == '/') *p = '\\';
    }
    wchar_t *w = utf8_to_wide(full);
    if (w && w[0]) ShellExecuteW(dlg, L"open", w, NULL, NULL, SW_SHOWNORMAL);
    free(w);
}

static void sessions_context_menu(SessionsDlg *d, HWND dlg, int profile_index) {
    (void)d;
    if (!g_app.cfg || profile_index < 0 || profile_index >= g_app.cfg->profile_count) return;
    g_app.panel_selected = profile_index;
    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING, 1, L"连接(&C)");
    AppendMenuW(m, MF_STRING, 2, L"编辑(&E)...");
    AppendMenuW(m, MF_STRING, 3, L"复制(&D)");
    AppendMenuW(m, MF_STRING, 4, L"移动到文件夹(&M)...");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 5, L"删除(&L)");
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(dlg);
    int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, 0,
                                  dlg, NULL);
    DestroyMenu(m);
    PostMessageW(dlg, WM_NULL, 0, 0);
    if (cmd == 1) {
        SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), 0);
    } else if (cmd == 2) {
        dialogs_show_session(dlg, profile_index);
        sessions_list_fill(d, dlg);
    } else if (cmd == 3) {
        SendMessageW(g_app.main, WM_COMMAND, MAKEWPARAM(IDC_PANEL_DUPLICATE_INTERNAL, 0), 0);
        sessions_list_fill(d, dlg);
    } else if (cmd == 4) {
        dialogs_move_profile_to_folder(dlg, profile_index);
        sessions_list_fill(d, dlg);
    } else if (cmd == 5) {
        SendMessageW(g_app.main, WM_COMMAND, MAKEWPARAM(IDC_PANEL_DELETE_INTERNAL, 0), 0);
        sessions_list_fill(d, dlg);
    }
}

static void sessions_add_tooltip(SessionsDlg *d, HWND dlg, int id, const wchar_t *text) {
    if (!d->tip) return;
    HWND ctl = GetDlgItem(dlg, id);
    if (!ctl) return;
    TOOLINFOW ti;
    memset(&ti, 0, sizeof ti);
    ti.cbSize = sizeof ti;
    ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    ti.hwnd = dlg;
    ti.uId = (UINT_PTR)ctl;
    ti.lpszText = (LPWSTR)text;
    SendMessageW(d->tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
}

static void sessions_drag_cancel(SessionsDlg *d, HWND dlg) {
    if (!d->dragging) return;
    HWND lv = GetDlgItem(dlg, IDC_SESS_LIST);
    if (d->iml) ImageList_EndDrag();
    ImageList_DragLeave(lv);
    if (GetCapture() == dlg) ReleaseCapture();
    d->dragging = false;
    d->drag_profile = -1;
    d->drag_item = -1;
    d->drop_item = -1;
}

static void sessions_drag_drop(SessionsDlg *d, HWND dlg, LPARAM lp) {
    HWND lv = GetDlgItem(dlg, IDC_SESS_LIST);
    POINT pt = {(short)LOWORD(lp), (short)HIWORD(lp)};
    MapWindowPoints(dlg, lv, &pt, 1);
    LVHITTESTINFO hti;
    memset(&hti, 0, sizeof hti);
    hti.pt = pt;
    int item = (int)SendMessageW(lv, LVM_HITTEST, 0, (LPARAM)&hti);
    int target = item >= 0 ? sessions_row_lparam(lv, item) : -1;
    int profile = d->drag_profile;
    sessions_drag_cancel(d, dlg);
    char dest[128] = "";
    if (target == SESS_LPARAM_PARENT) {
        sess_parent_folder(d->cwd, dest, sizeof dest);
    } else if (target <= SESS_LPARAM_FOLDER_BASE) {
        int fi = SESS_LPARAM_FOLDER_BASE - target;
        if (fi >= 0 && fi < d->folder_count) str_copy(dest, sizeof dest, d->folders[fi]);
        else return;
    } else {
        return;
    }
    if (!g_app.cfg || profile < 0 || profile >= g_app.cfg->profile_count) return;
    if (str_ieq(g_app.cfg->profiles[profile].folder, dest)) return;
    StrBuf err;
    sb_init(&err);
    if (sessions_move_profile(g_app.cfg, profile, dest, &err)) {
        g_app.panel_selected = -1;
        App_PanelRebuild();
        sessions_list_fill(d, dlg);
    } else {
        wchar_t *we = utf8_to_wide(err.data ? err.data : "无法移动会话。");
        MessageBoxW(dlg, we, L"移动会话", MB_OK | MB_ICONWARNING);
        free(we);
    }
    sb_free(&err);
}

static LRESULT CALLBACK sess_btn_subclass(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id,
                                          DWORD_PTR ref) {
    SessionsDlg *d = (SessionsDlg *)ref;
    int cid = (int)GetDlgCtrlID(hwnd);
    switch (msg) {
        case WM_MOUSEMOVE:
            if (d && d->hover_id != cid) {
                int old = d->hover_id;
                d->hover_id = cid;
                if (old) {
                    HWND prev = GetDlgItem(GetParent(hwnd), old);
                    if (prev) InvalidateRect(prev, NULL, FALSE);
                }
                InvalidateRect(hwnd, NULL, FALSE);
                TRACKMOUSEEVENT tme;
                tme.cbSize = sizeof tme;
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                tme.dwHoverTime = 0;
                TrackMouseEvent(&tme);
            }
            break;
        case WM_MOUSELEAVE:
            if (d && d->hover_id == cid) {
                d->hover_id = 0;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            break;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, sess_btn_subclass, id);
            break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK sess_list_subclass(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    if (msg == WM_SIZE) {
        LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
        sessions_fit_columns(hwnd);
        return r;
    }
    if (msg == WM_KEYDOWN && wp == VK_DELETE) {
        HWND dlg = GetParent(hwnd);
        int pi = sessions_selected_profile(dlg);
        if (ref && g_app.cfg && pi >= 0 && pi < g_app.cfg->profile_count) {
            PostMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDC_SESS_DELETE, BN_CLICKED), 0);
        }
        return 0;
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, sess_list_subclass, id);
    return DefSubclassProc(hwnd, msg, wp, lp);
}

static INT_PTR CALLBACK sessions_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    SessionsDlg *d = (SessionsDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
        case WM_INITDIALOG: {
            d = (SessionsDlg *)lp;
            SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)d);
            center_dialog(dlg);
            HWND lv = GetDlgItem(dlg, IDC_SESS_LIST);
            SendMessageW(lv, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, (LPARAM)LVS_EX_FULLROWSELECT);
            int dpi = g_app.dpi > 0 ? g_app.dpi : 96;
            const wchar_t *col_text[6] = {L"名称", L"主机", L"端口", L"协议", L"用户名", L"说明"};
            for (int i = 0; i < 6; i++) {
                LVCOLUMNW col;
                memset(&col, 0, sizeof col);
                col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
                col.fmt = LVCFMT_LEFT;
                col.pszText = (LPWSTR)col_text[i];
                col.cx = MulDiv(g_sess_col_widths[i], dpi, 96);
                SendMessageW(lv, LVM_INSERTCOLUMNW, (WPARAM)i, (LPARAM)&col);
            }
            sessions_fit_columns(lv);
            d->iml = sess_make_imagelist(dpi);
            if (d->iml) SendMessageW(lv, LVM_SETIMAGELIST, LVSIL_SMALL, (LPARAM)d->iml);
            d->tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL,
                                     WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
                                     CW_USEDEFAULT, CW_USEDEFAULT, dlg, NULL, g_app.inst, NULL);
            if (d->tip) SendMessageW(d->tip, TTM_SETDELAYTIME, TTDT_INITIAL, MAKELPARAM(350, 0));
            sessions_add_tooltip(d, dlg, IDC_SESS_NEW, L"新建会话");
            sessions_add_tooltip(d, dlg, IDC_SESS_CUT, L"剪切");
            sessions_add_tooltip(d, dlg, IDC_SESS_COPY, L"复制");
            sessions_add_tooltip(d, dlg, IDC_SESS_PASTE, L"粘贴");
            sessions_add_tooltip(d, dlg, IDC_SESS_DELETE, L"删除");
            sessions_add_tooltip(d, dlg, IDC_SESS_PROPS, L"属性");
            sessions_add_tooltip(d, dlg, IDC_SESS_OPEN_DIR, L"打开会话文件夹");
            sessions_add_tooltip(d, dlg, IDC_SESS_UP, L"回到上一级目录");
            sessions_add_tooltip(d, dlg, IDC_SESS_REFRESH, L"刷新目录");
            d->icon_sz = MulDiv(16, dpi, 96);
            if (d->icon_sz < 12) d->icon_sz = 12;
            const int icon_kinds[] = {SESS_ICON_FOLDER, SESS_ICON_NEW, SESS_ICON_UP,
                                      SESS_ICON_REFRESH, SESS_ICON_CUT, SESS_ICON_COPY,
                                      SESS_ICON_PASTE, SESS_ICON_DELETE, SESS_ICON_PROPS};
            for (int i = 0; i < (int)(sizeof icon_kinds / sizeof icon_kinds[0]); i++) {
                int k = icon_kinds[i];
                d->icon_bmp[k] = sess_render_icon(d->icon_sz, (SessIconKind)k, false);
                d->icon_dis[k] = sess_render_icon(d->icon_sz, (SessIconKind)k, true);
            }
            const int btn_ids[9] = {IDC_SESS_NEW,  IDC_SESS_OPEN_DIR, IDC_SESS_UP,    IDC_SESS_REFRESH,
                                    IDC_SESS_CUT,  IDC_SESS_COPY,     IDC_SESS_PASTE, IDC_SESS_DELETE,
                                    IDC_SESS_PROPS};
            for (int i = 0; i < 9; i++) {
                HWND b = GetDlgItem(dlg, btn_ids[i]);
                if (b) SetWindowSubclass(b, sess_btn_subclass, (UINT_PTR)btn_ids[i], (DWORD_PTR)d);
            }
            SetWindowSubclass(lv, sess_list_subclass, 1, (DWORD_PTR)d);
            if (g_app.cfg) {
                SendDlgItemMessageW(dlg, IDC_SESS_AUTOSHOW, BM_SETCHECK,
                                    g_app.cfg->sessions_show_on_startup ? BST_CHECKED : BST_UNCHECKED, 0);
            }
            d->cwd[0] = 0;
            d->drag_profile = -1;
            sessions_list_fill(d, dlg);
            SetFocus(lv);
            return FALSE;
        }
        case WM_DESTROY:
            if (d) {
                if (d->tip && IsWindow(d->tip)) DestroyWindow(d->tip);
                d->tip = NULL;
                if (d->iml) {
                    ImageList_Destroy(d->iml);
                    d->iml = NULL;
                }
                for (int i = 0; i < SESS_ICON_COUNT; i++) {
                    if (d->icon_bmp[i]) {
                        DeleteObject(d->icon_bmp[i]);
                        d->icon_bmp[i] = NULL;
                    }
                    if (d->icon_dis[i]) {
                        DeleteObject(d->icon_dis[i]);
                        d->icon_dis[i] = NULL;
                    }
                }
            }
            return FALSE;
        case WM_DRAWITEM: {
            DRAWITEMSTRUCT *di = (DRAWITEMSTRUCT *)lp;
            if (!di) return FALSE;
            int id = (int)di->CtlID;
            int ikind = -1;
            const wchar_t *label = NULL;
            switch (id) {
                case IDC_SESS_NEW:
                    ikind = SESS_ICON_NEW;
                    label = L"新建";
                    break;
                case IDC_SESS_CUT: ikind = SESS_ICON_CUT; break;
                case IDC_SESS_COPY: ikind = SESS_ICON_COPY; break;
                case IDC_SESS_PASTE: ikind = SESS_ICON_PASTE; break;
                case IDC_SESS_DELETE: ikind = SESS_ICON_DELETE; break;
                case IDC_SESS_PROPS:
                    ikind = SESS_ICON_PROPS;
                    label = L"属性";
                    break;
                case IDC_SESS_OPEN_DIR: ikind = SESS_ICON_FOLDER; break;
                case IDC_SESS_UP: ikind = SESS_ICON_UP; break;
                case IDC_SESS_REFRESH: ikind = SESS_ICON_REFRESH; break;
                default: return FALSE;
            }
            int dpi = g_app.dpi > 0 ? g_app.dpi : 96;
            bool pressed = (di->itemState & ODS_SELECTED) != 0;
            bool disabled = (di->itemState & ODS_DISABLED) != 0;
            bool hot = d && d->hover_id == id && !pressed && !disabled;
            HDC dc = di->hDC;
            RECT r = di->rcItem;
            FillRect(dc, &r, GetSysColorBrush(COLOR_BTNFACE));
            COLORREF fill, border;
            if (disabled) {
                fill = RGB(246, 246, 246);
                border = RGB(228, 228, 228);
            } else if (pressed) {
                fill = RGB(209, 228, 247);
                border = RGB(107, 161, 212);
            } else if (hot) {
                fill = RGB(238, 245, 253);
                border = RGB(147, 190, 232);
            } else {
                fill = RGB(252, 252, 252);
                border = RGB(213, 219, 226);
            }
            int rad = MulDiv(3, dpi, 96);
            if (rad < 2) rad = 2;
            HBRUSH br = CreateSolidBrush(fill);
            HPEN pen = CreatePen(PS_SOLID, 1, border);
            HGDIOBJ ob = SelectObject(dc, br);
            HGDIOBJ op = SelectObject(dc, pen);
            RoundRect(dc, r.left, r.top, r.right - 1, r.bottom - 1, rad, rad);
            SelectObject(dc, ob);
            SelectObject(dc, op);
            DeleteObject(br);
            DeleteObject(pen);
            int h = r.bottom - r.top;
            int isz = d && d->icon_sz > 0 ? d->icon_sz : MulDiv(16, dpi, 96);
            int iy = r.top + (h - isz) / 2;
            HBITMAP bmp = NULL;
            if (d) {
                bmp = disabled ? d->icon_dis[ikind] : d->icon_bmp[ikind];
                if (!bmp) bmp = d->icon_bmp[ikind];
            }
            if (label) {
                int pad = MulDiv(8, dpi, 96);
                int gap = MulDiv(5, dpi, 96);
                int ix = r.left + pad;
                sess_draw_bitmap(dc, bmp, ix, iy, isz, isz);
                RECT tr = {ix + isz + gap, r.top, r.right - pad, r.bottom};
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, disabled ? RGB(165, 169, 175) : RGB(38, 44, 52));
                HFONT hf = (HFONT)SendMessageW(dlg, WM_GETFONT, 0, 0);
                HGDIOBJ of = SelectObject(dc, hf ? hf : GetStockObject(DEFAULT_GUI_FONT));
                DrawTextW(dc, label, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
                SelectObject(dc, of);
            } else {
                int ix = r.left + ((r.right - r.left) - isz) / 2;
                sess_draw_bitmap(dc, bmp, ix, iy, isz, isz);
            }
            return TRUE;
        }
        case WM_MOUSEMOVE:
            if (d && d->dragging) {
                HWND lv = GetDlgItem(dlg, IDC_SESS_LIST);
                POINT pt = {(short)LOWORD(lp), (short)HIWORD(lp)};
                POINT lpt = pt;
                ClientToScreen(dlg, &pt);
                MapWindowPoints(dlg, lv, &lpt, 1);
                if (d->iml) ImageList_DragMove(pt.x, pt.y);
                LVHITTESTINFO hti;
                memset(&hti, 0, sizeof hti);
                hti.pt = lpt;
                int item = (int)SendMessageW(lv, LVM_HITTEST, 0, (LPARAM)&hti);
                d->drop_item = item;
                return TRUE;
            }
            break;
        case WM_LBUTTONUP:
            if (d && d->dragging) {
                sessions_drag_drop(d, dlg, lp);
                return TRUE;
            }
            break;
        case WM_CAPTURECHANGED:
            if (d && d->dragging) {
                if (d->iml) ImageList_EndDrag();
                ImageList_DragLeave(GetDlgItem(dlg, IDC_SESS_LIST));
                d->dragging = false;
                d->drag_profile = -1;
                d->drop_item = -1;
            }
            return TRUE;
        case WM_NOTIFY: {
            NMHDR *nm = (NMHDR *)lp;
            if (!nm || nm->idFrom != IDC_SESS_LIST) return FALSE;
            if (nm->code == NM_DBLCLK) {
                NMLISTVIEW *nmv = (NMLISTVIEW *)lp;
                if (nmv->iItem >= 0 && d) {
                    HWND lv = GetDlgItem(dlg, IDC_SESS_LIST);
                    int target = sessions_row_lparam(lv, nmv->iItem);
                    if (target == SESS_LPARAM_PARENT) {
                        char up[128];
                        sess_parent_folder(d->cwd, up, sizeof up);
                        sessions_navigate(d, dlg, up);
                    } else if (target <= SESS_LPARAM_FOLDER_BASE) {
                        int fi = SESS_LPARAM_FOLDER_BASE - target;
                        if (fi >= 0 && fi < d->folder_count) sessions_navigate(d, dlg, d->folders[fi]);
                    } else if (target >= 0) {
                        sessions_select_row(dlg, nmv->iItem);
                        SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), 0);
                    }
                }
                return TRUE;
            }
            if (nm->code == LVN_ITEMCHANGED) {
                NMLISTVIEW *nmv = (NMLISTVIEW *)lp;
                if (nmv->iItem >= 0 && (nmv->uChanged & LVIF_STATE) &&
                    ((nmv->uNewState & LVIS_SELECTED) != (nmv->uOldState & LVIS_SELECTED))) {
                    sessions_update_ok(dlg);
                }
                return FALSE;
            }
            if (nm->code == NM_RCLICK) {
                NMLISTVIEW *nmv = (NMLISTVIEW *)lp;
                int item = nmv->iItem;
                if (item >= 0 && d) {
                    int pi = sessions_row_lparam(GetDlgItem(dlg, IDC_SESS_LIST), item);
                    if (pi >= 0) {
                        sessions_select_row(dlg, item);
                        g_app.panel_selected = pi;
                        sessions_context_menu(d, dlg, pi);
                    }
                }
                return TRUE;
            }
            if (nm->code == LVN_BEGINDRAG) {
                NMLISTVIEW *nmv = (NMLISTVIEW *)lp;
                if (nmv->iItem >= 0 && d && d->iml) {
                    HWND lv = GetDlgItem(dlg, IDC_SESS_LIST);
                    int pi = sessions_row_lparam(lv, nmv->iItem);
                    if (pi >= 0) {
                        d->dragging = true;
                        d->drag_profile = pi;
                        d->drag_item = nmv->iItem;
                        d->drop_item = -1;
                        int isz = MulDiv(16, g_app.dpi > 0 ? g_app.dpi : 96, 96);
                        if (isz < 12) isz = 12;
                        if (ImageList_BeginDrag(d->iml, 1, isz / 2, isz / 2)) {
                            POINT pt;
                            GetCursorPos(&pt);
                            ScreenToClient(lv, &pt);
                            ImageList_DragEnter(lv, pt.x, pt.y);
                        }
                        SetCapture(dlg);
                        return TRUE;
                    }
                }
                return FALSE;
            }
            return FALSE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == IDC_SESS_NEW) {
                if (d) {
                    dialogs_show_session_in_folder(dlg, -1, d->cwd);
                    sessions_list_fill(d, dlg);
                }
                return TRUE;
            }
            if (id == IDC_SESS_OPEN_DIR) {
                if (d) sessions_open_folder_disk(d, dlg);
                return TRUE;
            }
            if (id == IDC_SESS_UP) {
                if (d && d->cwd[0]) {
                    char up[128];
                    sess_parent_folder(d->cwd, up, sizeof up);
                    sessions_navigate(d, dlg, up);
                }
                return TRUE;
            }
            if (id == IDC_SESS_REFRESH) {
                if (d) {
                    if (g_app.cfg) config_load_sessions_from_dir(g_app.cfg, NULL);
                    sessions_list_fill(d, dlg);
                }
                return TRUE;
            }
            if (id == IDC_SESS_CUT || id == IDC_SESS_COPY) {
                int pi = sessions_selected_profile(dlg);
                if (d && g_app.cfg && pi >= 0 && pi < g_app.cfg->profile_count) {
                    str_copy(d->clip_id, sizeof d->clip_id, g_app.cfg->profiles[pi].id);
                    d->clip_cut = (id == IDC_SESS_CUT);
                    sessions_update_ok(dlg);
                }
                return TRUE;
            }
            if (id == IDC_SESS_PASTE) {
                if (d && g_app.cfg) {
                    Config *cfg = g_app.cfg;
                    int src = config_find_profile_by_id(cfg, d->clip_id);
                    if (src >= 0 && src < cfg->profile_count) {
                        bool changed = false;
                        char sel_id[PLEX_PROFILE_ID_LEN] = "";
                        if (d->clip_cut) {
                            str_copy(sel_id, sizeof sel_id, cfg->profiles[src].id);
                            if (!str_ieq(cfg->profiles[src].folder, d->cwd)) {
                                StrBuf err;
                                sb_init(&err);
                                if (sessions_move_profile(cfg, src, d->cwd, &err)) changed = true;
                                else show_err_box(dlg, L"粘贴会话", &err, L"无法移动会话。");
                                sb_free(&err);
                            }
                            d->clip_id[0] = 0;
                            d->clip_cut = false;
                        } else {
                            Profile np = cfg->profiles[src];
                            char base[128];
                            str_copy(base, sizeof base, np.name);
                            char name[128] = "";
                            for (int n = 1; n < 1000; n++) {
                                if (n == 1) snprintf(name, sizeof name, "%.100s - 副本", base);
                                else snprintf(name, sizeof name, "%.100s - 副本 (%d)", base, n);
                                if (config_find_profile_by_name_in_folder(cfg, name, d->cwd) < 0) break;
                            }
                            str_copy(np.name, sizeof np.name, name);
                            str_copy(np.folder, sizeof np.folder, d->cwd);
                            np.id[0] = 0;
                            StrBuf err;
                            sb_init(&err);
                            if (profile_add(cfg, &np, &err)) {
                                str_copy(sel_id, sizeof sel_id, np.id);
                                changed = true;
                            } else {
                                show_err_box(dlg, L"粘贴会话", &err, L"无法复制会话。");
                            }
                            sb_free(&err);
                        }
                        if (changed) {
                            int ni = sel_id[0] ? config_find_profile_by_id(cfg, sel_id) : -1;
                            if (ni >= 0) g_app.panel_selected = ni;
                            App_PanelRebuild();
                            App_RefreshChrome();
                            sessions_list_fill(d, dlg);
                            if (ni >= 0) sessions_select_profile_row(dlg, ni);
                        }
                        sessions_update_ok(dlg);
                    } else {
                        d->clip_id[0] = 0;
                        d->clip_cut = false;
                        sessions_update_ok(dlg);
                    }
                }
                return TRUE;
            }
            if (id == IDC_SESS_DELETE) {
                int pi = sessions_selected_profile(dlg);
                if (d && g_app.cfg && pi >= 0 && pi < g_app.cfg->profile_count) {
                    Config *cfg = g_app.cfg;
                    char del_id[PLEX_PROFILE_ID_LEN];
                    str_copy(del_id, sizeof del_id, cfg->profiles[pi].id);
                    wchar_t *wn = utf8_to_wide(cfg->profiles[pi].name);
                    wchar_t msg[512];
                    _snwprintf(msg, 512, L"确定要删除会话 \"%ls\" 吗？", wn ? wn : L"");
                    msg[511] = 0;
                    free(wn);
                    if (MessageBoxW(dlg, msg, L"删除会话", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                        if (profile_delete(cfg, pi)) {
                            if (str_ieq(d->clip_id, del_id)) {
                                d->clip_id[0] = 0;
                                d->clip_cut = false;
                            }
                            if (g_app.panel_selected >= cfg->profile_count)
                                g_app.panel_selected = cfg->profile_count - 1;
                            App_PanelRebuild();
                            App_RefreshChrome();
                            sessions_list_fill(d, dlg);
                        } else {
                            MessageBoxW(dlg, L"无法删除会话文件（文件可能正被其他程序占用）。",
                                        L"删除会话", MB_OK | MB_ICONWARNING);
                        }
                    }
                }
                return TRUE;
            }
            if (id == IDC_SESS_PROPS) {
                int pi = sessions_selected_profile(dlg);
                if (d && g_app.cfg && pi >= 0 && pi < g_app.cfg->profile_count) {
                    dialogs_show_session(dlg, pi);
                    sessions_list_fill(d, dlg);
                }
                return TRUE;
            }
            if (id == IDOK) {
                int pi = sessions_selected_profile(dlg);
                if (pi < 0 || !g_app.cfg || pi >= g_app.cfg->profile_count) {
                    MessageBeep(MB_ICONWARNING);
                    return TRUE;
                }
                sessions_save_autoshow(dlg);
                EndDialog(dlg, (INT_PTR)(pi + 1));
                return TRUE;
            }
            if (id == IDCANCEL) {
                sessions_save_autoshow(dlg);
                EndDialog(dlg, 0);
                return TRUE;
            }
            break;
        }
        case WM_CLOSE:
            sessions_save_autoshow(dlg);
            EndDialog(dlg, 0);
            return TRUE;
        default:
            break;
    }
    return FALSE;
}

void dialogs_show_sessions(HWND parent) {
    SessionsDlg *d = xcalloc(1, sizeof *d);
    if (!d) return;
    d->drag_profile = -1;
    INT_PTR r = DialogBoxParamW(g_app.inst, MAKEINTRESOURCEW(IDD_SESSIONS), parent, sessions_proc, (LPARAM)d);
    if (d->iml) ImageList_Destroy(d->iml);
    free(d);
    if (r > 0 && g_app.cfg) {
        int idx = (int)(r - 1);
        if (idx >= 0 && idx < g_app.cfg->profile_count) {
            App_ConnectInActivePaneOrNewTab(&g_app.cfg->profiles[idx], true);
        }
    }
}

/* ---------------- find dialog (modeless) ---------------- */

typedef struct {
    Pane *pane;
} FindDlg;

static HWND g_find_dlg = NULL;
static FindDlg g_find_dlg_data;
static char g_find_history[16][256];
static int g_find_hist_count = 0;

static void find_hist_add(const char *q) {
    if (!q || !q[0]) return;
    int found = -1;
    for (int i = 0; i < g_find_hist_count; i++) {
        if (strcmp(g_find_history[i], q) == 0) {
            found = i;
            break;
        }
    }
    if (found == 0) return;
    int n = found > 0 ? found : g_find_hist_count;
    if (n > 15) n = 15;
    if (n > 0) memmove(g_find_history[1], g_find_history[0], (size_t)n * sizeof(g_find_history[0]));
    str_copy(g_find_history[0], sizeof g_find_history[0], q);
    if (found < 0 && g_find_hist_count < 16) g_find_hist_count++;
}

static void find_read_inputs(HWND dlg, char *query, size_t cap, int *flags) {
    get_utf8_text(dlg, IDC_FIND_TEXT, query, cap);
    trim_inplace(query);
    int f = 0;
    if (IsDlgButtonChecked(dlg, IDC_FIND_CASE) == BST_CHECKED) f |= PLEX_FIND_CASE;
    if (IsDlgButtonChecked(dlg, IDC_FIND_REGEX) == BST_CHECKED) f |= PLEX_FIND_REGEX;
    if (flags) *flags = f;
}

static void find_update_buttons(HWND dlg) {
    wchar_t buf[256];
    buf[0] = 0;
    GetDlgItemTextW(dlg, IDC_FIND_TEXT, buf, 256);
    EnableWindow(GetDlgItem(dlg, IDC_FIND_NEXT), buf[0] != 0);
}

static void find_do_search(HWND dlg, FindDlg *d) {
    char q[256];
    q[0] = 0;
    int flags = 0;
    find_read_inputs(dlg, q, sizeof q, &flags);
    if (!q[0]) {
        SetFocus(GetDlgItem(dlg, IDC_FIND_TEXT));
        return;
    }
    find_hist_add(q);
    Pane *p = App_ActivePane();
    if (!p || !p->hwnd || !IsWindow(p->hwnd)) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    bool backward = IsDlgButtonChecked(dlg, IDC_FIND_UP) == BST_CHECKED;
    if (d) d->pane = p;
    if (!pane_find(p, q, flags, backward, true)) {
        MessageBoxW(dlg, L"未找到匹配项。", L"查找", MB_OK | MB_ICONINFORMATION);
    }
}

static INT_PTR CALLBACK find_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    FindDlg *d = (FindDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
        case WM_INITDIALOG: {
            d = (FindDlg *)lp;
            SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)d);
            center_dialog(dlg);
            HWND combo = GetDlgItem(dlg, IDC_FIND_TEXT);
            Pane *p = d ? d->pane : App_ActivePane();
            const char *cur = p && p->find_query[0] ? p->find_query : NULL;
            if (cur && cur[0]) find_hist_add(cur);
            for (int i = 0; i < g_find_hist_count; i++) {
                wchar_t *w = utf8_to_wide(g_find_history[i]);
                if (w && w[0]) SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)w);
                free(w);
            }
            if (cur && cur[0]) {
                wchar_t *w = utf8_to_wide(cur);
                SetWindowTextW(combo, w ? w : L"");
                free(w);
            } else if (g_find_hist_count > 0) {
                wchar_t *w = utf8_to_wide(g_find_history[0]);
                SetWindowTextW(combo, w ? w : L"");
                free(w);
            }
            int flags = p ? p->find_flags : 0;
            CheckDlgButton(dlg, IDC_FIND_CASE, (flags & PLEX_FIND_CASE) ? BST_CHECKED : BST_UNCHECKED);
            CheckDlgButton(dlg, IDC_FIND_REGEX, (flags & PLEX_FIND_REGEX) ? BST_CHECKED : BST_UNCHECKED);
            bool up = p ? p->find_backward : true;
            CheckDlgButton(dlg, IDC_FIND_UP, up ? BST_CHECKED : BST_UNCHECKED);
            CheckDlgButton(dlg, IDC_FIND_DOWN, up ? BST_UNCHECKED : BST_CHECKED);
            find_update_buttons(dlg);
            return TRUE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id == IDC_FIND_TEXT) {
                if (code == CBN_EDITCHANGE || code == EN_CHANGE || code == CBN_SELCHANGE) find_update_buttons(dlg);
                return FALSE;
            }
            if (id == IDOK || (id == IDC_FIND_NEXT && code == BN_CLICKED)) {
                find_do_search(dlg, d);
                return TRUE;
            }
            if (id == IDCANCEL) {
                DestroyWindow(dlg);
                return TRUE;
            }
            break;
        }
        case WM_CLOSE:
            DestroyWindow(dlg);
            return TRUE;
        case WM_DESTROY:
            if (g_find_dlg == dlg) g_find_dlg = NULL;
            break;
        default:
            break;
    }
    return FALSE;
}

void dialogs_show_find(HWND parent, Pane *p) {
    if (!p) return;
    if (g_find_dlg && IsWindow(g_find_dlg)) {
        g_find_dlg_data.pane = p;
        ShowWindow(g_find_dlg, SW_SHOWNORMAL);
        SetForegroundWindow(g_find_dlg);
        HWND combo = GetDlgItem(g_find_dlg, IDC_FIND_TEXT);
        if (combo) {
            SetFocus(combo);
            SendMessageW(combo, CB_SETEDITSEL, 0, MAKELPARAM(0, -1));
        }
        return;
    }
    memset(&g_find_dlg_data, 0, sizeof g_find_dlg_data);
    g_find_dlg_data.pane = p;
    g_find_dlg = CreateDialogParamW(g_app.inst, MAKEINTRESOURCEW(IDD_FIND), parent ? parent : g_app.main, find_proc,
                                    (LPARAM)&g_find_dlg_data);
    if (!g_find_dlg) return;
    ShowWindow(g_find_dlg, SW_SHOW);
    HWND combo = GetDlgItem(g_find_dlg, IDC_FIND_TEXT);
    if (combo) {
        SetFocus(combo);
        SendMessageW(combo, CB_SETEDITSEL, 0, MAKELPARAM(0, -1));
    }
}

void dialogs_find_close(void) {
    if (g_find_dlg && IsWindow(g_find_dlg)) DestroyWindow(g_find_dlg);
    g_find_dlg = NULL;
}

void dialogs_find_close_for_pane(Pane *p) {
    if (g_find_dlg && IsWindow(g_find_dlg) && g_find_dlg_data.pane == p) {
        DestroyWindow(g_find_dlg);
        g_find_dlg = NULL;
    }
}

bool dialogs_find_handle_msg(MSG *msg) {
    if (!msg) return false;
    if (!g_find_dlg || !IsWindow(g_find_dlg)) {
        g_find_dlg = NULL;
        return false;
    }
    if (msg->hwnd != g_find_dlg && !IsChild(g_find_dlg, msg->hwnd)) return false;
    if (msg->message == WM_KEYDOWN) {
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (ctrl && msg->wParam == 'F') {
            HWND combo = GetDlgItem(g_find_dlg, IDC_FIND_TEXT);
            if (combo) {
                SetFocus(combo);
                SendMessageW(combo, CB_SETEDITSEL, 0, MAKELPARAM(0, -1));
            }
            return true;
        }
        if (msg->wParam == VK_F3) {
            find_do_search(g_find_dlg, &g_find_dlg_data);
            return true;
        }
    }
    return IsDialogMessageW(g_find_dlg, msg) != FALSE;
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
