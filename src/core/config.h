#ifndef PLEX_CONFIG_H
#define PLEX_CONFIG_H

#include "core/util.h"

#define PLEX_MAX_PROFILES 256
#define PLEX_PROFILE_ID_LEN 48
#define PLEX_AUTH_PASSWORD 0
#define PLEX_AUTH_PUBLICKEY 1
#define PLEX_AUTH_KBDINT 2
#define PLEX_PROTO_SSH 0
#define PLEX_PROTO_TELNET 1
#define PLEX_LOG_TXT 0
#define PLEX_LOG_HTML 1
#define PLEX_LOG_DEFAULT_TEMPLATE "%n_%Y-%m-%d_%t.log"

typedef struct {
    char id[PLEX_PROFILE_ID_LEN];
    char name[128];
    char folder[128];
    char description[256];
    char host[256];
    int port;
    int protocol; /* PLEX_PROTO_SSH / PLEX_PROTO_TELNET */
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
} Profile;

#define PLEX_MAX_QUICK_CMDS 12
#define PLEX_MAX_RESTORE_SESSIONS 32

typedef struct {
    char name[64];
    char text[512];
    bool enter;
} QuickCmd;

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
    bool confirm_multiline_paste;
    bool copy_on_select;
    int font_size;
    char font_family[64];
    char color_scheme[32];
    int cursor_style; /* 0 = block, 1 = underline, 2 = bar */
    char log_dir[512];
    char last_profile[PLEX_PROFILE_ID_LEN];
    bool show_statusbar;
    bool show_quick_cmd;
    bool window_maximized;
    RestoreSession restore_sessions[PLEX_MAX_RESTORE_SESSIONS];
    int restore_count;
    QuickCmd quick_cmds[PLEX_MAX_QUICK_CMDS];
    int quick_cmd_count;
} Config;

wchar_t *plex_local_dir(void);
void config_defaults(Config *cfg);
bool config_load(Config *cfg);
bool config_save(const Config *cfg);
void config_default_log_dir(char *out, size_t cap);
void config_effective_log_dir(const Config *cfg, const Profile *p, char *out, size_t cap);

void profile_init_defaults(Profile *p);
void profile_copy(Profile *dst, const Profile *src);
int config_find_profile_by_id(const Config *cfg, const char *id);
int config_find_profile_by_name(const Config *cfg, const char *name);
bool profile_is_valid(const Profile *p, StrBuf *err);
bool profile_add(Config *cfg, Profile *p, StrBuf *err);
bool profile_update(Config *cfg, int index, const Profile *p, StrBuf *err);
bool profile_delete(Config *cfg, int index);

char *make_id(void);
const char *auth_method_key(int m);
int auth_method_from_key(const char *s);

char *secret_protect_b64(const char *plain);
char *secret_unprotect_b64(const char *blob);
void profile_set_password(Profile *p, const char *pw, bool remember);
bool profile_get_password(const Profile *p, char *out, size_t cap);
void profile_set_passphrase(Profile *p, const char *pw, bool remember);
bool profile_get_passphrase(const Profile *p, char *out, size_t cap);

#endif
