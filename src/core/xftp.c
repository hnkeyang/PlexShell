#include "core/xftp.h"
#include "core/xsh.h"

#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static void set_err(char *err, size_t cap, const char *msg) {
    if (err && cap) str_copy(err, cap, msg ? msg : "");
}

/* ---------------- path helpers ---------------- */

static bool file_exists_w(const wchar_t *path) {
    if (!path || !path[0]) return false;
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool try_exe_candidate(const wchar_t *candidate, wchar_t *out, size_t cap) {
    if (!candidate || !candidate[0] || !out || cap == 0) return false;
    wchar_t expanded[MAX_PATH * 2];
    expanded[0] = 0;
    if (candidate[0] == L'\"') {
        const wchar_t *q = candidate + 1;
        const wchar_t *end = wcschr(q, L'\"');
        size_t n = end ? (size_t)(end - q) : wcslen(q);
        if (n >= sizeof expanded / sizeof expanded[0]) n = sizeof expanded / sizeof expanded[0] - 1;
        wmemcpy(expanded, q, n);
        expanded[n] = 0;
    } else {
        DWORD n = ExpandEnvironmentStringsW(candidate, expanded, (DWORD)(sizeof expanded / sizeof expanded[0]));
        if (n == 0 || n >= sizeof expanded / sizeof expanded[0]) {
            wcsncpy(expanded, candidate, sizeof expanded / sizeof expanded[0] - 1);
            expanded[sizeof expanded / sizeof expanded[0] - 1] = 0;
        }
    }
    wchar_t full[MAX_PATH];
    DWORD a = GetFileAttributesW(expanded);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
        _snwprintf(full, MAX_PATH, L"%ls\\Xftp.exe", expanded);
        full[MAX_PATH - 1] = 0;
    } else {
        wcsncpy(full, expanded, MAX_PATH - 1);
        full[MAX_PATH - 1] = 0;
    }
    if (!file_exists_w(full)) return false;
    wcsncpy(out, full, cap - 1);
    out[cap - 1] = 0;
    return true;
}

static bool reg_query_str(HKEY root, const wchar_t *subkey, const wchar_t *value, wchar_t *out, size_t cap) {
    HKEY k = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    wchar_t buf[MAX_PATH * 2];
    DWORD sz = (DWORD)(sizeof buf);
    DWORD type = 0;
    LONG r = RegQueryValueExW(k, value, NULL, &type, (LPBYTE)buf, &sz);
    RegCloseKey(k);
    if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || sz < sizeof(wchar_t)) return false;
    size_t n = sz / sizeof(wchar_t);
    if (n >= sizeof buf / sizeof buf[0]) n = sizeof buf / sizeof buf[0] - 1;
    buf[n] = 0;
    if (type == REG_EXPAND_SZ) {
        wchar_t exp[MAX_PATH * 2];
        DWORD en = ExpandEnvironmentStringsW(buf, exp, (DWORD)(sizeof exp / sizeof exp[0]));
        if (en > 0 && en < sizeof exp / sizeof exp[0]) {
            wcsncpy(buf, exp, sizeof buf / sizeof buf[0] - 1);
            buf[sizeof buf / sizeof buf[0] - 1] = 0;
        }
    }
    wcsncpy(out, buf, cap - 1);
    out[cap - 1] = 0;
    return out[0] != 0;
}

static bool reg_enum_versions(HKEY root, const wchar_t *base, wchar_t *out, size_t cap) {
    HKEY k = NULL;
    if (RegOpenKeyExW(root, base, 0, KEY_READ | KEY_ENUMERATE_SUB_KEYS, &k) != ERROR_SUCCESS) return false;
    bool found = false;
    for (DWORD idx = 0; !found; idx++) {
        wchar_t name[64];
        DWORD nl = (DWORD)(sizeof name / sizeof name[0]);
        LONG r = RegEnumKeyExW(k, idx, name, &nl, NULL, NULL, NULL, NULL);
        if (r != ERROR_SUCCESS) break;
        wchar_t sub[256];
        _snwprintf(sub, sizeof sub / sizeof sub[0], L"%ls\\%ls", base, name);
        sub[sizeof sub / sizeof sub[0] - 1] = 0;
        wchar_t val[MAX_PATH];
        if (!reg_query_str(root, sub, L"Path", val, MAX_PATH)) continue;
        if (try_exe_candidate(val, out, cap)) found = true;
    }
    RegCloseKey(k);
    return found;
}

