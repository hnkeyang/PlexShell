#include "core/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <objbase.h>
#include <shlobj.h>
#endif

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) abort();
    return p;
}

void *xcalloc(size_t n, size_t size) {
    void *p = calloc(n ? n : 1, size ? size : 1);
    if (!p) abort();
    return p;
}

void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) abort();
    return q;
}

char *xstrdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *p = xmalloc(n + 1);
    memcpy(p, s, n + 1);
    return p;
}

char *xstrdup_n(const char *s, size_t n) {
    char *p = xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

void sb_init(StrBuf *sb) {
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void sb_free(StrBuf *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void sb_clear(StrBuf *sb) {
    sb->len = 0;
    if (sb->data) sb->data[0] = '\0';
}

void sb_reserve(StrBuf *sb, size_t extra) {
    size_t need = sb->len + extra + 1;
    if (need <= sb->cap) return;
    size_t cap = sb->cap ? sb->cap : 64;
    while (cap < need) cap *= 2;
    sb->data = xrealloc(sb->data, cap);
    sb->cap = cap;
}

void sb_append(StrBuf *sb, const char *s, size_t len) {
    if (!s && len) return;
    sb_reserve(sb, len);
    if (len) memcpy(sb->data + sb->len, s, len);
    sb->len += len;
    sb->data[sb->len] = '\0';
}

void sb_append_str(StrBuf *sb, const char *s) {
    if (s) sb_append(sb, s, strlen(s));
}

void sb_append_c(StrBuf *sb, char c) {
    sb_reserve(sb, 1);
    sb->data[sb->len++] = c;
    sb->data[sb->len] = '\0';
}

void sb_appendf(StrBuf *sb, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        return;
    }
    sb_reserve(sb, (size_t)n + 1);
    vsnprintf(sb->data + sb->len, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    sb->len += (size_t)n;
}

char *sb_take(StrBuf *sb) {
    if (!sb->data) {
        sb->data = xcalloc(1, 1);
    }
    char *r = sb->data;
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
    return r;
}

void str_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) src = "";
    snprintf(dst, cap, "%s", src);
}

bool str_ieq(const char *a, const char *b) {
    if (!a || !b) return a == b;
    return _stricmp(a, b) == 0;
}

bool str_starts_with(const char *s, const char *prefix) {
    if (!s || !prefix) return false;
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

wchar_t *utf8_to_wide(const char *s) {
    if (!s) s = "";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) {
        wchar_t *empty = xmalloc(sizeof(wchar_t));
        empty[0] = 0;
        return empty;
    }
    wchar_t *w = xmalloc((size_t)n * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

char *wide_to_utf8(const wchar_t *s) {
    if (!s) s = L"";
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    if (n <= 0) n = 1;
    char *r = xmalloc((size_t)n);
    if (WideCharToMultiByte(CP_UTF8, 0, s, -1, r, n, NULL, NULL) <= 0) r[0] = '\0';
    return r;
}

char *utf8_to_wide_buf(const char *s, wchar_t *buf, size_t cap) {
    if (!buf || cap == 0) return NULL;
    buf[0] = 0;
    if (!s) return (char *)buf;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, buf, (int)cap);
    if (n <= 0) {
        buf[0] = 0;
        MultiByteToWideChar(CP_ACP, 0, s, -1, buf, (int)cap);
        buf[cap - 1] = 0;
    }
    return (char *)buf;
}

/* Strip or replace malformed UTF-8 bytes so files and UI never see broken sequences. */
void utf8_sanitize(char *s) {
    if (!s) return;
    unsigned char *p = (unsigned char *)s;
    unsigned char *w = p;
    while (*p) {
        unsigned char c = *p;
        if (c < 0x80) {
            *w++ = *p++;
        } else {
            uint32_t cp = 0;
            int n = utf8_decode_one((const char *)p, strlen((const char *)p), &cp);
            if (n <= 0) {
                p++;
                continue;
            }
            memcpy(w, p, (size_t)n);
            w += n;
            p += n;
        }
    }
    *w = '\0';
}

int utf8_encode(uint32_t cp, char *out) {
    if (cp <= 0x7F) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp <= 0x7FF) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp <= 0xFFFF) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    if (cp <= 0x10FFFF) {
        out[0] = (char)(0xF0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        return 4;
    }
    out[0] = '?';
    return 1;
}

/* Returns bytes consumed, 0 if incomplete/invalid. */
int utf8_decode_one(const char *s, size_t len, uint32_t *cp) {
    if (len == 0) return 0;
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80) {
        *cp = c;
        return 1;
    }
    int need;
    uint32_t v;
    if ((c & 0xE0) == 0xC0) {
        need = 2;
        v = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
        need = 3;
        v = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
        need = 4;
        v = c & 0x07;
    } else {
        return 0;
    }
    if ((size_t)need > len) return 0;
    for (int i = 1; i < need; i++) {
        unsigned char b = (unsigned char)s[i];
        if ((b & 0xC0) != 0x80) return 0;
        v = (v << 6) | (b & 0x3F);
    }
    if ((need == 2 && v < 0x80) || (need == 3 && v < 0x800) || (need == 4 && v < 0x10000) ||
        v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) {
        return 0;
    }
    *cp = v;
    return need;
}

