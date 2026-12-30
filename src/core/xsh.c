#include "core/xsh.h"
#include "core/ini.h"
#include "core/style.h"
#include "core/x11.h"
#include "core/encoding.h"

#include <bcrypt.h>
#include <wincrypt.h>
#include <sddl.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

/* ---------------- encoding helpers ---------------- */

static bool is_valid_utf8(const unsigned char *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        unsigned char c = s[i];
        if (c < 0x80) {
            i++;
        } else if ((c & 0xE0) == 0xC0) {
            if (i + 1 >= len) return false;
            unsigned char c1 = s[i + 1];
            if ((c1 & 0xC0) != 0x80) return false;
            unsigned int cp = ((unsigned int)(c & 0x1F) << 6) | (c1 & 0x3F);
            if (cp < 0x80) return false;
            i += 2;
        } else if ((c & 0xF0) == 0xE0) {
            if (i + 2 >= len) return false;
            unsigned char c1 = s[i + 1], c2 = s[i + 2];
            if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80) return false;
            unsigned int cp = ((unsigned int)(c & 0x0F) << 12) | ((unsigned int)(c1 & 0x3F) << 6) | (c2 & 0x3F);
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
            i += 3;
        } else if ((c & 0xF8) == 0xF0) {
            if (i + 3 >= len) return false;
            unsigned char c1 = s[i + 1], c2 = s[i + 2], c3 = s[i + 3];
            if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80) return false;
            unsigned int cp = ((unsigned int)(c & 0x07) << 18) | ((unsigned int)(c1 & 0x3F) << 12) |
                              ((unsigned int)(c2 & 0x3F) << 6) | (c3 & 0x3F);
            if (cp < 0x10000 || cp > 0x10FFFF) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

/* Decode raw file bytes (UTF-8 with/without BOM, otherwise ANSI/CP_ACP) to a
   UTF-8 C string. *was_utf8_out reports whether the file used UTF-8. */
static char *decode_text_bytes(const unsigned char *data, size_t len, bool *was_utf8_out) {
    if (len >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) {
        if (was_utf8_out) *was_utf8_out = true;
        char *out = xmalloc(len - 3 + 1);
        memcpy(out, data + 3, len - 3);
        out[len - 3] = 0;
        return out;
    }
    bool has_high = false;
    for (size_t i = 0; i < len; i++) {
        if (data[i] >= 0x80) {
            has_high = true;
            break;
        }
    }
    if (!has_high || is_valid_utf8(data, len)) {
        if (was_utf8_out) *was_utf8_out = has_high;
        char *out = xmalloc(len + 1);
        memcpy(out, data, len);
        out[len] = 0;
        return out;
    }
    /* ANSI (system code page, e.g. CP936 for Xshell 5 files). */
    int wn = MultiByteToWideChar(CP_ACP, 0, (const char *)data, (int)len, NULL, 0);
    if (wn <= 0) {
        if (was_utf8_out) *was_utf8_out = false;
        char *out = xmalloc(len + 1);
        memcpy(out, data, len);
        out[len] = 0;
        return out;
    }
    wchar_t *w = xmalloc(((size_t)wn + 1) * sizeof(wchar_t));
    MultiByteToWideChar(CP_ACP, 0, (const char *)data, (int)len, w, wn);
    w[wn] = 0;
    char *u = wide_to_utf8(w);
    free(w);
    if (was_utf8_out) *was_utf8_out = false;
    return u ? u : xstrdup("");
}

/* Encode UTF-8 text for a .xsh file: UTF-8 when requested or when characters
   cannot be represented in the system ANSI code page, otherwise ANSI/CP_ACP. */
static bool encode_text_out(const char *utf8, bool prefer_utf8, char **out, size_t *out_len, bool *used_utf8) {
    size_t len = strlen(utf8);
    if (prefer_utf8) {
        char *b = xmalloc(len + 1);
        memcpy(b, utf8, len + 1);
        *out = b;
        *out_len = len;
        if (used_utf8) *used_utf8 = true;
        return true;
    }
    wchar_t *w = utf8_to_wide(utf8);
    if (!w) return false;
    BOOL used_default = FALSE;
    int an = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w, -1, NULL, 0, NULL, &used_default);
    if (an <= 0 || used_default) {
        free(w);
        char *b = xmalloc(len + 1);
        memcpy(b, utf8, len + 1);
        *out = b;
        *out_len = len;
        if (used_utf8) *used_utf8 = true;
        return true;
    }
    char *buf = xmalloc((size_t)an + 1);
    int got = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w, -1, buf, an, NULL, &used_default);
    free(w);
    if (got <= 0 || used_default) {
        free(buf);
        char *b = xmalloc(len + 1);
        memcpy(b, utf8, len + 1);
        *out = b;
        *out_len = len;
        if (used_utf8) *used_utf8 = true;
        return true;
    }
    *out = buf;
    *out_len = (size_t)(got - 1);
    if (used_utf8) *used_utf8 = false;
    return true;
}

/* ---------------- Xshell password crypto ---------------- */

static void rc4_crypt(const unsigned char *key, size_t keylen, const unsigned char *in, size_t len,
                      unsigned char *out) {
    unsigned char S[256];
    for (int i = 0; i < 256; i++) S[i] = (unsigned char)i;
    int j = 0;
    for (int i = 0; i < 256; i++) {
        j = (j + S[i] + key[i % (int)keylen]) & 255;
        unsigned char t = S[i];
        S[i] = S[j];
        S[j] = t;
    }
    int a = 0, b = 0;
    for (size_t n = 0; n < len; n++) {
        a = (a + 1) & 255;
        b = (b + S[a]) & 255;
        unsigned char t = S[a];
        S[a] = S[b];
        S[b] = t;
        out[n] = in[n] ^ S[(S[a] + S[b]) & 255];
    }
}

static bool hash_bytes(const wchar_t *alg, const unsigned char *data, size_t len, unsigned char *out, ULONG out_len) {
    BCRYPT_ALG_HANDLE a = NULL;
    BCRYPT_HASH_HANDLE h = NULL;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&a, alg, NULL, 0) == 0 && BCryptCreateHash(a, &h, NULL, 0, NULL, 0, 0) == 0 &&
        BCryptHashData(h, (PUCHAR)data, (ULONG)len, 0) == 0 && BCryptFinishHash(h, out, out_len, 0) == 0) {
        ok = true;
    }
    if (h) BCryptDestroyHash(h);
    if (a) BCryptCloseAlgorithmProvider(a, 0);
    return ok;
}

static bool sha256_buf(const unsigned char *data, size_t len, unsigned char out[32]) {
    return hash_bytes(BCRYPT_SHA256_ALGORITHM, data, len, out, 32);
}

static bool current_sid(char *out, size_t cap) {
    out[0] = 0;
    HANDLE tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    DWORD len = 0;
    GetTokenInformation(tok, TokenUser, NULL, 0, &len);
    if (len == 0) {
        CloseHandle(tok);
        return false;
    }
    BYTE *buf = xmalloc(len);
    bool ok = false;
    if (GetTokenInformation(tok, TokenUser, buf, len, &len)) {
        TOKEN_USER *tu = (TOKEN_USER *)buf;
        LPWSTR sw = NULL;
        if (ConvertSidToStringSidW(tu->User.Sid, &sw)) {
            char *u = wide_to_utf8(sw);
            if (u && u[0]) {
                str_copy(out, cap, u);
                ok = true;
            }
            free(u);
            LocalFree(sw);
        }
    }
    free(buf);
    CloseHandle(tok);
    return ok;
}

static bool current_username(char *out, size_t cap) {
    out[0] = 0;
    wchar_t w[256];
    DWORD sz = (DWORD)(sizeof w / sizeof w[0]);
    if (!GetUserNameW(w, &sz) || !w[0]) return false;
    char *u = wide_to_utf8(w);
    if (!u) return false;
    str_copy(out, cap, u);
    free(u);
    return out[0] != 0;
}