static bool search_under_env(const wchar_t *envname, wchar_t *out, size_t cap) {
    const wchar_t *root = _wgetenv(envname);
    if (!root || !root[0]) return false;
    wchar_t pattern[MAX_PATH];
    _snwprintf(pattern, MAX_PATH, L"%ls\\NetSarang\\Xftp*", root);
    pattern[MAX_PATH - 1] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        wchar_t candidate[MAX_PATH];
        _snwprintf(candidate, MAX_PATH, L"%ls\\NetSarang\\%ls\\Xftp.exe", root, fd.cFileName);
        candidate[MAX_PATH - 1] = 0;
        if (file_exists_w(candidate)) {
            wcsncpy(out, candidate, cap - 1);
            out[cap - 1] = 0;
            found = true;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

bool xftp_find_exe(wchar_t *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = 0;
    static const wchar_t *const app_paths[] = {
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\Xftp.exe",
        L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\App Paths\\Xftp.exe",
    };
    const HKEY roots[] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};
    for (int r = 0; r < 2; r++) {
        wchar_t val[MAX_PATH];
        if (reg_query_str(roots[r], app_paths[0], NULL, val, MAX_PATH) ||
            reg_query_str(roots[r], app_paths[1], NULL, val, MAX_PATH)) {
            if (try_exe_candidate(val, out, cap)) return true;
        }
    }
    static const wchar_t *const ns_bases[] = {
        L"SOFTWARE\\NetSarang\\Xftp",
        L"SOFTWARE\\WOW6432Node\\NetSarang\\Xftp",
    };
    for (int r = 0; r < 2; r++) {
        for (int b = 0; b < 2; b++) {
            if (reg_enum_versions(roots[r], ns_bases[b], out, cap)) return true;
        }
    }
    if (search_under_env(L"ProgramFiles(x86)", out, cap)) return true;
    if (search_under_env(L"ProgramFiles", out, cap)) return true;
    if (search_under_env(L"ProgramW6432", out, cap)) return true;
    return false;
}

/* ---------------- session text ---------------- */

static void ini_clean_value(const char *utf8, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!utf8) return;
    wchar_t *w = utf8_to_wide(utf8);
    if (!w) return;
    for (wchar_t *p = w; *p; p++) {
        if (*p == L'\r' || *p == L'\n' || *p == L'\0') *p = L' ';
    }
    BOOL used_default = FALSE;
    int need = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w, -1, NULL, 0, NULL, NULL);
    bool ok = false;
    if (need > 0) {
        char *tmp = xmalloc((size_t)need);
        if (tmp && WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w, -1, tmp, need, NULL, &used_default) > 0 &&
            !used_default && (size_t)need <= cap) {
            memcpy(out, tmp, (size_t)need);
            ok = true;
        }
        free(tmp);
    }
    if (!ok) {
        size_t n = 0;
        for (const unsigned char *q = (const unsigned char *)utf8; *q && n + 1 < cap; q++) {
            out[n++] = (*q == '\r' || *q == '\n') ? ' ' : (char)*q;
        }
        out[n] = 0;
    }
    free(w);
}

bool xftp_session_text(const Profile *p, const char *password, StrBuf *out) {
    if (!p || !out) return false;
    sb_clear(out);
    if (p->protocol != PLEX_PROTO_SSH || !p->host[0]) return false;
    char host[320], user[256];
    ini_clean_value(p->host, host, sizeof host);
    ini_clean_value(p->username, user, sizeof user);
    if (!host[0]) return false;
    int port = p->port > 0 ? p->port : 22;

    char pw[512] = "";
    bool have_pw = false;
    if (password) {
        str_copy(pw, sizeof pw, password);
        have_pw = pw[0] != 0;
    } else if (p->remember_password && profile_get_password(p, pw, sizeof pw)) {
        have_pw = pw[0] != 0;
    }
    char pw_b64[4096] = "";
    if (have_pw) {
        /* Xftp .xfp uses the same NetSarang password format as .xsh
           (RC4 + SHA256 checksum keyed by the current Windows user SID). */
        if (!xsh_password_encrypt(pw, pw_b64, sizeof pw_b64)) pw_b64[0] = 0;
    }
    SecureZeroMemory(pw, sizeof pw);

    sb_append_str(out, "[SessionInfo]\r\n");
    sb_append_str(out, "Description=Xftp session file\r\nVersion=5.2\r\n");
    sb_append_str(out, "[Connection]\r\n");
    sb_appendf(out, "Host=%s\r\n", host);
    sb_appendf(out, "Protocol=1\r\nPort=%d\r\nIPV=0\r\n", port);
    sb_append_str(out, "Anonymous=FALSE\r\nProxy=\r\nUseAuthenticationAgent=FALSE\r\nAuthMethod=0\r\n");
    sb_appendf(out, "UserName=%s\r\n", user);
    sb_append_str(out, "UserKey=\r\nUserKeyPassPhrase=\r\n");
    sb_appendf(out, "Password=%s\r\n", pw_b64);
    sb_append_str(out, "PassiveMode=TRUE\r\nKeepAlive=FALSE\r\nTimeOut=60\r\nDescription=PlexShell\r\n");
    sb_append_str(out, "[Host]\r\nType=0\r\nUTF8=TRUE\r\n");
    sb_append_str(out, "[InitialFolder]\r\nWideLocal=\r\nWideRemote=/~\r\n");
    sb_append_str(out, "[Transfer]\r\nType=1\r\n");
    SecureZeroMemory(pw_b64, sizeof pw_b64);
    return true;
}

