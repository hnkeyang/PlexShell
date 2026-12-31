#ifndef PLEX_CONFIG_H
#define PLEX_CONFIG_H

#include "core/util.h"

#define PLEX_MAX_PROFILES 1024
#define PLEX_MAX_SESSION_FOLDERS 128
#define PLEX_PROFILE_ID_LEN 48
#define PLEX_AUTH_PASSWORD 0
#define PLEX_AUTH_PUBLICKEY 1
#define PLEX_AUTH_KBDINT 2
#define PLEX_PROTO_SSH 0
#define PLEX_PROTO_TELNET 1
#define PLEX_PROTO_SERIAL 2
#define PLEX_LOG_TXT 0
#define PLEX_LOG_HTML 1
#define PLEX_LOG_DEFAULT_TEMPLATE "%n_%Y-%m-%d_%t.log"
#define PLEX_MAX_FWD_RULES 32
#define PLEX_FWD_LOCAL 0   /* Local (Outgoing): local listen -> remote target */
#define PLEX_FWD_REMOTE 1  /* Remote (Incoming): remote listen -> local target */
#define PLEX_FWD_DYNAMIC 2 /* Dynamic (SOCKS4/5): local SOCKS proxy */
#define PLEX_PROXY_SOCKS5 0
#define PLEX_PROXY_SOCKS4 1
#define PLEX_PROXY_SOCKS4A 2
#define PLEX_PROXY_HTTP 3 /* HTTP CONNECT */
#define PLEX_MAX_EXPECT_SEND 32
#define PLEX_EXPECT_LEN 128
#define PLEX_SEND_LEN 256
#define PLEX_CMD_DETECT_PROMPT 0
#define PLEX_CMD_DETECT_OSC133 1
#define PLEX_PROMPT_REGEX_LEN 2048
/* Terminal font size bounds (points) shared by settings, .xsh and toolbar UI. */
#define PLEX_FONT_SIZE_MIN 6
#define PLEX_FONT_SIZE_MAX 200
#define PLEX_FONT_SIZE_DEFAULT 9

typedef struct {
    char expect[PLEX_EXPECT_LEN];
    char send[PLEX_SEND_LEN];
} ExpectSendRule;

typedef struct {
    int type; /* PLEX_FWD_LOCAL / PLEX_FWD_REMOTE / PLEX_FWD_DYNAMIC */
    char source[128]; /* bind host: local listener or remote listener address */
    int port;         /* listening port */
    bool local_only;  /* only accept local connections */
    char host[256];   /* target host (unused for dynamic) */
    int target_port;  /* target port (unused for dynamic) */
    char description[128];
} ForwardRule;

typedef struct {
    char id[PLEX_PROFILE_ID_LEN];
    char name[128];
    char folder[128];
    char description[256];
    char host[256];
    int port;
    int protocol; /* PLEX_PROTO_SSH / PLEX_PROTO_TELNET / PLEX_PROTO_SERIAL */
    /* Serial port settings (PLEX_PROTO_SERIAL). serial_stop_bits is an index:
       0 = 1, 1 = 1.5, 2 = 2. serial_parity: 0 None, 1 Odd, 2 Even, 3 Mark,
       4 Space. serial_flow: 0 None, 1 RTS/CTS, 2 XON/XOFF. */
    char serial_port[128]; /* "COM3" or a device path such as \\.\pipe\name */
    int serial_baud;
    int serial_data_bits; /* 5..8 */
    int serial_stop_bits;
    int serial_parity;
    int serial_flow;
    char username[128];
    int auth_method;
    bool remember_password;
    char password_enc[2048];
    char key_path[512];
    bool remember_passphrase;
    char passphrase_enc[2048];
    bool log_auto;
    int log_format;
    bool log_timestamps;
    char log_dir[512];
    char log_template[256];
    bool log_overwrite;
    bool log_prompt_path;
    bool log_raw;
    int cols;
    int rows;
    /* Per-session appearance. */
    char color_scheme[32];
    char font_family[64];
    int font_size;
    int cursor_style; /* 0 = block, 1 = underline, 2 = bar */
    char encoding[32]; /* Remote terminal encoding id, e.g. "UTF-8" / "GBK". */
    /* SSH X11 forwarding (CONNECTION:SSH ForwardX11 / Display, X DISPLAY mode). */
    bool forward_x11;
    char x11_display[128];
    /* SSH TCP/IP forwarding rules (CONNECTION:SSH FwdReq_*). */
    ForwardRule fwd_rules[PLEX_MAX_FWD_RULES];
    int fwd_count;
    /* SSH/Telnet connection through a proxy (CONNECTION:PROXY + [PlexShell]). */
    bool proxy_enabled;
    int proxy_type; /* PLEX_PROXY_SOCKS5 / SOCKS4 / SOCKS4A / HTTP */
    char proxy_host[256];
    int proxy_port;
    char proxy_user[128];
    bool remember_proxy_pass;
    char proxy_pass_enc[2048];
    /* Logon script (CONNECTION:AUTHENTICATION UseExpectSend/ExpectSend_*). */
    bool use_expect_send;
    ExpectSendRule expect_send[PLEX_MAX_EXPECT_SEND];
    int expect_send_count;
    bool use_init_script;
    char script_path[512];
    /* Command completion detection: prompt regex match (default) or injected
       OSC 133 shell integration script. */
    int cmd_detect_mode; /* PLEX_CMD_DETECT_PROMPT / PLEX_CMD_DETECT_OSC133 */
    /* Transient: source .xsh file was UTF-8 (not persisted in Profile itself). */
    bool xsh_utf8;
} Profile;