static void key_from_material(const char *material, unsigned char key[32]) {
    sha256_buf((const unsigned char *)material, strlen(material), key);
}

static char *reverse_dup(const char *s) {
    size_t n = strlen(s);
    char *r = xmalloc(n + 1);
    for (size_t i = 0; i < n; i++) r[i] = s[n - 1 - i];
    r[n] = 0;
    return r;
}

bool xsh_password_encrypt(const char *plain, char *b64_out, size_t cap) {
    if (!b64_out || cap == 0) return false;
    b64_out[0] = 0;
    if (!plain) plain = "";
    char sid[256];
    if (!current_sid(sid, sizeof sid)) return false;
    unsigned char key[32];
    key_from_material(sid, key);
    size_t n = strlen(plain);
    if (n > 4096) return false;
    unsigned char *raw = xmalloc(n + 32);
    rc4_crypt(key, sizeof key, (const unsigned char *)plain, n, raw);
    if (!sha256_buf((const unsigned char *)plain, n, raw + n)) {
        free(raw);
        return false;
    }
    DWORD out_n = 0;
    bool ok = false;
    DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    if (CryptBinaryToStringA(raw, (DWORD)(n + 32), flags, NULL, &out_n) || out_n > 0) {
        char *tmp = xmalloc(out_n + 1);
        if (CryptBinaryToStringA(raw, (DWORD)(n + 32), flags, tmp, &out_n)) {
            tmp[out_n] = 0;
            if (out_n < cap) {
                memcpy(b64_out, tmp, out_n + 1);
                ok = true;
            }
        }
        free(tmp);
    }
    free(raw);
    return ok;
}

static bool decrypt_try_key(const unsigned char *key, const unsigned char *data, size_t len, char *out, size_t cap) {
    if (len < 32) return false;
    size_t plen = len - 32;
    if (plen >= cap) return false;
    unsigned char *pt = xmalloc(plen ? plen : 1);
    rc4_crypt(key, 32, data, plen, pt);
    unsigned char digest[32];
    bool ok = sha256_buf(pt, plen, digest) && memcmp(digest, data + plen, 32) == 0;
    if (ok) {
        memcpy(out, pt, plen);
        out[plen] = 0;
    }
    if (ok) SecureZeroMemory(pt, plen ? plen : 1);
    free(pt);
    return ok;
}

bool xsh_password_decrypt_with(const char *b64, const char *sid, const char *user, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = 0;
    if (!b64 || !b64[0] || !sid || !sid[0]) return false;
    DWORD n = 0;
    if (!CryptStringToBinaryA(b64, 0, CRYPT_STRING_BASE64, NULL, &n, NULL, NULL) || n == 0) return false;
    unsigned char *data = xmalloc(n);
    if (!CryptStringToBinaryA(b64, 0, CRYPT_STRING_BASE64, data, &n, NULL, NULL)) {
        free(data);
        return false;
    }
    bool ok = false;
    unsigned char key[32];
    /* Xshell 5.3 - 7.0: SHA256(username + SID). */
    if (!ok && user && user[0]) {
        StrBuf sb;
        sb_init(&sb);
        sb_append_str(&sb, user);
        sb_append_str(&sb, sid);
        key_from_material(sb.data ? sb.data : "", key);
        sb_free(&sb);
        ok = decrypt_try_key(key, data, n, out, cap);
    }
    /* Xshell 5.1 - 5.2: SHA256(SID). */
    if (!ok) {
        key_from_material(sid, key);
        ok = decrypt_try_key(key, data, n, out, cap);
    }
    /* Xshell 7.1+: reversed material variants. */
    if (!ok && user && user[0]) {
        char *rsid = reverse_dup(sid);
        StrBuf sb;
        sb_init(&sb);
        sb_append_str(&sb, rsid);
        sb_append_str(&sb, user);
        key_from_material(sb.data ? sb.data : "", key);
        sb_free(&sb);
        free(rsid);
        ok = decrypt_try_key(key, data, n, out, cap);
    }
    /* Pre-5.1: MD5("!X@s#h$e%l^l&"), no checksum. */
    if (!ok && n < cap) {
        static const unsigned char fixed[16] = {0xba, 0x2d, 0x9b, 0x7e, 0x9c, 0xca, 0x73, 0xd1,
                                                0x52, 0xb2, 0x67, 0x72, 0x66, 0x2d, 0xf5, 0x5e};
        unsigned char *pt = xmalloc(n + 1);
        rc4_crypt(fixed, sizeof fixed, data, n, pt);
        pt[n] = 0;
        bool printable = true;
        for (DWORD i = 0; i < n; i++) {
            if (pt[i] < 0x20 || pt[i] == 0x7f) {
                printable = false;
                break;
            }
        }
        if (printable) {
            memcpy(out, pt, n + 1);
            ok = true;
        }
        free(pt);
    }
    free(data);
    return ok;
}

bool xsh_password_decrypt(const char *b64, char *plain_out, size_t cap) {
    char sid[256] = "", user[256] = "";
    if (!current_sid(sid, sizeof sid)) return false;
    current_username(user, sizeof user);
    return xsh_password_decrypt_with(b64, sid, user, plain_out, cap);
}

/* ---------------- validation ---------------- */

