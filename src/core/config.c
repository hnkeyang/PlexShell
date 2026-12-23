#include "core/config.h"
#include "core/keymap.h"
#include "core/style.h"

#include <cJSON.h>
#include <dpapi.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wincrypt.h>

#define SESSIONS_FILE L"sessions.json"
#define SETTINGS_FILE L"settings.json"

static wchar_t *dir_data(void) {
    const wchar_t *env = _wgetenv(L"PLEXSHELL_DATA_DIR");
    wchar_t path[MAX_PATH];
    if (env && env[0]) {
        _snwprintf(path, MAX_PATH, L"%ls", env);
    } else {
        wchar_t *base = win_get_appdata_dir();
        _snwprintf(path, MAX_PATH, L"%ls\\PlexShell", base ? base : L".");
        free(base);
    }
    path[MAX_PATH - 1] = 0;
    win_ensure_dir(path);
    return _wcsdup(path);
}

static wchar_t *dir_local(void) {
    const wchar_t *env = _wgetenv(L"PLEXSHELL_DATA_DIR");
    wchar_t path[MAX_PATH];
    if (env && env[0]) {
        _snwprintf(path, MAX_PATH, L"%ls", env);
    } else {
        wchar_t *base = win_get_localappdata_dir();
        _snwprintf(path, MAX_PATH, L"%ls\\PlexShell", base ? base : L".");
        free(base);
    }
    path[MAX_PATH - 1] = 0;
    win_ensure_dir(path);
    return _wcsdup(path);
}

wchar_t *plex_local_dir(void) {
    return dir_local();
}

