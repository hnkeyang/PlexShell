#include "core/known_hosts.h"
#include "core/config.h"

#include <bcrypt.h>
#include <wincrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static INIT_ONCE g_kh_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_kh_cs;

static BOOL CALLBACK kh_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    InitializeCriticalSection(&g_kh_cs);
    return TRUE;
}

static void kh_lock(void) {
    InitOnceExecuteOnce(&g_kh_once, kh_init_cb, NULL, NULL);
    EnterCriticalSection(&g_kh_cs);
}

static void kh_unlock(void) {
    LeaveCriticalSection(&g_kh_cs);
}

wchar_t *known_hosts_file_path(void) {
    const wchar_t *env = _wgetenv(L"PLEXSHELL_KNOWN_HOSTS");
    if (env && env[0]) return _wcsdup(env);
    wchar_t *dir = plex_local_dir();
    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%ls\\known_hosts", dir ? dir : L".");
    free(dir);
    path[MAX_PATH - 1] = 0;
    /* Ensure the parent directory exists (not the known_hosts file itself). */
    wchar_t parent[MAX_PATH];
    wcscpy(parent, path);
    wchar_t *slash = wcsrchr(parent, L'\\');
    if (slash) {
        *slash = 0;
        win_ensure_dir(parent);
    }
    return _wcsdup(path);
}

static char *b64_encode(const unsigned char *data, size_t len, bool pad) {
    DWORD n = 0;
    DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    if (!CryptBinaryToStringA(data, (DWORD)len, flags, NULL, &n)) return NULL;
    char *out = xmalloc(n + 1);
    if (!CryptBinaryToStringA(data, (DWORD)len, flags, out, &n)) {
        free(out);
        return NULL;
    }
    out[n] = 0;
    if (!pad) {
        size_t l = strlen(out);
        while (l > 0 && out[l - 1] == '=') out[--l] = 0;
    }
    return out;
}

char *known_hosts_fingerprint(const unsigned char *key, size_t keylen) {
    unsigned char hash[32];
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE h = NULL;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0 &&
        BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) == 0 &&
        BCryptHashData(h, (PUCHAR)key, (ULONG)keylen, 0) == 0 &&
        BCryptFinishHash(h, hash, sizeof hash, 0) == 0) {
        ok = true;
    }
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return NULL;
    char *b64 = b64_encode(hash, sizeof hash, false);
    if (!b64) return NULL;
    StrBuf sb;
    sb_init(&sb);
    sb_append_str(&sb, "SHA256:");
    sb_append_str(&sb, b64);
    free(b64);
    return sb_take(&sb);
}

static void host_token(const char *host, int port, char *out, size_t cap) {
    if (port == 22) {
        snprintf(out, cap, "%s", host);
    } else {
        snprintf(out, cap, "[%s]:%d", host, port);
    }
}

static char *read_text_file(const wchar_t *path) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart > 8 * 1024 * 1024) {
        CloseHandle(h);
        return NULL;
    }
    char *buf = xmalloc((size_t)sz.QuadPart + 1);
    DWORD rd = 0;
    if (!ReadFile(h, buf, (DWORD)sz.QuadPart, &rd, NULL)) rd = 0;
    CloseHandle(h);
    buf[rd] = 0;
    return buf;
}

static char *next_token(char **cursor) {
    char *p = *cursor;
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) {
        *cursor = p;
        return NULL;
    }
    char *start = p;
    while (*p && *p != ' ' && *p != '\t') p++;
    if (*p) *p++ = 0;
    *cursor = p;
    return start;
}

static bool host_list_matches(const char *hosts, const char *want) {
    char *copy = xstrdup(hosts);
    char *cur = copy;
    bool match = false;
    while (cur && *cur) {
        char *comma = strchr(cur, ',');
        if (comma) *comma = 0;
        if (str_ieq(cur, want)) {
            match = true;
            break;
        }
        if (!comma) break;
        cur = comma + 1;
    }
    free(copy);
    return match;
}

KhResult known_hosts_check(const char *host, int port, const unsigned char *key, size_t keylen,
                           const char *algo, char *fingerprint_out, size_t fp_cap) {
    if (!host || !key || keylen == 0) return KH_ERROR;
    char *fp = known_hosts_fingerprint(key, keylen);
    if (fp) {
        str_copy(fingerprint_out, fp_cap, fp);
    }
    char *b64key = b64_encode(key, keylen, true);
    if (!fp || !b64key) {
        free(fp);
        free(b64key);
        return KH_ERROR;
    }
    char tok[512];
    host_token(host, port, tok, sizeof tok);
    wchar_t *path = known_hosts_file_path();
    KhResult result = KH_UNKNOWN;

    kh_lock();
    char *text = read_text_file(path);
    if (text) {
        char *line = text;
        while (line && *line) {
            char *nl = strchr(line, '\n');
            if (nl) *nl = 0;
            size_t l = strlen(line);
            if (l && line[l - 1] == '\r') line[l - 1] = 0;
            while (*line == ' ' || *line == '\t') line++;
            if (*line != '#' && *line != '\0') {
                char *cur = line;
                char *hosts = next_token(&cur);
                char *type = hosts ? next_token(&cur) : NULL;
                char *blob = type ? next_token(&cur) : NULL;
                if (hosts && type && blob && host_list_matches(hosts, tok)) {
                    if (strcmp(blob, b64key) == 0 && (!algo || str_ieq(type, algo))) {
                        result = KH_OK;
                        break;
                    }
                    result = KH_MISMATCH;
                }
            }
            line = nl ? nl + 1 : NULL;
        }
        free(text);
    }
    kh_unlock();

    free(fp);
    free(b64key);
    free(path);
    return result;
}

bool known_hosts_add(const char *host, int port, const unsigned char *key, size_t keylen,
                     const char *algo, char *err, size_t err_cap) {
    if (!host || !key || keylen == 0 || !algo) {
        str_copy(err, err_cap, "无效的主机密钥");
        return false;
    }
    char *b64key = b64_encode(key, keylen, true);
    if (!b64key) {
        str_copy(err, err_cap, "无法编码主机密钥");
        return false;
    }
    char tok[512];
    host_token(host, port, tok, sizeof tok);
    StrBuf line;
    sb_init(&line);
    sb_appendf(&line, "%s %s %s\n", tok, algo, b64key);
    free(b64key);

    wchar_t *path = known_hosts_file_path();
    kh_lock();
    HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    bool ok = false;
    if (h != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0;
        if (WriteFile(h, line.data, (DWORD)line.len, &wrote, NULL) && wrote == line.len) ok = true;
        FlushFileBuffers(h);
        CloseHandle(h);
    }
    kh_unlock();
    if (!ok) {
        str_copy(err, err_cap, "无法写入 known_hosts");
    }
    sb_free(&line);
    free(path);
    return ok;
}