static bool is_reserved_stem(const wchar_t *s) {
    static const wchar_t *const names[] = {L"CON", L"PRN", L"AUX", L"NUL", L"COM1", L"COM2", L"COM3",
                                           L"COM4", L"COM5", L"COM6", L"COM7", L"COM8", L"COM9",
                                           L"LPT1", L"LPT2", L"LPT3", L"LPT4", L"LPT5", L"LPT6",
                                           L"LPT7", L"LPT8", L"LPT9"};
    for (int i = 0; i < (int)(sizeof names / sizeof names[0]); i++) {
        if (_wcsicmp(s, names[i]) == 0) return true;
    }
    return false;
}

void xftp_sanitize_name(const char *name, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    wchar_t *w = utf8_to_wide(name ? name : "");
    if (!w) {
        wcsncpy(out, L"session", cap - 1);
        out[cap - 1] = 0;
        return;
    }
    size_t n = 0;
    for (size_t i = 0; w[i] && n + 1 < cap && n < 80; i++) {
        wchar_t c = w[i];
        if (c < 32 || c == 127 || wcschr(L"<>:\"/\\|?*", c)) c = L'_';
        out[n++] = c;
    }
    out[n] = 0;
    while (n > 0 && (out[n - 1] == L' ' || out[n - 1] == L'.')) out[--n] = 0;
    size_t start = 0;
    while (out[start] == L' ') start++;
    if (start > 0 && n > start) {
        memmove(out, out + start, (n - start + 1) * sizeof(wchar_t));
    } else if (start > 0) {
        out[0] = 0;
    }
    if (!out[0]) wcsncpy(out, L"session", cap - 1);
    if (is_reserved_stem(out)) {
        size_t l = wcslen(out);
        if (l + 1 < cap) {
            out[l++] = L'_';
            out[l] = 0;
        }
    }
    free(w);
}

/* ---------------- temp file and launch ---------------- */

static bool write_all(HANDLE h, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        DWORD chunk = (DWORD)((len - off) > 0x40000000u ? 0x40000000u : (len - off));
        DWORD wrote = 0;
        if (!WriteFile(h, data + off, chunk, &wrote, NULL) || wrote == 0) return false;
        off += wrote;
    }
    return true;
}

bool xftp_write_temp_session(const Profile *p, const char *password, wchar_t *file_out, size_t file_cap,
                             wchar_t *dir_out, size_t dir_cap, char *err, size_t err_cap) {
    if (err && err_cap) err[0] = 0;
    if (file_out && file_cap) file_out[0] = 0;
    if (dir_out && dir_cap) dir_out[0] = 0;
    if (!p || p->protocol != PLEX_PROTO_SSH || !p->host[0]) {
        set_err(err, err_cap, "当前会话不是可用的 SSH 会话。");
        return false;
    }
    StrBuf sb;
    sb_init(&sb);
    if (!xftp_session_text(p, password, &sb)) {
        sb_free(&sb);
        set_err(err, err_cap, "无法生成 Xftp 会话内容。");
        return false;
    }
    wchar_t temp[MAX_PATH];
    DWORD tn = GetTempPathW(MAX_PATH, temp);
    if (tn == 0 || tn >= MAX_PATH) {
        sb_free(&sb);
        set_err(err, err_cap, "无法获取临时目录。");
        return false;
    }
    wchar_t base[MAX_PATH];
    _snwprintf(base, MAX_PATH, L"%lsPlexShell\\xftp", temp);
    base[MAX_PATH - 1] = 0;
    if (!win_ensure_dir(base)) {
        sb_free(&sb);
        set_err(err, err_cap, "无法创建 Xftp 临时目录。");
        return false;
    }
    wchar_t dir[MAX_PATH];
    dir[0] = 0;
    static int seq = 0;
    DWORD pid = GetCurrentProcessId();
    ULONGLONG tick = GetTickCount64();
    for (int attempt = 0; attempt < 64; attempt++) {
        _snwprintf(dir, MAX_PATH, L"%ls\\%lu_%llu_%d", base, (unsigned long)pid, (unsigned long long)tick, ++seq);
        dir[MAX_PATH - 1] = 0;
        if (CreateDirectoryW(dir, NULL)) break;
        dir[0] = 0;
    }
    if (!dir[0]) {
        sb_free(&sb);
        set_err(err, err_cap, "无法创建 Xftp 临时会话目录。");
        return false;
    }
    wchar_t stem[128];
    xftp_sanitize_name(p->name[0] ? p->name : p->host, stem, 128);
    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%ls\\%ls.xfp", dir, stem);
    path[MAX_PATH - 1] = 0;
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    bool ok = false;
    if (h != INVALID_HANDLE_VALUE) {
        ok = write_all(h, sb.data ? sb.data : "", sb.len);
        CloseHandle(h);
        if (!ok) DeleteFileW(path);
    }
    sb_free(&sb);
    if (!ok) {
        RemoveDirectoryW(dir);
        set_err(err, err_cap, "无法写入 Xftp 临时会话文件。");
        return false;
    }
    if (file_out && file_cap) {
        wcsncpy(file_out, path, file_cap - 1);
        file_out[file_cap - 1] = 0;
    }
    if (dir_out && dir_cap) {
        wcsncpy(dir_out, dir, dir_cap - 1);
        dir_out[dir_cap - 1] = 0;
    }
    return true;
}