char *make_id(void) {
    GUID g;
    if (FAILED(CoCreateGuid(&g))) {
        static unsigned counter = 0;
        char buf[PLEX_PROFILE_ID_LEN];
        snprintf(buf, sizeof buf, "p-%08lx-%08x", (unsigned long)GetTickCount64(), ++counter);
        return xstrdup(buf);
    }
    char buf[PLEX_PROFILE_ID_LEN];
    snprintf(buf, sizeof buf, "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             (unsigned long)g.Data1, g.Data2, g.Data3,
             g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
             g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    return xstrdup(buf);
}

char *secret_protect_b64(const char *plain) {
    if (!plain) plain = "";
    DATA_BLOB in;
    in.pbData = (BYTE *)plain;
    in.cbData = (DWORD)strlen(plain);
    DATA_BLOB out = {0};
    if (!CryptProtectData(&in, L"PlexShell", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        return NULL;
    }
    DWORD n = 0;
    if (!CryptBinaryToStringA(out.pbData, out.cbData, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, NULL, &n)) {
        LocalFree(out.pbData);
        return NULL;
    }
    char *b64 = xmalloc(n + 1);
    if (!CryptBinaryToStringA(out.pbData, out.cbData, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, b64, &n)) {
        free(b64);
        LocalFree(out.pbData);
        return NULL;
    }
    b64[n] = 0;
    LocalFree(out.pbData);
    return b64;
}

char *secret_unprotect_b64(const char *blob) {
    if (!blob || !blob[0]) return NULL;
    DWORD n = 0;
    if (!CryptStringToBinaryA(blob, 0, CRYPT_STRING_BASE64, NULL, &n, NULL, NULL)) return NULL;
    BYTE *raw = xmalloc(n);
    if (!CryptStringToBinaryA(blob, 0, CRYPT_STRING_BASE64, raw, &n, NULL, NULL)) {
        free(raw);
        return NULL;
    }
    DATA_BLOB in = {n, raw};
    DATA_BLOB out = {0};
    char *plain = NULL;
    if (CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        plain = xmalloc(out.cbData + 1);
        memcpy(plain, out.pbData, out.cbData);
        plain[out.cbData] = 0;
        SecureZeroMemory(out.pbData, out.cbData);
        LocalFree(out.pbData);
    }
    free(raw);
    return plain;
}

void profile_set_password(Profile *p, const char *pw, bool remember) {
    memset(p->password_enc, 0, sizeof p->password_enc);
    p->remember_password = false;
    if (remember && pw && pw[0]) {
        char *enc = secret_protect_b64(pw);
        if (enc) {
            str_copy(p->password_enc, sizeof p->password_enc, enc);
            p->remember_password = true;
            free(enc);
        }
    }
}

bool profile_get_password(const Profile *p, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = 0;
    if (!p->remember_password || !p->password_enc[0]) return false;
    char *plain = secret_unprotect_b64(p->password_enc);
    if (!plain) return false;
    str_copy(out, cap, plain);
    SecureZeroMemory(plain, strlen(plain));
    free(plain);
    return true;
}

void profile_set_passphrase(Profile *p, const char *pw, bool remember) {
    memset(p->passphrase_enc, 0, sizeof p->passphrase_enc);
    p->remember_passphrase = false;
    if (remember && pw && pw[0]) {
        char *enc = secret_protect_b64(pw);
        if (enc) {
            str_copy(p->passphrase_enc, sizeof p->passphrase_enc, enc);
            p->remember_passphrase = true;
            free(enc);
        }
    }
}

bool profile_get_passphrase(const Profile *p, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = 0;
    if (!p->remember_passphrase || !p->passphrase_enc[0]) return false;
    char *plain = secret_unprotect_b64(p->passphrase_enc);
    if (!plain) return false;
    str_copy(out, cap, plain);
    SecureZeroMemory(plain, strlen(plain));
    free(plain);
    return true;
}

void config_default_log_dir(char *out, size_t cap) {
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        exe[0] = 0;
    } else {
        wchar_t *slash = wcsrchr(exe, L'\\');
        if (!slash) slash = wcsrchr(exe, L'/');
        if (slash) *slash = 0;
    }
    wchar_t wpath[MAX_PATH];
    _snwprintf(wpath, MAX_PATH, L"%ls\\logs", exe[0] ? exe : L".");
    wpath[MAX_PATH - 1] = 0;
    char *u = wide_to_utf8(wpath);
    str_copy(out, cap, u);
    free(u);
}

void config_effective_log_dir(const Config *cfg, const Profile *p, char *out, size_t cap) {
    (void)cfg;
    if (p && p->log_dir[0]) {
        str_copy(out, cap, p->log_dir);
    } else {
        config_default_log_dir(out, cap);
    }
}

void config_default_session_dir(char *out, size_t cap) {
    wchar_t *dir = dir_data();
    char *u = wide_to_utf8(dir ? dir : L"");
    str_copy(out, cap, u ? u : "");
    free(u);
    free(dir);
}

void config_effective_session_dir(const Config *cfg, char *out, size_t cap) {
    if (cfg && cfg->session_dir[0]) str_copy(out, cap, cfg->session_dir);
    else config_default_session_dir(out, cap);
}

void config_default_zmodem_dir(char *out, size_t cap) {
    wchar_t *docs = win_get_documents_dir();
    wchar_t wpath[MAX_PATH];
    _snwprintf(wpath, MAX_PATH, L"%ls\\PlexShell\\Downloads", docs && docs[0] ? docs : L".");
    wpath[MAX_PATH - 1] = 0;
    free(docs);
    char *u = wide_to_utf8(wpath);
    str_copy(out, cap, u ? u : "");
    free(u);
}

void config_effective_zmodem_dir(const Config *cfg, char *out, size_t cap) {
    if (cfg && cfg->zmodem_dir[0]) str_copy(out, cap, cfg->zmodem_dir);
    else config_default_zmodem_dir(out, cap);
}

void config_effective_zmodem_upload_dir(const Config *cfg, char *out, size_t cap) {
    if (cfg && cfg->zmodem_upload_dir[0]) str_copy(out, cap, cfg->zmodem_upload_dir);
    else str_copy(out, cap, "");
}

void profile_init_defaults(Profile *p) {
    memset(p, 0, sizeof *p);
    p->port = 22;
    p->protocol = PLEX_PROTO_SSH;
    p->auth_method = PLEX_AUTH_PASSWORD;
    p->log_format = PLEX_LOG_TXT;
    str_copy(p->log_template, sizeof p->log_template, PLEX_LOG_DEFAULT_TEMPLATE);
    p->log_overwrite = true;
    p->log_prompt_path = false;
    p->log_raw = false;
    p->cols = 120;
    p->rows = 32;
    str_copy(p->color_scheme, sizeof p->color_scheme, "classic");
    str_copy(p->font_family, sizeof p->font_family, "Consolas");
    p->font_size = 9;
    p->cursor_style = 0;
}

void profile_copy(Profile *dst, const Profile *src) {
    memcpy(dst, src, sizeof *dst);
}

void config_defaults(Config *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->scrollback_lines = 2000;
    cfg->confirm_multiline_paste = true;
    cfg->copy_on_select = false;
    cfg->font_size = 9;
    str_copy(cfg->font_family, sizeof cfg->font_family, "Consolas");
    str_copy(cfg->color_scheme, sizeof cfg->color_scheme, "classic");
    cfg->cursor_style = 0;
    cfg->show_statusbar = true;
    cfg->show_quick_cmd = true;
    cfg->window_maximized = false;
    cfg->session_dir[0] = 0;
    cfg->zmodem_enabled = true;
    cfg->zmodem_close_on_done = false;
    cfg->zmodem_dir[0] = 0;
    cfg->zmodem_upload_dir[0] = 0;
    cfg->startup_count = 0;
    cfg->mouse_middle = 0;
    cfg->mouse_right = 1;
    str_copy(cfg->word_delimiters, sizeof cfg->word_delimiters, PLEX_WORD_DELIM_DEFAULT);
    keymap_set_defaults(cfg->keybinds, &cfg->keybind_count);
    cfg->quick_cmd_count = 0;
    config_default_log_dir(cfg->log_dir, sizeof cfg->log_dir);
}

const char *auth_method_key(int m) {
    switch (m) {
        case PLEX_AUTH_PUBLICKEY: return "publickey";
        case PLEX_AUTH_KBDINT: return "keyboard-interactive";
        default: return "password";
    }
}

int auth_method_from_key(const char *s) {
    if (!s) return PLEX_AUTH_PASSWORD;
    if (str_ieq(s, "publickey")) return PLEX_AUTH_PUBLICKEY;
    if (str_ieq(s, "keyboard-interactive") || str_ieq(s, "kbdint")) return PLEX_AUTH_KBDINT;
    return PLEX_AUTH_PASSWORD;
}

static void jstr(const cJSON *o, const char *key, char *out, size_t cap) {
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);
    if (cJSON_IsString(it) && it->valuestring) str_copy(out, cap, it->valuestring);
}

