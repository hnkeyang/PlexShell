#include "core/config.h"
#include "core/ini.h"
#include "core/keymap.h"
#include "core/style.h"
#include "core/xsh.h"
#include "ui/resource.h"

#include <cJSON.h>
#include <dpapi.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wincrypt.h>

#define SETTINGS_INI L"settings.ini"
#define SETTINGS_JSON L"settings.json"
#define SESSIONS_JSON L"sessions.json"
#define SESSIONS_JSON_MIGRATED L"sessions.json.migrated"
#define SETTINGS_JSON_MIGRATED L"settings.json.migrated"

/* ---------------- data directories ---------------- */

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

/* ---------------- secrets (DPAPI, in-memory only for sessions) ---------------- */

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

/* ---------------- log / zmodem / session dirs ---------------- */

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

/* ---------------- profile defaults ---------------- */

void profile_init_defaults(Profile *p) {
    memset(p, 0, sizeof *p);
    p->port = 22;
    p->protocol = PLEX_PROTO_SSH;
    str_copy(p->serial_port, sizeof p->serial_port, "COM1");
    p->serial_baud = 9600;
    p->serial_data_bits = 8;
    p->serial_stop_bits = 0;
    p->serial_parity = 0;
    p->serial_flow = 0;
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
    cfg->sessions_show_on_startup = false;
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

/* ---------------- legacy JSON helpers (migration only) ---------------- */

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
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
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
    if (rd >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF) {
        memmove(buf, buf + 3, rd - 3 + 1);
        rd -= 3;
    }
    if (len_out) *len_out = rd;
    return buf;
}

/* The effective session directory is recorded in a small pointer file inside
   the default data directory so settings.ini itself can live in the session
   directory (and travel with it). */
static wchar_t *session_dir_pointer_path(void) {
    wchar_t *dir = dir_data();
    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%ls\\session_dir.txt", dir ? dir : L"");
    path[MAX_PATH - 1] = 0;
    free(dir);
    return _wcsdup(path);
}

static bool read_session_dir_pointer(char *out, size_t cap) {
    if (out && cap) out[0] = 0;
    wchar_t *pp = session_dir_pointer_path();
    size_t len = 0;
    char *text = read_utf8_file(pp, &len);
    free(pp);
    if (!text) return false;
    while (len > 0 && (text[len - 1] == '\r' || text[len - 1] == '\n' || text[len - 1] == ' ' || text[len - 1] == '\t')) {
        text[--len] = 0;
    }
    char *p = text;
    while (*p == ' ' || *p == '\t') p++;
    bool ok = p[0] != 0;
    if (ok) str_copy(out, cap, p);
    free(text);
    return ok;
}

static void write_session_dir_pointer(const char *session_dir_utf8) {
    wchar_t *pp = session_dir_pointer_path();
    if (!session_dir_utf8 || !session_dir_utf8[0]) {
        DeleteFileW(pp);
    } else {
        win_atomic_write(pp, session_dir_utf8, strlen(session_dir_utf8));
    }
    free(pp);
}