#define PLEX_MAX_QUICK_CMDS 12
#define PLEX_MAX_RESTORE_SESSIONS 32
#define PLEX_MAX_STARTUP_SESSIONS 16
#define PLEX_MAX_KEYBINDS 64
#define PLEX_KB_TYPE_MENU 0
#define PLEX_KB_TYPE_STRING 1
#define PLEX_WORD_DELIM_DEFAULT "\\:;~`!@#$%^&*()-=+|[]{}'\",.<>/?"

typedef struct {
    char name[64];
    char text[512];
    bool enter;
} QuickCmd;

typedef struct {
    char combo[64];  /* Canonical text such as "Ctrl+Shift+C" */
    int type;        /* PLEX_KB_TYPE_MENU / PLEX_KB_TYPE_STRING */
    int action;      /* Menu command ID when type == PLEX_KB_TYPE_MENU */
    char param[256]; /* Tab index / quick command index / text to send */
} KeyBinding;

/* Snapshot of a pane that was still connected when the app was closed. */
typedef struct {
    char id[PLEX_PROFILE_ID_LEN];
    char name[128];
    char host[256];
    int port;
    int protocol;
    char username[128];
} RestoreSession;

typedef struct {
    Profile profiles[PLEX_MAX_PROFILES];
    int profile_count;
    int scrollback_lines;
    bool copy_on_select;
    int font_size;
    char font_family[64];
    char color_scheme[32];
    int cursor_style; /* 0 = block, 1 = underline, 2 = bar */
    char log_dir[512];
    char session_dir[512]; /* Empty means the default data directory. */
    /* Transient: sub-folders discovered in the session directory. */
    char session_folders[PLEX_MAX_SESSION_FOLDERS][128];
    int session_folder_count;
    bool zmodem_enabled;
    bool zmodem_close_on_done; /* Auto-close the ZMODEM progress window on completion. */
    char zmodem_dir[512];        /* Empty means Documents\PlexShell\Downloads. */
    char zmodem_upload_dir[512]; /* Last used upload folder; empty means system default. */
    bool notify_auto_close;      /* Command-completion toast auto-closes. */
    int notify_timeout_sec;      /* Auto-close delay in seconds (1-300). */
    int notify_prompt_delay_sec; /* Prompt match confirmation delay (0-30). */
    char prompt_regexes[PLEX_PROMPT_REGEX_LEN]; /* Custom prompt regexes, one per line. */
    char last_profile[PLEX_PROFILE_ID_LEN];
    bool show_statusbar;
    bool show_quick_cmd;
    bool sessions_show_on_startup; /* Show the 会话 dialog at startup. */
    bool window_maximized;
    RestoreSession restore_sessions[PLEX_MAX_RESTORE_SESSIONS];
    int restore_count;
    char startup_sessions[PLEX_MAX_STARTUP_SESSIONS][PLEX_PROFILE_ID_LEN];
    int startup_count;
    int mouse_middle; /* 0 = do nothing, 1 = popup menu, 2 = paste */
    int mouse_right;  /* 0 = do nothing, 1 = popup menu, 2 = paste */
    char word_delimiters[128];
    KeyBinding keybinds[PLEX_MAX_KEYBINDS];
    int keybind_count;
    QuickCmd quick_cmds[PLEX_MAX_QUICK_CMDS];
    int quick_cmd_count;
    /* Links bar display order (profile ids); persisted in settings.ini. */
    char link_order[PLEX_MAX_PROFILES][PLEX_PROFILE_ID_LEN];
    int link_order_count;
    /* SFTP file browser panel (settings.ini [Files]). */
    bool show_filepanel;
    char editor_path[512];          /* External editor; empty auto-detects Notepad++. */
    bool file_auto_upload;          /* Re-upload edited files automatically after save. */
    char sftp_download_dir[512];    /* Last local download folder. */
} Config;