static bool jbool(const cJSON *o, const char *key, bool def) {
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);
    if (cJSON_IsBool(it)) return cJSON_IsTrue(it);
    if (cJSON_IsNumber(it)) return it->valueint != 0;
    return def;
}

static int jint(const cJSON *o, const char *key, int def) {
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);
    if (cJSON_IsNumber(it)) return it->valueint;
    return def;
}

static char *read_utf8_file(const wchar_t *path, size_t *len_out) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(h);
        return NULL;
    }
    char *buf = xmalloc((size_t)sz.QuadPart + 1);
    DWORD rd = 0;
    if (!ReadFile(h, buf, (DWORD)sz.QuadPart, &rd, NULL)) rd = 0;
    CloseHandle(h);
    buf[rd] = 0;
    /* Strip UTF-8 BOM if present. */
    if (rd >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF) {
        memmove(buf, buf + 3, rd - 3 + 1);
        rd -= 3;
    }
    if (len_out) *len_out = rd;
    return buf;
}

static void parse_profile(const cJSON *pj, Profile *p) {
    profile_init_defaults(p);
    jstr(pj, "id", p->id, sizeof p->id);
    jstr(pj, "name", p->name, sizeof p->name);
    jstr(pj, "folder", p->folder, sizeof p->folder);
    jstr(pj, "description", p->description, sizeof p->description);
    jstr(pj, "host", p->host, sizeof p->host);
    jstr(pj, "username", p->username, sizeof p->username);
    int port = jint(pj, "port", 22);
    if (port < 1 || port > 65535) port = 22;
    p->port = port;
    char proto[16] = "ssh";
    jstr(pj, "protocol", proto, sizeof proto);
    p->protocol = str_ieq(proto, "telnet") ? PLEX_PROTO_TELNET : PLEX_PROTO_SSH;
    char am[64] = "";
    jstr(pj, "auth", am, sizeof am);
    p->auth_method = auth_method_from_key(am);
    p->remember_password = jbool(pj, "remember_password", false);
    jstr(pj, "password_enc", p->password_enc, sizeof p->password_enc);
    jstr(pj, "key_path", p->key_path, sizeof p->key_path);
    p->remember_passphrase = jbool(pj, "remember_passphrase", false);
    jstr(pj, "passphrase_enc", p->passphrase_enc, sizeof p->passphrase_enc);
    p->log_auto = jbool(pj, "log_auto", false);
    char lf[16] = "txt";
    jstr(pj, "log_format", lf, sizeof lf);
    p->log_format = str_ieq(lf, "html") ? PLEX_LOG_HTML : PLEX_LOG_TXT;
    p->log_timestamps = jbool(pj, "log_timestamps", false);
    jstr(pj, "log_dir", p->log_dir, sizeof p->log_dir);
    jstr(pj, "log_template", p->log_template, sizeof p->log_template);
    if (!p->log_template[0]) str_copy(p->log_template, sizeof p->log_template, PLEX_LOG_DEFAULT_TEMPLATE);
    p->log_overwrite = jbool(pj, "log_overwrite", true);
    p->log_prompt_path = jbool(pj, "log_prompt_path", false);
    p->log_raw = jbool(pj, "log_raw", false);
    p->cols = jint(pj, "cols", 120);
    p->rows = jint(pj, "rows", 32);
    if (p->cols < 20 || p->cols > 1000) p->cols = 120;
    if (p->rows < 5 || p->rows > 300) p->rows = 32;
    char scheme[32] = "";
    jstr(pj, "color_scheme", scheme, sizeof scheme);
    if (scheme[0] && plex_theme_find(scheme) >= 0) str_copy(p->color_scheme, sizeof p->color_scheme, scheme);
    char family[64] = "";
    jstr(pj, "font_family", family, sizeof family);
    if (family[0]) str_copy(p->font_family, sizeof p->font_family, family);
    p->font_size = jint(pj, "font_size", p->font_size);
    if (p->font_size < 6) p->font_size = 6;
    if (p->font_size > 32) p->font_size = 32;
    p->cursor_style = jint(pj, "cursor_style", p->cursor_style);
    if (p->cursor_style < 0 || p->cursor_style > 2) p->cursor_style = 0;
    if (!p->id[0]) {
        char *id = make_id();
        str_copy(p->id, sizeof p->id, id);
        free(id);
    }
}

