#include "ui/app.h"
#include "core/config.h"
#include "core/util.h"
#include "ui/resource.h"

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

static void set_utf8_text(HWND dlg, int id, const char *text) {
    wchar_t *w = utf8_to_wide(text ? text : "");
    SetDlgItemTextW(dlg, id, w);
    free(w);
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

/* ---------------- session properties dialog ---------------- */

typedef struct {
    int index;
    Profile p;
    char password[512];
    char passphrase[512];
} SessionDlg;

static void session_update_auth_controls(HWND dlg, int method) {
    BOOL pw = method == PLEX_AUTH_PASSWORD;
    BOOL key = method == PLEX_AUTH_PUBLICKEY;
    EnableWindow(GetDlgItem(dlg, IDC_PASSWORD), pw);
    EnableWindow(GetDlgItem(dlg, IDC_REMEMBER), pw);
    EnableWindow(GetDlgItem(dlg, IDC_KEYFILE), key);
    EnableWindow(GetDlgItem(dlg, IDC_BROWSE_KEY), key);
    EnableWindow(GetDlgItem(dlg, IDC_PASSPHRASE), key);
    EnableWindow(GetDlgItem(dlg, IDC_REMEMBER_PASS), key);
}

static INT_PTR CALLBACK session_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    SessionDlg *d = (SessionDlg *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg) {
        case WM_INITDIALOG: {
            d = (SessionDlg *)lp;
            SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)d);
            center_dialog(dlg);
            SetWindowTextW(dlg, L"会话属性");
            set_utf8_text(dlg, IDC_NAME, d->p.name);
            set_utf8_text(dlg, IDC_FOLDER, d->p.folder);
            set_utf8_text(dlg, IDC_HOST, d->p.host);
            wchar_t num[16];
            _snwprintf(num, 16, L"%d", d->p.port > 0 ? d->p.port : 22);
            SetDlgItemTextW(dlg, IDC_PORT, num);
            set_utf8_text(dlg, IDC_USER, d->p.username);

            HWND auth = GetDlgItem(dlg, IDC_AUTH);
            SendMessageW(auth, CB_ADDSTRING, 0, (LPARAM)L"密码 (password)");
            SendMessageW(auth, CB_ADDSTRING, 0, (LPARAM)L"公钥 (publickey)");
            SendMessageW(auth, CB_ADDSTRING, 0, (LPARAM)L"键盘交互 (keyboard-interactive)");
            int am = d->p.auth_method;
            if (am < 0 || am > 2) am = 0;
            SendMessageW(auth, CB_SETCURSEL, (WPARAM)am, 0);

            set_utf8_text(dlg, IDC_PASSWORD, d->password);
            CheckDlgButton(dlg, IDC_REMEMBER, d->p.remember_password ? BST_CHECKED : BST_UNCHECKED);
            set_utf8_text(dlg, IDC_KEYFILE, d->p.key_path);
            set_utf8_text(dlg, IDC_PASSPHRASE, d->passphrase);
            CheckDlgButton(dlg, IDC_REMEMBER_PASS, d->p.remember_passphrase ? BST_CHECKED : BST_UNCHECKED);

            CheckDlgButton(dlg, IDC_LOG_AUTO, d->p.log_auto ? BST_CHECKED : BST_UNCHECKED);
            HWND lf = GetDlgItem(dlg, IDC_LOGFMT);
            SendMessageW(lf, CB_ADDSTRING, 0, (LPARAM)L"文本 (TXT)");
            SendMessageW(lf, CB_ADDSTRING, 0, (LPARAM)L"网页 (HTML)");
            SendMessageW(lf, CB_SETCURSEL, (WPARAM)(d->p.log_format == PLEX_LOG_HTML ? 1 : 0), 0);
            CheckDlgButton(dlg, IDC_LOG_TS, d->p.log_timestamps ? BST_CHECKED : BST_UNCHECKED);
            char eff[600];
            if (d->p.log_dir[0]) str_copy(eff, sizeof eff, d->p.log_dir);
            else config_effective_log_dir(g_app.cfg, NULL, eff, sizeof eff);
            set_utf8_text(dlg, IDC_LOGDIR, eff);

            session_update_auth_controls(dlg, am);
            SendDlgItemMessageW(dlg, IDC_NAME, EM_SETSEL, 0, -1);
            SetFocus(GetDlgItem(dlg, IDC_NAME));
            return FALSE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id == IDC_AUTH && code == CBN_SELCHANGE) {
                int sel = (int)SendDlgItemMessageW(dlg, IDC_AUTH, CB_GETCURSEL, 0, 0);
                session_update_auth_controls(dlg, sel);
                return TRUE;
            }
            if (id == IDC_BROWSE_KEY && code == BN_CLICKED) {
                wchar_t path[MAX_PATH];
                GetDlgItemTextW(dlg, IDC_KEYFILE, path, MAX_PATH);
                if (dialogs_browse_key(dlg, path, MAX_PATH)) SetDlgItemTextW(dlg, IDC_KEYFILE, path);
                return TRUE;
            }
            if (id == IDC_BROWSE_LOG && code == BN_CLICKED) {
                wchar_t path[MAX_PATH];
                GetDlgItemTextW(dlg, IDC_LOGDIR, path, MAX_PATH);
                if (dialogs_browse_folder(dlg, path, MAX_PATH)) SetDlgItemTextW(dlg, IDC_LOGDIR, path);
                return TRUE;
            }
            if (id == IDOK) {
                Profile np = d->p;
                get_utf8_text(dlg, IDC_NAME, np.name, sizeof np.name);
                get_utf8_text(dlg, IDC_FOLDER, np.folder, sizeof np.folder);
                get_utf8_text(dlg, IDC_HOST, np.host, sizeof np.host);
                get_utf8_text(dlg, IDC_USER, np.username, sizeof np.username);
                trim_inplace(np.name);
                trim_inplace(np.folder);
                trim_inplace(np.host);
                trim_inplace(np.username);
                BOOL ok = FALSE;
                unsigned port = GetDlgItemInt(dlg, IDC_PORT, &ok, FALSE);
                np.port = ok ? (int)port : 0;
                np.auth_method = (int)SendDlgItemMessageW(dlg, IDC_AUTH, CB_GETCURSEL, 0, 0);
                if (np.auth_method < 0) np.auth_method = 0;
                get_utf8_text(dlg, IDC_KEYFILE, np.key_path, sizeof np.key_path);
                trim_inplace(np.key_path);
                np.log_auto = IsDlgButtonChecked(dlg, IDC_LOG_AUTO) == BST_CHECKED;
                np.log_format = (int)SendDlgItemMessageW(dlg, IDC_LOGFMT, CB_GETCURSEL, 0, 0) == 1 ? PLEX_LOG_HTML : PLEX_LOG_TXT;
                np.log_timestamps = IsDlgButtonChecked(dlg, IDC_LOG_TS) == BST_CHECKED;
                get_utf8_text(dlg, IDC_LOGDIR, np.log_dir, sizeof np.log_dir);
                trim_inplace(np.log_dir);

                StrBuf err;
                sb_init(&err);
                if (!np.name[0]) sb_append_str(&err, "会话名称不能为空。");
                else if (!np.host[0]) sb_append_str(&err, "主机地址不能为空。");
                else if (!np.username[0]) sb_append_str(&err, "用户名不能为空。");
                else if (!ok || port < 1 || port > 65535) sb_append_str(&err, "端口必须是 1-65535 之间的数字。");
                else if (np.auth_method == PLEX_AUTH_PUBLICKEY && !np.key_path[0]) sb_append_str(&err, "公钥认证需要选择私钥文件。");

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
                    get_utf8_text(dlg, IDC_PASSWORD, pw, sizeof pw);
                    get_utf8_text(dlg, IDC_PASSPHRASE, pp, sizeof pp);
                    bool rem = IsDlgButtonChecked(dlg, IDC_REMEMBER) == BST_CHECKED;
                    bool remp = IsDlgButtonChecked(dlg, IDC_REMEMBER_PASS) == BST_CHECKED;
                    profile_set_password(&np, pw, rem && np.auth_method == PLEX_AUTH_PASSWORD);
                    profile_set_passphrase(&np, pp, remp && np.auth_method == PLEX_AUTH_PUBLICKEY);
                    SecureZeroMemory(pw, sizeof pw);
                    SecureZeroMemory(pp, sizeof pp);
                    bool saved;
                    if (d->index < 0) saved = profile_add(g_app.cfg, &np, &err);
                    else saved = profile_update(g_app.cfg, d->index, &np, &err);
                    if (saved) {
                        App_SaveConfig();
                        App_PanelRebuild();
                        if (d->index < 0) g_app.panel_selected = g_app.cfg->profile_count - 1;
                        App_RefreshChrome();
                        EndDialog(dlg, 1);
                        sb_free(&err);
                        return TRUE;
                    }
                }
                wchar_t *wmsg = utf8_to_wide(err.data ? err.data : "保存失败");
                MessageBoxW(dlg, wmsg, L"会话属性", MB_OK | MB_ICONWARNING);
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
            if (!d->echo) SendDlgItemMessageW(dlg, IDC_PROMPT_EDIT, EM_SETPASSWORDCHAR, (WPARAM)L'\u25CF', 0);
            SetFocus(GetDlgItem(dlg, IDC_PROMPT_EDIT));
            return FALSE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == IDOK) {
                if (d && d->out && d->cap) {
                    GetDlgItemTextW(dlg, IDC_PROMPT_EDIT, d->out, (int)d->cap);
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
    d.out = out;
    d.cap = cap;
    INT_PTR r = DialogBoxParamW(g_app.inst, MAKEINTRESOURCEW(IDD_PROMPT), parent, prompt_proc, (LPARAM)&d);
    return r == 1;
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
