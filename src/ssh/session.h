#ifndef PLEX_SESSION_H
#define PLEX_SESSION_H

#include "core/config.h"
#include "term/term.h"

#define PLEX_WM_SESSION_EVENT (WM_APP + 11)

typedef enum {
    SS_IDLE = 0,
    SS_CONNECTING,
    SS_HANDSHAKING,
    SS_HOSTKEY,
    SS_AUTHENTICATING,
    SS_OPENING,
    SS_CONNECTED,
    SS_DISCONNECTED,
    SS_FAILED
} SessionState;

typedef enum {
    SEV_STATE = 1,
    SEV_PROMPT,
    SEV_TITLE,
    SEV_BELL,
    SEV_TERM,
    SEV_LOG,
    SEV_NOTICE,
    SEV_ZMODEM,
    SEV_CMD
} SessionEventType;

#define PLEX_CMD_EV_START 0
#define PLEX_CMD_EV_DONE 1

#define PLEX_ZMODEM_EV_START 0
#define PLEX_ZMODEM_EV_PROGRESS 1
#define PLEX_ZMODEM_EV_DONE 2

typedef enum {
    PROMPT_NONE = 0,
    PROMPT_HOSTKEY,
    PROMPT_PASSWORD,
    PROMPT_PASSPHRASE,
    PROMPT_KBDINT,
    PROMPT_ZMODEM_DIR,
    PROMPT_ZMODEM_FILES
} PromptKind;

typedef struct {
    int type;
    int state;
    int code;
    char text[1024];
    /* ZMODEM details (SEV_ZMODEM): counts are bytes, speed is bytes/second. */
    uint64_t zm_done;
    uint64_t zm_total;
    uint64_t zm_speed;
    char zm_name[512]; /* current file base name (UTF-8) */
    char zm_dir[1024]; /* download destination directory (UTF-8) */
    /* SEV_CMD: command runtime in milliseconds. */
    uint64_t cmd_ms;
} SessionEvent;

typedef struct {
    int kind;
    bool echo;
    char title[128];
    char text[1024];
    char aux[1024];
} SessionPrompt;

typedef struct Session Session;

Session *session_create(const Profile *profile, const Config *cfg, HWND notify);
/* Create a new terminal session attached to the same SSH connection as
   `source`, opening an additional SSH channel without re-authenticating. */
Session *session_create_shared(Session *source, const Profile *profile, const Config *cfg, HWND notify);
bool session_can_share(Session *s);
void session_destroy(Session *s);

void session_start(Session *s);
void session_disconnect(Session *s);
void session_send(Session *s, const char *data, size_t len);
void session_set_encoding(Session *s, const char *encoding_id);
void session_resize(Session *s, int cols, int rows);
/* Drag-and-drop ZMODEM upload: queue newline-separated UTF-8 file paths and
   run `rz` on the remote; the transfer starts when the peer sends ZRINIT. */
bool session_zmodem_upload_files(Session *s, const char *paths_nl_utf8);
bool session_zmodem_busy(Session *s);

Term *session_term(Session *s);
int session_state(Session *s);
bool session_connected(Session *s);

bool session_log_toggle(Session *s, bool enable, bool *now_active, char *path, size_t path_cap,
                        char *err, size_t err_cap);
bool session_log_start_path(Session *s, const char *path, bool *now_active, char *out, size_t out_cap,
                            char *err, size_t err_cap);
bool session_log_active(Session *s);
void session_log_path(Session *s, char *out, size_t cap);
void session_ack_update(Session *s);

bool session_prompt_get(Session *s, SessionPrompt *out);
void session_prompt_answer(Session *s, bool ok, bool trust, const char *answer);
void session_set_password_override(Session *s, const char *pw);
bool session_password_auth_failed(Session *s);

#endif