static bool read_profiles_file(Config *cfg, const wchar_t *path) {
    size_t len = 0;
    char *text = read_utf8_file(path, &len);
    if (!text) return false;
    bool ok = false;
    cJSON *root = cJSON_Parse(text);
    if (root) {
        cfg->profile_count = 0;
        const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "profiles");
        if (cJSON_IsArray(arr)) {
            const cJSON *it = NULL;
            cJSON_ArrayForEach(it, arr) {
                if (!cJSON_IsObject(it) || cfg->profile_count >= PLEX_MAX_PROFILES) continue;
                parse_profile(it, &cfg->profiles[cfg->profile_count]);
                cfg->profile_count++;
            }
        }
        cJSON_Delete(root);
        ok = true;
    }
    free(text);
    return ok;
}

bool config_load_sessions_from_dir(Config *cfg, const char *dir_utf8) {
    if (!cfg) return false;
    wchar_t *sdir = NULL;
    if (dir_utf8 && dir_utf8[0]) sdir = utf8_to_wide(dir_utf8);
    if (!sdir || !sdir[0]) {
        free(sdir);
        sdir = dir_data();
    }
    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%ls\\%ls", sdir, SESSIONS_FILE);
    path[MAX_PATH - 1] = 0;
    bool ok = read_profiles_file(cfg, path);
    free(sdir);
    return ok;
}