static void parse_profile_legacy(const cJSON *pj, Profile *p) {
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
    p->protocol = str_ieq(proto, "telnet") ? PLEX_PROTO_TELNET
                  : (str_ieq(proto, "serial") ? PLEX_PROTO_SERIAL : PLEX_PROTO_SSH);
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

/* ---------------- settings.ini ---------------- */

static void ini_set_int(IniDoc *d, const char *sec, const char *key, int v) {
    char b[32];
    snprintf(b, sizeof b, "%d", v);
    ini_set(d, sec, key, b);
}

static void ini_set_bool(IniDoc *d, const char *sec, const char *key, bool v) {
    ini_set(d, sec, key, v ? "1" : "0");
}

static int ini_int(const IniDoc *d, const char *sec, const char *key, int def) {
    const char *v = ini_get(d, sec, key);
    if (!v || !v[0]) return def;
    char *end = NULL;
    long n = strtol(v, &end, 10);
    if (!end || *end) return def;
    return (int)n;
}

static bool ini_bool(const IniDoc *d, const char *sec, const char *key, bool def) {
    const char *v = ini_get(d, sec, key);
    if (!v || !v[0]) return def;
    if (str_ieq(v, "true") || str_ieq(v, "yes") || str_ieq(v, "on")) return true;
    if (str_ieq(v, "false") || str_ieq(v, "no") || str_ieq(v, "off")) return false;
    return strtol(v, NULL, 10) != 0;
}

static void ini_to_buf(const IniDoc *d, const char *sec, const char *key, char *out, size_t cap, const char *def) {
    const char *v = ini_get(d, sec, key);
    if (v) str_copy(out, cap, v);
    else if (def) str_copy(out, cap, def);
}

static bool write_settings_ini(const Config *cfg, const wchar_t *path) {
    IniDoc *d = ini_new(true);
    ini_set_int(d, "General", "Version", 2);
    ini_set(d, "General", "LastProfile", cfg->last_profile);
    ini_set_int(d, "General", "ScrollbackLines", cfg->scrollback_lines);
    ini_set_bool(d, "General", "ConfirmMultilinePaste", cfg->confirm_multiline_paste);
    ini_set_bool(d, "General", "CopyOnSelect", cfg->copy_on_select);
    ini_set_int(d, "General", "FontSize", cfg->font_size);
    ini_set(d, "General", "FontFamily", cfg->font_family);
    ini_set(d, "General", "ColorScheme", cfg->color_scheme);
    ini_set_int(d, "General", "CursorStyle", cfg->cursor_style);
    ini_set(d, "General", "LogDir", cfg->log_dir);
    ini_set(d, "General", "SessionDir", cfg->session_dir);
    ini_set_int(d, "General", "MouseMiddle", cfg->mouse_middle);
    ini_set_int(d, "General", "MouseRight", cfg->mouse_right);
    ini_set_bool(d, "General", "ShowStatusBar", cfg->show_statusbar);
    ini_set_bool(d, "General", "ShowQuickCmd", cfg->show_quick_cmd);
    ini_set_bool(d, "General", "ShowSessionsDialog", cfg->sessions_show_on_startup);
    ini_set_bool(d, "General", "WindowMaximized", cfg->window_maximized);
    ini_set(d, "General", "WordDelimiters", cfg->word_delimiters);

    ini_set_bool(d, "Zmodem", "Enabled", cfg->zmodem_enabled);
    ini_set_bool(d, "Zmodem", "CloseOnDone", cfg->zmodem_close_on_done);
    ini_set(d, "Zmodem", "Dir", cfg->zmodem_dir);
    ini_set(d, "Zmodem", "UploadDir", cfg->zmodem_upload_dir);

    for (int i = 0; i < cfg->keybind_count && i < PLEX_MAX_KEYBINDS; i++) {
        const KeyBinding *kb = &cfg->keybinds[i];
        if (!kb->combo[0]) continue;
        char sec[48];
        snprintf(sec, sizeof sec, "KeyBinding.%d", i);
        ini_set(d, sec, "Combo", kb->combo);
        ini_set_int(d, sec, "Type", kb->type == PLEX_KB_TYPE_STRING ? PLEX_KB_TYPE_STRING : PLEX_KB_TYPE_MENU);
        ini_set_int(d, sec, "Action", kb->action);
        ini_set(d, sec, "Param", kb->param);
    }
    for (int i = 0; i < cfg->quick_cmd_count && i < PLEX_MAX_QUICK_CMDS; i++) {
        const QuickCmd *qc = &cfg->quick_cmds[i];
        if (!qc->text[0]) continue;
        char sec[48];
        snprintf(sec, sizeof sec, "QuickCommand.%d", i);
        ini_set(d, sec, "Name", qc->name);
        ini_set(d, sec, "Text", qc->text);
        ini_set_bool(d, sec, "Enter", qc->enter);
    }
    for (int i = 0; i < cfg->startup_count && i < PLEX_MAX_STARTUP_SESSIONS; i++) {
        if (!cfg->startup_sessions[i][0]) continue;
        char sec[48];
        snprintf(sec, sizeof sec, "StartupSession.%d", i);
        ini_set(d, sec, "Id", cfg->startup_sessions[i]);
    }
    for (int i = 0; i < cfg->restore_count && i < PLEX_MAX_RESTORE_SESSIONS; i++) {
        const RestoreSession *rs = &cfg->restore_sessions[i];
        char sec[48];
        snprintf(sec, sizeof sec, "RestoreSession.%d", i);
        ini_set(d, sec, "Id", rs->id);
        ini_set(d, sec, "Name", rs->name);
        ini_set(d, sec, "Host", rs->host);
        ini_set_int(d, sec, "Port", rs->port);
        ini_set(d, sec, "Protocol", rs->protocol == PLEX_PROTO_TELNET ? "telnet"
                                     : (rs->protocol == PLEX_PROTO_SERIAL ? "serial" : "ssh"));
        ini_set(d, sec, "Username", rs->username);
    }
    size_t len = 0;
    char *text = ini_serialize(d, &len);
    ini_free(d);
    if (!text) return false;
    bool ok = win_atomic_write(path, text, len);
    free(text);
    return ok;
}

static void load_settings_ini(Config *cfg, const IniDoc *d) {
    ini_to_buf(d, "General", "LastProfile", cfg->last_profile, sizeof cfg->last_profile, cfg->last_profile);
    cfg->scrollback_lines = ini_int(d, "General", "ScrollbackLines", cfg->scrollback_lines);
    if (cfg->scrollback_lines < 100) cfg->scrollback_lines = 100;
    if (cfg->scrollback_lines > 50000) cfg->scrollback_lines = 50000;
    cfg->confirm_multiline_paste = ini_bool(d, "General", "ConfirmMultilinePaste", cfg->confirm_multiline_paste);
    cfg->copy_on_select = ini_bool(d, "General", "CopyOnSelect", cfg->copy_on_select);
    cfg->font_size = ini_int(d, "General", "FontSize", cfg->font_size);
    if (cfg->font_size < 8) cfg->font_size = 8;
    if (cfg->font_size > 28) cfg->font_size = 28;
    char buf[512];
    buf[0] = 0;
    ini_to_buf(d, "General", "FontFamily", buf, sizeof buf, "");
    if (buf[0]) str_copy(cfg->font_family, sizeof cfg->font_family, buf);
    buf[0] = 0;
    ini_to_buf(d, "General", "ColorScheme", buf, sizeof buf, "");
    if (buf[0] && plex_theme_find(buf) >= 0) str_copy(cfg->color_scheme, sizeof cfg->color_scheme, buf);
    cfg->cursor_style = ini_int(d, "General", "CursorStyle", 0);
    if (cfg->cursor_style < 0 || cfg->cursor_style > 2) cfg->cursor_style = 0;
    ini_to_buf(d, "General", "LogDir", cfg->log_dir, sizeof cfg->log_dir, cfg->log_dir);
    ini_to_buf(d, "General", "SessionDir", cfg->session_dir, sizeof cfg->session_dir, "");
    if (!cfg->log_dir[0]) config_default_log_dir(cfg->log_dir, sizeof cfg->log_dir);
    cfg->mouse_middle = ini_int(d, "General", "MouseMiddle", cfg->mouse_middle);
    if (cfg->mouse_middle < 0 || cfg->mouse_middle > 2) cfg->mouse_middle = 0;
    cfg->mouse_right = ini_int(d, "General", "MouseRight", cfg->mouse_right);
    if (cfg->mouse_right < 0 || cfg->mouse_right > 2) cfg->mouse_right = 1;
    cfg->show_statusbar = ini_bool(d, "General", "ShowStatusBar", cfg->show_statusbar);
    cfg->show_quick_cmd = ini_bool(d, "General", "ShowQuickCmd", cfg->show_quick_cmd);
    cfg->sessions_show_on_startup = ini_bool(d, "General", "ShowSessionsDialog", cfg->sessions_show_on_startup);
    cfg->window_maximized = ini_bool(d, "General", "WindowMaximized", cfg->window_maximized);
    buf[0] = 0;
    ini_to_buf(d, "General", "WordDelimiters", buf, sizeof buf, "");
    if (buf[0]) str_copy(cfg->word_delimiters, sizeof cfg->word_delimiters, buf);

    cfg->zmodem_enabled = ini_bool(d, "Zmodem", "Enabled", cfg->zmodem_enabled);
    cfg->zmodem_close_on_done = ini_bool(d, "Zmodem", "CloseOnDone", cfg->zmodem_close_on_done);
    ini_to_buf(d, "Zmodem", "Dir", cfg->zmodem_dir, sizeof cfg->zmodem_dir, "");
    ini_to_buf(d, "Zmodem", "UploadDir", cfg->zmodem_upload_dir, sizeof cfg->zmodem_upload_dir, "");

    cfg->keybind_count = 0;
    for (int n = 0; n < PLEX_MAX_KEYBINDS; n++) {
        char sec[48];
        snprintf(sec, sizeof sec, "KeyBinding.%d", n);
        if (!ini_has_section(d, sec)) break;
        KeyBinding kb;
        memset(&kb, 0, sizeof kb);
        ini_to_buf(d, sec, "Combo", kb.combo, sizeof kb.combo, "");
        if (!kb.combo[0]) continue;
        kb.type = ini_int(d, sec, "Type", PLEX_KB_TYPE_MENU);
        if (kb.type != PLEX_KB_TYPE_STRING) kb.type = PLEX_KB_TYPE_MENU;
        kb.action = ini_int(d, sec, "Action", 0);
        ini_to_buf(d, sec, "Param", kb.param, sizeof kb.param, "");
        if (kb.type == PLEX_KB_TYPE_MENU && kb.action <= 0) continue;
        cfg->keybinds[cfg->keybind_count++] = kb;
    }
    cfg->quick_cmd_count = 0;
    for (int n = 0; n < PLEX_MAX_QUICK_CMDS; n++) {
        char sec[48];
        snprintf(sec, sizeof sec, "QuickCommand.%d", n);
        if (!ini_has_section(d, sec)) break;
        QuickCmd qc;
        memset(&qc, 0, sizeof qc);
        ini_to_buf(d, sec, "Name", qc.name, sizeof qc.name, "");
        ini_to_buf(d, sec, "Text", qc.text, sizeof qc.text, "");
        qc.enter = ini_bool(d, sec, "Enter", true);
        if (!qc.text[0]) continue;
        cfg->quick_cmds[cfg->quick_cmd_count++] = qc;
    }
    cfg->startup_count = 0;
    for (int n = 0; n < PLEX_MAX_STARTUP_SESSIONS; n++) {
        char sec[48];
        snprintf(sec, sizeof sec, "StartupSession.%d", n);
        if (!ini_has_section(d, sec)) break;
        char id[PLEX_PROFILE_ID_LEN];
        ini_to_buf(d, sec, "Id", id, sizeof id, "");
        if (!id[0]) continue;
        str_copy(cfg->startup_sessions[cfg->startup_count++], PLEX_PROFILE_ID_LEN, id);
    }
    cfg->restore_count = 0;
    for (int n = 0; n < PLEX_MAX_RESTORE_SESSIONS; n++) {
        char sec[48];
        snprintf(sec, sizeof sec, "RestoreSession.%d", n);
        if (!ini_has_section(d, sec)) break;
        RestoreSession rs;
        memset(&rs, 0, sizeof rs);
        ini_to_buf(d, sec, "Id", rs.id, sizeof rs.id, "");
        ini_to_buf(d, sec, "Name", rs.name, sizeof rs.name, "");
        ini_to_buf(d, sec, "Host", rs.host, sizeof rs.host, "");
        rs.port = ini_int(d, sec, "Port", 22);
        if (rs.port < 1 || rs.port > 65535) rs.port = 22;
        char proto[16] = "ssh";
        ini_to_buf(d, sec, "Protocol", proto, sizeof proto, "ssh");
        rs.protocol = str_ieq(proto, "telnet")   ? PLEX_PROTO_TELNET
                      : (str_ieq(proto, "serial") ? PLEX_PROTO_SERIAL : PLEX_PROTO_SSH);
        ini_to_buf(d, sec, "Username", rs.username, sizeof rs.username, "");
        if (!rs.host[0] && !rs.name[0]) continue;
        cfg->restore_sessions[cfg->restore_count++] = rs;
    }
}

static bool load_settings_json_legacy(Config *cfg, const wchar_t *path) {
    size_t len = 0;
    char *text = read_utf8_file(path, &len);
    if (!text) return false;
    cJSON *root = cJSON_Parse(text);
    free(text);
    if (!root) return false;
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
            rs.protocol = str_ieq(proto, "telnet")   ? PLEX_PROTO_TELNET
                          : (str_ieq(proto, "serial") ? PLEX_PROTO_SERIAL : PLEX_PROTO_SSH);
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
    return true;
}

bool config_load(Config *cfg) {
    config_defaults(cfg);
    wchar_t *dir = dir_data();
    wchar_t ipath[MAX_PATH], jpath[MAX_PATH], bak[MAX_PATH];
    _snwprintf(ipath, MAX_PATH, L"%ls\\%ls", dir, SETTINGS_INI);
    _snwprintf(jpath, MAX_PATH, L"%ls\\%ls", dir, SETTINGS_JSON);
    _snwprintf(bak, MAX_PATH, L"%ls\\%ls", dir, SETTINGS_JSON_MIGRATED);
    ipath[MAX_PATH - 1] = jpath[MAX_PATH - 1] = bak[MAX_PATH - 1] = 0;

    char pointed[512] = "";
    bool have_ptr = read_session_dir_pointer(pointed, sizeof pointed);
    bool loaded = false;
    if (have_ptr) {
        wchar_t *pdir = utf8_to_wide(pointed);
        if (pdir && pdir[0]) {
            win_ensure_dir(pdir);
            wchar_t spath[MAX_PATH];
            _snwprintf(spath, MAX_PATH, L"%ls\\%ls", pdir, SETTINGS_INI);
            spath[MAX_PATH - 1] = 0;
            size_t len = 0;
            char *text = read_utf8_file(spath, &len);
            if (text) {
                IniDoc *d = ini_parse(text, len, true);
                free(text);
                if (d) {
                    load_settings_ini(cfg, d);
                    ini_free(d);
                }
            }
            str_copy(cfg->session_dir, sizeof cfg->session_dir, pointed);
            loaded = true;
        }
        free(pdir);
    }
    if (!loaded) {
        size_t len = 0;
        char *text = read_utf8_file(ipath, &len);
        if (text) {
            IniDoc *d = ini_parse(text, len, true);
            free(text);
            if (d) {
                load_settings_ini(cfg, d);
                ini_free(d);
            }
        } else if (load_settings_json_legacy(cfg, jpath)) {
            /* One-time migration: settings.json -> settings.ini. */
            write_settings_ini(cfg, ipath);
            MoveFileExW(jpath, bak, MOVEFILE_REPLACE_EXISTING);
        }
        /* Previous versions kept settings.ini in the default directory even
           when SessionDir pointed elsewhere: move it into the session dir. */
        if (cfg->session_dir[0]) {
            wchar_t *pdir = utf8_to_wide(cfg->session_dir);
            if (pdir && pdir[0] && _wcsicmp(pdir, dir) != 0) {
                win_ensure_dir(pdir);
                wchar_t spath[MAX_PATH];
                _snwprintf(spath, MAX_PATH, L"%ls\\%ls", pdir, SETTINGS_INI);
                spath[MAX_PATH - 1] = 0;
                /* If the session dir already has a settings.ini prefer it. */
                size_t slen = 0;
                char *stext = read_utf8_file(spath, &slen);
                if (stext) {
                    IniDoc *d = ini_parse(stext, slen, true);
                    free(stext);
                    if (d) {
                        config_defaults(cfg);
                        load_settings_ini(cfg, d);
                        ini_free(d);
                        str_copy(cfg->session_dir, sizeof cfg->session_dir, pointed[0] ? pointed : "");
                        if (!cfg->session_dir[0]) {
                            char *u = wide_to_utf8(pdir);
                            if (u) {
                                str_copy(cfg->session_dir, sizeof cfg->session_dir, u);
                                free(u);
                            }
                        }
                    }
                } else {
                    write_settings_ini(cfg, spath);
                }
                wchar_t *pp = session_dir_pointer_path();
                char *u = wide_to_utf8(pdir);
                if (u) win_atomic_write(pp, u, strlen(u));
                free(u);
                free(pp);
                DeleteFileW(ipath);
            }
            free(pdir);
        }
    }
    free(dir);

    /* Older configs (version 2 and below) predate some default shortcuts such as
       terminal Find (Ctrl+F / F3 / Shift+F3). Add missing defaults for those
       actions when the action and combo are both still unbound. */
    {
        static const int ensure_actions[] = {IDM_EDIT_FIND, IDM_EDIT_FIND_NEXT, IDM_EDIT_FIND_PREV};
        KeyBinding defs[PLEX_MAX_KEYBINDS];
        int defc = 0;
        keymap_set_defaults(defs, &defc);
        for (size_t k = 0; k < sizeof ensure_actions / sizeof ensure_actions[0]; k++) {
            int act = ensure_actions[k];
            const KeyBinding *def = NULL;
            for (int i = 0; i < defc; i++) {
                if (defs[i].type == PLEX_KB_TYPE_MENU && defs[i].action == act) {
                    def = &defs[i];
                    break;
                }
            }
            if (!def) continue;
            bool have_action = false, covered = false;
            for (int j = 0; j < cfg->keybind_count; j++) {
                if (cfg->keybinds[j].type == PLEX_KB_TYPE_MENU && cfg->keybinds[j].action == act) have_action = true;
                if (str_ieq(cfg->keybinds[j].combo, def->combo)) covered = true;
            }
            if (!have_action && !covered && cfg->keybind_count < PLEX_MAX_KEYBINDS) {
                cfg->keybinds[cfg->keybind_count++] = *def;
            }
        }
    }

    config_load_sessions_from_dir(cfg, NULL);
    return true;
}

bool config_save(const Config *cfg) {
    if (!cfg) return false;
    wchar_t *defdir = dir_data();
    wchar_t *effdir = NULL;
    if (cfg->session_dir[0]) {
        effdir = utf8_to_wide(cfg->session_dir);
    }
    if (!effdir || !effdir[0]) {
        free(effdir);
        effdir = _wcsdup(defdir ? defdir : L"");
    }
    bool external = cfg->session_dir[0] && effdir && defdir && _wcsicmp(effdir, defdir) != 0;
    if (effdir && effdir[0]) win_ensure_dir(effdir);
    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%ls\\%ls", effdir ? effdir : L"", SETTINGS_INI);
    path[MAX_PATH - 1] = 0;
    bool ok = write_settings_ini(cfg, path);
    if (external) {
        write_session_dir_pointer(cfg->session_dir);
        wchar_t defpath[MAX_PATH];
        _snwprintf(defpath, MAX_PATH, L"%ls\\%ls", defdir, SETTINGS_INI);
        defpath[MAX_PATH - 1] = 0;
        DeleteFileW(defpath);
    } else {
        write_session_dir_pointer(NULL);
    }
    free(effdir);
    free(defdir);
    return ok;
}

void config_delete_settings_in_dir(const char *dir_utf8) {
    if (!dir_utf8 || !dir_utf8[0]) return;
    wchar_t *d = utf8_to_wide(dir_utf8);
    if (!d || !d[0]) {
        free(d);
        return;
    }
    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%ls\\%ls", d, SETTINGS_INI);
    path[MAX_PATH - 1] = 0;
    DeleteFileW(path);
    free(d);
}

/* ---------------- session directory (.xsh) ---------------- */

static int ci_cmp(const char *a, const char *b) {
    const unsigned char *pa = (const unsigned char *)(a ? a : "");
    const unsigned char *pb = (const unsigned char *)(b ? b : "");
    while (*pa && *pb) {
        int ca = tolower(*pa);
        int cb = tolower(*pb);
        if (ca != cb) return ca - cb;
        pa++;
        pb++;
    }
    return (int)*pa - (int)*pb;
}

static int cmp_folder(const void *a, const void *b) {
    return ci_cmp((const char *)a, (const char *)b);
}

static int cmp_profile(const void *a, const void *b) {
    const Profile *pa = (const Profile *)a;
    const Profile *pb = (const Profile *)b;
    int c = ci_cmp(pa->folder, pb->folder);
    if (c != 0) return c;
    return ci_cmp(pa->name, pb->name);
}

static bool has_folder_ci(const Config *cfg, const char *rel) {
    for (int i = 0; i < cfg->session_folder_count; i++) {
        if (str_ieq(cfg->session_folders[i], rel)) return true;
    }
    return false;
}

static void add_folder(Config *cfg, const char *rel) {
    if (!rel || !rel[0]) return;
    if (has_folder_ci(cfg, rel)) return;
    if (cfg->session_folder_count >= PLEX_MAX_SESSION_FOLDERS) return;
    str_copy(cfg->session_folders[cfg->session_folder_count++], 128, rel);
}

static bool is_xsh_name(const wchar_t *name) {
    const wchar_t *dot = wcsrchr(name, L'.');
    if (!dot) return false;
    return _wcsicmp(dot, L".xsh") == 0;
}

static bool ensure_parent_dir(const wchar_t *path) {
    wchar_t parent[MAX_PATH];
    wcsncpy(parent, path, MAX_PATH - 1);
    parent[MAX_PATH - 1] = 0;
    wchar_t *slash = wcsrchr(parent, L'\\');
    if (!slash) return false;
    *slash = 0;
    return win_ensure_dir(parent);
}

static bool build_session_path_w(const wchar_t *root, const char *folder, const char *name, wchar_t *out, size_t cap) {
    if (!root || wcslen(root) + 2 >= cap) return false;
    wcscpy(out, root);
    size_t len = wcslen(out);
    if (folder && folder[0]) {
        const char *p = folder;
        while (*p) {
            const char *sl = strchr(p, '/');
            size_t n = sl ? (size_t)(sl - p) : strlen(p);
            if (n == 0 || n >= 128) return false;
            char seg[128];
            memcpy(seg, p, n);
            seg[n] = 0;
            wchar_t *ws = utf8_to_wide(seg);
            if (!ws || !ws[0]) {
                free(ws);
                return false;
            }
            size_t wl = wcslen(ws);
            if (len + 1 + wl + 8 >= cap) {
                free(ws);
                return false;
            }
            out[len++] = L'\\';
            wcscpy(out + len, ws);
            len += wl;
            free(ws);
            if (!sl) break;
            p = sl + 1;
        }
    }
    wchar_t *wn = utf8_to_wide(name ? name : "");
    if (!wn) return false;
    size_t wl = wcslen(wn);
    if (len + 1 + wl + 5 >= cap) {
        free(wn);
        return false;
    }
    out[len++] = L'\\';
    wcscpy(out + len, wn);
    wcscat(out, L".xsh");
    free(wn);
    return true;
}

static bool build_folder_path_w(const wchar_t *root, const char *folder, wchar_t *out, size_t cap) {
    if (!root || wcslen(root) + 2 >= cap) return false;
    wcscpy(out, root);
    size_t len = wcslen(out);
    if (folder && folder[0]) {
        const char *p = folder;
        while (*p) {
            const char *sl = strchr(p, '/');
            size_t n = sl ? (size_t)(sl - p) : strlen(p);
            if (n == 0 || n >= 128) return false;
            char seg[128];
            memcpy(seg, p, n);
            seg[n] = 0;
            wchar_t *ws = utf8_to_wide(seg);
            if (!ws || !ws[0]) {
                free(ws);
                return false;
            }
            size_t wl = wcslen(ws);
            if (len + 1 + wl + 2 >= cap) {
                free(ws);
                return false;
            }
            out[len++] = L'\\';
            wcscpy(out + len, ws);
            len += wl;
            free(ws);
            if (!sl) break;
            p = sl + 1;
        }
    }
    return true;
}

static wchar_t *session_root_w(const Config *cfg, const char *dir_utf8) {
    char eff[512] = "";
    if (dir_utf8 && dir_utf8[0]) str_copy(eff, sizeof eff, dir_utf8);
    else config_effective_session_dir(cfg, eff, sizeof eff);
    return utf8_to_wide(eff);
}

static bool profile_exists_in_folder(const Config *cfg, const char *folder, const char *name, int exclude_index) {
    for (int i = 0; i < cfg->profile_count; i++) {
        if (i == exclude_index) continue;
        if (str_ieq(cfg->profiles[i].folder, folder ? folder : "") && str_ieq(cfg->profiles[i].name, name)) return true;
    }
    return false;
}

/* Make a legacy profile name/folder safe for use as a file/directory name. */
static void sanitize_component(const char *in, char *out, size_t cap) {
    if (!in) in = "";
    wchar_t *w = utf8_to_wide(in);
    if (!w) {
        str_copy(out, cap, "会话");
        return;
    }
    size_t n = wcslen(w);
    for (size_t i = 0; i < n; i++) {
        wchar_t c = w[i];
        if (c < 0x20 || c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'/' || c == L'\\' ||
            c == L'|' || c == L'?' || c == L'*')
            w[i] = L'_';
    }
    while (n > 0 && (w[n - 1] == L' ' || w[n - 1] == L'.')) w[--n] = 0;
    if (n == 0) {
        free(w);
        str_copy(out, cap, "会话");
        return;
    }
    char *u = wide_to_utf8(w);
    free(w);
    if (!u) {
        str_copy(out, cap, "会话");
        return;
    }
    StrBuf err;
    sb_init(&err);
    if (!xsh_name_is_valid(u, &err)) {
        /* Reserved device name (CON/PRN/...) or too long: prefix/shorten. */
        char tmp[160];
        snprintf(tmp, sizeof tmp, "_%.100s", u);
        str_copy(out, cap, tmp);
    } else {
        str_copy(out, cap, u);
    }
    sb_free(&err);
    free(u);
}

static void migrate_sessions_json(const Config *cfg, const wchar_t *root) {
    wchar_t jpath[MAX_PATH], bak[MAX_PATH];
    _snwprintf(jpath, MAX_PATH, L"%ls\\%ls", root, SESSIONS_JSON);
    _snwprintf(bak, MAX_PATH, L"%ls\\%ls", root, SESSIONS_JSON_MIGRATED);
    jpath[MAX_PATH - 1] = bak[MAX_PATH - 1] = 0;
    size_t len = 0;
    char *text = read_utf8_file(jpath, &len);
    if (!text) return;
    cJSON *jroot = cJSON_Parse(text);
    free(text);
    if (!jroot) return;
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(jroot, "profiles");
    if (cJSON_IsArray(arr)) {
        const cJSON *it = NULL;
        cJSON_ArrayForEach(it, arr) {
            if (!cJSON_IsObject(it)) continue;
            Profile p;
            parse_profile_legacy(it, &p);
            char safe_name[128] = "";
            sanitize_component(p.name, safe_name, sizeof safe_name);
            str_copy(p.name, sizeof p.name, safe_name);
            xsh_normalize_folder(p.folder, sizeof p.folder);
            StrBuf verr;
            sb_init(&verr);
            if (!xsh_folder_is_valid(p.folder, &verr)) p.folder[0] = 0;
            sb_free(&verr);
            wchar_t fdir[MAX_PATH];
            if (build_folder_path_w(root, p.folder, fdir, MAX_PATH)) win_ensure_dir(fdir);
            wchar_t target[MAX_PATH];
            char use_name[128];
            str_copy(use_name, sizeof use_name, p.name);
            if (!build_session_path_w(root, p.folder, use_name, target, MAX_PATH)) continue;
            for (int n = 2; n < 1000 && GetFileAttributesW(target) != INVALID_FILE_ATTRIBUTES; n++) {
                snprintf(use_name, sizeof use_name, "%.112s (%d)", p.name, n);
                if (!build_session_path_w(root, p.folder, use_name, target, MAX_PATH)) break;
            }
            if (GetFileAttributesW(target) != INVALID_FILE_ATTRIBUTES) continue;
            StrBuf werr;
            sb_init(&werr);
            if (xsh_profile_write(target, &p, false, NULL, &werr)) {
                str_copy(p.name, sizeof p.name, use_name);
            }
            sb_free(&werr);
        }
    }
    cJSON_Delete(jroot);
    if (GetFileAttributesW(jpath) != INVALID_FILE_ATTRIBUTES) MoveFileExW(jpath, bak, MOVEFILE_REPLACE_EXISTING);
}

static void scan_dir_rec(Config *cfg, const wchar_t *dir_w, const char *rel, int depth) {
    wchar_t pattern[MAX_PATH];
    if (wcslen(dir_w) + 3 >= MAX_PATH) return;
    _snwprintf(pattern, MAX_PATH, L"%ls\\*", dir_w);
    pattern[MAX_PATH - 1] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        wchar_t full[MAX_PATH];
        if (wcslen(dir_w) + 1 + wcslen(fd.cFileName) >= MAX_PATH) continue;
        _snwprintf(full, MAX_PATH, L"%ls\\%ls", dir_w, fd.cFileName);
        full[MAX_PATH - 1] = 0;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth >= 8) continue;
            char *seg = wide_to_utf8(fd.cFileName);
            if (!seg) continue;
            char child[128] = "";
            if (rel[0]) _snprintf(child, sizeof child, "%s/%s", rel, seg);
            else _snprintf(child, sizeof child, "%s", seg);
            child[sizeof child - 1] = 0;
            free(seg);
            if (!child[0] || strlen(child) >= 128) continue;
            add_folder(cfg, child);
            scan_dir_rec(cfg, full, child, depth + 1);
        } else if (is_xsh_name(fd.cFileName)) {
            if (cfg->profile_count >= PLEX_MAX_PROFILES) continue;
            Profile p;
            bool id_added = false;
            int r = xsh_profile_load(full, &p, &id_added);
            if (r != XSH_LOAD_OK) continue;
            str_copy(p.folder, sizeof p.folder, rel);
            bool dup = false;
            for (int i = 0; i < cfg->profile_count; i++) {
                if (strcmp(cfg->profiles[i].id, p.id) == 0) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                char *nid = make_id();
                str_copy(p.id, sizeof p.id, nid);
                free(nid);
                id_added = true;
            }
            if (id_added) {
                StrBuf e;
                sb_init(&e);
                xsh_profile_write(full, &p, p.xsh_utf8, full, &e);
                sb_free(&e);
            }
            cfg->profiles[cfg->profile_count++] = p;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

bool config_load_sessions_from_dir(Config *cfg, const char *dir_utf8) {
    if (!cfg) return false;
    wchar_t *root = session_root_w(cfg, dir_utf8);
    if (!root || !root[0]) {
        free(root);
        return false;
    }
    win_ensure_dir(root);
    cfg->profile_count = 0;
    cfg->session_folder_count = 0;
    migrate_sessions_json(cfg, root);
    scan_dir_rec(cfg, root, "", 0);
    if (cfg->session_folder_count > 1) {
        qsort(cfg->session_folders, (size_t)cfg->session_folder_count, sizeof cfg->session_folders[0], cmp_folder);
    }
    if (cfg->profile_count > 1) {
        qsort(cfg->profiles, (size_t)cfg->profile_count, sizeof(Profile), cmp_profile);
    }
    free(root);
    return true;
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

int config_find_profile_by_name_in_folder(const Config *cfg, const char *name, const char *folder) {
    if (!name) return -1;
    if (!folder) folder = "";
    for (int i = 0; i < cfg->profile_count; i++) {
        if (str_ieq(cfg->profiles[i].folder, folder) && str_ieq(cfg->profiles[i].name, name)) return i;
    }
    return -1;
}

bool profile_is_valid(const Profile *p, StrBuf *err) {
    if (!p->name[0]) {
        if (err) sb_append_str(err, "会话名称不能为空。");
        return false;
    }
    if (p->protocol == PLEX_PROTO_SERIAL) {
        if (!p->serial_port[0]) {
            if (err) sb_append_str(err, "串口端口不能为空。");
            return false;
        }
        return true;
    }
    if (!p->host[0]) {
        if (err) sb_append_str(err, "主机地址不能为空。");
        return false;
    }
    if (p->port < 1 || p->port > 65535) {
        if (err) sb_append_str(err, "端口必须在 1-65535 之间。");
        return false;
    }
    if (p->protocol != PLEX_PROTO_TELNET && p->protocol != PLEX_PROTO_SERIAL && !p->username[0]) {
        if (err) sb_append_str(err, "用户名不能为空。");
        return false;
    }
    if (p->protocol != PLEX_PROTO_TELNET && p->protocol != PLEX_PROTO_SERIAL &&
        p->auth_method == PLEX_AUTH_PUBLICKEY && !p->key_path[0]) {
        if (err) sb_append_str(err, "公钥认证需要选择私钥文件。");
        return false;
    }
    return true;
}

bool profile_add(Config *cfg, Profile *p, StrBuf *err) {
    if (!cfg || !p) return false;
    if (cfg->profile_count >= PLEX_MAX_PROFILES) {
        if (err) sb_append_str(err, "会话数量已达上限。");
        return false;
    }
    Profile np = *p;
    xsh_normalize_folder(np.folder, sizeof np.folder);
    if (!np.name[0]) {
        if (err) sb_append_str(err, "会话名称不能为空。");
        return false;
    }
    if (!xsh_name_is_valid(np.name, err)) return false;
    if (!xsh_folder_is_valid(np.folder, err)) return false;
    if (profile_exists_in_folder(cfg, np.folder, np.name, -1)) {
        if (err) sb_appendf(err, "当前文件夹中已存在名为“%s”的会话，请换一个名称。", np.name);
        return false;
    }
    if (!np.id[0] || config_find_profile_by_id(cfg, np.id) >= 0) {
        char *id = make_id();
        str_copy(np.id, sizeof np.id, id);
        free(id);
    }
    wchar_t *root = session_root_w(cfg, NULL);
    wchar_t path[MAX_PATH];
    if (!root || !build_session_path_w(root, np.folder, np.name, path, MAX_PATH)) {
        free(root);
        if (err) sb_append_str(err, "会话路径过长或无效。");
        return false;
    }
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
        free(root);
        if (err) sb_appendf(err, "目标位置已存在同名会话文件：%s", np.name);
        return false;
    }
    if (!ensure_parent_dir(path)) {
        free(root);
        if (err) sb_append_str(err, "无法创建会话文件夹。");
        return false;
    }
    free(root);
    np.xsh_utf8 = false;
    if (!xsh_profile_write(path, &np, false, NULL, err)) return false;
    add_folder(cfg, np.folder);
    *p = np;
    cfg->profiles[cfg->profile_count++] = np;
    if (cfg->session_folder_count > 1) {
        qsort(cfg->session_folders, (size_t)cfg->session_folder_count, sizeof cfg->session_folders[0], cmp_folder);
    }
    if (cfg->profile_count > 1) {
        qsort(cfg->profiles, (size_t)cfg->profile_count, sizeof(Profile), cmp_profile);
    }
    return true;
}

bool profile_update(Config *cfg, int index, const Profile *p, StrBuf *err) {
    if (!cfg || !p || index < 0 || index >= cfg->profile_count) {
        if (err) sb_append_str(err, "会话不存在。");
        return false;
    }
    Profile old = cfg->profiles[index];
    Profile np = *p;
    str_copy(np.id, sizeof np.id, old.id);
    xsh_normalize_folder(np.folder, sizeof np.folder);
    if (!np.name[0]) {
        if (err) sb_append_str(err, "会话名称不能为空。");
        return false;
    }
    if (!xsh_name_is_valid(np.name, err)) return false;
    if (!xsh_folder_is_valid(np.folder, err)) return false;
    if (profile_exists_in_folder(cfg, np.folder, np.name, index)) {
        if (err) sb_appendf(err, "当前文件夹中已存在名为“%s”的会话，请换一个名称。", np.name);
        return false;
    }
    wchar_t *root = session_root_w(cfg, NULL);
    wchar_t oldpath[MAX_PATH], newpath[MAX_PATH];
    if (!root || !build_session_path_w(root, old.folder, old.name, oldpath, MAX_PATH) ||
        !build_session_path_w(root, np.folder, np.name, newpath, MAX_PATH)) {
        free(root);
        if (err) sb_append_str(err, "会话路径过长或无效。");
        return false;
    }
    free(root);
    bool same_path = _wcsicmp(oldpath, newpath) == 0;
    if (!same_path && GetFileAttributesW(newpath) != INVALID_FILE_ATTRIBUTES) {
        if (err) sb_append_str(err, "目标位置已存在同名会话文件。");
        return false;
    }
    if (!same_path && !ensure_parent_dir(newpath)) {
        if (err) sb_append_str(err, "无法创建会话文件夹。");
        return false;
    }
    np.xsh_utf8 = old.xsh_utf8;
    if (!xsh_profile_write(newpath, &np, old.xsh_utf8, oldpath, err)) return false;
    if (!same_path) {
        if (!DeleteFileW(oldpath)) {
            DeleteFileW(newpath);
            if (err) sb_append_str(err, "无法移除旧的会话文件。");
            return false;
        }
    }
    add_folder(cfg, np.folder);
    cfg->profiles[index] = np;
    if (cfg->profile_count > 1) {
        qsort(cfg->profiles, (size_t)cfg->profile_count, sizeof(Profile), cmp_profile);
    }
    return true;
}

bool profile_delete(Config *cfg, int index) {
    if (!cfg || index < 0 || index >= cfg->profile_count) return false;
    wchar_t *root = session_root_w(cfg, NULL);
    wchar_t path[MAX_PATH];
    bool ok = true;
    if (root && build_session_path_w(root, cfg->profiles[index].folder, cfg->profiles[index].name, path, MAX_PATH)) {
        if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES && !DeleteFileW(path)) ok = false;
    }
    free(root);
    if (!ok) return false;
    if (index < cfg->profile_count - 1) {
        memmove(&cfg->profiles[index], &cfg->profiles[index + 1],
                (size_t)(cfg->profile_count - index - 1) * sizeof(Profile));
    }
    cfg->profile_count--;
    memset(&cfg->profiles[cfg->profile_count], 0, sizeof(Profile));
    return true;
}