static bool ci_eq_w(const wchar_t *a, const wchar_t *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (towlower(*a) != towlower(*b)) return false;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static bool reserved_device_name(const wchar_t *name) {
    wchar_t base[16];
    size_t n = 0;
    for (const wchar_t *p = name; *p && *p != L'.' && n + 1 < sizeof base / sizeof base[0]; p++) base[n++] = *p;
    base[n] = 0;
    while (n > 0 && base[n - 1] == L' ') base[--n] = 0;
    static const wchar_t *names[] = {L"CON", L"PRN", L"AUX", L"NUL", L"COM1", L"COM2", L"COM3", L"COM4",
                                     L"COM5", L"COM6", L"COM7", L"COM8", L"COM9", L"LPT1", L"LPT2", L"LPT3",
                                     L"LPT4", L"LPT5", L"LPT6", L"LPT7", L"LPT8", L"LPT9"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (ci_eq_w(base, names[i])) return true;
    }
    return false;
}

/* Validate a single path component; returns false with a message in err. */
static bool valid_component(const wchar_t *w, size_t len, bool allow_empty_name_error, StrBuf *err,
                            const char *too_long_msg, const char *illegal_msg, const char *trailing_msg) {
    if (len == 0) {
        if (allow_empty_name_error && err) sb_append_str(err, "文件夹名称不能为空。");
        return !allow_empty_name_error;
    }
    if (len > 120) {
        if (err) sb_append_str(err, too_long_msg);
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        wchar_t c = w[i];
        if (c < 0x20 || c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'/' || c == L'\\' ||
            c == L'|' || c == L'?' || c == L'*') {
            if (err) sb_append_str(err, illegal_msg);
            return false;
        }
    }
    if (w[len - 1] == L' ' || w[len - 1] == L'.') {
        if (err) sb_append_str(err, trailing_msg);
        return false;
    }
    wchar_t *tmp = xmalloc((len + 1) * sizeof(wchar_t));
    memcpy(tmp, w, len * sizeof(wchar_t));
    tmp[len] = 0;
    bool reserved = reserved_device_name(tmp);
    free(tmp);
    if (reserved) {
        if (err) sb_append_str(err, "名称不能使用 Windows 系统保留名称（CON、PRN、AUX、NUL、COM1-9、LPT1-9）。");
        return false;
    }
    return true;
}

bool xsh_name_is_valid(const char *name, StrBuf *err) {
    if (!name || !name[0]) {
        if (err) sb_append_str(err, "会话名称不能为空。");
        return false;
    }
    wchar_t *w = utf8_to_wide(name);
    if (!w) return false;
    bool ok = valid_component(w, wcslen(w), true, err, "会话名称过长（最多 120 个字符）。",
                              "会话名称不能包含下列字符：\\ / : * ? \" < > | 。",
                              "会话名称不能以点或空格结尾。");
    free(w);
    return ok;
}

bool xsh_folder_is_valid(const char *folder, StrBuf *err) {
    if (!folder || !folder[0]) return true;
    if (strlen(folder) >= 128) {
        if (err) sb_append_str(err, "文件夹路径过长（最多 127 字节）。");
        return false;
    }
    wchar_t *w = utf8_to_wide(folder);
    if (!w) return false;
    const wchar_t *p = w;
    bool ok = true;
    while (ok && *p) {
        const wchar_t *slash = wcschr(p, L'/');
        size_t seg_len = slash ? (size_t)(slash - p) : wcslen(p);
        if (seg_len == 0) {
            if (err) sb_append_str(err, "文件夹路径格式无效。");
            ok = false;
            break;
        }
        if ((seg_len == 1 && p[0] == L'.') || (seg_len == 2 && p[0] == L'.' && p[1] == L'.')) {
            if (err) sb_append_str(err, "文件夹路径不能包含 . 或 ..。");
            ok = false;
            break;
        }
        if (!valid_component(p, seg_len, false, err, "文件夹名称过长（每级最多 120 个字符）。",
                             "文件夹名称不能包含下列字符：\\ / : * ? \" < > | 。",
                             "文件夹名称不能以点或空格结尾。")) {
            ok = false;
            break;
        }
        if (!slash) break;
        p = slash + 1;
        if (!*p) {
            if (err) sb_append_str(err, "文件夹路径不能以 / 结尾。");
            ok = false;
        }
    }
    free(w);
    return ok;
}

void xsh_normalize_folder(char *folder, size_t cap) {
    if (!folder || cap == 0) return;
    for (char *p = folder; *p; p++) {
        if (*p == '\\') *p = '/';
    }
    /* trim leading slashes/spaces */
    char *s = folder;
    while (*s == '/' || *s == ' ') s++;
    if (s != folder) memmove(folder, s, strlen(s) + 1);
    /* trim trailing slashes/spaces */
    size_t n = strlen(folder);
    while (n > 0 && (folder[n - 1] == '/' || folder[n - 1] == ' ')) folder[--n] = 0;
}

/* ---------------- .xsh template ---------------- */

static const char *XSH_TEMPLATE =
    "[CONNECTION:PROXY]\r\n"
    "StartUp=0\r\n"
    "Proxy=\r\n"
    "[CONNECTION:SERIAL]\r\n"
    "BaudRate=6\r\n"
    "StopBits=0\r\n"
    "FlowCtrl=0\r\n"
    "Parity=0\r\n"
    "DataBits=3\r\n"
    "ComPort=0\r\n"
    "[SessionInfo]\r\n"
    "Version=" PLEX_SESSION_FORMAT_VERSION "\r\n"
    "Description=" PLEX_SESSION_DESCRIPTION "\r\n"
    "[TRACE]\r\n"
    "SockConn=1\r\n"
    "SshLogin=0\r\n"
    "SshTunneling=0\r\n"
    "SshPacket=0\r\n"
    "TelnetOptNego=0\r\n"
    "[CONNECTION:SSH]\r\n"
    "LaunchAuthAgent=1\r\n"
    "ForwardToXmanager=0\r\n"
    "Compression=0\r\n"
    "KeyExchange=\r\n"
    "KeyExchangeList=ecdh-sha2-nistp256,ecdh-sha2-nistp384,ecdh-sha2-nistp521,diffie-hellman-group-exchange-sha256,diffie-hellman-group-exchange-sha1,diffie-hellman-group14-sha1,diffie-hellman-group1-sha1\r\n"
    "NoTerminal=0\r\n"
    "CipherList=aes128-cbc,3des-cbc,blowfish-cbc,cast128-cbc,arcfour,aes192-cbc,aes256-cbc,rijndael128-cbc,rijndael192-cbc,rijndael256-cbc,aes256-ctr,aes192-ctr,aes128-ctr,rijndael-cbc@lysator.liu.se\r\n"
    "UseAuthAgent=0\r\n"
    "MAC=\r\n"
    "ForwardX11=0\r\n"
    "InitRemoteDirectory=\r\n"
    "VexMode=0\r\n"
    "Cipher=\r\n"
    "Display=localhost:0.0\r\n"
    "FwdReqCount=0\r\n"
    "InitLocalDirectory=\r\n"
    "MACList=hmac-sha1,hmac-sha1-96,hmac-md5,hmac-md5-96,hmac-ripemd160,hmac-ripemd160@openssh.com\r\n"
    "[USERINTERFACE]\r\n"
    "NoQuickButton=0\r\n"
    "ShowOnLinkBar=0\r\n"
    "QuickCommand=\r\n"
    "[CONNECTION:FTP]\r\n"
    "Passive=1\r\n"
    "InitRemoteDirectory=\r\n"
    "InitLocalDirectory=\r\n"
    "[TRANSFER]\r\n"
    "FolderMethod=0\r\n"
    "DropXferHandler=2\r\n"
    "XmodemUploadCmd=rx\r\n"
    "ZmodemUploadCmd=rz -E\r\n"
    "FolderPath=\r\n"
    "YmodemUploadCmd=rb -E\r\n"
    "AutoZmodem=1\r\n"
    "SendFolderPath=\r\n"
    "DuplMethod=0\r\n"
    "XYMODEM_1K=0\r\n"
    "[CONNECTION]\r\n"
    "PasteDelay=0\r\n"
    "Port=22\r\n"
    "Host=\r\n"
    "Protocol=SSH\r\n"
    "AutoReconnect=0\r\n"
    "AutoReconnectLimit=0\r\n"
    "Description=\r\n"
    "AutoReconnectInterval=30\r\n"
    "FtpPort=21\r\n"
    "UseNaglesAlgorithm=0\r\n"
    "IPV=0\r\n"
    "[TERMINAL]\r\n"
    "Rows=32\r\n"
    "CtrlAltIsAltGr=1\r\n"
    "InitOriginMode=0\r\n"
    "InitReverseMode=0\r\n"
    "DisableBlinkingText=0\r\n"
    "CodePage=65001\r\n"
    "InitAutoWrapMode=1\r\n"
    "Cols=120\r\n"
    "InitEchoMode=0\r\n"
    "Type=xterm\r\n"
    "DisableAlternateScreen=0\r\n"
    "CJKAmbiAsWide=1\r\n"
    "ScrollBottomOnKeyPress=0\r\n"
    "DisableTitleChange=0\r\n"
    "ForceEraseOnDEL=0\r\n"
    "InitInsertMode=0\r\n"
    "ShiftForcesLocalUseOfMouse=1\r\n"
    "FontLineCharacter=1\r\n"
    "ScrollbackSize=10240\r\n"
    "InitCursorMode=0\r\n"
    "BackspaceSends=2\r\n"
    "UseAltAsMeta=0\r\n"
    "UseInitSize=1\r\n"
    "UseLAltAsMeta=0\r\n"
    "UseRAltAsMeta=0\r\n"
    "IgnoreResizeRequest=0\r\n"
    "DeleteSends=0\r\n"
    "AltKeyMapPath=\r\n"
    "DisableTermPrinting=0\r\n"
    "ScrollBottomOnTermOutput=1\r\n"
    "FontPowerLine=1\r\n"
    "ScrollErasedText=1\r\n"
    "KeyMap=0\r\n"
    "RecvLLAsCRLF=0\r\n"
    "EraseWithBackgroundColor=1\r\n"
    "InitKeypadMode=0\r\n"
    "InitNewlineMode=0\r\n"
    "TerminalNameForEcho=PlexShell\r\n"
    "[TERMINAL:WINDOW]\r\n"
    "ColorScheme=XTerm\r\n"
    "FontQuality=0\r\n"
    "LineSpace=0\r\n"
    "CursorColor=65280\r\n"
    "CursorBlinkInterval=600\r\n"
    "TabColorType=0\r\n"
    "CursorAppearance=0\r\n"
    "TabColorOther=0\r\n"
    "FontSize=9\r\n"
    "CursorBlink=0\r\n"
    "BoldMethod=2\r\n"
    "BGImageFile=\r\n"
    "CursorTextColor=0\r\n"
    "BGImagePos=0\r\n"
    "FontFace=Consolas\r\n"
    "CharSpace=0\r\n"
    "MarginBottom=2\r\n"
    "MarginLeft=2\r\n"
    "MarginTop=2\r\n"
    "MarginRight=2\r\n"
    "[CONNECTION:TELNET]\r\n"
    "XdispLoc=1\r\n"
    "NegoMode=0\r\n"
    "Display=$PCADDR:0.0\r\n"
    "[CONNECTION:AUTHENTICATION]\r\n"
    "Library=0\r\n"
    "Passphrase=\r\n"
    "Delegation=0\r\n"
    "UseInitScript=0\r\n"
    "TelnetLoginPrompt=ogin:\r\n"
    "UseExpectSend=0\r\n"
    "Password=\r\n"
    "RloginPasswordPrompt=assword:\r\n"
    "TelnetPasswordPrompt=assword:\r\n"
    "ExpectSend_Count=0\r\n"
    "Method=0\r\n"
    "ScriptPath=\r\n"
    "UserKey=\r\n"
    "UserName=\r\n"
    "[LOGGING]\r\n"
    "FilePath=%n_%Y-%m-%d_%t.log\r\n"
    "Overwrite=1\r\n"
    "TermCode=0\r\n"
    "AutoStart=0\r\n"
    "Timestamp=0\r\n"
    "Prompt=0\r\n"
    "[CONNECTION:RLOGIN]\r\n"
    "TermSpeed=38400\r\n"
    "[CONNECTION:KEEPALIVE]\r\n"
    "SendKeepAliveInterval=60\r\n"
    "KeepAliveInterval=60\r\n"
    "TCPKeepAlive=0\r\n"
    "KeepAliveString=\r\n"
    "SendKeepAlive=0\r\n"
    "KeepAlive=1\r\n"
    "[PlexShell]\r\n"
    "Id=\r\n";

/* ---------------- file I/O ---------------- */

static unsigned char *read_file_bytes(const wchar_t *path, size_t *len_out) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(h);
        return NULL;
    }
    size_t len = (size_t)sz.QuadPart;
    unsigned char *buf = xmalloc(len + 1);
    size_t got = 0;
    while (got < len) {
        DWORD rd = 0;
        if (!ReadFile(h, buf + got, (DWORD)(len - got), &rd, NULL) || rd == 0) break;
        got += rd;
    }
    CloseHandle(h);
    buf[got] = 0;
    *len_out = got;
    return buf;
}