bool config_load(Config *cfg) {
    config_defaults(cfg);
    wchar_t *dir = dir_data();

    /* settings.json */
    wchar_t spath[MAX_PATH];
    _snwprintf(spath, MAX_PATH, L"%ls\\%ls", dir, SETTINGS_FILE);
    size_t len = 0;
    char *text = read_utf8_file(spath, &len);
    if (text) {
        cJSON *root = cJSON_Parse(text);
        if (root) {
            int settings_ver = jint(root, "version", 1);
            cfg->scrollback_lines = jint(root, "scrollback_lines", cfg->scrollback_lines);
            if (cfg->scrollback_lines < 100) cfg->scrollback_lines = 100;
            if (cfg->scrollback_lines > 50000) cfg->scrollback_lines = 50000;
            cfg->confirm_multiline_paste = jbool(root, "confirm_multiline_paste", true);
            cfg->copy_on_select = jbool(root, "copy_on_select", false);
            cfg->font_size = jint(root, "font_size", 9);
            if (cfg->font_size < 8) cfg->font_size = 8;
            if (cfg->font_size > 28) cfg->font_size = 28;
            char family[64] = "";
            jstr(root, "font_family", family, sizeof family);
            if (family[0]) str_copy(cfg->font_family, sizeof cfg->font_family, family);
            char scheme[32] = "";
            jstr(root, "color_scheme", scheme, sizeof scheme);
            if (scheme[0] && plex_theme_find(scheme) >= 0) str_copy(cfg->color_scheme, sizeof cfg->color_scheme, scheme);
            cfg->cursor_style = jint(root, "cursor_style", 0);
            if (cfg->cursor_style < 0 || cfg->cursor_style > 2) cfg->cursor_style = 0;
            jstr(root, "log_dir", cfg->log_dir, sizeof cfg->log_dir);
            jstr(root, "session_dir", cfg->session_dir, sizeof cfg->session_dir);
            cfg->zmodem_enabled = jbool(root, "zmodem_enabled", cfg->zmodem_enabled);
            cfg->zmodem_close_on_done = jbool(root, "zmodem_close_on_done", cfg->zmodem_close_on_done);
            jstr(root, "zmodem_dir", cfg->zmodem_dir, sizeof cfg->zmodem_dir);
            jstr(root, "zmodem_upload_dir", cfg->zmodem_upload_dir, sizeof cfg->zmodem_upload_dir);
            jstr(root, "last_profile", cfg->last_profile, sizeof cfg->last_profile);
            if (!cfg->log_dir[0]) config_default_log_dir(cfg->log_dir, sizeof cfg->log_dir);
            cfg->show_statusbar = jbool(root, "show_statusbar", cfg->show_statusbar);
            cfg->show_quick_cmd = jbool(root, "show_quick_cmd", cfg->show_quick_cmd);
            cfg->window_maximized = jbool(root, "window_maximized", cfg->window_maximized);
            cfg->mouse_middle = jint(root, "mouse_middle", cfg->mouse_middle);
            if (cfg->mouse_middle < 0 || cfg->mouse_middle > 2) cfg->mouse_middle = 0;
            cfg->mouse_right = jint(root, "mouse_right", cfg->mouse_right);
            if (cfg->mouse_right < 0 || cfg->mouse_right > 2) cfg->mouse_right = 1;
            jstr(root, "word_delimiters", cfg->word_delimiters, sizeof cfg->word_delimiters);
            if (settings_ver < 2 && strcmp(cfg->word_delimiters, "!\"$'()*;<>[\\]^`{|}") == 0) {
                /* Upgraded default delimiter set for version 1 files that kept the old default. */
                str_copy(cfg->word_delimiters, sizeof cfg->word_delimiters, PLEX_WORD_DELIM_DEFAULT);
            }
            cfg->startup_count = 0;
            const cJSON *sarr = cJSON_GetObjectItemCaseSensitive(root, "startup_sessions");
            if (cJSON_IsArray(sarr)) {
                const cJSON *it = NULL;
                cJSON_ArrayForEach(it, sarr) {
                    if (!cJSON_IsString(it) || !it->valuestring || !it->valuestring[0]) continue;
                    if (cfg->startup_count >= PLEX_MAX_STARTUP_SESSIONS) break;
                    str_copy(cfg->startup_sessions[cfg->startup_count], PLEX_PROFILE_ID_LEN, it->valuestring);
                    cfg->startup_count++;
                }
            }
            const cJSON *karr = cJSON_GetObjectItemCaseSensitive(root, "keybindings");
            if (cJSON_IsArray(karr)) {
                cfg->keybind_count = 0;
                const cJSON *it = NULL;
                cJSON_ArrayForEach(it, karr) {
                    if (!cJSON_IsObject(it) || cfg->keybind_count >= PLEX_MAX_KEYBINDS) continue;
                    KeyBinding kb;
                    memset(&kb, 0, sizeof kb);
                    jstr(it, "combo", kb.combo, sizeof kb.combo);
                    if (!kb.combo[0]) continue;
                    kb.type = jint(it, "type", PLEX_KB_TYPE_MENU);
                    if (kb.type != PLEX_KB_TYPE_STRING) kb.type = PLEX_KB_TYPE_MENU;
                    kb.action = jint(it, "action", 0);
                    jstr(it, "param", kb.param, sizeof kb.param);
                    if (kb.type == PLEX_KB_TYPE_MENU && kb.action <= 0) continue;
                    cfg->keybinds[cfg->keybind_count++] = kb;
                }
                /* Version 1 files only stored the first batch of shortcuts; append
                   newer default actions (menu Alt shortcuts, quick commands) that are
                   not covered yet without discarding user customisations. */
                if (settings_ver < 2) {
                    KeyBinding defs[PLEX_MAX_KEYBINDS];
                    int defc = 0;
                    keymap_set_defaults(defs, &defc);
                    for (int i = 0; i < defc && cfg->keybind_count < PLEX_MAX_KEYBINDS; i++) {
                        const KeyBinding *d = &defs[i];
                        bool covered = false;
                        for (int j = 0; j < cfg->keybind_count; j++) {
                            if (str_ieq(cfg->keybinds[j].combo, d->combo)) {
                                covered = true;
                                break;
                            }
                        }
                        if (!covered) cfg->keybinds[cfg->keybind_count++] = *d;
                    }
                }
            }
            cfg->restore_count = 0;
            const cJSON *rarr = cJSON_GetObjectItemCaseSensitive(root, "restore_sessions");
            if (cJSON_IsArray(rarr)) {
                const cJSON *it = NULL;
                cJSON_ArrayForEach(it, rarr) {
                    if (!cJSON_IsObject(it) || cfg->restore_count >= PLEX_MAX_RESTORE_SESSIONS) continue;
                    RestoreSession rs;
                    memset(&rs, 0, sizeof rs);
                    jstr(it, "id", rs.id, sizeof rs.id);
                    jstr(it, "name", rs.name, sizeof rs.name);
                    jstr(it, "host", rs.host, sizeof rs.host);
                    int port = jint(it, "port", 22);
                    if (port < 1 || port > 65535) port = 22;
                    rs.port = port;
                    char proto[16] = "ssh";
                    jstr(it, "protocol", proto, sizeof proto);
                    rs.protocol = str_ieq(proto, "telnet") ? PLEX_PROTO_TELNET : PLEX_PROTO_SSH;
                    jstr(it, "username", rs.username, sizeof rs.username);
                    if (!rs.host[0] && !rs.name[0]) continue;
                    cfg->restore_sessions[cfg->restore_count++] = rs;
                }
            }
            cfg->quick_cmd_count = 0;
            const cJSON *qarr = cJSON_GetObjectItemCaseSensitive(root, "quick_cmds");
            if (cJSON_IsArray(qarr)) {
                const cJSON *it = NULL;
                cJSON_ArrayForEach(it, qarr) {
                    if (!cJSON_IsObject(it) || cfg->quick_cmd_count >= PLEX_MAX_QUICK_CMDS) continue;
                    QuickCmd qc;
                    memset(&qc, 0, sizeof qc);
                    qc.enter = true;
                    jstr(it, "name", qc.name, sizeof qc.name);
                    jstr(it, "text", qc.text, sizeof qc.text);
                    qc.enter = jbool(it, "enter", true);
                    if (!qc.text[0]) continue;
                    cfg->quick_cmds[cfg->quick_cmd_count++] = qc;
                }
            }
            cJSON_Delete(root);
        }
        free(text);
    }

    /* sessions.json */
    wchar_t *sdir = NULL;
    if (cfg->session_dir[0]) sdir = utf8_to_wide(cfg->session_dir);
    if (!sdir || !sdir[0]) {
        free(sdir);
        sdir = dir_data();
    }
    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%ls\\%ls", sdir, SESSIONS_FILE);
    path[MAX_PATH - 1] = 0;
    read_profiles_file(cfg, path);
    free(sdir);
    free(dir);
    return true;
}