bool config_profile_path_utf8(const Config *cfg, int index, char *out, size_t cap) {
    if (!cfg || index < 0 || index >= cfg->profile_count || !out || cap == 0) return false;
    out[0] = 0;
    wchar_t *root = session_root_w(cfg, NULL);
    wchar_t path[MAX_PATH];
    bool ok = root && build_session_path_w(root, cfg->profiles[index].folder, cfg->profiles[index].name, path, MAX_PATH);
    free(root);
    if (!ok) return false;
    char *u = wide_to_utf8(path);
    if (!u) return false;
    str_copy(out, cap, u);
    free(u);
    return true;
}

/* ---------------- folders & links bar ---------------- */

static bool write_folder_ini(const wchar_t *dir_w) {
    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%ls\\folder.ini", dir_w);
    path[MAX_PATH - 1] = 0;
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) return true;
    static const char content[] = "[State]\r\nExpanded=1\r\n";
    return win_atomic_write(path, content, sizeof content - 1);
}

static bool folder_prefix_match(const char *folder, const char *prefix, size_t plen) {
    if (!folder || !prefix) return false;
    if (strlen(folder) < plen) return false;
    for (size_t i = 0; i < plen; i++) {
        if (tolower((unsigned char)folder[i]) != tolower((unsigned char)prefix[i])) return false;
    }
    return folder[plen] == 0 || folder[plen] == '/';
}