static int parse_int_field(const char *s, int def) {
    if (!s || !s[0]) return def;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (!end || *end) return def;
    return (int)v;
}

static bool field_bool(const char *s, bool def) {
    if (!s || !s[0]) return def;
    return strcmp(s, "0") != 0;
}

/* Match a color scheme name ignoring case and separators ("Solarized Dark" ==
   "solarized-dark", "XTerm" == "xterm"). */
static bool color_name_match(const char *a, const char *b) {
    if (!a || !b) return false;
    for (;;) {
        while (*a == ' ' || *a == '\t' || *a == '-' || *a == '_') a++;
        while (*b == ' ' || *b == '\t' || *b == '-' || *b == '_') b++;
        if (!*a || !*b) return *a == 0 && *b == 0;
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++;
        b++;
    }
}

static const char *xsh_theme_id(const char *name) {
    if (!name || !name[0]) return NULL;
    int n = 0;
    const PlexTheme *presets = plex_theme_presets(&n);
    for (int i = 0; i < n; i++) {
        if (presets[i].id && color_name_match(name, presets[i].id)) return presets[i].id;
    }
    return NULL;
}

static void copy_stem_to_name(const wchar_t *path, char *out, size_t cap) {
    const wchar_t *base = path;
    for (const wchar_t *p = path; *p; p++) {
        if (*p == L'\\' || *p == L'/') base = p + 1;
    }
    wchar_t stem[512];
    size_t n = 0;
    for (const wchar_t *p = base; *p && n + 1 < sizeof stem / sizeof stem[0]; p++) stem[n++] = *p;
    stem[n] = 0;
    if (n >= 4) {
        wchar_t *dot = wcsrchr(stem, L'.');
        if (dot && dot > stem && (ci_eq_w(dot, L".xsh") || ci_eq_w(dot, L".XSH"))) *dot = 0;
    }
    char *u = wide_to_utf8(stem);
    if (!u) {
        out[0] = 0;
        return;
    }
    /* Truncate on a UTF-8 boundary to fit the profile field. */
    size_t len = strlen(u);
    if (len >= cap) {
        len = cap - 1;
        while (len > 0 && ((unsigned char)u[len] & 0xC0) == 0x80) len--;
    }
    memcpy(out, u, len);
    out[len] = 0;
    free(u);
}

static bool valid_id(const char *id) {
    if (!id || !id[0]) return false;
    size_t n = strlen(id);
    if (n >= PLEX_PROFILE_ID_LEN) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)id[i];
        if (!(isalnum(c) || c == '-' || c == '_')) return false;
    }
    return true;
}

/* Xshell's [CONNECTION:SERIAL] enumerations. */
static const int XSH_SERIAL_BAUDS[] = {
    110, 300, 600, 1200, 2400, 4800, 9600, 14400, 19200, 38400, 56000, 57600, 115200, 128000, 256000
};

static int serial_baud_from_index(int idx) {
    int n = (int)(sizeof XSH_SERIAL_BAUDS / sizeof XSH_SERIAL_BAUDS[0]);
    if (idx >= 0 && idx < n) return XSH_SERIAL_BAUDS[idx];
    if (idx >= 50) return idx;
    return 9600;
}

static int serial_baud_to_index(int baud) {
    int n = (int)(sizeof XSH_SERIAL_BAUDS / sizeof XSH_SERIAL_BAUDS[0]);
    for (int i = 0; i < n; i++) {
        if (XSH_SERIAL_BAUDS[i] == baud) return i;
    }
    return baud;
}

/* Numeric ComPort values in Xshell files are COM port numbers (0 = default). */
static int serial_port_com_number(const char *s) {
    if (!s || !s[0]) return -1;
    if (!((s[0] == 'C' || s[0] == 'c') && (s[1] == 'O' || s[1] == 'o') && (s[2] == 'M' || s[2] == 'm'))) return -1;
    const char *d = s + 3;
    if (!*d) return -1;
    for (const char *q = d; *q; q++) {
        if (*q < '0' || *q > '9') return -1;
    }
    long v = strtol(d, NULL, 10);
    if (v < 1 || v > 999) return -1;
    return (int)v;
}