static cJSON *profile_to_json(const Profile *p) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", p->id);
    cJSON_AddStringToObject(o, "name", p->name);
    cJSON_AddStringToObject(o, "folder", p->folder);
    cJSON_AddStringToObject(o, "description", p->description);
    cJSON_AddStringToObject(o, "host", p->host);
    cJSON_AddNumberToObject(o, "port", p->port);
    cJSON_AddStringToObject(o, "protocol", p->protocol == PLEX_PROTO_TELNET ? "telnet" : "ssh");
    cJSON_AddStringToObject(o, "username", p->username);
    cJSON_AddStringToObject(o, "auth", auth_method_key(p->auth_method));
    cJSON_AddBoolToObject(o, "remember_password", p->remember_password);
    cJSON_AddStringToObject(o, "password_enc", p->remember_password ? p->password_enc : "");
    cJSON_AddStringToObject(o, "key_path", p->key_path);
    cJSON_AddBoolToObject(o, "remember_passphrase", p->remember_passphrase);
    cJSON_AddStringToObject(o, "passphrase_enc", p->remember_passphrase ? p->passphrase_enc : "");
    cJSON_AddBoolToObject(o, "log_auto", p->log_auto);
    cJSON_AddStringToObject(o, "log_format", p->log_format == PLEX_LOG_HTML ? "html" : "txt");
    cJSON_AddBoolToObject(o, "log_timestamps", p->log_timestamps);
    cJSON_AddStringToObject(o, "log_dir", p->log_dir);
    cJSON_AddStringToObject(o, "log_template", p->log_template[0] ? p->log_template : PLEX_LOG_DEFAULT_TEMPLATE);
    cJSON_AddBoolToObject(o, "log_overwrite", p->log_overwrite);
    cJSON_AddBoolToObject(o, "log_prompt_path", p->log_prompt_path);
    cJSON_AddBoolToObject(o, "log_raw", p->log_raw);
    cJSON_AddNumberToObject(o, "cols", p->cols);
    cJSON_AddNumberToObject(o, "rows", p->rows);
    cJSON_AddStringToObject(o, "color_scheme", p->color_scheme);
    cJSON_AddStringToObject(o, "font_family", p->font_family);
    cJSON_AddNumberToObject(o, "font_size", p->font_size);
    cJSON_AddNumberToObject(o, "cursor_style", p->cursor_style);
    return o;
}