bool sessions_create_folder(Config *cfg, const char *rel, StrBuf *err) {
    if (!cfg || !rel || !rel[0]) {
        if (err) sb_append_str(err, "文件夹名称不能为空。");
        return false;
    }
    char norm[128];
    str_copy(norm, sizeof norm, rel);
    xsh_normalize_folder(norm, sizeof norm);
    if (!norm[0]) {
        if (err) sb_append_str(err, "文件夹名称不能为空。");
        return false;
    }
    if (!xsh_folder_is_valid(norm, err)) return false;
    wchar_t *root = session_root_w(cfg, NULL);
    wchar_t dir_w[MAX_PATH];
    if (!root || !build_folder_path_w(root, norm, dir_w, MAX_PATH)) {
        free(root);
        if (err) sb_append_str(err, "文件夹路径过长或无效。");
        return false;
    }
    free(root);
    DWORD attr = GetFileAttributesW(dir_w);
    if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        if (err) sb_append_str(err, "同名文件已存在，无法创建文件夹。");
        return false;
    }
    if (!win_ensure_dir(dir_w)) {
        if (err) sb_append_str(err, "无法创建文件夹。");
        return false;
    }
    write_folder_ini(dir_w);
    /* Register the new folder and its parent prefixes. */
    char prefix[128];
    str_copy(prefix, sizeof prefix, norm);
    for (;;) {
        add_folder(cfg, prefix);
        char *sl = strrchr(prefix, '/');
        if (!sl) break;
        *sl = 0;
    }
    if (cfg->session_folder_count > 1) {
        qsort(cfg->session_folders, (size_t)cfg->session_folder_count, sizeof cfg->session_folders[0], cmp_folder);
    }
    return true;
}