void xftp_remove_temp_dir(const wchar_t *dir) {
    if (!dir || !dir[0]) return;
    wchar_t pattern[MAX_PATH];
    _snwprintf(pattern, MAX_PATH, L"%ls\\*", dir);
    pattern[MAX_PATH - 1] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            wchar_t child[MAX_PATH];
            _snwprintf(child, MAX_PATH, L"%ls\\%ls", dir, fd.cFileName);
            child[MAX_PATH - 1] = 0;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) xftp_remove_temp_dir(child);
            else {
                SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir);
}

bool xftp_open_session(const Profile *p, const char *password, wchar_t *cleanup_dir, size_t cleanup_cap, char *err,
                       size_t err_cap) {
    if (err && err_cap) err[0] = 0;
    if (cleanup_dir && cleanup_cap) cleanup_dir[0] = 0;
    if (!p || p->protocol != PLEX_PROTO_SSH || !p->host[0]) {
        set_err(err, err_cap, "当前会话不是可用的 SSH 会话。");
        return false;
    }
    wchar_t exe[MAX_PATH];
    if (!xftp_find_exe(exe, MAX_PATH)) {
        set_err(err, err_cap, "未检测到 Xftp，请先安装 Xftp 5 或更高版本。");
        return false;
    }
    wchar_t file[MAX_PATH], dir[MAX_PATH];
    if (!xftp_write_temp_session(p, password, file, MAX_PATH, dir, MAX_PATH, err, err_cap)) return false;
    wchar_t params[MAX_PATH + 4];
    _snwprintf(params, MAX_PATH + 4, L"\"%ls\"", file);
    params[MAX_PATH + 3] = 0;
    HINSTANCE r = ShellExecuteW(NULL, L"open", exe, params, NULL, SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32) {
        xftp_remove_temp_dir(dir);
        set_err(err, err_cap, "无法启动 Xftp。");
        return false;
    }
    if (cleanup_dir && cleanup_cap) {
        wcsncpy(cleanup_dir, dir, cleanup_cap - 1);
        cleanup_dir[cleanup_cap - 1] = 0;
    }
    return true;
}

void xftp_cleanup_stale(void) {
    wchar_t temp[MAX_PATH];
    DWORD tn = GetTempPathW(MAX_PATH, temp);
    if (tn == 0 || tn >= MAX_PATH) return;
    wchar_t pattern[MAX_PATH];
    _snwprintf(pattern, MAX_PATH, L"%lsPlexShell\\xftp\\*", temp);
    pattern[MAX_PATH - 1] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    FILETIME nowft;
    GetSystemTimeAsFileTime(&nowft);
    ULARGE_INTEGER now;
    now.HighPart = nowft.dwHighDateTime;
    now.LowPart = nowft.dwLowDateTime;
    const ULONGLONG one_hour = 3600ULL * 10000000ULL;
    ULONGLONG cutoff = now.QuadPart > one_hour ? now.QuadPart - one_hour : 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        ULARGE_INTEGER modified;
        modified.HighPart = fd.ftLastWriteTime.dwHighDateTime;
        modified.LowPart = fd.ftLastWriteTime.dwLowDateTime;
        if (modified.QuadPart >= cutoff) continue;
        wchar_t dir[MAX_PATH];
        _snwprintf(dir, MAX_PATH, L"%lsPlexShell\\xftp\\%ls", temp, fd.cFileName);
        dir[MAX_PATH - 1] = 0;
        xftp_remove_temp_dir(dir);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}