bool config_save(const Config *cfg) {
    wchar_t *dir = dir_data();
    bool ok = true;

    cJSON *sroot = cJSON_CreateObject();
    cJSON_AddNumberToObject(sroot, "version", 2);
    cJSON_AddStringToObject(sroot, "last_profile", cfg->last_profile);
    cJSON_AddNumberToObject(sroot, "scrollback_lines", cfg->scrollback_lines);
    cJSON_AddBoolToObject(sroot, "confirm_multiline_paste", cfg->confirm_multiline_paste);
    cJSON_AddBoolToObject(sroot, "copy_on_select", cfg->copy_on_select);
    cJSON_AddNumberToObject(sroot, "font_size", cfg->font_size);
    cJSON_AddStringToObject(sroot, "font_family", cfg->font_family);
    cJSON_AddStringToObject(sroot, "color_scheme", cfg->color_scheme);
    cJSON_AddNumberToObject(sroot, "cursor_style", cfg->cursor_style);
    cJSON_AddStringToObject(sroot, "log_dir", cfg->log_dir);
    cJSON_AddStringToObject(sroot, "session_dir", cfg->session_dir);
    cJSON_AddBoolToObject(sroot, "zmodem_enabled", cfg->zmodem_enabled);
    cJSON_AddBoolToObject(sroot, "zmodem_close_on_done", cfg->zmodem_close_on_done);
    cJSON_AddStringToObject(sroot, "zmodem_dir", cfg->zmodem_dir);
    cJSON_AddStringToObject(sroot, "zmodem_upload_dir", cfg->zmodem_upload_dir);
    cJSON_AddBoolToObject(sroot, "show_statusbar", cfg->show_statusbar);
    cJSON_AddBoolToObject(sroot, "show_quick_cmd", cfg->show_quick_cmd);
    cJSON_AddBoolToObject(sroot, "window_maximized", cfg->window_maximized);
    cJSON_AddNumberToObject(sroot, "mouse_middle", cfg->mouse_middle);
    cJSON_AddNumberToObject(sroot, "mouse_right", cfg->mouse_right);
    cJSON_AddStringToObject(sroot, "word_delimiters", cfg->word_delimiters);
    cJSON *sarr = cJSON_AddArrayToObject(sroot, "startup_sessions");
    for (int i = 0; i < cfg->startup_count && i < PLEX_MAX_STARTUP_SESSIONS; i++) {
        if (cfg->startup_sessions[i][0]) cJSON_AddItemToArray(sarr, cJSON_CreateString(cfg->startup_sessions[i]));
    }
    cJSON *karr = cJSON_AddArrayToObject(sroot, "keybindings");
    for (int i = 0; i < cfg->keybind_count && i < PLEX_MAX_KEYBINDS; i++) {
        const KeyBinding *kb = &cfg->keybinds[i];
        if (!kb->combo[0]) continue;
        cJSON *ko = cJSON_CreateObject();
        if (!ko) continue;
        cJSON_AddStringToObject(ko, "combo", kb->combo);
        cJSON_AddNumberToObject(ko, "type", kb->type == PLEX_KB_TYPE_STRING ? PLEX_KB_TYPE_STRING : PLEX_KB_TYPE_MENU);
        cJSON_AddNumberToObject(ko, "action", kb->action);
        cJSON_AddStringToObject(ko, "param", kb->param);
        cJSON_AddItemToArray(karr, ko);
    }
    cJSON *rarr = cJSON_AddArrayToObject(sroot, "restore_sessions");
    for (int i = 0; i < cfg->restore_count && i < PLEX_MAX_RESTORE_SESSIONS; i++) {
        const RestoreSession *rs = &cfg->restore_sessions[i];
        cJSON *ro = cJSON_CreateObject();
        if (!ro) continue;
        cJSON_AddStringToObject(ro, "id", rs->id);
        cJSON_AddStringToObject(ro, "name", rs->name);
        cJSON_AddStringToObject(ro, "host", rs->host);
        cJSON_AddNumberToObject(ro, "port", rs->port);
        cJSON_AddStringToObject(ro, "protocol", rs->protocol == PLEX_PROTO_TELNET ? "telnet" : "ssh");
        cJSON_AddStringToObject(ro, "username", rs->username);
        cJSON_AddItemToArray(rarr, ro);
    }
    cJSON *qarr = cJSON_AddArrayToObject(sroot, "quick_cmds");
    for (int i = 0; i < cfg->quick_cmd_count && i < PLEX_MAX_QUICK_CMDS; i++) {
        cJSON *qo = cJSON_CreateObject();
        if (!qo) continue;
        cJSON_AddStringToObject(qo, "name", cfg->quick_cmds[i].name);
        cJSON_AddStringToObject(qo, "text", cfg->quick_cmds[i].text);
        cJSON_AddBoolToObject(qo, "enter", cfg->quick_cmds[i].enter);
        cJSON_AddItemToArray(qarr, qo);
    }
    char *stext = cJSON_Print(sroot);
    cJSON_Delete(sroot);
    wchar_t spath[MAX_PATH];
    _snwprintf(spath, MAX_PATH, L"%ls\\%ls", dir, SETTINGS_FILE);
    if (!stext || !win_atomic_write(spath, stext, strlen(stext))) ok = false;
    if (stext) free(stext);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "version", 1);
    cJSON *arr = cJSON_AddArrayToObject(root, "profiles");
    for (int i = 0; i < cfg->profile_count; i++) {
        cJSON_AddItemToArray(arr, profile_to_json(&cfg->profiles[i]));
    }
    char *text = cJSON_Print(root);
    cJSON_Delete(root);
    wchar_t *sdir = NULL;
    if (cfg->session_dir[0]) sdir = utf8_to_wide(cfg->session_dir);
    if (!sdir || !sdir[0]) {
        free(sdir);
        sdir = dir_data();
    }
    win_ensure_dir(sdir);
    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%ls\\%ls", sdir, SESSIONS_FILE);
    path[MAX_PATH - 1] = 0;
    if (!text || !win_atomic_write(path, text, strlen(text))) ok = false;
    if (text) free(text);
    free(sdir);
    free(dir);
    return ok;
}