bool sessions_rename_folder(Config *cfg, const char *old_rel, const char *new_name, StrBuf *err) {
    if (!cfg || !old_rel || !old_rel[0] || !new_name || !new_name[0]) {
        if (err) sb_append_str(err, "文件夹名称不能为空。");
        return false;
    }
    char oldn[128];
    str_copy(oldn, sizeof oldn, old_rel);
    xsh_normalize_folder(oldn, sizeof oldn);
    if (!oldn[0]) return false;
    char parent[128] = "";
    const char *sl = strrchr(oldn, '/');
    if (sl) {
        size_t plen = (size_t)(sl - oldn);
        if (plen >= sizeof parent) plen = sizeof parent - 1;
        memcpy(parent, oldn, plen);
        parent[plen] = 0;
    }
    char newn[128];
    char namecopy[128];
    str_copy(namecopy, sizeof namecopy, new_name);
    if (strchr(namecopy, '/') || strchr(namecopy, '\\')) {
        if (err) sb_append_str(err, "文件夹名称不能包含 / 或 \\。");
        return false;
    }
    xsh_normalize_folder(namecopy, sizeof namecopy);
    if (parent[0]) {
        size_t plen = strlen(parent), nlen = strlen(namecopy);
        if (plen + 1 + nlen >= sizeof newn) {
            if (err) sb_append_str(err, "文件夹路径过长（最多 127 字节）。");
            return false;
        }
        memcpy(newn, parent, plen);
        newn[plen] = '/';
        memcpy(newn + plen + 1, namecopy, nlen + 1);
    } else {
        str_copy(newn, sizeof newn, namecopy);
    }
    if (!xsh_folder_is_valid(newn, err)) return false;
    if (str_ieq(oldn, newn)) return true;
    if (has_folder_ci(cfg, newn)) {
        if (err) sb_appendf(err, "已存在名为“%s”的文件夹。", newn);
        return false;
    }
    wchar_t *root = session_root_w(cfg, NULL);
    wchar_t oldw[MAX_PATH], neww[MAX_PATH];
    if (!root || !build_folder_path_w(root, oldn, oldw, MAX_PATH) || !build_folder_path_w(root, newn, neww, MAX_PATH)) {
        free(root);
        if (err) sb_append_str(err, "文件夹路径过长或无效。");
        return false;
    }
    free(root);
    DWORD attr = GetFileAttributesW(oldw);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        if (err) sb_append_str(err, "要重命名的文件夹不存在。");
        return false;
    }
    if (GetFileAttributesW(neww) != INVALID_FILE_ATTRIBUTES) {
        if (err) sb_append_str(err, "目标文件夹已存在。");
        return false;
    }
    if (!MoveFileExW(oldw, neww, 0)) {
        if (err) sb_append_str(err, "无法重命名文件夹（可能被其他程序占用）。");
        return false;
    }
    size_t oldlen = strlen(oldn);
    for (int i = 0; i < cfg->session_folder_count; i++) {
        if (folder_prefix_match(cfg->session_folders[i], oldn, oldlen)) {
            char upd[128];
            snprintf(upd, sizeof upd, "%s%s", newn, cfg->session_folders[i] + oldlen);
            str_copy(cfg->session_folders[i], 128, upd);
        }
    }
    for (int i = 0; i < cfg->profile_count; i++) {
        if (folder_prefix_match(cfg->profiles[i].folder, oldn, oldlen)) {
            char upd[128];
            snprintf(upd, sizeof upd, "%s%s", newn, cfg->profiles[i].folder + oldlen);
            str_copy(cfg->profiles[i].folder, sizeof cfg->profiles[i].folder, upd);
        }
    }
    if (cfg->session_folder_count > 1) {
        qsort(cfg->session_folders, (size_t)cfg->session_folder_count, sizeof cfg->session_folders[0], cmp_folder);
    }
    if (cfg->profile_count > 1) {
        qsort(cfg->profiles, (size_t)cfg->profile_count, sizeof(Profile), cmp_profile);
    }
    return true;
}