int xsh_profile_load(const wchar_t *path, Profile *p, bool *id_added_out) {
    if (id_added_out) *id_added_out = false;
    size_t len = 0;
    unsigned char *raw = read_file_bytes(path, &len);
    if (!raw) return XSH_LOAD_ERROR;
    bool was_utf8 = false;
    char *text = decode_text_bytes(raw, len, &was_utf8);
    free(raw);
    if (!text) return XSH_LOAD_ERROR;
    IniDoc *doc = ini_parse(text, strlen(text), false);
    free(text);

    const char *proto = ini_get(doc, "CONNECTION", "Protocol");
    int protocol = PLEX_PROTO_SSH;
    if (proto && proto[0]) {
        if (str_ieq(proto, "SSH")) protocol = PLEX_PROTO_SSH;
        else if (str_ieq(proto, "TELNET")) protocol = PLEX_PROTO_TELNET;
        else if (str_ieq(proto, "SERIAL")) protocol = PLEX_PROTO_SERIAL;
        else {
            ini_free(doc);
            return XSH_LOAD_SKIP;
        }
    }

    profile_init_defaults(p);
    p->protocol = protocol;
    p->xsh_utf8 = was_utf8;
    copy_stem_to_name(path, p->name, sizeof p->name);

    const char *v;
    if ((v = ini_get(doc, "CONNECTION", "Host")) != NULL) str_copy(p->host, sizeof p->host, v);
    int port = parse_int_field(ini_get(doc, "CONNECTION", "Port"), 22);
    if (port < 1 || port > 65535) port = protocol == PLEX_PROTO_TELNET ? 23 : 22;
    p->port = port;
    if ((v = ini_get(doc, "CONNECTION", "Description")) != NULL) str_copy(p->description, sizeof p->description, v);

    if (protocol == PLEX_PROTO_SERIAL) {
        int bi = parse_int_field(ini_get(doc, "CONNECTION:SERIAL", "BaudRate"), 6);
        p->serial_baud = serial_baud_from_index(bi);
        int db = parse_int_field(ini_get(doc, "CONNECTION:SERIAL", "DataBits"), 3);
        p->serial_data_bits = (db >= 0 && db <= 3) ? 5 + db : 8;
        int sb = parse_int_field(ini_get(doc, "CONNECTION:SERIAL", "StopBits"), 0);
        p->serial_stop_bits = (sb >= 0 && sb <= 2) ? sb : 0;
        int pa = parse_int_field(ini_get(doc, "CONNECTION:SERIAL", "Parity"), 0);
        p->serial_parity = (pa >= 0 && pa <= 4) ? pa : 0;
        int fl = parse_int_field(ini_get(doc, "CONNECTION:SERIAL", "FlowCtrl"), 0);
        p->serial_flow = (fl >= 0 && fl <= 2) ? fl : 0;
        const char *cp = ini_get(doc, "CONNECTION:SERIAL", "ComPort");
        if (cp && cp[0]) {
            char *end = NULL;
            long num = strtol(cp, &end, 10);
            if (end && end != cp && *end == 0) {
                if (num > 0) _snprintf(p->serial_port, sizeof p->serial_port, "COM%ld", num);
                else str_copy(p->serial_port, sizeof p->serial_port, "COM1");
            } else {
                str_copy(p->serial_port, sizeof p->serial_port, cp);
            }
            p->serial_port[sizeof p->serial_port - 1] = 0;
        }
    }

    if ((v = ini_get(doc, "CONNECTION:AUTHENTICATION", "UserName")) != NULL) {
        str_copy(p->username, sizeof p->username, v);
    }
    const char *method = ini_get(doc, "CONNECTION:AUTHENTICATION", "Method");
    if (method) {
        int m = parse_int_field(method, 0);
        p->auth_method = m == 1 ? PLEX_AUTH_PUBLICKEY : (m == 2 ? PLEX_AUTH_KBDINT : PLEX_AUTH_PASSWORD);
    }

    const char *pwb64 = ini_get(doc, "CONNECTION:AUTHENTICATION", "Password");
    if (pwb64 && pwb64[0]) {
        char plain[512] = "";
        if (xsh_password_decrypt(pwb64, plain, sizeof plain)) {
            profile_set_password(p, plain, true);
        }
        SecureZeroMemory(plain, sizeof plain);
    }
    const char *ppb64 = ini_get(doc, "CONNECTION:AUTHENTICATION", "Passphrase");
    if (ppb64 && ppb64[0]) {
        char plain[512] = "";
        if (xsh_password_decrypt(ppb64, plain, sizeof plain)) {
            profile_set_passphrase(p, plain, true);
        }
        SecureZeroMemory(plain, sizeof plain);
    }

    /* Logon scripts: Expect/Send rules + script run on connection. */
    p->use_expect_send = field_bool(ini_get(doc, "CONNECTION:AUTHENTICATION", "UseExpectSend"), false);
    p->use_init_script = field_bool(ini_get(doc, "CONNECTION:AUTHENTICATION", "UseInitScript"), false);
    p->expect_send_count = 0;
    int es_cnt = parse_int_field(ini_get(doc, "CONNECTION:AUTHENTICATION", "ExpectSend_Count"), 0);
    if (es_cnt < 0) es_cnt = 0;
    if (es_cnt > PLEX_MAX_EXPECT_SEND) es_cnt = PLEX_MAX_EXPECT_SEND;
    for (int i = 0; i < es_cnt; i++) {
        ExpectSendRule *r = &p->expect_send[i];
        memset(r, 0, sizeof *r);
        char key[64];
        snprintf(key, sizeof key, "ExpectSend_Expect_%d", i);
        const char *ev = ini_get(doc, "CONNECTION:AUTHENTICATION", key);
        if (!ev) {
            snprintf(key, sizeof key, "ExpectSend_%d_Expect", i);
            ev = ini_get(doc, "CONNECTION:AUTHENTICATION", key);
        }
        if (ev) str_copy(r->expect, sizeof r->expect, ev);
        snprintf(key, sizeof key, "ExpectSend_Send_%d", i);
        const char *sv = ini_get(doc, "CONNECTION:AUTHENTICATION", key);
        if (!sv) {
            snprintf(key, sizeof key, "ExpectSend_%d_Send", i);
            sv = ini_get(doc, "CONNECTION:AUTHENTICATION", key);
        }
        if (sv) str_copy(r->send, sizeof r->send, sv);
        p->expect_send_count = i + 1;
    }
    p->script_path[0] = 0;
    if ((v = ini_get(doc, "CONNECTION:AUTHENTICATION", "ScriptPath")) != NULL && v[0]) {
        str_copy(p->script_path, sizeof p->script_path, v);
    }

    if ((v = ini_get(doc, "PlexShell", "KeyPath")) != NULL && v[0]) {
        str_copy(p->key_path, sizeof p->key_path, v);
    } else if ((v = ini_get(doc, "CONNECTION:AUTHENTICATION", "UserKey")) != NULL && v[0]) {
        /* Older Xshell files may carry a real key file path in UserKey; plain
           key-manager names (e.g. "X270") are not usable paths. */
        if (strchr(v, '\\') || strchr(v, '/') || strchr(v, ':')) str_copy(p->key_path, sizeof p->key_path, v);
    }

    int cols = parse_int_field(ini_get(doc, "TERMINAL", "Cols"), 120);
    if (cols < 20 || cols > 1000) cols = 120;
    int rows = parse_int_field(ini_get(doc, "TERMINAL", "Rows"), 32);
    if (rows < 5 || rows > 300) rows = 32;
    p->cols = cols;
    p->rows = rows;

    if ((v = ini_get(doc, "TERMINAL:WINDOW", "FontFace")) != NULL && v[0]) {
        str_copy(p->font_family, sizeof p->font_family, v);
    }
    int fsz = parse_int_field(ini_get(doc, "TERMINAL:WINDOW", "FontSize"), 9);
    if (fsz < PLEX_FONT_SIZE_MIN) fsz = PLEX_FONT_SIZE_MIN;
    if (fsz > PLEX_FONT_SIZE_MAX) fsz = PLEX_FONT_SIZE_MAX;
    p->font_size = fsz;

    /* Xshell stores the terminal character encoding as [TERMINAL] CodePage. */
    int enc_cp = parse_int_field(ini_get(doc, "TERMINAL", "CodePage"), 65001);
    int enc_idx = plex_encoding_find_codepage((unsigned int)(enc_cp > 0 ? enc_cp : 65001));
    str_copy(p->encoding, sizeof p->encoding, plex_encoding_id(enc_idx < 0 ? 0 : enc_idx));

    /* PlexShell stores its scheme id in [PlexShell]; pure Xshell files carry a
       scheme name in [TERMINAL:WINDOW] ColorScheme (commonly XTerm). */
    p->color_scheme[0] = 0;
    if ((v = ini_get(doc, "PlexShell", "ColorScheme")) != NULL && v[0]) {
        const char *tid = xsh_theme_id(v);
        if (tid) str_copy(p->color_scheme, sizeof p->color_scheme, tid);
    }
    if (!p->color_scheme[0]) {
        v = ini_get(doc, "TERMINAL:WINDOW", "ColorScheme");
        if (v && v[0]) {
            const char *tid = xsh_theme_id(v);
            if (tid) str_copy(p->color_scheme, sizeof p->color_scheme, tid);
        }
    }
    int cs = parse_int_field(ini_get(doc, "PlexShell", "CursorStyle"), 0);
    p->cursor_style = (cs < 0 || cs > 2) ? 0 : cs;
    v = ini_get(doc, "PlexShell", "CmdDetectMode");
    if (v && (str_ieq(v, "osc133") || strcmp(v, "1") == 0)) p->cmd_detect_mode = PLEX_CMD_DETECT_OSC133;
    else p->cmd_detect_mode = PLEX_CMD_DETECT_PROMPT;

    p->log_auto = field_bool(ini_get(doc, "LOGGING", "AutoStart"), false);
    if ((v = ini_get(doc, "LOGGING", "FilePath")) != NULL && v[0]) {
        str_copy(p->log_template, sizeof p->log_template, v);
    } else {
        str_copy(p->log_template, sizeof p->log_template, PLEX_LOG_DEFAULT_TEMPLATE);
    }
    p->log_overwrite = field_bool(ini_get(doc, "LOGGING", "Overwrite"), true);
    p->log_timestamps = field_bool(ini_get(doc, "LOGGING", "Timestamp"), false);
    if ((v = ini_get(doc, "PlexShell", "LogFormat")) != NULL && str_ieq(v, "html")) p->log_format = PLEX_LOG_HTML;
    else p->log_format = PLEX_LOG_TXT;
    if ((v = ini_get(doc, "PlexShell", "LogDir")) != NULL) str_copy(p->log_dir, sizeof p->log_dir, v);
    p->log_raw = field_bool(ini_get(doc, "PlexShell", "LogRaw"), false);
    p->log_prompt_path = field_bool(ini_get(doc, "PlexShell", "LogPromptPath"), false);

    p->forward_x11 = field_bool(ini_get(doc, "CONNECTION:SSH", "ForwardX11"), false);
    p->x11_display[0] = 0;
    if ((v = ini_get(doc, "CONNECTION:SSH", "Display")) != NULL && v[0]) {
        str_copy(p->x11_display, sizeof p->x11_display, v);
    }
    if (!p->x11_display[0]) str_copy(p->x11_display, sizeof p->x11_display, PLEX_X11_DISPLAY_DEFAULT);

    p->fwd_count = 0;
    int fwd_cnt = parse_int_field(ini_get(doc, "CONNECTION:SSH", "FwdReqCount"), 0);
    if (fwd_cnt < 0) fwd_cnt = 0;
    if (fwd_cnt > PLEX_MAX_FWD_RULES) fwd_cnt = PLEX_MAX_FWD_RULES;
    for (int i = 0; i < fwd_cnt; i++) {
        ForwardRule *r = &p->fwd_rules[i];
        memset(r, 0, sizeof *r);
        char key[64];
        snprintf(key, sizeof key, "FwdReq_%d_Incoming", i);
        r->type = parse_int_field(ini_get(doc, "CONNECTION:SSH", key), 0);
        if (r->type < 0 || r->type > 2) r->type = PLEX_FWD_LOCAL;
        snprintf(key, sizeof key, "FwdReq_%d_Source", i);
        if ((v = ini_get(doc, "CONNECTION:SSH", key)) != NULL) {
            str_copy(r->source, sizeof r->source, v);
        }
        snprintf(key, sizeof key, "FwdReq_%d_Port", i);
        r->port = parse_int_field(ini_get(doc, "CONNECTION:SSH", key), 0);
        if (r->port < 0) r->port = 0;
        if (r->port > 65535) r->port = 65535;
        snprintf(key, sizeof key, "FwdReq_%d_LocalOnly", i);
        r->local_only = field_bool(ini_get(doc, "CONNECTION:SSH", key), false);
        snprintf(key, sizeof key, "FwdReq_%d_Host", i);
        if ((v = ini_get(doc, "CONNECTION:SSH", key)) != NULL) {
            str_copy(r->host, sizeof r->host, v);
        }
        snprintf(key, sizeof key, "FwdReq_%d_HostPort", i);
        r->target_port = parse_int_field(ini_get(doc, "CONNECTION:SSH", key), 0);
        if (r->target_port < 0) r->target_port = 0;
        if (r->target_port > 65535) r->target_port = 65535;
        snprintf(key, sizeof key, "FwdReq_%d_Description", i);
        if ((v = ini_get(doc, "CONNECTION:SSH", key)) != NULL) {
            str_copy(r->description, sizeof r->description, v);
        }
        p->fwd_count = i + 1;
    }

    /* Connection proxy: [CONNECTION:PROXY] StartUp/Proxy plus [PlexShell]
       private fields for the full settings and encrypted password. */
    p->proxy_enabled = field_bool(ini_get(doc, "CONNECTION:PROXY", "StartUp"), false);
    p->proxy_type = PLEX_PROXY_SOCKS5;
    const char *pt = ini_get(doc, "PlexShell", "ProxyType");
    if (pt && pt[0]) {
        int t = parse_int_field(pt, PLEX_PROXY_SOCKS5);
        if (t < PLEX_PROXY_SOCKS5 || t > PLEX_PROXY_HTTP) t = PLEX_PROXY_SOCKS5;
        p->proxy_type = t;
    }
    if ((v = ini_get(doc, "PlexShell", "ProxyHost")) != NULL) {
        str_copy(p->proxy_host, sizeof p->proxy_host, v);
    }
    const char *pport = ini_get(doc, "PlexShell", "ProxyPort");
    if (pport && pport[0]) {
        int ppv = parse_int_field(pport, 1080);
        if (ppv >= 1 && ppv <= 65535) p->proxy_port = ppv;
    }
    if ((v = ini_get(doc, "PlexShell", "ProxyUser")) != NULL) {
        str_copy(p->proxy_user, sizeof p->proxy_user, v);
    }
    const char *ppw = ini_get(doc, "PlexShell", "ProxyPass");
    if (ppw && ppw[0]) {
        char plain[512] = "";
        if (xsh_password_decrypt(ppw, plain, sizeof plain)) {
            profile_set_proxy_password(p, plain, true);
        }
        SecureZeroMemory(plain, sizeof plain);
    }
    if (!p->proxy_host[0]) {
        /* Fallback for files that only carry [CONNECTION:PROXY] Proxy=host:port. */
        const char *pv = ini_get(doc, "CONNECTION:PROXY", "Proxy");
        if (pv && pv[0]) {
            const char *colon = strrchr(pv, ':');
            if (colon && colon != pv) {
                size_t hl = (size_t)(colon - pv);
                if (hl >= sizeof p->proxy_host) hl = sizeof p->proxy_host - 1;
                memcpy(p->proxy_host, pv, hl);
                p->proxy_host[hl] = 0;
                int ppv = parse_int_field(colon + 1, 0);
                if (ppv >= 1 && ppv <= 65535) p->proxy_port = ppv;
            } else {
                str_copy(p->proxy_host, sizeof p->proxy_host, pv);
            }
        }
    }

    const char *id = ini_get(doc, "PlexShell", "Id");
    if (valid_id(id)) {
        str_copy(p->id, sizeof p->id, id);
    } else {
        char *nid = make_id();
        str_copy(p->id, sizeof p->id, nid);
        free(nid);
        if (id_added_out) *id_added_out = true;
    }
    ini_free(doc);
    return XSH_LOAD_OK;
}

