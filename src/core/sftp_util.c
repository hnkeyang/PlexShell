#include "core/sftp_util.h"
#include "core/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <windows.h>

void sftp_path_normalize(const char *in, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!in || !in[0]) {
        str_copy(out, cap, "/");
        return;
    }
    const char *segs[128];
    size_t lens[128];
    int n = 0;
    const char *p = in;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/') p++;
        size_t len = (size_t)(p - s);
        if (len == 1 && s[0] == '.') continue;
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            if (n > 0) n--;
            continue;
        }
        if (n < 128) {
            segs[n] = s;
            lens[n] = len;
            n++;
        }
    }
    if (n == 0) {
        str_copy(out, cap, "/");
        return;
    }
    size_t pos = 0;
    for (int i = 0; i < n; i++) {
        if (pos + 1 + lens[i] + 1 > cap) break;
        out[pos++] = '/';
        memcpy(out + pos, segs[i], lens[i]);
        pos += lens[i];
    }
    out[pos] = 0;
}

void sftp_path_join(const char *dir, const char *name, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!name || !name[0]) {
        sftp_path_normalize(dir, out, cap);
        return;
    }
    if (name[0] == '/') {
        sftp_path_normalize(name, out, cap);
        return;
    }
    char tmp[2048];
    if (dir && dir[0]) snprintf(tmp, sizeof tmp, "%s/%s", dir, name);
    else snprintf(tmp, sizeof tmp, "/%s", name);
    sftp_path_normalize(tmp, out, cap);
}

void sftp_path_parent(const char *path, char *out, size_t cap) {
    if (!out || cap == 0) return;
    char norm[2048];
    sftp_path_normalize(path, norm, sizeof norm);
    char *slash = strrchr(norm, '/');
    if (!slash || slash == norm) {
        str_copy(out, cap, "/");
        return;
    }
    *slash = 0;
    str_copy(out, cap, norm);
}

const char *sftp_path_basename(const char *path) {
    if (!path || !path[0]) return "";
    const char *slash = strrchr(path, '/');
    if (!slash) return path;
    if (slash[1] == 0) return "/";
    return slash + 1;
}

void sftp_sanitize_filename(const char *in, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!in) return;
    size_t pos = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && pos + 1 < cap; p++) {
        unsigned char c = *p;
        bool bad = c < 0x20 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' ||
                   c == '|' || c == '?' || c == '*';
        out[pos++] = bad ? '_' : (char)c;
    }
    out[pos] = 0;
    while (pos > 0 && (out[pos - 1] == '.' || (unsigned char)out[pos - 1] <= 0x20)) out[--pos] = 0;
    if (!out[0] || strcmp(out, ".") == 0 || strcmp(out, "..") == 0) str_copy(out, cap, "file");
}

void sftp_format_mode(uint32_t mode, char *out, size_t cap) {
    if (!out || cap < 11) {
        if (out && cap) out[0] = 0;
        return;
    }
    char t = '-';
    uint32_t fmt = mode & 0170000u;
    if (fmt == 0040000u) t = 'd';
    else if (fmt == 0120000u) t = 'l';
    else if (fmt == 0140000u) t = 's';
    else if (fmt == 0010000u) t = 'p';
    else if (fmt == 0020000u) t = 'c';
    else if (fmt == 0060000u) t = 'b';
    out[0] = t;
    out[1] = (mode & 0400) ? 'r' : '-';
    out[2] = (mode & 0200) ? 'w' : '-';
    out[3] = (mode & 0100) ? 'x' : '-';
    out[4] = (mode & 040) ? 'r' : '-';
    out[5] = (mode & 020) ? 'w' : '-';
    out[6] = (mode & 010) ? 'x' : '-';
    out[7] = (mode & 04) ? 'r' : '-';
    out[8] = (mode & 02) ? 'w' : '-';
    out[9] = (mode & 01) ? 'x' : '-';
    out[10] = 0;
}