bool sessions_delete_folder(Config *cfg, const char *rel, StrBuf *err) {
    if (!cfg || !rel || !rel[0]) return false;
    char norm[128];
    str_copy(norm, sizeof norm, rel);
    xsh_normalize_folder(norm, sizeof norm);
    if (!norm[0]) return false;
    size_t nlen = strlen(norm);
    for (int i = 0; i < cfg->profile_count; i++) {
        if (folder_prefix_match(cfg->profiles[i].folder, norm, nlen)) {
            if (err) sb_append_str(err, "文件夹中仍有会话，请先删除会话或将它们移出。");
            return false;
        }
    }
    for (int i = 0; i < cfg->session_folder_count; i++) {
        if (str_ieq(cfg->session_folders[i], norm)) continue;
        if (folder_prefix_match(cfg->session_folders[i], norm, nlen)) {
            if (err) sb_append_str(err, "文件夹中包含子文件夹，请先删除子文件夹。");
            return false;
        }
    }
    wchar_t *root = session_root_w(cfg, NULL);
    wchar_t dir_w[MAX_PATH];
    if (!root || !build_folder_path_w(root, norm, dir_w, MAX_PATH)) {
        free(root);
        if (err) sb_append_str(err, "文件夹路径无效。");
        return false;
    }
    free(root);
    wchar_t pattern[MAX_PATH];
    _snwprintf(pattern, MAX_PATH, L"%ls\\*", dir_w);
    pattern[MAX_PATH - 1] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            if (_wcsicmp(fd.cFileName, L"folder.ini") == 0) continue;
            FindClose(h);
            if (err) sb_append_str(err, "文件夹不为空，无法删除。");
            return false;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    wchar_t ini_path[MAX_PATH];
    _snwprintf(ini_path, MAX_PATH, L"%ls\\folder.ini", dir_w);
    ini_path[MAX_PATH - 1] = 0;
    if (GetFileAttributesW(ini_path) != INVALID_FILE_ATTRIBUTES) DeleteFileW(ini_path);
    if (!RemoveDirectoryW(dir_w)) {
        if (err) sb_append_str(err, "无法删除文件夹（可能被其他程序占用）。");
        return false;
    }
    for (int i = 0; i < cfg->session_folder_count; i++) {
        if (str_ieq(cfg->session_folders[i], norm)) {
            for (int j = i; j < cfg->session_folder_count - 1; j++) {
                str_copy(cfg->session_folders[j], 128, cfg->session_folders[j + 1]);
            }
            cfg->session_folder_count--;
            memset(cfg->session_folders[cfg->session_folder_count], 0, sizeof cfg->session_folders[0]);
            break;
        }
    }
    return true;
}

bool sessions_move_profile(Config *cfg, int index, const char *new_folder, StrBuf *err) {
    if (!cfg || index < 0 || index >= cfg->profile_count) {
        if (err) sb_append_str(err, "会话不存在。");
        return false;
    }
    Profile np = cfg->profiles[index];
    str_copy(np.folder, sizeof np.folder, new_folder ? new_folder : "");
    return profile_update(cfg, index, &np, err);
}

bool sessions_add_to_links(Config *cfg, int index, StrBuf *err) {
    if (!cfg || index < 0 || index >= cfg->profile_count) {
        if (err) sb_append_str(err, "会话不存在。");
        return false;
    }
    if (str_ieq(cfg->profiles[index].folder, "Links")) return true;
    Profile np = cfg->profiles[index];
    str_copy(np.folder, sizeof np.folder, "Links");
    if (profile_exists_in_folder(cfg, np.folder, np.name, index)) {
        char base[128];
        str_copy(base, sizeof base, np.name);
        for (int n = 2; n < 1000; n++) {
            snprintf(np.name, sizeof np.name, "%.100s (%d)", base, n);
            if (!profile_exists_in_folder(cfg, np.folder, np.name, index)) break;
        }
    }
    return profile_update(cfg, index, &np, err);
}