static void set_or_remove(IniDoc *doc, const char *section, const char *key, const char *value) {
    if (value && value[0]) ini_set(doc, section, key, value);
    else ini_remove(doc, section, key);
}

bool xsh_profile_write(const wchar_t *path, const Profile *p, bool prefer_utf8, const wchar_t *seed_path, StrBuf *err) {
    IniDoc *doc = NULL;
    if (seed_path && seed_path[0]) {
        size_t len = 0;
        unsigned char *raw = read_file_bytes(seed_path, &len);
        if (raw) {
            bool was_utf8 = false;
            char *text = decode_text_bytes(raw, len, &was_utf8);
            free(raw);
            if (text) {
                doc = ini_parse(text, strlen(text), false);
                free(text);
                if (was_utf8) prefer_utf8 = true;
            }
        }
    }
    if (!doc) doc = ini_parse(XSH_TEMPLATE, strlen(XSH_TEMPLATE), false);

    ini_set(doc, "SessionInfo", "Version", PLEX_SESSION_FORMAT_VERSION);
    ini_set(doc, "SessionInfo", "Description", PLEX_SESSION_DESCRIPTION);

    char num[32];
    ini_set(doc, "CONNECTION", "Host", p->host);
    snprintf(num, sizeof num, "%d", p->port > 0 ? p->port : 22);
    ini_set(doc, "CONNECTION", "Port", num);
    ini_set(doc, "CONNECTION", "Protocol",
            p->protocol == PLEX_PROTO_TELNET ? "TELNET" : (p->protocol == PLEX_PROTO_SERIAL ? "SERIAL" : "SSH"));
    ini_set(doc, "CONNECTION", "Description", p->description);

    if (p->protocol == PLEX_PROTO_SERIAL) {
        const char *port = p->serial_port[0] ? p->serial_port : "COM1";
        int com = serial_port_com_number(port);
        char portbuf[160];
        if (com > 0) _snprintf(portbuf, sizeof portbuf, "%d", com);
        else str_copy(portbuf, sizeof portbuf, port);
        ini_set(doc, "CONNECTION:SERIAL", "ComPort", portbuf);
        _snprintf(num, sizeof num, "%d", serial_baud_to_index(p->serial_baud > 0 ? p->serial_baud : 9600));
        ini_set(doc, "CONNECTION:SERIAL", "BaudRate", num);
        int db = (p->serial_data_bits >= 5 && p->serial_data_bits <= 8) ? p->serial_data_bits - 5 : 3;
        _snprintf(num, sizeof num, "%d", db);
        ini_set(doc, "CONNECTION:SERIAL", "DataBits", num);
        int sb = (p->serial_stop_bits >= 0 && p->serial_stop_bits <= 2) ? p->serial_stop_bits : 0;
        _snprintf(num, sizeof num, "%d", sb);
        ini_set(doc, "CONNECTION:SERIAL", "StopBits", num);
        int pa = (p->serial_parity >= 0 && p->serial_parity <= 4) ? p->serial_parity : 0;
        _snprintf(num, sizeof num, "%d", pa);
        ini_set(doc, "CONNECTION:SERIAL", "Parity", num);
        int fl = (p->serial_flow >= 0 && p->serial_flow <= 2) ? p->serial_flow : 0;
        _snprintf(num, sizeof num, "%d", fl);
        ini_set(doc, "CONNECTION:SERIAL", "FlowCtrl", num);
    }

    ini_set(doc, "CONNECTION:AUTHENTICATION", "UserName", p->username);
    snprintf(num, sizeof num, "%d", p->auth_method == PLEX_AUTH_PUBLICKEY ? 1 : (p->auth_method == PLEX_AUTH_KBDINT ? 2 : 0));
    ini_set(doc, "CONNECTION:AUTHENTICATION", "Method", num);

    char pw[512] = "", pp[512] = "";
    char b64[4096] = "";
    if (p->remember_password && profile_get_password(p, pw, sizeof pw) && pw[0] && xsh_password_encrypt(pw, b64, sizeof b64)) {
        ini_set(doc, "CONNECTION:AUTHENTICATION", "Password", b64);
    } else {
        ini_set(doc, "CONNECTION:AUTHENTICATION", "Password", "");
    }
    b64[0] = 0;
    if (p->remember_passphrase && profile_get_passphrase(p, pp, sizeof pp) && pp[0] &&
        xsh_password_encrypt(pp, b64, sizeof b64)) {
        ini_set(doc, "CONNECTION:AUTHENTICATION", "Passphrase", b64);
    } else {
        ini_set(doc, "CONNECTION:AUTHENTICATION", "Passphrase", "");
    }
    SecureZeroMemory(pw, sizeof pw);
    SecureZeroMemory(pp, sizeof pp);
    SecureZeroMemory(b64, sizeof b64);

    /* Logon scripts: Expect/Send rules + optional script run on connection. */
    ini_set(doc, "CONNECTION:AUTHENTICATION", "UseExpectSend", p->use_expect_send ? "1" : "0");
    ini_set(doc, "CONNECTION:AUTHENTICATION", "UseInitScript", p->use_init_script ? "1" : "0");
    set_or_remove(doc, "CONNECTION:AUTHENTICATION", "ScriptPath", p->script_path);
    {
        int es_count = p->expect_send_count;
        if (es_count < 0) es_count = 0;
        if (es_count > PLEX_MAX_EXPECT_SEND) es_count = PLEX_MAX_EXPECT_SEND;
        int old_es = parse_int_field(ini_get(doc, "CONNECTION:AUTHENTICATION", "ExpectSend_Count"), 0);
        if (old_es < 0) old_es = 0;
        if (old_es > 256) old_es = 256;
        if (old_es < es_count) old_es = es_count;
        for (int i = es_count; i < old_es; i++) {
            char key[64];
            snprintf(key, sizeof key, "ExpectSend_Expect_%d", i);
            ini_remove(doc, "CONNECTION:AUTHENTICATION", key);
            snprintf(key, sizeof key, "ExpectSend_Send_%d", i);
            ini_remove(doc, "CONNECTION:AUTHENTICATION", key);
            snprintf(key, sizeof key, "ExpectSend_%d_Expect", i);
            ini_remove(doc, "CONNECTION:AUTHENTICATION", key);
            snprintf(key, sizeof key, "ExpectSend_%d_Send", i);
            ini_remove(doc, "CONNECTION:AUTHENTICATION", key);
        }
        snprintf(num, sizeof num, "%d", es_count);
        ini_set(doc, "CONNECTION:AUTHENTICATION", "ExpectSend_Count", num);
        for (int i = 0; i < es_count; i++) {
            const ExpectSendRule *r = &p->expect_send[i];
            char key[64];
            snprintf(key, sizeof key, "ExpectSend_Expect_%d", i);
            ini_set(doc, "CONNECTION:AUTHENTICATION", key, r->expect);
            snprintf(key, sizeof key, "ExpectSend_Send_%d", i);
            ini_set(doc, "CONNECTION:AUTHENTICATION", key, r->send);
        }
    }
    int ptype = p->proxy_type;
    if (ptype < PLEX_PROXY_SOCKS5 || ptype > PLEX_PROXY_HTTP) ptype = PLEX_PROXY_SOCKS5;
    bool proxy_has_cfg = p->proxy_host[0] || p->proxy_enabled || p->proxy_user[0];
    char proxyval[320] = "";
    if (proxy_has_cfg && p->proxy_host[0]) {
        snprintf(proxyval, sizeof proxyval, "%s:%d", p->proxy_host, p->proxy_port > 0 ? p->proxy_port : 1080);
    }
    ini_set(doc, "CONNECTION:PROXY", "StartUp", p->proxy_enabled ? "1" : "0");
    ini_set(doc, "CONNECTION:PROXY", "Proxy", proxyval);
    if (proxy_has_cfg) {
        snprintf(num, sizeof num, "%d", ptype);
        ini_set(doc, "PlexShell", "ProxyType", num);
        set_or_remove(doc, "PlexShell", "ProxyHost", p->proxy_host);
        snprintf(num, sizeof num, "%d", p->proxy_port > 0 ? p->proxy_port : 1080);
        ini_set(doc, "PlexShell", "ProxyPort", num);
        set_or_remove(doc, "PlexShell", "ProxyUser", p->proxy_user);
        char ppp[512] = "";
        b64[0] = 0;
        if (p->remember_proxy_pass && profile_get_proxy_password(p, ppp, sizeof ppp) && ppp[0] &&
            xsh_password_encrypt(ppp, b64, sizeof b64)) {
            ini_set(doc, "PlexShell", "ProxyPass", b64);
        } else {
            ini_remove(doc, "PlexShell", "ProxyPass");
        }
        SecureZeroMemory(ppp, sizeof ppp);
        SecureZeroMemory(b64, sizeof b64);
    } else {
        ini_remove(doc, "PlexShell", "ProxyType");
        ini_remove(doc, "PlexShell", "ProxyHost");
        ini_remove(doc, "PlexShell", "ProxyPort");
        ini_remove(doc, "PlexShell", "ProxyUser");
        ini_remove(doc, "PlexShell", "ProxyPass");
    }

    snprintf(num, sizeof num, "%d", p->cols > 0 ? p->cols : 120);
    ini_set(doc, "TERMINAL", "Cols", num);
    snprintf(num, sizeof num, "%d", p->rows > 0 ? p->rows : 32);
    ini_set(doc, "TERMINAL", "Rows", num);
    int enc_idx = plex_encoding_find(p->encoding);
    if (enc_idx < 0) enc_idx = 0;
    snprintf(num, sizeof num, "%u", plex_encoding_by_index(enc_idx)->codepage);
    ini_set(doc, "TERMINAL", "CodePage", num);

    /* Xshell's X11 forwarding fields (X DISPLAY mode; Xmanager is not used). */
    ini_set(doc, "CONNECTION:SSH", "ForwardX11", p->forward_x11 ? "1" : "0");
    ini_set(doc, "CONNECTION:SSH", "ForwardToXmanager", "0");
    ini_set(doc, "CONNECTION:SSH", "Display",
            p->x11_display[0] ? p->x11_display : PLEX_X11_DISPLAY_DEFAULT);

    /* Xshell TCP/IP forwarding rules: FwdReqCount + FwdReq_<n>_*. */
    int fwd_count = p->fwd_count;
    if (fwd_count < 0) fwd_count = 0;
    if (fwd_count > PLEX_MAX_FWD_RULES) fwd_count = PLEX_MAX_FWD_RULES;
    int old_fwd = parse_int_field(ini_get(doc, "CONNECTION:SSH", "FwdReqCount"), 0);
    if (old_fwd < 0) old_fwd = 0;
    if (old_fwd > 256) old_fwd = 256;
    if (old_fwd < fwd_count) old_fwd = fwd_count;
    for (int i = fwd_count; i < old_fwd; i++) {
        static const char *suffixes[] = {"Incoming", "Source", "Port", "LocalOnly", "Host", "HostPort",
                                         "Description"};
        for (int k = 0; k < (int)(sizeof suffixes / sizeof suffixes[0]); k++) {
            char key[64];
            snprintf(key, sizeof key, "FwdReq_%d_%s", i, suffixes[k]);
            ini_remove(doc, "CONNECTION:SSH", key);
        }
    }
    snprintf(num, sizeof num, "%d", fwd_count);
    ini_set(doc, "CONNECTION:SSH", "FwdReqCount", num);
    for (int i = 0; i < fwd_count; i++) {
        const ForwardRule *r = &p->fwd_rules[i];
        char key[64];
        int type = r->type;
        if (type < 0 || type > 2) type = PLEX_FWD_LOCAL;
        snprintf(key, sizeof key, "FwdReq_%d_Incoming", i);
        snprintf(num, sizeof num, "%d", type);
        ini_set(doc, "CONNECTION:SSH", key, num);
        snprintf(key, sizeof key, "FwdReq_%d_Source", i);
        ini_set(doc, "CONNECTION:SSH", key, r->source);
        snprintf(key, sizeof key, "FwdReq_%d_Port", i);
        snprintf(num, sizeof num, "%d", r->port > 0 ? r->port : 0);
        ini_set(doc, "CONNECTION:SSH", key, num);
        snprintf(key, sizeof key, "FwdReq_%d_LocalOnly", i);
        ini_set(doc, "CONNECTION:SSH", key, r->local_only ? "1" : "0");
        snprintf(key, sizeof key, "FwdReq_%d_Host", i);
        ini_set(doc, "CONNECTION:SSH", key, type == PLEX_FWD_DYNAMIC ? "" : r->host);
        snprintf(key, sizeof key, "FwdReq_%d_HostPort", i);
        snprintf(num, sizeof num, "%d", type == PLEX_FWD_DYNAMIC ? 0 : (r->target_port > 0 ? r->target_port : 0));
        ini_set(doc, "CONNECTION:SSH", key, num);
        snprintf(key, sizeof key, "FwdReq_%d_Description", i);
        ini_set(doc, "CONNECTION:SSH", key, r->description);
    }

    ini_set(doc, "TERMINAL:WINDOW", "FontFace", p->font_family[0] ? p->font_family : "Consolas");
    snprintf(num, sizeof num, "%d", p->font_size > 0 ? p->font_size : 9);
    ini_set(doc, "TERMINAL:WINDOW", "FontSize", num);

    ini_set(doc, "LOGGING", "AutoStart", p->log_auto ? "1" : "0");
    ini_set(doc, "LOGGING", "FilePath", p->log_template[0] ? p->log_template : PLEX_LOG_DEFAULT_TEMPLATE);
    ini_set(doc, "LOGGING", "Overwrite", p->log_overwrite ? "1" : "0");
    ini_set(doc, "LOGGING", "Timestamp", p->log_timestamps ? "1" : "0");

    /* Minimal [PlexShell] section: only fields without an Xshell counterpart. */
    ini_set(doc, "PlexShell", "Id", p->id[0] ? p->id : "");
    set_or_remove(doc, "PlexShell", "KeyPath", p->key_path);
    set_or_remove(doc, "PlexShell", "ColorScheme", p->color_scheme);
    if (p->cursor_style > 0 && p->cursor_style <= 2) {
        snprintf(num, sizeof num, "%d", p->cursor_style);
        ini_set(doc, "PlexShell", "CursorStyle", num);
    } else {
        ini_remove(doc, "PlexShell", "CursorStyle");
    }
    if (p->log_format == PLEX_LOG_HTML) ini_set(doc, "PlexShell", "LogFormat", "html");
    else ini_remove(doc, "PlexShell", "LogFormat");
    if (p->cmd_detect_mode == PLEX_CMD_DETECT_OSC133) ini_set(doc, "PlexShell", "CmdDetectMode", "osc133");
    else ini_remove(doc, "PlexShell", "CmdDetectMode");
    set_or_remove(doc, "PlexShell", "LogDir", p->log_dir);
    if (p->log_raw) ini_set(doc, "PlexShell", "LogRaw", "1");
    else ini_remove(doc, "PlexShell", "LogRaw");
    if (p->log_prompt_path) ini_set(doc, "PlexShell", "LogPromptPath", "1");
    else ini_remove(doc, "PlexShell", "LogPromptPath");

    size_t text_len = 0;
    char *text = ini_serialize(doc, &text_len);
    ini_free(doc);
    if (!text) {
        if (err) sb_append_str(err, "无法生成会话配置内容。");
        return false;
    }
    char *out = NULL;
    size_t out_len = 0;
    bool used_utf8 = false;
    if (!encode_text_out(text, prefer_utf8, &out, &out_len, &used_utf8)) {
        free(text);
        if (err) sb_append_str(err, "无法转换会话配置编码。");
        return false;
    }
    free(text);
    bool ok = win_atomic_write(path, out, out_len);
    free(out);
    if (!ok) {
        if (err) {
            sb_append_str(err, "无法写入会话文件：");
            char *u = wide_to_utf8(path);
            if (u) {
                sb_append_str(err, u);
                free(u);
            }
        }
        return false;
    }
    return true;
}