size_t utf8_strlen(const char *s) {
    size_t n = 0;
    if (!s) return 0;
    while (*s) {
        uint32_t cp;
        int k = utf8_decode_one(s, strlen(s), &cp);
        if (k <= 0) k = 1;
        s += k;
        n++;
    }
    return n;
}

uint64_t now_ms(void) {
    union {
        FILETIME ft;
        uint64_t v;
    } u;
    GetSystemTimeAsFileTime(&u.ft);
    return (u.v - 116444736000000000ULL) / 10000ULL;
}

void format_time_str(char *out, size_t cap, const char *fmt) {
    time_t t = time(NULL);
    struct tm tmv;
    localtime_s(&tmv, &t);
    if (!strftime(out, cap, fmt, &tmv)) {
        if (cap) out[0] = '\0';
    }
}

#ifdef _WIN32
static wchar_t *known_folder(REFKNOWNFOLDERID id) {
    PWSTR p = NULL;
    if (FAILED(SHGetKnownFolderPath(id, 0, NULL, &p)) || !p) return NULL;
    wchar_t *r = _wcsdup(p);
    CoTaskMemFree(p);
    return r;
}

wchar_t *win_get_appdata_dir(void) {
    const wchar_t *env = _wgetenv(L"APPDATA");
    if (env && env[0]) return _wcsdup(env);
    return known_folder(&FOLDERID_RoamingAppData);
}

wchar_t *win_get_localappdata_dir(void) {
    const wchar_t *env = _wgetenv(L"LOCALAPPDATA");
    if (env && env[0]) return _wcsdup(env);
    return known_folder(&FOLDERID_LocalAppData);
}

wchar_t *win_get_documents_dir(void) {
    wchar_t *p = known_folder(&FOLDERID_Documents);
    if (p) return p;
    const wchar_t *profile = _wgetenv(L"USERPROFILE");
    if (profile && profile[0]) {
        wchar_t buf[MAX_PATH];
        _snwprintf(buf, MAX_PATH, L"%ls\\Documents", profile);
        return _wcsdup(buf);
    }
    return _wcsdup(L".");
}

bool win_ensure_dir(const wchar_t *dir) {
    if (!dir || !dir[0]) return false;
    wchar_t tmp[MAX_PATH];
    size_t n = wcslen(dir);
    if (n >= MAX_PATH) return false;
    wcscpy(tmp, dir);
    for (wchar_t *p = tmp; *p; p++) {
        if (*p == L'\\' || *p == L'/') {
            if (p == tmp) continue;
            wchar_t saved = *p;
            *p = 0;
            CreateDirectoryW(tmp, NULL);
            *p = saved;
        }
    }
    CreateDirectoryW(tmp, NULL);
    DWORD attr = GetFileAttributesW(tmp);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

bool win_atomic_write(const wchar_t *path, const void *data, size_t len) {
    wchar_t tmp[MAX_PATH];
    _snwprintf(tmp, MAX_PATH, L"%ls.tmp", path);
    tmp[MAX_PATH - 1] = 0;
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    const char *p = (const char *)data;
    DWORD total = 0;
    bool ok = true;
    while (total < len) {
        DWORD chunk = (DWORD)((len - total) > 0x40000000u ? 0x40000000u : (len - total));
        DWORD wrote = 0;
        if (!WriteFile(h, p + total, chunk, &wrote, NULL) || wrote == 0) {
            ok = false;
            break;
        }
        total += wrote;
    }
    FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(tmp);
        return false;
    }
    if (!MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp);
        return false;
    }
    return true;
}
#endif