void sftp_format_size(uint64_t bytes, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (bytes < 1024) {
        snprintf(out, cap, "%llu B", (unsigned long long)bytes);
    } else if (bytes < 1024ull * 1024ull) {
        snprintf(out, cap, "%.1f KB", (double)bytes / 1024.0);
    } else if (bytes < 1024ull * 1024ull * 1024ull) {
        snprintf(out, cap, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    } else {
        snprintf(out, cap, "%.1f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    }
}

void sftp_format_time(uint32_t mtime, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (mtime == 0) return;
    time_t t = (time_t)mtime;
    struct tm *tmv = localtime(&t);
    if (!tmv) return;
    snprintf(out, cap, "%04d-%02d-%02d %02d:%02d", tmv->tm_year + 1900, tmv->tm_mon + 1, tmv->tm_mday, tmv->tm_hour,
             tmv->tm_min);
}

static bool file_exists_w(const wchar_t *path) {
    if (!path || !path[0]) return false;
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static bool reg_app_path(const HKEY root, const wchar_t *subkey, wchar_t *out, size_t cap) {
    HKEY h = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    wchar_t buf[MAX_PATH];
    DWORD sz = sizeof buf;
    DWORD type = 0;
    LONG r = RegQueryValueExW(h, NULL, NULL, &type, (LPBYTE)buf, &sz);
    RegCloseKey(h);
    if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return false;
    buf[(sizeof buf / sizeof buf[0]) - 1] = 0;
    wchar_t *s = buf;
    while (*s == L' ' || *s == L'"') s++;
    size_t len = wcslen(s);
    while (len > 0 && (s[len - 1] == L' ' || s[len - 1] == L'"' || s[len - 1] == L'\r' || s[len - 1] == L'\n')) {
        s[--len] = 0;
    }
    if (!file_exists_w(s)) return false;
    wcsncpy(out, s, cap - 1);
    out[cap - 1] = 0;
    return true;
}

int sftp_editor_find(const char *configured_utf8, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = 0;
    if (configured_utf8 && configured_utf8[0]) {
        wchar_t *w = utf8_to_wide(configured_utf8);
        if (w) {
            bool ok = file_exists_w(w);
            if (ok) {
                wcsncpy(out, w, cap - 1);
                out[cap - 1] = 0;
            }
            free(w);
            if (ok) return 1;
        }
    }
    static const wchar_t *const keys[] = {
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\npp++.exe",
        L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\App Paths\\npp++.exe",
    };
    for (int i = 0; i < 2; i++) {
        if (reg_app_path(HKEY_CURRENT_USER, keys[i], out, cap)) return 2;
    }
    for (int i = 0; i < 2; i++) {
        if (reg_app_path(HKEY_LOCAL_MACHINE, keys[i], out, cap)) return 2;
    }
    static const wchar_t *const envs[] = {L"ProgramFiles", L"ProgramFiles(x86)", L"ProgramW6432"};
    for (int i = 0; i < 3; i++) {
        wchar_t dir[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(envs[i], dir, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) continue;
        wchar_t full[MAX_PATH];
        _snwprintf(full, MAX_PATH, L"%ls\\Notepad++\\notepad++.exe", dir);
        full[MAX_PATH - 1] = 0;
        if (file_exists_w(full)) {
            wcsncpy(out, full, cap - 1);
            out[cap - 1] = 0;
            return 2;
        }
    }
    return 0;
}

void sftp_edit_local_path(const char *profile_id, const char *remote_path, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    wchar_t base[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        wchar_t tmp[MAX_PATH];
        DWORD tn = GetTempPathW(MAX_PATH, tmp);
        if (tn == 0 || tn >= MAX_PATH) {
            wcscpy(base, L".");
        } else {
            _snwprintf(base, MAX_PATH, L"%lsPlexShell", tmp);
            base[MAX_PATH - 1] = 0;
        }
    } else {
        wchar_t tmp[MAX_PATH];
        _snwprintf(tmp, MAX_PATH, L"%ls\\PlexShell", base);
        tmp[MAX_PATH - 1] = 0;
        wcscpy(base, tmp);
    }
    char safe_id[96];
    size_t p = 0;
    if (profile_id) {
        for (const char *q = profile_id; *q && p + 1 < sizeof safe_id; q++) {
            char c = *q;
            bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                      c == '_';
            safe_id[p++] = ok ? c : '_';
        }
    }
    if (p == 0) str_copy(safe_id, sizeof safe_id, "default");
    else safe_id[p] = 0;
    uint64_t h = 1469598103934665603ull;
    if (remote_path) {
        for (const unsigned char *q = (const unsigned char *)remote_path; *q; q++) {
            h ^= *q;
            h *= 1099511628211ull;
        }
    }
    char base_name[256];
    sftp_sanitize_filename(sftp_path_basename(remote_path), base_name, sizeof base_name);
    wchar_t *wid = utf8_to_wide(safe_id);
    wchar_t *wname = utf8_to_wide(base_name);
    if (!wid || !wname) {
        free(wid);
        free(wname);
        return;
    }
    _snwprintf(out, cap, L"%ls\\edit\\%ls\\%016llx\\%ls", base, wid, (unsigned long long)h, wname);
    out[cap - 1] = 0;
    free(wid);
    free(wname);
}