int config_find_profile_by_id(const Config *cfg, const char *id) {
    if (!id) return -1;
    for (int i = 0; i < cfg->profile_count; i++) {
        if (strcmp(cfg->profiles[i].id, id) == 0) return i;
    }
    return -1;
}

int config_find_profile_by_name(const Config *cfg, const char *name) {
    if (!name) return -1;
    for (int i = 0; i < cfg->profile_count; i++) {
        if (str_ieq(cfg->profiles[i].name, name)) return i;
    }
    return -1;
}

bool profile_is_valid(const Profile *p, StrBuf *err) {
    if (!p->name[0]) {
        if (err) sb_append_str(err, "会话名称不能为空。");
        return false;
    }
    if (!p->host[0]) {
        if (err) sb_append_str(err, "主机地址不能为空。");
        return false;
    }
    if (p->port < 1 || p->port > 65535) {
        if (err) sb_append_str(err, "端口必须在 1-65535 之间。");
        return false;
    }
    if (p->protocol != PLEX_PROTO_TELNET && !p->username[0]) {
        if (err) sb_append_str(err, "用户名不能为空。");
        return false;
    }
    if (p->protocol != PLEX_PROTO_TELNET && p->auth_method == PLEX_AUTH_PUBLICKEY && !p->key_path[0]) {
        if (err) sb_append_str(err, "公钥认证需要选择私钥文件。");
        return false;
    }
    return true;
}

bool profile_add(Config *cfg, Profile *p, StrBuf *err) {
    if (cfg->profile_count >= PLEX_MAX_PROFILES) {
        if (err) sb_append_str(err, "会话数量已达上限。");
        return false;
    }
    if (!p->id[0]) {
        char *id = make_id();
        str_copy(p->id, sizeof p->id, id);
        free(id);
    }
    cfg->profiles[cfg->profile_count++] = *p;
    return true;
}

bool profile_update(Config *cfg, int index, const Profile *p, StrBuf *err) {
    if (index < 0 || index >= cfg->profile_count) {
        if (err) sb_append_str(err, "会话不存在。");
        return false;
    }
    Profile *dst = &cfg->profiles[index];
    char old_id[PLEX_PROFILE_ID_LEN];
    str_copy(old_id, sizeof old_id, dst->id);
    *dst = *p;
    str_copy(dst->id, sizeof dst->id, old_id);
    return true;
}

bool profile_delete(Config *cfg, int index) {
    if (index < 0 || index >= cfg->profile_count) return false;
    if (index < cfg->profile_count - 1) {
        memmove(&cfg->profiles[index], &cfg->profiles[index + 1],
                (size_t)(cfg->profile_count - index - 1) * sizeof(Profile));
    }
    cfg->profile_count--;
    memset(&cfg->profiles[cfg->profile_count], 0, sizeof(Profile));
    return true;
}