wchar_t *plex_local_dir(void);
void config_defaults(Config *cfg);
bool config_load(Config *cfg);
bool config_save(const Config *cfg);
void config_delete_settings_in_dir(const char *dir_utf8);
void config_default_log_dir(char *out, size_t cap);
void config_effective_log_dir(const Config *cfg, const Profile *p, char *out, size_t cap);
void config_default_session_dir(char *out, size_t cap);
void config_effective_session_dir(const Config *cfg, char *out, size_t cap);
void config_default_zmodem_dir(char *out, size_t cap);
void config_effective_zmodem_dir(const Config *cfg, char *out, size_t cap);
void config_effective_zmodem_upload_dir(const Config *cfg, char *out, size_t cap);

/* Session directory (one .xsh per host, sub-directories are folders,
   "Links" folder is the links bar). */
bool config_load_sessions_from_dir(Config *cfg, const char *dir_utf8);

/* Xshell-style font size presets (6..12 step 1, 14..28 step 2, then 36/48/72).
   Writes up to max entries into out and returns the number written. */
int plex_font_size_presets(int *out, int max);

void profile_init_defaults(Profile *p);
void profile_copy(Profile *dst, const Profile *src);
int config_find_profile_by_id(const Config *cfg, const char *id);
int config_find_profile_by_name(const Config *cfg, const char *name);
int config_find_profile_by_name_in_folder(const Config *cfg, const char *name, const char *folder);
bool profile_is_valid(const Profile *p, StrBuf *err);
bool profile_add(Config *cfg, Profile *p, StrBuf *err);
bool profile_update(Config *cfg, int index, const Profile *p, StrBuf *err);
bool profile_delete(Config *cfg, int index);
bool config_profile_path_utf8(const Config *cfg, int index, char *out, size_t cap);

/* Folder and links-bar file operations. */
bool sessions_create_folder(Config *cfg, const char *rel, StrBuf *err);
bool sessions_rename_folder(Config *cfg, const char *old_rel, const char *new_name, StrBuf *err);
bool sessions_delete_folder(Config *cfg, const char *rel, StrBuf *err);
bool sessions_move_profile(Config *cfg, int index, const char *new_folder, StrBuf *err);
bool sessions_add_to_links(Config *cfg, int index, StrBuf *err);

/* Persist the current links-bar profile order into cfg->link_order. */
void config_sync_link_order(Config *cfg);

char *make_id(void);
const char *auth_method_key(int m);
int auth_method_from_key(const char *s);

char *secret_protect_b64(const char *plain);
char *secret_unprotect_b64(const char *blob);
void profile_set_password(Profile *p, const char *pw, bool remember);
bool profile_get_password(const Profile *p, char *out, size_t cap);
void profile_set_passphrase(Profile *p, const char *pw, bool remember);
bool profile_get_passphrase(const Profile *p, char *out, size_t cap);
void profile_set_proxy_password(Profile *p, const char *pw, bool remember);
bool profile_get_proxy_password(const Profile *p, char *out, size_t cap);

#endif
