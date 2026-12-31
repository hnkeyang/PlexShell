#include "ssh/session.h"
#include "ssh/sftp.h"
#include "core/logger.h"
#include "core/known_hosts.h"
#include "core/x11.h"
#include "core/zmodem.h"
#include "core/login_script.h"
#include "core/shell_integration.h"
#include "core/prompt_detect.h"
#include "core/prompt_match.h"
#include "core/encoding.h"

#include <libssh2.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ws2tcpip.h>

#ifndef SOCKET_ERROR
#define SOCKET_ERROR (-1)
#endif

typedef struct {
    char *data;
    size_t len;
    size_t off;
    size_t cap;
} OutBuf;

/* One forwarded X11 connection: an incoming SSH "x11" channel paired with a
   local TCP connection to the X server (Xming etc.). All access happens under
   SshShared.cs on the worker thread (the libssh2 X11 callback also runs while
   that lock is held). */
typedef struct X11Relay {
    LIBSSH2_CHANNEL *channel;
    SOCKET sock;
    WSAEVENT ev;
    OutBuf to_remote;
    OutBuf to_local;
    bool local_eof;
    bool remote_eof;
    bool eof_sent;
    bool dead;
    struct X11Relay *next;
} X11Relay;

/* One active TCP/IP forwarding rule bound on this SSH connection. */
typedef struct FwdRuleAct {
    int type;
    char source[128];
    int port;
    bool local_only;
    char host[256];
    int target_port;
    char description[128];
    SOCKET listen_sock; /* local listener (local/dynamic) */
    WSAEVENT listen_ev;
    LIBSSH2_LISTENER *remote_listener; /* remote listener (remote) */
    struct FwdRuleAct *next;
} FwdRuleAct;

/* One forwarded connection (local/dynamic client socket or remote forwarded
   channel paired with a local target socket). All fields are protected by
   SshShared.cs and driven by fwd_pump_shared(). */
enum {
    FC_SOCKS = 0,       /* dynamic: reading SOCKS4/5 handshake */
    FC_NEED_OPEN = 1,   /* local/dynamic: waiting to open direct-tcpip */
    FC_OPENING = 2,     /* direct-tcpip open request in progress */
    FC_LOCAL_CONNECT = 3, /* remote forwarding: connecting to local target */
    FC_RELAY = 4,       /* bidirectional data relay */
    FC_CLOSING = 5      /* flushing a SOCKS failure reply before close */
};

typedef struct FwdConn {
    FwdRuleAct *rule;
    int state;
    SOCKET sock;
    WSAEVENT ev;
    LIBSSH2_CHANNEL *channel;
    OutBuf to_remote;
    OutBuf to_local;
    char target_host[256];
    int target_port;
    bool sock_eof;
    bool chan_eof;
    bool eof_sent;
    bool dead;
    uint64_t deadline;
    int socks_ver;
    int socks_step;
    char socks_buf[600];
    size_t socks_len;
    struct FwdConn *next;
} FwdConn;

/* Refcounted SSH transport shared by duplicated SSH channels. Every libssh2
   and socket operation on the connection is serialized by `cs`. */
typedef struct SshShared {
    CRITICAL_SECTION cs;
    LIBSSH2_SESSION *ssh;
    SOCKET sock;
    WSAEVENT sock_event;
    volatile LONG refs;
    volatile LONG dead;
    int dead_state;
    char dead_text[256];
    uint64_t last_keepalive;
    /* X11 forwarding state shared by all channels on this SSH connection. */
    char x11_display[128];
    X11Relay *x11_relays;
    volatile LONG x11_count;
    /* TCP/IP forwarding state shared by all channels on this SSH connection. */
    FwdRuleAct *fwd_rules;
    FwdConn *fwd_conns;
    int fwd_conn_count;
    /* Event handles retired from closed relays; kept open until the shared
       connection is released so a worker waiting on a snapshot never touches
       a closed/reused handle. */
    WSAEVENT *retired_events;
    size_t retired_count;
    size_t retired_cap;
} SshShared;

struct Session {
    Profile profile;
    Config *cfg;
    HWND notify;
    Term *term;
    Logger *logger;
    int log_format;
    bool log_timestamps;
    bool log_auto;
    char log_dir[512];
    char log_template[256];
    bool log_overwrite;
    bool log_prompt_path;
    bool log_raw;

    volatile LONG state;
    volatile LONG connected;
    volatile LONG update_pending;

    HANDLE thread;
    HANDLE wake_event;
    HANDLE cancel_event;
    HANDLE prompt_event;

    CRITICAL_SECTION cs;
    SOCKET sock;
    char *input;
    size_t input_len;
    size_t input_cap;
    bool resize_pending;
    int resize_cols;
    int resize_rows;
    unsigned resize_gen;

    CRITICAL_SECTION prompt_cs;
    SessionPrompt prompt;
    bool prompt_waiting;
    bool prompt_ok;
    bool prompt_trust;
    char prompt_answer[16384];

    /* ZMODEM file transfer state (worker thread only). */
    Zmodem *zm;
    bool zm_scanning;
    int zm_scan_state;
    unsigned char zm_scan_buf[32];
    size_t zm_scan_len;
    uint64_t zm_scan_since; /* when the current scan buffer became pending */
    uint64_t zm_suppress_until;
    char zm_dir[1024]; /* download destination directory (UTF-8) */
    bool zm_done_posted;
    uint64_t zm_drain_last_ms;
    uint64_t zm_fin_oo_since;

    /* Drag-and-drop ZMODEM upload request: UI fills zm_upload_files under cs;
       the worker sends "rz\r" and consumes the list when ZRINIT arrives. */
    char zm_upload_files[16384];
    bool zm_upload_req;
    uint64_t zm_upload_ts;
    volatile LONG zm_busy;

    /* One-shot password supplied by the UI (local shell retry prompt). */
    char pw_override[512];
    bool has_pw_override;
    volatile LONG pw_auth_failed;

    /* Shared SSH transport (owned ref; NULL until connected for the owner). */
    SshShared *shared;
    bool shared_pre; /* true when created with session_create_shared() */

    /* Logon script state (worker thread only). */
    LoginMatcher login;
    char *login_script_text;
    const char *login_script_pos;
    bool login_script_active;
    uint64_t login_script_next_ms;

    /* One-time OSC 133 shell integration bootstrap for interactive SSH shells
       (worker thread only, except sii_user_input which UI sets under cs). */
    bool sii_allowed;
    bool sii_sent;
    uint64_t sii_connect_ms;
    uint64_t sii_last_out_ms;
    volatile LONG sii_user_input;
    ShellIntroFilter sii_filter;
    StrBuf sii_clean;

    /* Prompt-regex command detection (worker thread only). */
    PromptDetect pcmd;
    PlexPromptMatcher *prompt_matcher;

    /* Terminal character encoding (remote bytes <-> UTF-8). enc_index is
       guarded by cs; the decoder and decode buffer are worker-thread only. */
    int enc_index;
    PlexDecoder dec;
    StrBuf dec_out;
};

static INIT_ONCE g_net_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK net_init(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    libssh2_init(0);
    return TRUE;
}

static void ensure_net(void) {
    InitOnceExecuteOnce(&g_net_once, net_init, NULL, NULL);
}

static void post_event(Session *s, int type, int state, int code, const char *text) {
    if (!s->notify) return;
    SessionEvent *ev = xcalloc(1, sizeof *ev);
    ev->type = type;
    ev->state = state;
    ev->code = code;
    if (text) str_copy(ev->text, sizeof ev->text, text);
    if (!PostMessageW(s->notify, PLEX_WM_SESSION_EVENT, 0, (LPARAM)ev)) {
        free(ev);
    }
}

static void post_cmd_state(Session *s, int code, int state, uint64_t cmd_ms) {
    if (!s->notify) return;
    SessionEvent *ev = xcalloc(1, sizeof *ev);
    ev->type = SEV_CMD;
    ev->code = code;
    ev->state = state;
    ev->cmd_ms = cmd_ms;
    if (!PostMessageW(s->notify, PLEX_WM_SESSION_EVENT, 0, (LPARAM)ev)) {
        free(ev);
    }
}

static void post_cmd_event(Session *s, const TermCmdEvent *ce) {
    if (!s->notify || !ce) return;
    post_cmd_state(s, ce->kind == TERM_CMD_EVENT_DONE ? PLEX_CMD_EV_DONE : PLEX_CMD_EV_START, ce->exit_code,
                   ce->duration_ms);
}

static void post_term_cmd_events(Session *s) {
    TermCmdEvent ce;
    while (term_take_cmd_event(s->term, &ce)) {
        if (s->profile.cmd_detect_mode == PLEX_CMD_DETECT_OSC133) post_cmd_event(s, &ce);
    }
}

static bool pcmd_enabled(const Session *s) {
    return s->profile.cmd_detect_mode != PLEX_CMD_DETECT_OSC133;
}

static void pcmd_emit(Session *s, const PromptDetectEvent *pe) {
    if (pe->done) post_cmd_state(s, PLEX_CMD_EV_DONE, -1, pe->done_ms);
    if (pe->start) post_cmd_state(s, PLEX_CMD_EV_START, 0, 0);
}

static void pcmd_on_input(Session *s, const char *data, size_t len) {
    if (!pcmd_enabled(s) || !data || !len) return;
    PromptDetectEvent pe = prompt_detect_input(&s->pcmd, data, len, now_ms());
    pcmd_emit(s, &pe);
}

static void pcmd_on_output(Session *s) {
    if (!pcmd_enabled(s) || !s->pcmd.running || !s->prompt_matcher) return;
    bool match = term_prompt_line_match(s->term, s->prompt_matcher);
    PromptDetectEvent pe = prompt_detect_output(&s->pcmd, match, now_ms());
    pcmd_emit(s, &pe);
}

static void pcmd_tick(Session *s) {
    if (!pcmd_enabled(s)) return;
    PromptDetectEvent pe = prompt_detect_tick(&s->pcmd, now_ms());
    pcmd_emit(s, &pe);
}

static void post_zmodem_event(Session *s, int code, int state, const char *text, const char *name, uint64_t done,
                              uint64_t total, uint64_t speed) {
    if (!s->notify) return;
    SessionEvent *ev = xcalloc(1, sizeof *ev);
    ev->type = SEV_ZMODEM;
    ev->state = state;
    ev->code = code;
    if (text) str_copy(ev->text, sizeof ev->text, text);
    ev->zm_done = done;
    ev->zm_total = total;
    ev->zm_speed = speed;
    if (name) str_copy(ev->zm_name, sizeof ev->zm_name, name);
    str_copy(ev->zm_dir, sizeof ev->zm_dir, s->zm_dir);
    if (!PostMessageW(s->notify, PLEX_WM_SESSION_EVENT, 0, (LPARAM)ev)) {
        free(ev);
    }
}

static void set_state(Session *s, int st, const char *text) {
    InterlockedExchange(&s->state, st);
    post_event(s, SEV_STATE, st, 0, text);
}

static bool is_cancelled(Session *s) {
    return WaitForSingleObject(s->cancel_event, 0) == WAIT_OBJECT_0;
}

static void mark_dirty(Session *s) {
    if (InterlockedExchange(&s->update_pending, 1) == 0) {
        post_event(s, SEV_TERM, 0, 0, NULL);
    }
}

static void publish_sock(Session *s, SOCKET sock) {
    EnterCriticalSection(&s->cs);
    s->sock = sock;
    LeaveCriticalSection(&s->cs);
}

static SOCKET current_sock(Session *s) {
    EnterCriticalSection(&s->cs);
    SOCKET x = s->sock;
    LeaveCriticalSection(&s->cs);
    return x;
}

static bool prompt_request(Session *s, int kind, const char *title, const char *text, const char *aux, bool echo,
                           char *answer, size_t answer_cap, bool *trust_out) {
    if (is_cancelled(s)) return false;
    if (trust_out) *trust_out = false;
    if (answer && answer_cap) answer[0] = 0;
    EnterCriticalSection(&s->prompt_cs);
    memset(&s->prompt, 0, sizeof s->prompt);
    s->prompt.kind = kind;
    s->prompt.echo = echo;
    str_copy(s->prompt.title, sizeof s->prompt.title, title ? title : "PlexShell");
    str_copy(s->prompt.text, sizeof s->prompt.text, text ? text : "");
    str_copy(s->prompt.aux, sizeof s->prompt.aux, aux ? aux : "");
    s->prompt_ok = false;
    s->prompt_trust = false;
    s->prompt_answer[0] = 0;
    s->prompt_waiting = true;
    ResetEvent(s->prompt_event);
    LeaveCriticalSection(&s->prompt_cs);

    post_event(s, SEV_PROMPT, 0, kind, s->prompt.title);

    HANDLE waits[2] = {s->prompt_event, s->cancel_event};
    DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);

    EnterCriticalSection(&s->prompt_cs);
    bool ok = (w == WAIT_OBJECT_0) && s->prompt_ok;
    bool trust = s->prompt_trust;
    if (ok && answer && answer_cap) str_copy(answer, answer_cap, s->prompt_answer);
    if (trust_out) *trust_out = trust;
    SecureZeroMemory(s->prompt_answer, sizeof s->prompt_answer);
    s->prompt_waiting = false;
    LeaveCriticalSection(&s->prompt_cs);
    return ok;
}

bool session_prompt_get(Session *s, SessionPrompt *out) {
    if (!s || !out) return false;
    EnterCriticalSection(&s->prompt_cs);
    bool ok = s->prompt_waiting;
    if (ok) *out = s->prompt;
    LeaveCriticalSection(&s->prompt_cs);
    return ok;
}

void session_set_password_override(Session *s, const char *pw) {
    if (!s) return;
    SecureZeroMemory(s->pw_override, sizeof s->pw_override);
    if (pw) str_copy(s->pw_override, sizeof s->pw_override, pw);
    s->has_pw_override = true;
}

bool session_password_auth_failed(Session *s) {
    return s != NULL && InterlockedCompareExchange(&s->pw_auth_failed, 0, 0) != 0;
}

void session_prompt_answer(Session *s, bool ok, bool trust, const char *answer) {
    if (!s) return;
    EnterCriticalSection(&s->prompt_cs);
    if (s->prompt_waiting) {
        s->prompt_ok = ok;
        s->prompt_trust = trust;
        if (ok && answer) str_copy(s->prompt_answer, sizeof s->prompt_answer, answer);
        else s->prompt_answer[0] = 0;
        SetEvent(s->prompt_event);
    }
    LeaveCriticalSection(&s->prompt_cs);
}

static SshShared *shared_create(LIBSSH2_SESSION *ssh, SOCKET sock) {
    SshShared *sh = xcalloc(1, sizeof *sh);
    InitializeCriticalSection(&sh->cs);
    sh->ssh = ssh;
    sh->sock = sock;
    sh->sock_event = WSA_INVALID_EVENT;
    sh->refs = 1;
    sh->last_keepalive = now_ms();
    str_copy(sh->x11_display, sizeof sh->x11_display, PLEX_X11_DISPLAY_DEFAULT);
    if (sock != INVALID_SOCKET) {
        sh->sock_event = WSACreateEvent();
        if (sh->sock_event == WSA_INVALID_EVENT ||
            WSAEventSelect(sock, sh->sock_event, FD_READ | FD_WRITE | FD_CLOSE) != 0) {
            if (sh->sock_event != WSA_INVALID_EVENT) {
                WSACloseEvent(sh->sock_event);
                sh->sock_event = WSA_INVALID_EVENT;
            }
        }
    }
    return sh;
}

static void x11_free_all_locked(SshShared *sh);
static void fwd_free_all_locked(SshShared *sh);
static void shared_free_retired_events_locked(SshShared *sh);

static void shared_mark_dead_locked(SshShared *sh, int state, const char *text) {
    if (!sh) return;
    if (InterlockedCompareExchange(&sh->dead, 0, 0)) return;
    str_copy(sh->dead_text, sizeof sh->dead_text, text && text[0] ? text : "连接已断开");
    sh->dead_state = state;
    InterlockedExchange(&sh->dead, 1);
}

static void shared_release(SshShared *sh) {
    if (!sh) return;
    if (InterlockedDecrement(&sh->refs) > 0) return;
    EnterCriticalSection(&sh->cs);
    x11_free_all_locked(sh);
    fwd_free_all_locked(sh);
    shared_free_retired_events_locked(sh);
    LIBSSH2_SESSION *ssh = sh->ssh;
    SOCKET sock = sh->sock;
    sh->ssh = NULL;
    sh->sock = INVALID_SOCKET;
    if (ssh) {
        libssh2_session_set_timeout(ssh, 500);
        libssh2_session_set_blocking(ssh, 1);
        DWORD short_to = 500;
        if (sock != INVALID_SOCKET) {
            setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&short_to, sizeof short_to);
            setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&short_to, sizeof short_to);
        }
        libssh2_session_disconnect_ex(ssh, SSH_DISCONNECT_BY_APPLICATION, "bye", "en");
        libssh2_session_free(ssh);
    }
    if (sock != INVALID_SOCKET) {
        if (sh->sock_event != WSA_INVALID_EVENT) {
            WSAEventSelect(sock, NULL, 0);
            WSACloseEvent(sh->sock_event);
            sh->sock_event = WSA_INVALID_EVENT;
        }
        closesocket(sock);
    }
    LeaveCriticalSection(&sh->cs);
    DeleteCriticalSection(&sh->cs);
    free(sh);
}

/* ---------------- shared transport helpers for SFTP ---------------- */

void shared_lock(SshShared *sh) {
    if (sh) EnterCriticalSection(&sh->cs);
}

void shared_unlock(SshShared *sh) {
    if (sh) LeaveCriticalSection(&sh->cs);
}

bool shared_dead_locked(SshShared *sh) {
    return !sh || InterlockedCompareExchange(&sh->dead, 0, 0) != 0;
}

void shared_mark_dead(SshShared *sh, int state, const char *text) {
    if (sh) shared_mark_dead_locked(sh, state, text);
}

void shared_enter_blocking_locked(SshShared *sh, int timeout_ms) {
    if (!sh || !sh->ssh) return;
    libssh2_session_set_timeout(sh->ssh, timeout_ms > 0 ? timeout_ms : 0);
    libssh2_session_set_blocking(sh->ssh, 1);
    DWORD to = timeout_ms > 0 ? (DWORD)timeout_ms : 20000;
    if (sh->sock != INVALID_SOCKET) {
        setsockopt(sh->sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof to);
        setsockopt(sh->sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&to, sizeof to);
    }
}

void shared_leave_blocking_locked(SshShared *sh) {
    if (!sh || !sh->ssh) return;
    if (!InterlockedCompareExchange(&sh->dead, 0, 0)) {
        DWORD normal_to = 20000;
        if (sh->sock != INVALID_SOCKET) {
            setsockopt(sh->sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&normal_to, sizeof normal_to);
            setsockopt(sh->sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&normal_to, sizeof normal_to);
        }
        libssh2_session_set_timeout(sh->ssh, 0);
        libssh2_session_set_blocking(sh->ssh, 0);
    }
}

LIBSSH2_SESSION *shared_ssh_locked(SshShared *sh) {
    return sh ? sh->ssh : NULL;
}

void session_shared_unref(SshShared *sh) {
    shared_release(sh);
}

SftpConn *session_sftp_ref(Session *s) {
    if (!s || s->profile.protocol != PLEX_PROTO_SSH) return NULL;
    if ((int)InterlockedCompareExchange(&s->state, 0, 0) != SS_CONNECTED) return NULL;
    if (!InterlockedCompareExchange(&s->connected, 0, 0)) return NULL;
    EnterCriticalSection(&s->cs);
    SshShared *sh = s->shared;
    if (sh && !InterlockedCompareExchange(&sh->dead, 0, 0)) InterlockedIncrement(&sh->refs);
    else sh = NULL;
    LeaveCriticalSection(&s->cs);
    if (!sh) return NULL;
    SftpConn *c = xcalloc(1, sizeof *c);
    if (!c) {
        shared_release(sh);
        return NULL;
    }
    c->sh = sh;
    return c;
}

static Session *session_alloc(const Profile *profile, const Config *cfg, HWND notify) {
    ensure_net();
    Session *s = xcalloc(1, sizeof *s);
    s->profile = *profile;
    s->cfg = (Config *)cfg;
    s->notify = notify;
    s->log_format = profile->log_format;
    s->log_timestamps = profile->log_timestamps;
    s->log_auto = profile->log_auto;
    str_copy(s->log_template, sizeof s->log_template, profile->log_template);
    s->log_overwrite = profile->log_overwrite;
    s->log_prompt_path = profile->log_prompt_path;
    s->log_raw = profile->log_raw;
    if (cfg) config_effective_log_dir(cfg, profile, s->log_dir, sizeof s->log_dir);
    else config_default_log_dir(s->log_dir, sizeof s->log_dir);

    InitializeCriticalSection(&s->cs);
    InitializeCriticalSection(&s->prompt_cs);
    s->sock = INVALID_SOCKET;
    s->wake_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->cancel_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    s->prompt_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->state = SS_IDLE;
    int sb = cfg ? cfg->scrollback_lines : 2000;
    int cols = profile->cols > 0 ? profile->cols : 80;
    int rows = profile->rows > 0 ? profile->rows : 24;
    s->term = term_create(rows, cols, sb);
    s->logger = logger_create();
    shell_intro_filter_reset(&s->sii_filter);
    sb_init(&s->sii_clean);
    int enc_idx = plex_encoding_find(profile->encoding);
    if (enc_idx < 0) enc_idx = 0;
    s->enc_index = enc_idx;
    plex_decoder_init(&s->dec, enc_idx);
    sb_init(&s->dec_out);
    prompt_detect_init(&s->pcmd, cfg ? cfg->notify_prompt_delay_sec : 2);
    if (pcmd_enabled(s)) s->prompt_matcher = prompt_matcher_for_config(cfg);
    return s;
}

Session *session_create(const Profile *profile, const Config *cfg, HWND notify) {
    return session_alloc(profile, cfg, notify);
}

Session *session_create_shared(Session *source, const Profile *profile, const Config *cfg, HWND notify) {
    if (!source || !profile) return NULL;
    SshShared *sh = NULL;
    EnterCriticalSection(&source->cs);
    SshShared *cand = source->shared;
    if (cand && !InterlockedCompareExchange(&cand->dead, 0, 0)) {
        InterlockedIncrement(&cand->refs);
        sh = cand;
    }
    LeaveCriticalSection(&source->cs);
    if (!sh) return NULL;
    Session *s = session_alloc(profile, cfg, notify);
    if (!s) {
        shared_release(sh);
        return NULL;
    }
    s->shared = sh;
    s->shared_pre = true;
    return s;
}

bool session_can_share(Session *s) {
    if (!s) return false;
    if (s->profile.protocol != PLEX_PROTO_SSH) return false;
    if ((int)InterlockedCompareExchange(&s->state, 0, 0) != SS_CONNECTED) return false;
    if (!InterlockedCompareExchange(&s->connected, 0, 0)) return false;
    EnterCriticalSection(&s->cs);
    SshShared *sh = s->shared;
    bool ok = sh && !InterlockedCompareExchange(&sh->dead, 0, 0);
    LeaveCriticalSection(&s->cs);
    return ok;
}

static unsigned __stdcall worker_main(void *arg);

void session_start(Session *s) {
    if (!s || s->thread) return;
    ensure_net();
    ResetEvent(s->cancel_event);
    ResetEvent(s->prompt_event);
    SetEvent(s->wake_event);
    ResetEvent(s->wake_event);
    InterlockedExchange(&s->connected, 0);
    InterlockedExchange(&s->update_pending, 0);
    InterlockedExchange(&s->sii_user_input, 0);
    s->sii_allowed = false;
    s->sii_sent = false;
    s->sii_connect_ms = 0;
    s->sii_last_out_ms = 0;
    shell_intro_filter_reset(&s->sii_filter);
    prompt_detect_reset(&s->pcmd);
    EnterCriticalSection(&s->cs);
    s->input_len = 0;
    s->resize_pending = false;
    LeaveCriticalSection(&s->cs);

    unsigned tid = 0;
    uintptr_t h = _beginthreadex(NULL, 0, worker_main, s, 0, &tid);
    s->thread = (HANDLE)h;
    if (!s->thread) {
        set_state(s, SS_FAILED, "无法创建会话线程");
    }
}

void session_disconnect(Session *s) {
    if (!s) return;
    SetEvent(s->cancel_event);
    if (s->wake_event) SetEvent(s->wake_event);
    EnterCriticalSection(&s->cs);
    if (s->sock != INVALID_SOCKET) shutdown(s->sock, SD_BOTH);
    LeaveCriticalSection(&s->cs);
    if (s->thread) {
        WaitForSingleObject(s->thread, INFINITE);
        CloseHandle(s->thread);
        s->thread = NULL;
    }
    InterlockedExchange(&s->connected, 0);
    logger_stop(s->logger);
}

void session_destroy(Session *s) {
    if (!s) return;
    session_disconnect(s);
    if (s->shared) {
        SshShared *sh = s->shared;
        s->shared = NULL;
        shared_release(sh);
    }
    SecureZeroMemory(s->pw_override, sizeof s->pw_override);
    free(s->login_script_text);
    s->login_script_text = NULL;
    term_destroy(s->term);
    logger_destroy(s->logger);
    free(s->input);
    sb_free(&s->sii_clean);
    sb_free(&s->dec_out);
    term_prompt_matcher_destroy(s->prompt_matcher);
    if (s->wake_event) CloseHandle(s->wake_event);
    if (s->cancel_event) CloseHandle(s->cancel_event);
    if (s->prompt_event) CloseHandle(s->prompt_event);
    DeleteCriticalSection(&s->cs);
    DeleteCriticalSection(&s->prompt_cs);
    free(s);
}

static int session_encoding_index(Session *s) {
    if (!s) return 0;
    EnterCriticalSection(&s->cs);
    int idx = s->enc_index;
    LeaveCriticalSection(&s->cs);
    return idx;
}

void session_set_encoding(Session *s, const char *encoding_id) {
    if (!s) return;
    int idx = plex_encoding_find(encoding_id);
    if (idx < 0) idx = 0;
    EnterCriticalSection(&s->cs);
    s->enc_index = idx;
    LeaveCriticalSection(&s->cs);
}

void session_send(Session *s, const char *data, size_t len) {
    if (!s || !data || !len) return;
    if (!InterlockedCompareExchange(&s->connected, 0, 0)) return;
    InterlockedExchange(&s->sii_user_input, 1);
    EnterCriticalSection(&s->cs);
    StrBuf enc;
    sb_init(&enc);
    if (s->enc_index > 0) plex_encode_utf8(s->enc_index, data, len, &enc);
    else sb_append(&enc, data, len);
    if (enc.len) {
        if (s->input_len + enc.len > s->input_cap) {
            size_t ncap = s->input_cap ? s->input_cap : 4096;
            while (ncap < s->input_len + enc.len) ncap *= 2;
            s->input = xrealloc(s->input, ncap);
            s->input_cap = ncap;
        }
        memcpy(s->input + s->input_len, enc.data, enc.len);
        s->input_len += enc.len;
    }
    LeaveCriticalSection(&s->cs);
    sb_free(&enc);
    if (s->wake_event) SetEvent(s->wake_event);
}

bool session_zmodem_busy(Session *s) {
    return s && InterlockedCompareExchange(&s->zm_busy, 0, 0) != 0;
}

bool session_zmodem_upload_files(Session *s, const char *paths_nl_utf8) {
    if (!s || !paths_nl_utf8 || !paths_nl_utf8[0]) return false;
    if (!session_connected(s)) return false;
    if (InterlockedCompareExchange(&s->zm_busy, 0, 0)) return false;
    size_t len = strlen(paths_nl_utf8);
    if (len >= sizeof s->zm_upload_files) return false;
    EnterCriticalSection(&s->cs);
    memcpy(s->zm_upload_files, paths_nl_utf8, len + 1);
    s->zm_upload_req = true;
    s->zm_upload_ts = now_ms();
    LeaveCriticalSection(&s->cs);
    if (s->wake_event) SetEvent(s->wake_event);
    return true;
}

void session_resize(Session *s, int cols, int rows) {
    if (!s) return;
    if (cols < 2) cols = 2;
    if (rows < 2) rows = 2;
    term_resize(s->term, rows, cols);
    EnterCriticalSection(&s->cs);
    s->resize_pending = true;
    s->resize_cols = cols;
    s->resize_rows = rows;
    s->resize_gen++;
    LeaveCriticalSection(&s->cs);
    SetEvent(s->wake_event);
}

Term *session_term(Session *s) {
    return s ? s->term : NULL;
}

int session_state(Session *s) {
    return s ? (int)InterlockedCompareExchange(&s->state, 0, 0) : SS_IDLE;
}

bool session_connected(Session *s) {
    return s && InterlockedCompareExchange(&s->connected, 0, 0) != 0;
}

bool session_log_active(Session *s) {
    return s && s->logger && logger_active(s->logger);
}

void session_log_path(Session *s, char *out, size_t cap) {
    if (!s || !s->logger) {
        if (out && cap) out[0] = 0;
        return;
    }
    logger_copy_path(s->logger, out, cap);
}

void session_ack_update(Session *s) {
    if (s) InterlockedExchange(&s->update_pending, 0);
}

static void build_log_path(const char *dir, const char *tmpl, const char *session_name, char *out, size_t cap) {
    char exp[300];
    logger_expand_template(tmpl, session_name, exp, sizeof exp);
    if (strchr(exp, '\\') || strchr(exp, '/') || strchr(exp, ':')) {
        str_copy(out, cap, exp);
    } else if (dir && dir[0]) {
        snprintf(out, cap, "%s\\%s", dir, exp);
    } else {
        str_copy(out, cap, exp);
    }
}

bool session_log_start_path(Session *s, const char *path, bool *now_active, char *out, size_t out_cap,
                            char *err, size_t err_cap) {
    if (!s) return false;
    if (err && err_cap) err[0] = 0;
    if (out && out_cap) out[0] = 0;
    if (!session_connected(s)) {
        str_copy(err, err_cap, "会话未连接，无法开始记录日志");
        return false;
    }
    bool ok = logger_start_path(s->logger, path, s->profile.name, s->profile.host, s->log_overwrite,
                                s->log_timestamps, s->log_raw, out, out_cap, err, err_cap);
    if (now_active) *now_active = logger_active(s->logger);
    return ok;
}

bool session_log_toggle(Session *s, bool enable, bool *now_active, char *path, size_t path_cap, char *err,
                        size_t err_cap) {
    if (!s) return false;
    if (err && err_cap) err[0] = 0;
    if (path && path_cap) path[0] = 0;
    if (enable) {
        if (!session_connected(s)) {
            str_copy(err, err_cap, "会话未连接，无法开始记录日志");
            return false;
        }
        char full[1024];
        build_log_path(s->log_dir, s->log_template, s->profile.name, full, sizeof full);
        bool ok = logger_start_path(s->logger, full, s->profile.name, s->profile.host, s->log_overwrite,
                                    s->log_timestamps, s->log_raw, path, path_cap, err, err_cap);
        if (now_active) *now_active = logger_active(s->logger);
        return ok;
    }
    logger_stop(s->logger);
    logger_copy_path(s->logger, path, path_cap);
    if (now_active) *now_active = false;
    return true;
}

/* ---------------- worker helpers ---------------- */

static const char *hostkey_algo(int type) {
    switch (type) {
        case LIBSSH2_HOSTKEY_TYPE_RSA: return "ssh-rsa";
        case LIBSSH2_HOSTKEY_TYPE_DSS: return "ssh-dss";
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_256: return "ecdsa-sha2-nistp256";
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_384: return "ecdsa-sha2-nistp384";
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_521: return "ecdsa-sha2-nistp521";
        case LIBSSH2_HOSTKEY_TYPE_ED25519: return "ssh-ed25519";
        default: return "unknown";
    }
}

static char *ssh_errmsg(LIBSSH2_SESSION *ssh) {
    char *msg = NULL;
    int len = 0;
    if (libssh2_session_last_error(ssh, &msg, &len, 0) <= 0 || !msg) return xstrdup("未知错误");
    return xstrdup_n(msg, (size_t)len);
}

static bool list_has_method(const char *list, const char *method) {
    if (!list) return false;
    size_t ml = strlen(method);
    const char *p = list;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t l = comma ? (size_t)(comma - p) : strlen(p);
        if (l == ml && _strnicmp(p, method, ml) == 0) return true;
        if (!comma) break;
        p = comma + 1;
    }
    return false;
}

static bool sock_wait_io(Session *s, SOCKET sock, bool want_write, uint64_t deadline, bool *timed_out) {
    if (timed_out) *timed_out = false;
    while (!is_cancelled(s)) {
        if (now_ms() >= deadline) {
            if (timed_out) *timed_out = true;
            return false;
        }
        fd_set rfds, wfds, efds;
        FD_ZERO(&rfds);
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        if (want_write) FD_SET(sock, &wfds);
        else FD_SET(sock, &rfds);
        FD_SET(sock, &efds);
        struct timeval tv = {0, 100 * 1000};
        int sr = select(0, want_write ? NULL : &rfds, want_write ? &wfds : NULL, &efds, &tv);
        if (sr > 0) {
            if (FD_ISSET(sock, &efds)) {
                int soerr = 0;
                int slen = sizeof soerr;
                getsockopt(sock, SOL_SOCKET, SO_ERROR, (char *)&soerr, &slen);
                WSASetLastError(soerr ? soerr : WSAECONNRESET);
                return false;
            }
            if (want_write ? FD_ISSET(sock, &wfds) : FD_ISSET(sock, &rfds)) return true;
        } else if (sr < 0) {
            return false;
        }
    }
    return false;
}

static bool sock_send_all(Session *s, SOCKET sock, const void *data, size_t len, uint64_t deadline, bool *timed_out) {
    const char *p = (const char *)data;
    size_t off = 0;
    while (off < len) {
        int n = send(sock, p + off, (int)(len - off), 0);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n == 0) {
            WSASetLastError(WSAECONNRESET);
            return false;
        }
        int e = WSAGetLastError();
        if (e != WSAEWOULDBLOCK && e != WSAEINPROGRESS && e != WSAEINTR) return false;
        if (!sock_wait_io(s, sock, true, deadline, timed_out)) return false;
    }
    return true;
}

static bool sock_recv_exact(Session *s, SOCKET sock, void *data, size_t len, uint64_t deadline, bool *timed_out) {
    char *p = (char *)data;
    size_t off = 0;
    while (off < len) {
        int n = recv(sock, p + off, (int)(len - off), 0);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n == 0) {
            WSASetLastError(WSAECONNRESET);
            return false;
        }
        int e = WSAGetLastError();
        if (e != WSAEWOULDBLOCK && e != WSAEINPROGRESS && e != WSAEINTR) return false;
        if (!sock_wait_io(s, sock, false, deadline, timed_out)) return false;
    }
    return true;
}

static bool parse_ipv4_literal(const char *s, unsigned char out[4]) {
    int part = 0, val = 0, digits = 0;
    for (const char *p = s;; p++) {
        if (*p >= '0' && *p <= '9') {
            val = val * 10 + (*p - '0');
            if (++digits > 3 || val > 255) return false;
        } else if (*p == '.' || *p == 0) {
            if (digits == 0 || part >= 4) return false;
            out[part++] = (unsigned char)val;
            val = 0;
            digits = 0;
            if (*p == 0) break;
        } else {
            return false;
        }
    }
    return part == 4;
}

static void base64_encode_str(const char *in, char *out, size_t cap) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t len = strlen(in);
    size_t o = 0;
    for (size_t i = 0; i < len && o + 4 < cap; i += 3) {
        unsigned v = ((unsigned char)in[i]) << 16;
        if (i + 1 < len) v |= ((unsigned char)in[i + 1]) << 8;
        if (i + 2 < len) v |= (unsigned char)in[i + 2];
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = (i + 1 < len) ? tbl[(v >> 6) & 63] : '=';
        out[o++] = (i + 2 < len) ? tbl[v & 63] : '=';
    }
    out[o] = 0;
}

static const char *socks5_reply_text(int rep) {
    switch (rep) {
        case 1: return "一般性 SOCKS 服务器故障";
        case 2: return "连接不被规则允许";
        case 3: return "网络不可达";
        case 4: return "主机不可达";
        case 5: return "连接被拒绝";
        case 6: return "TTL 过期";
        case 7: return "不支持的命令";
        case 8: return "不支持的地址类型";
        default: return "未知错误";
    }
}

static bool proxy_socks5_handshake(Session *s, SOCKET sock, const char *user, const char *pass, uint64_t deadline,
                                   char *err, size_t err_cap) {
    const Profile *p = &s->profile;
    unsigned char buf[600];
    unsigned char rep[8];
    bool to = false;

    size_t n = 0;
    buf[n++] = 5;
    if (user[0]) {
        buf[n++] = 2;
        buf[n++] = 0;
        buf[n++] = 2;
    } else {
        buf[n++] = 1;
        buf[n++] = 0;
    }
    if (!sock_send_all(s, sock, buf, n, deadline, &to)) {
        if (!is_cancelled(s))
            snprintf(err, err_cap,
                     to ? "连接代理服务器 %s:%d 后发送 SOCKS5 握手请求超时"
                        : "向代理服务器 %s:%d 发送 SOCKS5 握手请求失败",
                     p->proxy_host, p->proxy_port);
        return false;
    }
    if (!sock_recv_exact(s, sock, rep, 2, deadline, &to)) {
        if (!is_cancelled(s))
            snprintf(err, err_cap,
                     to ? "代理服务器 %s:%d 未响应 SOCKS5 握手（等待超时），请确认代理地址和协议类型"
                        : "代理服务器 %s:%d 在 SOCKS5 握手阶段关闭了连接",
                     p->proxy_host, p->proxy_port);
        return false;
    }
    if (rep[0] != 5) {
        snprintf(err, err_cap, "代理服务器 %s:%d 返回了无效的 SOCKS5 握手响应 (版本 %d)", p->proxy_host,
                 p->proxy_port, rep[0]);
        return false;
    }
    if (rep[1] == 0xFF) {
        snprintf(err, err_cap, "代理服务器 %s:%d 不接受提供的认证方式，请检查用户名和密码设置", p->proxy_host,
                 p->proxy_port);
        return false;
    }
    if (rep[1] == 2) {
        if (!user[0] || !pass[0]) {
            snprintf(err, err_cap, "代理服务器 %s:%d 要求用户名和密码认证，请在会话属性 → SSH → 代理中填写",
                     p->proxy_host, p->proxy_port);
            return false;
        }
        size_t ul = strlen(user), pl = strlen(pass);
        if (ul > 255) ul = 255;
        if (pl > 255) pl = 255;
        buf[0] = 1;
        buf[1] = (unsigned char)ul;
        memcpy(buf + 2, user, ul);
        buf[2 + ul] = (unsigned char)pl;
        memcpy(buf + 3 + ul, pass, pl);
        if (!sock_send_all(s, sock, buf, 3 + ul + pl, deadline, &to)) {
            if (!is_cancelled(s))
                snprintf(err, err_cap,
                         to ? "向代理服务器 %s:%d 发送 SOCKS5 认证信息超时"
                            : "向代理服务器 %s:%d 发送 SOCKS5 认证信息失败",
                         p->proxy_host, p->proxy_port);
            return false;
        }
        if (!sock_recv_exact(s, sock, rep, 2, deadline, &to)) {
            if (!is_cancelled(s))
                snprintf(err, err_cap,
                         to ? "代理服务器 %s:%d 未响应 SOCKS5 认证（等待超时）"
                            : "代理服务器 %s:%d 在 SOCKS5 认证阶段关闭了连接",
                         p->proxy_host, p->proxy_port);
            return false;
        }
        if (rep[0] != 1 || rep[1] != 0) {
            snprintf(err, err_cap, "代理服务器 %s:%d SOCKS5 认证失败（用户名或密码错误）", p->proxy_host,
                     p->proxy_port);
            return false;
        }
    } else if (rep[1] != 0) {
        snprintf(err, err_cap, "代理服务器 %s:%d 选择了不支持的 SOCKS5 认证方式 (0x%02X)", p->proxy_host,
                 p->proxy_port, rep[1]);
        return false;
    }

    /* CONNECT request. */
    size_t pos = 0;
    buf[pos++] = 5;
    buf[pos++] = 1;
    buf[pos++] = 0;
    unsigned char ip4[4];
    unsigned char ip6[16];
    if (parse_ipv4_literal(p->host, ip4)) {
        buf[pos++] = 1;
        memcpy(buf + pos, ip4, 4);
        pos += 4;
    } else if (strchr(p->host, ':') && InetPtonA(AF_INET6, p->host, ip6) == 1) {
        buf[pos++] = 4;
        memcpy(buf + pos, ip6, 16);
        pos += 16;
    } else {
        size_t hl = strlen(p->host);
        if (hl > 255) hl = 255;
        buf[pos++] = 3;
        buf[pos++] = (unsigned char)hl;
        memcpy(buf + pos, p->host, hl);
        pos += hl;
    }
    buf[pos++] = (unsigned char)(p->port >> 8);
    buf[pos++] = (unsigned char)(p->port & 0xff);
    if (!sock_send_all(s, sock, buf, pos, deadline, &to)) {
        if (!is_cancelled(s))
            snprintf(err, err_cap,
                     to ? "向代理服务器 %s:%d 发送 SOCKS5 连接目标 %s:%d 的请求超时"
                        : "向代理服务器 %s:%d 发送 SOCKS5 连接目标 %s:%d 的请求失败",
                     p->proxy_host, p->proxy_port, p->host, p->port);
        return false;
    }
    if (!sock_recv_exact(s, sock, rep, 4, deadline, &to)) {
        if (!is_cancelled(s))
            snprintf(err, err_cap,
                     to ? "经由代理服务器 %s:%d 连接目标 %s:%d 超时（代理未返回 CONNECT 应答，可能是代理无法访问目标或目标网络不通）"
                        : "经由代理服务器 %s:%d 连接目标 %s:%d 时连接被代理关闭",
                     p->proxy_host, p->proxy_port, p->host, p->port);
        return false;
    }
    if (rep[0] != 5) {
        snprintf(err, err_cap, "代理服务器 %s:%d 返回了无效的 SOCKS5 应答 (版本 %d)", p->proxy_host,
                 p->proxy_port, rep[0]);
        return false;
    }
    if (rep[1] != 0) {
        snprintf(err, err_cap, "经由代理服务器 %s:%d 连接目标 %s:%d 失败: %s (rep=%d)", p->proxy_host,
                 p->proxy_port, p->host, p->port, socks5_reply_text(rep[1]), rep[1]);
        return false;
    }
    size_t remain = 0;
    if (rep[3] == 1) remain = 4 + 2;
    else if (rep[3] == 4) remain = 16 + 2;
    else if (rep[3] == 3) {
        unsigned char dlen = 0;
        if (!sock_recv_exact(s, sock, &dlen, 1, deadline, &to)) {
            if (!is_cancelled(s))
                snprintf(err, err_cap,
                         to ? "经由代理服务器 %s:%d 连接目标 %s:%d 的应答读取超时"
                            : "经由代理服务器 %s:%d 连接目标 %s:%d 的应答中断",
                         p->proxy_host, p->proxy_port, p->host, p->port);
            return false;
        }
        remain = (size_t)dlen + 2;
    } else {
        snprintf(err, err_cap, "代理服务器 %s:%d 返回了不支持的地址类型 (%d)", p->proxy_host, p->proxy_port,
                 rep[3]);
        return false;
    }
    while (remain > 0) {
        size_t chunk = remain < sizeof buf ? remain : sizeof buf;
        if (!sock_recv_exact(s, sock, buf, chunk, deadline, &to)) {
            if (!is_cancelled(s))
                snprintf(err, err_cap,
                         to ? "经由代理服务器 %s:%d 连接目标 %s:%d 的应答读取超时"
                            : "经由代理服务器 %s:%d 连接目标 %s:%d 的应答中断",
                         p->proxy_host, p->proxy_port, p->host, p->port);
            return false;
        }
        remain -= chunk;
    }
    return true;
}

static bool proxy_socks4_handshake(Session *s, SOCKET sock, const char *user, bool is_4a, uint64_t deadline,
                                   char *err, size_t err_cap) {
    const Profile *p = &s->profile;
    unsigned char buf[600];
    memset(buf, 0, sizeof buf);
    size_t pos = 0;
    buf[pos++] = 4;
    buf[pos++] = 1;
    buf[pos++] = (unsigned char)(p->port >> 8);
    buf[pos++] = (unsigned char)(p->port & 0xff);
    if (is_4a) {
        buf[pos++] = 0;
        buf[pos++] = 0;
        buf[pos++] = 0;
        buf[pos++] = 1;
    } else {
        struct addrinfo hints;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        struct addrinfo *res = NULL;
        if (getaddrinfo(p->host, NULL, &hints, &res) != 0 || !res) {
            snprintf(err, err_cap, "SOCKS4 需要本地解析目标主机名，但无法解析 \"%s\"（可改用 SOCKS4A 由代理解析）",
                     p->host);
            return false;
        }
        struct sockaddr_in *sin = (struct sockaddr_in *)res->ai_addr;
        memcpy(buf + pos, &sin->sin_addr, 4);
        pos += 4;
        freeaddrinfo(res);
    }
    size_t ul = strlen(user);
    if (ul > 255) ul = 255;
    memcpy(buf + pos, user, ul);
    pos += ul;
    buf[pos++] = 0;
    if (is_4a) {
        size_t hl = strlen(p->host);
        if (hl > 255) hl = 255;
        memcpy(buf + pos, p->host, hl);
        pos += hl;
        buf[pos++] = 0;
    }
    bool to = false;
    if (!sock_send_all(s, sock, buf, pos, deadline, &to)) {
        if (!is_cancelled(s))
            snprintf(err, err_cap,
                     to ? "向代理服务器 %s:%d 发送 SOCKS4 连接目标 %s:%d 的请求超时"
                        : "向代理服务器 %s:%d 发送 SOCKS4 连接目标 %s:%d 的请求失败",
                     p->proxy_host, p->proxy_port, p->host, p->port);
        return false;
    }
    unsigned char rep[8];
    if (!sock_recv_exact(s, sock, rep, 8, deadline, &to)) {
        if (!is_cancelled(s))
            snprintf(err, err_cap,
                     to ? "经由代理服务器 %s:%d 连接目标 %s:%d 超时（代理未返回 SOCKS4 应答，可能是代理无法访问目标或目标网络不通）"
                        : "经由代理服务器 %s:%d 连接目标 %s:%d 时连接被代理关闭",
                     p->proxy_host, p->proxy_port, p->host, p->port);
        return false;
    }
    if (rep[0] != 0 && rep[0] != 4) {
        snprintf(err, err_cap, "代理服务器 %s:%d 返回了无效的 SOCKS4 应答 (版本 %d)", p->proxy_host,
                 p->proxy_port, rep[0]);
        return false;
    }
    if (rep[1] != 0x5A) {
        const char *why = rep[1] == 0x5B ? "连接请求被拒绝或失败"
                          : rep[1] == 0x5C ? "无法连接 identd"
                          : rep[1] == 0x5D ? "identd 用户不匹配"
                                           : "未知错误";
        snprintf(err, err_cap, "经由代理服务器 %s:%d 连接目标 %s:%d 失败: %s (0x%02X)", p->proxy_host,
                 p->proxy_port, p->host, p->port, why, rep[1]);
        return false;
    }
    return true;
}

static bool proxy_http_handshake(Session *s, SOCKET sock, const char *user, const char *pass, uint64_t deadline,
                                 char *err, size_t err_cap) {
    const Profile *p = &s->profile;
    char hostport[320];
    if (strchr(p->host, ':')) snprintf(hostport, sizeof hostport, "[%s]:%d", p->host, p->port);
    else snprintf(hostport, sizeof hostport, "%s:%d", p->host, p->port);
    char auth[768] = "";
    if (user[0] || pass[0]) {
        char creds[768];
        snprintf(creds, sizeof creds, "%s:%s", user, pass);
        char b64[1024];
        base64_encode_str(creds, b64, sizeof b64);
        SecureZeroMemory(creds, sizeof creds);
        snprintf(auth, sizeof auth, "Proxy-Authorization: Basic %s\r\n", b64);
        SecureZeroMemory(b64, sizeof b64);
    }
    char req[1536];
    int rn = snprintf(req, sizeof req,
                      "CONNECT %s HTTP/1.1\r\nHost: %s\r\nProxy-Connection: Keep-Alive\r\n%s\r\n", hostport, hostport,
                      auth);
    if (rn <= 0 || rn >= (int)sizeof req) {
        snprintf(err, err_cap, "HTTP 代理请求过长");
        return false;
    }
    bool to = false;
    if (!sock_send_all(s, sock, req, (size_t)rn, deadline, &to)) {
        if (!is_cancelled(s))
            snprintf(err, err_cap,
                     to ? "向代理服务器 %s:%d 发送 HTTP CONNECT 连接目标 %s:%d 的请求超时"
                        : "向代理服务器 %s:%d 发送 HTTP CONNECT 连接目标 %s:%d 的请求失败",
                     p->proxy_host, p->proxy_port, p->host, p->port);
        return false;
    }
    /* Read the response header one byte at a time so no tunnelled SSH banner
       bytes are consumed. */
    char hdr[2048];
    size_t hl = 0;
    while (hl + 1 < sizeof hdr) {
        char c;
        if (!sock_recv_exact(s, sock, &c, 1, deadline, &to)) {
            if (!is_cancelled(s))
                snprintf(err, err_cap,
                         to ? "经由代理服务器 %s:%d 通过 HTTP CONNECT 连接目标 %s:%d 超时（代理未返回响应，可能是代理无法访问目标或目标网络不通）"
                            : "经由代理服务器 %s:%d 通过 HTTP CONNECT 连接目标 %s:%d 时连接被代理关闭",
                         p->proxy_host, p->proxy_port, p->host, p->port);
            return false;
        }
        hdr[hl++] = c;
        if (hl >= 4 && memcmp(hdr + hl - 4, "\r\n\r\n", 4) == 0) break;
    }
    hdr[hl] = 0;
    if (hl < 12 || _strnicmp(hdr, "HTTP/", 5) != 0) {
        snprintf(err, err_cap, "代理服务器 %s:%d 返回了无效的 HTTP 响应", p->proxy_host, p->proxy_port);
        return false;
    }
    const char *sp = strchr(hdr, ' ');
    int status = sp ? atoi(sp + 1) : 0;
    if (status < 200 || status > 299) {
        char line[200];
        size_t ln = 0;
        while (ln + 1 < sizeof line && hdr[ln] && hdr[ln] != '\r' && hdr[ln] != '\n') {
            line[ln] = hdr[ln];
            ln++;
        }
        line[ln] = 0;
        if (status == 407) {
            snprintf(err, err_cap, "代理服务器 %s:%d 通过 HTTP CONNECT 连接目标 %s:%d 需要认证 (407)，请检查用户名和密码",
                     p->proxy_host, p->proxy_port, p->host, p->port);
        } else {
            snprintf(err, err_cap, "经由代理服务器 %s:%d 通过 HTTP CONNECT 连接目标 %s:%d 失败: %s", p->proxy_host,
                     p->proxy_port, p->host, p->port, line[0] ? line : "未知状态");
        }
        return false;
    }
    return true;
}

static bool proxy_handshake(Session *s, SOCKET sock, char *err, size_t err_cap) {
    const Profile *p = &s->profile;
    uint64_t deadline = now_ms() + 15000;
    char user[128] = "";
    char pass[512] = "";
    str_copy(user, sizeof user, p->proxy_user);
    if (p->remember_proxy_pass) profile_get_proxy_password(p, pass, sizeof pass);
    bool ok;
    switch (p->proxy_type) {
        case PLEX_PROXY_SOCKS4: ok = proxy_socks4_handshake(s, sock, user, false, deadline, err, err_cap); break;
        case PLEX_PROXY_SOCKS4A: ok = proxy_socks4_handshake(s, sock, user, true, deadline, err, err_cap); break;
        case PLEX_PROXY_HTTP: ok = proxy_http_handshake(s, sock, user, pass, deadline, err, err_cap); break;
        default: ok = proxy_socks5_handshake(s, sock, user, pass, deadline, err, err_cap); break;
    }
    SecureZeroMemory(pass, sizeof pass);
    return ok;
}

/* Open a non-blocking TCP connection to host:port. On success the socket is
   published for cancellation and left non-blocking. *last_err receives 0 on
   success/cancel, -1 when DNS resolution failed, or a Winsock error code. */
static SOCKET tcp_open_host(Session *s, const char *host, int port, int *last_err) {
    *last_err = 0;
    char portstr[16];
    snprintf(portstr, sizeof portstr, "%d", port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    struct addrinfo *res = NULL;
    int gai = getaddrinfo(host, portstr, &hints, &res);
    if (gai != 0 || !res) {
        *last_err = -1;
        return INVALID_SOCKET;
    }
    SOCKET result = INVALID_SOCKET;
    int last_err_local = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        if (is_cancelled(s)) break;
        SOCKET sock = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (sock == INVALID_SOCKET) {
            last_err_local = WSAGetLastError();
            continue;
        }
        publish_sock(s, sock);
        u_long nb = 1;
        ioctlsocket(sock, FIONBIO, &nb);
        int cr = connect(sock, ai->ai_addr, (int)ai->ai_addrlen);
        bool ok = false;
        if (cr == 0) {
            ok = true;
        } else if (WSAGetLastError() == WSAEWOULDBLOCK || WSAGetLastError() == WSAEINPROGRESS) {
            uint64_t deadline = now_ms() + 15000;
            while (!is_cancelled(s) && now_ms() < deadline) {
                fd_set wfds, efds;
                FD_ZERO(&wfds);
                FD_ZERO(&efds);
                FD_SET(sock, &wfds);
                FD_SET(sock, &efds);
                struct timeval tv = {0, 100 * 1000};
                int sr = select(0, NULL, &wfds, &efds, &tv);
                if (sr > 0) {
                    int soerr = 0;
                    int slen = sizeof soerr;
                    getsockopt(sock, SOL_SOCKET, SO_ERROR, (char *)&soerr, &slen);
                    if (soerr == 0 && FD_ISSET(sock, &wfds)) {
                        ok = true;
                    } else {
                        last_err_local = soerr;
                    }
                    break;
                }
            }
            if (!ok && !last_err_local && !is_cancelled(s)) last_err_local = WSAETIMEDOUT;
        } else {
            last_err_local = WSAGetLastError();
        }
        if (ok) {
            result = sock;
            break;
        }
        publish_sock(s, INVALID_SOCKET);
        closesocket(sock);
        if (is_cancelled(s)) break;
    }
    freeaddrinfo(res);
    if (result != INVALID_SOCKET) return result;
    if (is_cancelled(s)) *last_err = 0;
    else *last_err = last_err_local ? last_err_local : WSAETIMEDOUT;
    return INVALID_SOCKET;
}

static SOCKET tcp_connect(Session *s, char *err, size_t err_cap) {
    bool use_proxy = s->profile.proxy_enabled && s->profile.protocol != PLEX_PROTO_SERIAL;
    if (use_proxy &&
        (!s->profile.proxy_host[0] || s->profile.proxy_port < 1 || s->profile.proxy_port > 65535)) {
        snprintf(err, err_cap, "代理服务器配置无效：请填写代理主机和端口");
        return INVALID_SOCKET;
    }
    const char *chost = use_proxy ? s->profile.proxy_host : s->profile.host;
    int cport = use_proxy ? s->profile.proxy_port : s->profile.port;
    int last_err = 0;
    SOCKET sock = tcp_open_host(s, chost, cport, &last_err);
    if (sock == INVALID_SOCKET) {
        if (!is_cancelled(s)) {
            if (last_err == -1) {
                if (use_proxy) snprintf(err, err_cap, "无法解析代理服务器主机名 \"%s\"", chost);
                else snprintf(err, err_cap, "无法解析主机名 \"%s\"", chost);
            } else if (last_err == WSAETIMEDOUT) {
                if (use_proxy) snprintf(err, err_cap, "连接代理服务器 %s:%d 超时", chost, cport);
                else snprintf(err, err_cap, "连接 %s:%d 超时", chost, cport);
            } else if (last_err == WSAECONNREFUSED) {
                if (use_proxy) snprintf(err, err_cap, "代理服务器拒绝连接: %s:%d", chost, cport);
                else snprintf(err, err_cap, "连接被拒绝: %s:%d", chost, cport);
            } else {
                if (use_proxy)
                    snprintf(err, err_cap, "无法连接代理服务器 %s:%d (Winsock 错误 %d)", chost, cport, last_err);
                else snprintf(err, err_cap, "无法连接 %s:%d (Winsock 错误 %d)", chost, cport, last_err);
            }
        }
        return INVALID_SOCKET;
    }
    if (use_proxy) {
        char perr[512] = "";
        if (!proxy_handshake(s, sock, perr, sizeof perr)) {
            publish_sock(s, INVALID_SOCKET);
            closesocket(sock);
            if (!is_cancelled(s)) snprintf(err, err_cap, "%s", perr[0] ? perr : "代理连接失败");
            return INVALID_SOCKET;
        }
    }
    if (is_cancelled(s)) {
        publish_sock(s, INVALID_SOCKET);
        closesocket(sock);
        return INVALID_SOCKET;
    }
    u_long nb = 0;
    ioctlsocket(sock, FIONBIO, &nb);
    DWORD timeout = 20000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof timeout);
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof timeout);
    BOOL nodelay = TRUE;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof nodelay);
    return sock;
}

static void kbdint_callback(const char *name, int name_len, const char *instruction, int instruction_len,
                            int num_prompts, const LIBSSH2_USERAUTH_KBDINT_PROMPT *prompts,
                            LIBSSH2_USERAUTH_KBDINT_RESPONSE *responses, void **abstract) {
    Session *s = (Session *)(*abstract);
    char aux[256] = "";
    if (name && name_len > 0) {
        int n = name_len < (int)sizeof aux - 1 ? name_len : (int)sizeof aux - 1;
        memcpy(aux, name, (size_t)n);
        aux[n] = 0;
    }
    if (instruction && instruction_len > 0) {
        size_t cur = strlen(aux);
        int n = instruction_len < (int)sizeof aux - 1 - (int)cur ? instruction_len : (int)sizeof aux - 1 - (int)cur;
        if (n > 0) {
            if (cur) aux[cur++] = ' ';
            memcpy(aux + cur, instruction, (size_t)n);
            aux[cur + (size_t)n] = 0;
        }
        utf8_sanitize(aux);
    }
    for (int i = 0; i < num_prompts; i++) {
        char text[1024] = "";
        size_t l = prompts[i].length < sizeof text - 1 ? prompts[i].length : sizeof text - 1;
        memcpy(text, prompts[i].text, l);
        text[l] = 0;
        utf8_sanitize(text);
        char answer[512] = "";
        bool ok = false;
        bool echo = prompts[i].echo != 0;
        if (s && !is_cancelled(s)) {
            char title[128];
            snprintf(title, sizeof title, "SSH 键盘交互 - %s", s->profile.host);
            ok = prompt_request(s, PROMPT_KBDINT, title, text, aux, echo, answer, sizeof answer, NULL);
        }
        if (ok) {
            size_t al = strlen(answer);
            char *copy = xmalloc(al + 1);
            memcpy(copy, answer, al + 1);
            responses[i].text = copy;
            responses[i].length = (unsigned int)al;
            SecureZeroMemory(answer, sizeof answer);
        } else {
            char *copy = xmalloc(1);
            copy[0] = 0;
            responses[i].text = copy;
            responses[i].length = 0;
        }
    }
    (void)name_len;
    (void)instruction_len;
}

static char *read_all_file_w(const wchar_t *path, size_t *len_out) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(h);
        return NULL;
    }
    char *buf = xmalloc((size_t)sz.QuadPart + 1);
    DWORD rd = 0;
    if (!ReadFile(h, buf, (DWORD)sz.QuadPart, &rd, NULL)) rd = 0;
    CloseHandle(h);
    buf[rd] = 0;
    if (len_out) *len_out = rd;
    return buf;
}

static bool auth_publickey(Session *s, LIBSSH2_SESSION *ssh, char *err, size_t err_cap) {
    wchar_t *wpriv = utf8_to_wide(s->profile.key_path);
    size_t priv_len = 0;
    char *priv = read_all_file_w(wpriv, &priv_len);
    if (!priv || priv_len == 0) {
        snprintf(err, err_cap, "无法读取私钥文件: %s", s->profile.key_path);
        free(priv);
        free(wpriv);
        return false;
    }
    char pubpath_utf8[600];
    snprintf(pubpath_utf8, sizeof pubpath_utf8, "%s.pub", s->profile.key_path);
    wchar_t *wpub = utf8_to_wide(pubpath_utf8);
    size_t pub_len = 0;
    char *pub = NULL;
    if (GetFileAttributesW(wpub) != INVALID_FILE_ATTRIBUTES) {
        pub = read_all_file_w(wpub, &pub_len);
    }
    free(wpub);

    char pass[512] = "";
    bool have_stored = profile_get_passphrase(&s->profile, pass, sizeof pass);
    int rc = -1;
    for (int attempt = 0; attempt < 2; attempt++) {
        rc = libssh2_userauth_publickey_frommemory(ssh, s->profile.username, strlen(s->profile.username),
                                                   pub ? pub : NULL, pub_len, priv, priv_len, pass);
        if (rc == 0) break;
        if (is_cancelled(s)) break;
        if (attempt == 0 && !have_stored) {
            char title[128], text[512];
            snprintf(title, sizeof title, "输入私钥口令 - %s", s->profile.host);
            snprintf(text, sizeof text, "请输入私钥 \"%s\" 的口令（若私钥未加密，直接确定）：", s->profile.key_path);
            if (!prompt_request(s, PROMPT_PASSPHRASE, title, text, s->profile.key_path, false, pass, sizeof pass, NULL)) {
                break;
            }
        } else {
            break;
        }
    }
    SecureZeroMemory(pass, sizeof pass);
    SecureZeroMemory(priv, priv_len);
    free(priv);
    free(pub);
    free(wpriv);
    if (rc == 0) return true;
    if (is_cancelled(s)) return false;
    char *em = ssh_errmsg(ssh);
    snprintf(err, err_cap, "公钥认证失败: %s", em ? em : "未知错误");
    free(em);
    return false;
}

static bool do_authenticate(Session *s, LIBSSH2_SESSION *ssh, char *err, size_t err_cap) {
    if (libssh2_userauth_authenticated(ssh)) return true;
    char *methods_raw = libssh2_userauth_list(ssh, s->profile.username, (unsigned int)strlen(s->profile.username));
    char methods[256] = "";
    if (methods_raw) str_copy(methods, sizeof methods, methods_raw);
    if (!methods[0]) {
        if (libssh2_userauth_authenticated(ssh)) return true;
        snprintf(err, err_cap, "服务器未提供任何认证方式");
        return false;
    }
    const char *want = auth_method_key(s->profile.auth_method);
    if (s->profile.auth_method == PLEX_AUTH_KBDINT) want = "keyboard-interactive";
    if (!list_has_method(methods, want)) {
        snprintf(err, err_cap, "服务器不支持认证方式 \"%s\"，支持的认证方式: %s", want, methods);
        return false;
    }

    int rc = -1;
    if (s->profile.auth_method == PLEX_AUTH_PASSWORD) {
        char pw[512] = "";
        bool have = false;
        if (s->has_pw_override) {
            str_copy(pw, sizeof pw, s->pw_override);
            SecureZeroMemory(s->pw_override, sizeof s->pw_override);
            s->has_pw_override = false;
            have = true;
        }
        if (!have) have = profile_get_password(&s->profile, pw, sizeof pw);
        if (!have) {
            char title[128], text[512];
            snprintf(title, sizeof title, "SSH 密码认证 - %s", s->profile.host);
            snprintf(text, sizeof text, "请输入 %s@%s 的密码：", s->profile.username, s->profile.host);
            if (!prompt_request(s, PROMPT_PASSWORD, title, text, s->profile.username, false, pw, sizeof pw, NULL)) {
                snprintf(err, err_cap, "认证已取消");
                SecureZeroMemory(pw, sizeof pw);
                return false;
            }
        }
        if (!is_cancelled(s)) rc = libssh2_userauth_password(ssh, s->profile.username, pw);
        SecureZeroMemory(pw, sizeof pw);
    } else if (s->profile.auth_method == PLEX_AUTH_KBDINT) {
        *libssh2_session_abstract(ssh) = s;
        unsigned int ulen = (unsigned int)strlen(s->profile.username);
        rc = libssh2_userauth_keyboard_interactive_ex(ssh, s->profile.username, ulen, kbdint_callback);
    } else {
        if (!auth_publickey(s, ssh, err, err_cap)) return false;
        rc = 0;
    }

    if (rc == 0 && libssh2_userauth_authenticated(ssh)) return true;
    if (is_cancelled(s)) return false;
    if (s->profile.auth_method == PLEX_AUTH_PASSWORD) InterlockedExchange(&s->pw_auth_failed, 1);
    if (rc == 0) {
        char *em = ssh_errmsg(ssh);
        snprintf(err, err_cap, "认证失败: %s（服务器支持: %s）", em ? em : "未知错误", methods);
        free(em);
    } else {
        char *em = ssh_errmsg(ssh);
        snprintf(err, err_cap, "认证失败: %s（服务器支持: %s）", em ? em : "未知错误", methods);
        free(em);
    }
    return false;
}

static void ob_append(OutBuf *o, const char *data, size_t n) {
    if (!n) return;
    if (o->off > 0 && (o->off == o->len || o->len + n > o->cap)) {
        memmove(o->data, o->data + o->off, o->len - o->off);
        o->len -= o->off;
        o->off = 0;
    }
    if (o->len + n > o->cap) {
        size_t ncap = o->cap ? o->cap : 4096;
        while (ncap < o->len + n) ncap *= 2;
        o->data = xrealloc(o->data, ncap);
        o->cap = ncap;
    }
    memcpy(o->data + o->len, data, n);
    o->len += n;
}

static void ob_clear(OutBuf *o) {
    o->off = 0;
    o->len = 0;
}

static void ob_free(OutBuf *o) {
    free(o->data);
    o->data = NULL;
    o->off = 0;
    o->len = 0;
    o->cap = 0;
}

/* ---------------- X11 forwarding (X DISPLAY -> local X server) ---------------- */

static SOCKET x11_connect_local(const char *display, char *err, size_t err_cap) {
    X11Display xd;
    char derr[128] = "";
    if (!x11_parse_display(display && display[0] ? display : PLEX_X11_DISPLAY_DEFAULT, &xd, derr, sizeof derr)) {
        str_copy(err, err_cap, derr[0] ? derr : "X DISPLAY 格式无效");
        return INVALID_SOCKET;
    }
    char portstr[16];
    snprintf(portstr, sizeof portstr, "%d", xd.port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    struct addrinfo *res = NULL;
    /* Windows may resolve "localhost" to ::1 only (hosts file), while Xming
       listens on IPv4 127.0.0.1; prefer the IPv4 loopback for localhost. */
    const char *resolve_host = str_ieq(xd.host, "localhost") ? "127.0.0.1" : xd.host;
    if (getaddrinfo(resolve_host, portstr, &hints, &res) != 0 || !res) {
        snprintf(err, err_cap, "无法解析 X 服务器主机名 \"%s\"", xd.host);
        return INVALID_SOCKET;
    }
    SOCKET result = INVALID_SOCKET;
    uint64_t deadline = now_ms() + 600;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        SOCKET sock = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (sock == INVALID_SOCKET) continue;
        u_long nb = 1;
        ioctlsocket(sock, FIONBIO, &nb);
        int cr = connect(sock, ai->ai_addr, (int)ai->ai_addrlen);
        bool ok = cr == 0;
        if (!ok) {
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK || e == WSAEINPROGRESS) {
                while (now_ms() < deadline) {
                    fd_set wfds, efds;
                    FD_ZERO(&wfds);
                    FD_ZERO(&efds);
                    FD_SET(sock, &wfds);
                    FD_SET(sock, &efds);
                    struct timeval tv = {0, 50 * 1000};
                    int sr = select(0, NULL, &wfds, &efds, &tv);
                    if (sr > 0) {
                        int soerr = 0;
                        int slen = sizeof soerr;
                        getsockopt(sock, SOL_SOCKET, SO_ERROR, (char *)&soerr, &slen);
                        if (soerr == 0 && FD_ISSET(sock, &wfds)) ok = true;
                        break;
                    }
                }
            }
        }
        if (ok) {
            BOOL nodelay = TRUE;
            setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof nodelay);
            result = sock;
            break;
        }
        closesocket(sock);
    }
    freeaddrinfo(res);
    if (result == INVALID_SOCKET) {
        snprintf(err, err_cap, "无法连接本地 X 服务器 %s:%d", xd.host, xd.port);
    }
    return result;
}

static void x11_close_channel_locked(SshShared *sh, X11Relay *r) {
    if (!r || !r->channel) return;
    if (sh && sh->ssh) {
        /* Serialized by sh->cs: briefly use blocking mode with a short timeout
           so EOF/close packets get a chance to be sent before freeing. */
        libssh2_session_set_timeout(sh->ssh, 500);
        libssh2_session_set_blocking(sh->ssh, 1);
        DWORD short_to = 500;
        if (sh->sock != INVALID_SOCKET) {
            setsockopt(sh->sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&short_to, sizeof short_to);
            setsockopt(sh->sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&short_to, sizeof short_to);
        }
        if (!r->eof_sent) {
            if (libssh2_channel_send_eof(r->channel) == 0) r->eof_sent = true;
        }
        libssh2_channel_close(r->channel);
        libssh2_channel_free(r->channel);
        r->channel = NULL;
        if (!InterlockedCompareExchange(&sh->dead, 0, 0)) {
            DWORD normal_to = 20000;
            if (sh->sock != INVALID_SOCKET) {
                setsockopt(sh->sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&normal_to, sizeof normal_to);
                setsockopt(sh->sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&normal_to, sizeof normal_to);
            }
            libssh2_session_set_timeout(sh->ssh, 0);
            libssh2_session_set_blocking(sh->ssh, 0);
        }
    } else {
        libssh2_channel_free(r->channel);
        r->channel = NULL;
    }
}

static void shared_retire_event_locked(SshShared *sh, WSAEVENT ev) {
    if (!sh || ev == WSA_INVALID_EVENT) return;
    WSAResetEvent(ev);
    if (sh->retired_count == sh->retired_cap) {
        size_t ncap = sh->retired_cap ? sh->retired_cap * 2 : 16;
        sh->retired_events = xrealloc(sh->retired_events, ncap * sizeof *sh->retired_events);
        sh->retired_cap = ncap;
    }
    sh->retired_events[sh->retired_count++] = ev;
}

static void x11_relay_destroy_locked(SshShared *sh, X11Relay *r) {
    if (!r) return;
    if (r->sock != INVALID_SOCKET && r->ev != WSA_INVALID_EVENT) {
        WSAEventSelect(r->sock, NULL, 0);
    }
    if (r->channel) x11_close_channel_locked(sh, r);
    if (r->ev != WSA_INVALID_EVENT) {
        shared_retire_event_locked(sh, r->ev);
        r->ev = WSA_INVALID_EVENT;
    }
    if (r->sock != INVALID_SOCKET) {
        closesocket(r->sock);
        r->sock = INVALID_SOCKET;
    }
    ob_free(&r->to_remote);
    ob_free(&r->to_local);
    InterlockedDecrement(&sh->x11_count);
    free(r);
}

static void shared_free_retired_events_locked(SshShared *sh) {
    if (!sh) return;
    for (size_t i = 0; i < sh->retired_count; i++) {
        if (sh->retired_events[i] != WSA_INVALID_EVENT) WSACloseEvent(sh->retired_events[i]);
    }
    free(sh->retired_events);
    sh->retired_events = NULL;
    sh->retired_count = 0;
    sh->retired_cap = 0;
}

static void x11_free_all_locked(SshShared *sh) {
    if (!sh) return;
    while (sh->x11_relays) {
        X11Relay *r = sh->x11_relays;
        sh->x11_relays = r->next;
        r->next = NULL;
        x11_relay_destroy_locked(sh, r);
    }
    InterlockedExchange(&sh->x11_count, 0);
}

static void x11_flush_to_remote_locked(X11Relay *r) {
    while (!r->dead && r->to_remote.off < r->to_remote.len) {
        ssize_t wn = libssh2_channel_write(r->channel, r->to_remote.data + r->to_remote.off,
                                           r->to_remote.len - r->to_remote.off);
        if (wn > 0) {
            r->to_remote.off += (size_t)wn;
        } else if (wn == LIBSSH2_ERROR_EAGAIN || wn == 0) {
            break;
        } else {
            r->dead = true;
        }
    }
    if (r->to_remote.off >= r->to_remote.len) ob_clear(&r->to_remote);
}

static void x11_pump_shared(SshShared *sh) {
    if (!sh) return;
    if (!InterlockedCompareExchange(&sh->x11_count, 0, 0)) return;
    char buf[16384];
    EnterCriticalSection(&sh->cs);
    if (!sh->ssh || InterlockedCompareExchange(&sh->dead, 0, 0)) {
        LeaveCriticalSection(&sh->cs);
        return;
    }
    X11Relay **pp = &sh->x11_relays;
    while (*pp) {
        X11Relay *r = *pp;
        if (!r->channel) {
            *pp = r->next;
            x11_relay_destroy_locked(sh, r);
            continue;
        }
        /* 1. Flush local -> remote pending bytes. */
        x11_flush_to_remote_locked(r);

        /* 2. Read local X server data and send it to the remote channel. */
        if (!r->dead && r->sock != INVALID_SOCKET && r->to_remote.len - r->to_remote.off < 65536) {
            for (int k = 0; k < 4; k++) {
                int n = recv(r->sock, buf, sizeof buf, 0);
                if (n > 0) {
                    ob_append(&r->to_remote, buf, (size_t)n);
                    if (r->to_remote.len - r->to_remote.off >= 65536) break;
                } else if (n == 0) {
                    r->local_eof = true;
                    break;
                } else {
                    int e = WSAGetLastError();
                    if (e == WSAEWOULDBLOCK) break;
                    if (e == WSAEINTR) continue;
                    r->dead = true;
                    break;
                }
            }
            x11_flush_to_remote_locked(r);
        }

        /* 3. Read remote channel data and queue it for the local X server. */
        if (!r->dead && !r->remote_eof && r->to_local.len - r->to_local.off < 65536) {
            for (int k = 0; k < 4; k++) {
                ssize_t n = libssh2_channel_read(r->channel, buf, sizeof buf);
                if (n > 0) {
                    ob_append(&r->to_local, buf, (size_t)n);
                    if (r->to_local.len - r->to_local.off >= 65536) break;
                } else if (n == 0) {
                    r->remote_eof = true;
                    break;
                } else if (n == LIBSSH2_ERROR_EAGAIN) {
                    break;
                } else {
                    r->dead = true;
                    break;
                }
            }
        }

        /* 4. Flush remote -> local pending bytes. */
        while (!r->dead && r->sock != INVALID_SOCKET && r->to_local.off < r->to_local.len) {
            int wn = send(r->sock, r->to_local.data + r->to_local.off, (int)(r->to_local.len - r->to_local.off), 0);
            if (wn > 0) {
                r->to_local.off += (size_t)wn;
            } else {
                int e = WSAGetLastError();
                if (e == WSAEWOULDBLOCK) break;
                if (e == WSAEINTR) continue;
                r->dead = true;
                break;
            }
        }
        if (r->to_local.off >= r->to_local.len) ob_clear(&r->to_local);

        /* 5. Propagate EOF / finish the channel once both dirs drained. */
        if (!r->dead) {
            if (r->local_eof && !r->eof_sent && r->to_remote.off >= r->to_remote.len) {
                int er = libssh2_channel_send_eof(r->channel);
                if (er == 0 || er == LIBSSH2_ERROR_EAGAIN) {
                    if (er == 0) r->eof_sent = true;
                } else {
                    r->dead = true;
                }
            }
            if (r->remote_eof && r->to_local.off >= r->to_local.len) r->dead = true;
        }

        if (r->dead) {
            *pp = r->next;
            r->next = NULL;
            x11_relay_destroy_locked(sh, r);
            /* A blocking close may have processed another x11 channel open;
               the new node was inserted at sh->x11_relays. Restart scanning
               from the current link when it is the head. */
            if (pp == &sh->x11_relays) pp = &sh->x11_relays;
        } else {
            pp = &r->next;
        }
    }
    LeaveCriticalSection(&sh->cs);
}

static void x11_open_callback(LIBSSH2_SESSION *session, LIBSSH2_CHANNEL *channel, const char *shost, int sport,
                              void **abstract) {
    (void)session;
    (void)shost;
    (void)sport;
    SshShared *sh = (abstract && *abstract) ? (SshShared *)*abstract : NULL;
    if (!channel) return;
    if (!sh) {
        /* Early open before the shared connection was published: reject. */
        libssh2_channel_free(channel);
        return;
    }
    /* Invoked inside a libssh2 call while sh->cs is held. */
    libssh2_channel_set_blocking(channel, 0);
    char err[128] = "";
    SOCKET sock = x11_connect_local(sh->x11_display, err, sizeof err);
    X11Relay *r = xcalloc(1, sizeof *r);
    r->channel = channel;
    r->sock = sock;
    r->ev = WSA_INVALID_EVENT;
    if (sock != INVALID_SOCKET) {
        r->ev = WSACreateEvent();
        if (r->ev == WSA_INVALID_EVENT ||
            WSAEventSelect(sock, r->ev, FD_READ | FD_WRITE | FD_CLOSE) != 0) {
            if (r->ev != WSA_INVALID_EVENT) {
                WSACloseEvent(r->ev);
                r->ev = WSA_INVALID_EVENT;
            }
        }
    }
    r->dead = sock == INVALID_SOCKET;
    r->next = sh->x11_relays;
    sh->x11_relays = r;
    InterlockedIncrement(&sh->x11_count);
}

/* Collect socket event handles under sh->cs for the worker wait. Event handles
   stay valid until shared_release even after their relay is closed. */
static DWORD shared_collect_wait_handles_locked(SshShared *sh, HANDLE *out, DWORD cap, bool *truncated) {
    DWORD n = 0;
    if (sh->sock_event != WSA_INVALID_EVENT && n < cap) out[n++] = (HANDLE)sh->sock_event;
    for (X11Relay *r = sh->x11_relays; r; r = r->next) {
        if (r->ev == WSA_INVALID_EVENT) continue;
        if (n < cap) out[n++] = (HANDLE)r->ev;
        else {
            *truncated = true;
            break;
        }
    }
    if (!*truncated) {
        for (FwdRuleAct *rule = sh->fwd_rules; rule; rule = rule->next) {
            if (rule->listen_ev == WSA_INVALID_EVENT) continue;
            if (n < cap) out[n++] = (HANDLE)rule->listen_ev;
            else {
                *truncated = true;
                break;
            }
        }
    }
    if (!*truncated) {
        for (FwdConn *c = sh->fwd_conns; c; c = c->next) {
            if (c->ev == WSA_INVALID_EVENT) continue;
            if (n < cap) out[n++] = (HANDLE)c->ev;
            else {
                *truncated = true;
                break;
            }
        }
    }
    return n;
}

static void shared_clear_net_events(SshShared *sh) {
    if (!sh) return;
    EnterCriticalSection(&sh->cs);
    if (sh->sock_event != WSA_INVALID_EVENT && sh->sock != INVALID_SOCKET) {
        WSANETWORKEVENTS ne;
        WSAEnumNetworkEvents(sh->sock, sh->sock_event, &ne);
    }
    for (X11Relay *r = sh->x11_relays; r; r = r->next) {
        if (r->sock != INVALID_SOCKET && r->ev != WSA_INVALID_EVENT) {
            WSANETWORKEVENTS ne;
            WSAEnumNetworkEvents(r->sock, r->ev, &ne);
        }
    }
    for (FwdRuleAct *rule = sh->fwd_rules; rule; rule = rule->next) {
        if (rule->listen_sock != INVALID_SOCKET && rule->listen_ev != WSA_INVALID_EVENT) {
            WSANETWORKEVENTS ne;
            WSAEnumNetworkEvents(rule->listen_sock, rule->listen_ev, &ne);
        }
    }
    for (FwdConn *c = sh->fwd_conns; c; c = c->next) {
        if (c->sock != INVALID_SOCKET && c->ev != WSA_INVALID_EVENT) {
            WSANETWORKEVENTS ne;
            WSAEnumNetworkEvents(c->sock, c->ev, &ne);
        }
    }
    LeaveCriticalSection(&sh->cs);
}

/* ---------------- TCP/IP forwarding (Local / Remote / Dynamic SOCKS4/5) ---------------- */

#define FWD_MAX_CONNS 128

static bool fwd_rule_valid(const ForwardRule *r) {
    if (!r) return false;
    if (r->type != PLEX_FWD_LOCAL && r->type != PLEX_FWD_REMOTE && r->type != PLEX_FWD_DYNAMIC) return false;
    if (r->port < 1 || r->port > 65535) return false;
    if (r->type != PLEX_FWD_DYNAMIC) {
        if (!r->host[0]) return false;
        if (r->target_port < 1 || r->target_port > 65535) return false;
    }
    return true;
}

static const char *fwd_local_bind_host(const ForwardRule *r) {
    if (r->local_only) return "127.0.0.1";
    if (!r->source[0] || str_ieq(r->source, "localhost")) return "127.0.0.1";
    if (str_ieq(r->source, "*") || str_ieq(r->source, "any")) return "0.0.0.0";
    return r->source;
}

static const char *fwd_remote_bind_host(const ForwardRule *r) {
    if (r->local_only) return "127.0.0.1";
    if (!r->source[0] || str_ieq(r->source, "localhost")) return "localhost";
    if (str_ieq(r->source, "*") || str_ieq(r->source, "any")) return "*";
    return r->source;
}

static SOCKET fwd_listen_local(const ForwardRule *rule, char *err, size_t err_cap) {
    const char *host = fwd_local_bind_host(rule);
    char portstr[16];
    snprintf(portstr, sizeof portstr, "%d", rule->port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_PASSIVE;
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, portstr, &hints, &res) != 0 || !res) {
        snprintf(err, err_cap, "无法解析侦听地址 \"%s\"", host);
        return INVALID_SOCKET;
    }
    SOCKET result = INVALID_SOCKET;
    int last = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        SOCKET s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET) {
            last = WSAGetLastError();
            continue;
        }
        if (bind(s, ai->ai_addr, (int)ai->ai_addrlen) == 0 && listen(s, SOMAXCONN) == 0) {
            result = s;
            break;
        }
        last = WSAGetLastError();
        closesocket(s);
    }
    freeaddrinfo(res);
    if (result == INVALID_SOCKET) {
        if (last == WSAEADDRINUSE) snprintf(err, err_cap, "端口 %d 已被占用", rule->port);
        else if (last == WSAEACCES) snprintf(err, err_cap, "没有权限侦听端口 %d", rule->port);
        else snprintf(err, err_cap, "无法侦听 %s:%d (Winsock 错误 %d)", host, rule->port, last);
    }
    return result;
}

static void fwd_close_channel_locked(SshShared *sh, LIBSSH2_CHANNEL *channel) {
    if (!channel) return;
    if (sh && sh->ssh) {
        libssh2_session_set_timeout(sh->ssh, 500);
        libssh2_session_set_blocking(sh->ssh, 1);
        DWORD short_to = 500;
        if (sh->sock != INVALID_SOCKET) {
            setsockopt(sh->sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&short_to, sizeof short_to);
            setsockopt(sh->sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&short_to, sizeof short_to);
        }
        libssh2_channel_send_eof(channel);
        libssh2_channel_close(channel);
        libssh2_channel_free(channel);
        if (!InterlockedCompareExchange(&sh->dead, 0, 0)) {
            DWORD normal_to = 20000;
            if (sh->sock != INVALID_SOCKET) {
                setsockopt(sh->sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&normal_to, sizeof normal_to);
                setsockopt(sh->sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&normal_to, sizeof normal_to);
            }
            libssh2_session_set_timeout(sh->ssh, 0);
            libssh2_session_set_blocking(sh->ssh, 0);
        }
    } else {
        libssh2_channel_free(channel);
    }
}

static void fwd_conn_destroy_locked(SshShared *sh, FwdConn *c) {
    if (!c) return;
    if (c->sock != INVALID_SOCKET && c->ev != WSA_INVALID_EVENT) {
        WSAEventSelect(c->sock, NULL, 0);
    }
    if (c->channel) fwd_close_channel_locked(sh, c->channel);
    if (c->ev != WSA_INVALID_EVENT) {
        shared_retire_event_locked(sh, c->ev);
        c->ev = WSA_INVALID_EVENT;
    }
    if (c->sock != INVALID_SOCKET) {
        closesocket(c->sock);
        c->sock = INVALID_SOCKET;
    }
    ob_free(&c->to_remote);
    ob_free(&c->to_local);
    if (sh && sh->fwd_conn_count > 0) sh->fwd_conn_count--;
    free(c);
}

static void fwd_free_all_locked(SshShared *sh) {
    if (!sh) return;
    while (sh->fwd_conns) {
        FwdConn *c = sh->fwd_conns;
        sh->fwd_conns = c->next;
        c->next = NULL;
        fwd_conn_destroy_locked(sh, c);
    }
    while (sh->fwd_rules) {
        FwdRuleAct *r = sh->fwd_rules;
        sh->fwd_rules = r->next;
        if (r->listen_sock != INVALID_SOCKET && r->listen_ev != WSA_INVALID_EVENT) {
            WSAEventSelect(r->listen_sock, NULL, 0);
        }
        if (r->listen_sock != INVALID_SOCKET) closesocket(r->listen_sock);
        if (r->listen_ev != WSA_INVALID_EVENT) {
            shared_retire_event_locked(sh, r->listen_ev);
            r->listen_ev = WSA_INVALID_EVENT;
        }
        if (r->remote_listener && sh->ssh && !InterlockedCompareExchange(&sh->dead, 0, 0)) {
            (void)libssh2_channel_forward_cancel(r->remote_listener);
            r->remote_listener = NULL;
        }
        free(r);
    }
    sh->fwd_conn_count = 0;
}

static FwdConn *fwd_conn_new_locked(SshShared *sh, FwdRuleAct *rule, SOCKET sock, LIBSSH2_CHANNEL *channel,
                                    int state) {
    FwdConn *c = xcalloc(1, sizeof *c);
    c->rule = rule;
    c->state = state;
    c->sock = sock;
    c->ev = WSA_INVALID_EVENT;
    c->channel = channel;
    c->socks_ver = 0;
    c->deadline = now_ms() + 10000;
    if (sock != INVALID_SOCKET) {
        u_long nb = 1;
        ioctlsocket(sock, FIONBIO, &nb);
        c->ev = WSACreateEvent();
        if (c->ev == WSA_INVALID_EVENT || WSAEventSelect(sock, c->ev, FD_READ | FD_WRITE | FD_CLOSE) != 0) {
            if (c->ev != WSA_INVALID_EVENT) {
                WSACloseEvent(c->ev);
                c->ev = WSA_INVALID_EVENT;
            }
        }
    }
    c->next = sh->fwd_conns;
    sh->fwd_conns = c;
    sh->fwd_conn_count++;
    return c;
}

/* Queue a SOCKS success/failure reply for the current client. */
static void fwd_queue_socks_reply(FwdConn *c, bool ok, unsigned char v5err) {
    if (c->socks_ver == 5) {
        unsigned char rep[10] = {5, ok ? 0 : (unsigned char)(v5err ? v5err : 5), 0, 1, 0, 0, 0, 0, 0, 0};
        ob_append(&c->to_local, (const char *)rep, sizeof rep);
    } else if (c->socks_ver == 4) {
        unsigned char rep[8] = {0, ok ? 0x5a : 0x5b, 0, 0, 0, 0, 0, 0};
        ob_append(&c->to_local, (const char *)rep, sizeof rep);
    }
}

static void fwd_socks_fail(FwdConn *c, unsigned char v5err) {
    fwd_queue_socks_reply(c, false, v5err);
    c->state = FC_CLOSING;
    c->deadline = now_ms() + 5000;
}

/* Parse buffered SOCKS4/4a/5 handshake bytes.
   Returns 0 = need more data, 1 = target ready, -1 = failed (reply queued). */
static int fwd_socks_parse(FwdConn *c) {
    for (;;) {
        if (c->socks_len == 0) return 0;
        unsigned char ver = (unsigned char)c->socks_buf[0];
        if (ver != 4 && ver != 5) {
            c->state = FC_CLOSING;
            c->deadline = now_ms() + 5000;
            return -1;
        }
        c->socks_ver = ver;
        if (ver == 5) {
            if (c->socks_step == 0) {
                if (c->socks_len < 2) return 0;
                size_t nm = (size_t)(unsigned char)c->socks_buf[1];
                if (c->socks_len < 2 + nm) return 0;
                bool noauth = false;
                for (size_t i = 0; i < nm; i++) {
                    if ((unsigned char)c->socks_buf[2 + i] == 0) noauth = true;
                }
                if (!noauth) {
                    unsigned char rep[2] = {5, 0xFF};
                    ob_append(&c->to_local, (const char *)rep, sizeof rep);
                    c->state = FC_CLOSING;
                    c->deadline = now_ms() + 5000;
                    return -1;
                }
                unsigned char rep[2] = {5, 0};
                ob_append(&c->to_local, (const char *)rep, sizeof rep);
                size_t used = 2 + nm;
                memmove(c->socks_buf, c->socks_buf + used, c->socks_len - used);
                c->socks_len -= used;
                c->socks_step = 1;
                continue;
            }
            if (c->socks_len < 4) return 0;
            if ((unsigned char)c->socks_buf[0] != 5) {
                fwd_socks_fail(c, 5);
                return -1;
            }
            if ((unsigned char)c->socks_buf[1] != 1) {
                fwd_socks_fail(c, 7);
                return -1;
            }
            int atyp = (unsigned char)c->socks_buf[3];
            char host[256] = "";
            int port = 0;
            size_t used = 0;
            if (atyp == 1) {
                if (c->socks_len < 10) return 0;
                snprintf(host, sizeof host, "%u.%u.%u.%u", (unsigned char)c->socks_buf[4],
                         (unsigned char)c->socks_buf[5], (unsigned char)c->socks_buf[6],
                         (unsigned char)c->socks_buf[7]);
                port = ((unsigned char)c->socks_buf[8] << 8) | (unsigned char)c->socks_buf[9];
                used = 10;
            } else if (atyp == 4) {
                if (c->socks_len < 22) return 0;
                struct sockaddr_in6 sa6;
                memset(&sa6, 0, sizeof sa6);
                sa6.sin6_family = AF_INET6;
                memcpy(&sa6.sin6_addr, c->socks_buf + 4, 16);
                if (getnameinfo((struct sockaddr *)&sa6, sizeof sa6, host, sizeof host, NULL, 0,
                                NI_NUMERICHOST) != 0) {
                    fwd_socks_fail(c, 8);
                    return -1;
                }
                port = ((unsigned char)c->socks_buf[20] << 8) | (unsigned char)c->socks_buf[21];
                used = 22;
            } else if (atyp == 3) {
                if (c->socks_len < 5) return 0;
                size_t dl = (size_t)(unsigned char)c->socks_buf[4];
                if (dl == 0 || dl >= sizeof host) {
                    fwd_socks_fail(c, 8);
                    return -1;
                }
                if (c->socks_len < 5 + dl + 2) return 0;
                memcpy(host, c->socks_buf + 5, dl);
                host[dl] = 0;
                port = ((unsigned char)c->socks_buf[5 + dl] << 8) | (unsigned char)c->socks_buf[6 + dl];
                used = 5 + dl + 2;
            } else {
                fwd_socks_fail(c, 8);
                return -1;
            }
            if (port <= 0 || !host[0]) {
                fwd_socks_fail(c, 5);
                return -1;
            }
            str_copy(c->target_host, sizeof c->target_host, host);
            c->target_port = port;
            if (c->socks_len > used) ob_append(&c->to_remote, c->socks_buf + used, c->socks_len - used);
            c->socks_len = 0;
            c->state = FC_NEED_OPEN;
            c->deadline = now_ms() + 10000;
            return 1;
        } else {
            if (c->socks_len < 8) return 0;
            if ((unsigned char)c->socks_buf[0] != 4) {
                fwd_socks_fail(c, 5);
                return -1;
            }
            if ((unsigned char)c->socks_buf[1] != 1) {
                fwd_socks_fail(c, 5);
                return -1;
            }
            int port = ((unsigned char)c->socks_buf[2] << 8) | (unsigned char)c->socks_buf[3];
            size_t pos = 8;
            while (pos < c->socks_len && c->socks_buf[pos] != 0) pos++;
            if (pos >= c->socks_len) {
                if (c->socks_len >= sizeof c->socks_buf) {
                    fwd_socks_fail(c, 5);
                    return -1;
                }
                return 0;
            }
            size_t used = pos + 1;
            char host[256] = "";
            bool is4a = (unsigned char)c->socks_buf[4] == 0 && (unsigned char)c->socks_buf[5] == 0 &&
                         (unsigned char)c->socks_buf[6] == 0 && (unsigned char)c->socks_buf[7] != 0;
            if (is4a) {
                size_t dstart = used, dend = dstart;
                while (dend < c->socks_len && c->socks_buf[dend] != 0) dend++;
                if (dend >= c->socks_len) {
                    if (c->socks_len >= sizeof c->socks_buf) {
                        fwd_socks_fail(c, 5);
                        return -1;
                    }
                    return 0;
                }
                size_t dl = dend - dstart;
                if (dl == 0 || dl >= sizeof host) {
                    fwd_socks_fail(c, 5);
                    return -1;
                }
                memcpy(host, c->socks_buf + dstart, dl);
                host[dl] = 0;
                used = dend + 1;
            } else {
                snprintf(host, sizeof host, "%u.%u.%u.%u", (unsigned char)c->socks_buf[4],
                         (unsigned char)c->socks_buf[5], (unsigned char)c->socks_buf[6],
                         (unsigned char)c->socks_buf[7]);
            }
            if (port <= 0 || !host[0]) {
                fwd_socks_fail(c, 5);
                return -1;
            }
            str_copy(c->target_host, sizeof c->target_host, host);
            c->target_port = port;
            if (c->socks_len > used) ob_append(&c->to_remote, c->socks_buf + used, c->socks_len - used);
            c->socks_len = 0;
            c->state = FC_NEED_OPEN;
            c->deadline = now_ms() + 10000;
            return 1;
        }
    }
}

static void fwd_pump_socks_locked(FwdConn *c) {
    if (!c || c->dead || c->sock == INVALID_SOCKET) return;
    for (;;) {
        if (c->socks_len >= sizeof c->socks_buf) {
            fwd_socks_fail(c, 5);
            return;
        }
        int n = recv(c->sock, c->socks_buf + c->socks_len, (int)(sizeof c->socks_buf - c->socks_len), 0);
        if (n > 0) {
            c->socks_len += (size_t)n;
        } else if (n == 0) {
            c->dead = true;
            return;
        } else {
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK) break;
            if (e == WSAEINTR) continue;
            c->dead = true;
            return;
        }
    }
    if (now_ms() > c->deadline) {
        fwd_socks_fail(c, 5);
        return;
    }
    fwd_socks_parse(c);
}

/* Read local socket data into to_remote (bound the backlog to 64 KiB). */
static void fwd_pump_sock_read_locked(FwdConn *c) {
    if (!c || c->dead || c->sock_eof || c->sock == INVALID_SOCKET) return;
    if (!c->channel && c->state != FC_NEED_OPEN && c->state != FC_OPENING) return;
    if (c->state == FC_SOCKS || c->state == FC_LOCAL_CONNECT || c->state == FC_CLOSING) return;
    char buf[16384];
    for (int k = 0; k < 4; k++) {
        if (c->to_remote.len - c->to_remote.off >= 65536) break;
        int n = recv(c->sock, buf, sizeof buf, 0);
        if (n > 0) {
            ob_append(&c->to_remote, buf, (size_t)n);
            if (c->to_remote.len - c->to_remote.off >= 65536) break;
        } else if (n == 0) {
            c->sock_eof = true;
            break;
        } else {
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK) break;
            if (e == WSAEINTR) continue;
            c->dead = true;
            break;
        }
    }
}

static void fwd_flush_to_remote_locked(FwdConn *c) {
    if (!c || !c->channel) return;
    while (!c->dead && c->to_remote.off < c->to_remote.len) {
        ssize_t wn = libssh2_channel_write(c->channel, c->to_remote.data + c->to_remote.off,
                                           c->to_remote.len - c->to_remote.off);
        if (wn > 0) {
            c->to_remote.off += (size_t)wn;
        } else if (wn == LIBSSH2_ERROR_EAGAIN || wn == 0) {
            break;
        } else {
            c->dead = true;
        }
    }
    if (c->to_remote.off >= c->to_remote.len) ob_clear(&c->to_remote);
}

static void fwd_pump_channel_read_locked(FwdConn *c) {
    if (!c || c->dead || c->chan_eof || !c->channel) return;
    if (c->to_local.len - c->to_local.off >= 65536) return;
    char buf[16384];
    for (int k = 0; k < 4; k++) {
        if (c->to_local.len - c->to_local.off >= 65536) break;
        ssize_t n = libssh2_channel_read(c->channel, buf, sizeof buf);
        if (n > 0) {
            ob_append(&c->to_local, buf, (size_t)n);
        } else if (n == 0) {
            c->chan_eof = true;
            break;
        } else if (n == LIBSSH2_ERROR_EAGAIN) {
            break;
        } else {
            c->dead = true;
            break;
        }
    }
}

static void fwd_flush_to_local_locked(FwdConn *c) {
    if (!c || c->sock == INVALID_SOCKET) return;
    while (c->to_local.off < c->to_local.len) {
        int wn = send(c->sock, c->to_local.data + c->to_local.off,
                      (int)(c->to_local.len - c->to_local.off), 0);
        if (wn > 0) {
            c->to_local.off += (size_t)wn;
        } else {
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK) break;
            if (e == WSAEINTR) continue;
            c->dead = true;
            break;
        }
    }
    if (c->to_local.off >= c->to_local.len) ob_clear(&c->to_local);
}

static void fwd_fail_open_locked(FwdConn *c) {
    if (c->rule && c->rule->type == PLEX_FWD_DYNAMIC) {
        fwd_socks_fail(c, 5);
    } else {
        c->dead = true;
    }
}

/* Non-blocking connect to a local target (remote forwarding). Returns 0 on
   immediate success, 1 when connecting, -1 on immediate failure. */
static int fwd_start_local_connect(const char *host, int port, SOCKET *out) {
    *out = INVALID_SOCKET;
    const char *resolve = (str_ieq(host, "localhost")) ? "127.0.0.1" : host;
    char portstr[16];
    snprintf(portstr, sizeof portstr, "%d", port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    struct addrinfo *res = NULL;
    if (getaddrinfo(resolve, portstr, &hints, &res) != 0 || !res) return -1;
    int rc = -1;
    SOCKET pending = INVALID_SOCKET;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        SOCKET s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
        int cr = connect(s, ai->ai_addr, (int)ai->ai_addrlen);
        if (cr == 0) {
            *out = s;
            rc = 0;
            break;
        }
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEINVAL) {
            pending = s;
            rc = 1;
            break;
        }
        closesocket(s);
    }
    freeaddrinfo(res);
    if (rc == 1 && pending != INVALID_SOCKET) *out = pending;
    return rc;
}

/* Bind listeners for the profile's rules on the shared connection. Duplicate
   rules (for example when a duplicated SSH channel shares the transport) are
   skipped. bind failures produce a SEV_NOTICE event. */
static void fwd_apply_profile_rules(Session *s, SshShared *sh) {
    if (!s || !sh || s->profile.fwd_count <= 0) return;
    char notices[8][512];
    int nnotice = 0;
    EnterCriticalSection(&sh->cs);
    if (!sh->ssh || InterlockedCompareExchange(&sh->dead, 0, 0)) {
        LeaveCriticalSection(&sh->cs);
        return;
    }
    int count = s->profile.fwd_count;
    if (count > PLEX_MAX_FWD_RULES) count = PLEX_MAX_FWD_RULES;
    for (int i = 0; i < count; i++) {
        const ForwardRule *r = &s->profile.fwd_rules[i];
        if (!fwd_rule_valid(r)) {
            if (nnotice < 8) {
                snprintf(notices[nnotice++], 512, "端口转发规则无效，已跳过: %s（类型/端口/目标主机配置不完整）",
                         r->description[0] ? r->description : "未命名规则");
            }
            continue;
        }
        bool dup = false;
        for (FwdRuleAct *a = sh->fwd_rules; a; a = a->next) {
            if (a->type != r->type || a->port != r->port || a->local_only != r->local_only) continue;
            if (!str_ieq(a->source, r->source)) continue;
            if (r->type != PLEX_FWD_DYNAMIC &&
                (!str_ieq(a->host, r->host) || a->target_port != r->target_port))
                continue;
            dup = true;
            break;
        }
        if (dup) continue;
        FwdRuleAct *a = xcalloc(1, sizeof *a);
        a->type = r->type;
        str_copy(a->source, sizeof a->source, r->source);
        a->port = r->port;
        a->local_only = r->local_only;
        str_copy(a->host, sizeof a->host, r->host);
        a->target_port = r->target_port;
        str_copy(a->description, sizeof a->description, r->description);
        a->listen_sock = INVALID_SOCKET;
        a->listen_ev = WSA_INVALID_EVENT;
        a->remote_listener = NULL;
        if (r->type == PLEX_FWD_LOCAL || r->type == PLEX_FWD_DYNAMIC) {
            char err[256] = "";
            a->listen_sock = fwd_listen_local(r, err, sizeof err);
            if (a->listen_sock != INVALID_SOCKET) {
                u_long nb = 1;
                ioctlsocket(a->listen_sock, FIONBIO, &nb);
                a->listen_ev = WSACreateEvent();
                if (a->listen_ev == WSA_INVALID_EVENT ||
                    WSAEventSelect(a->listen_sock, a->listen_ev, FD_ACCEPT | FD_CLOSE) != 0) {
                    if (a->listen_ev != WSA_INVALID_EVENT) {
                        WSACloseEvent(a->listen_ev);
                        a->listen_ev = WSA_INVALID_EVENT;
                    }
                }
            } else if (nnotice < 8) {
                const char *listen_host = fwd_local_bind_host(r);
                if (r->type == PLEX_FWD_DYNAMIC) {
                    snprintf(notices[nnotice++], 512, "无法创建动态端口转发 (SOCKS4/5) %s:%d: %s", listen_host,
                             r->port, err);
                } else {
                    snprintf(notices[nnotice++], 512, "无法创建本地端口转发 %s:%d → %s:%d: %s", listen_host,
                             r->port, r->host, r->target_port, err);
                }
            }
        } else {
            const char *bh = fwd_remote_bind_host(r);
            libssh2_session_set_timeout(sh->ssh, 3000);
            libssh2_session_set_blocking(sh->ssh, 1);
            int bound = 0;
            LIBSSH2_LISTENER *lis = libssh2_channel_forward_listen_ex(sh->ssh, bh, r->port, &bound, 16);
            char lerr[256] = "";
            if (!lis) {
                char *em = ssh_errmsg(sh->ssh);
                str_copy(lerr, sizeof lerr, em ? em : "未知错误");
                free(em);
            }
            libssh2_session_set_timeout(sh->ssh, 0);
            libssh2_session_set_blocking(sh->ssh, 0);
            if (lis) {
                a->remote_listener = lis;
            } else if (nnotice < 8) {
                snprintf(notices[nnotice++], 512, "无法创建远程端口转发 %s:%d → %s:%d: %s", bh, r->port, r->host,
                         r->target_port, lerr);
            }
        }
        a->next = sh->fwd_rules;
        sh->fwd_rules = a;
    }
    LeaveCriticalSection(&sh->cs);
    for (int i = 0; i < nnotice; i++) post_event(s, SEV_NOTICE, 0, 0, notices[i]);
}

static void fwd_pump_shared(SshShared *sh) {
    if (!sh) return;
    EnterCriticalSection(&sh->cs);
    if (!sh->ssh || InterlockedCompareExchange(&sh->dead, 0, 0) || (!sh->fwd_rules && !sh->fwd_conns)) {
        LeaveCriticalSection(&sh->cs);
        return;
    }

    /* Accept new local client connections. Accept until the backlog is empty
       so a queued connection is never missed after the event is reset. */
    for (FwdRuleAct *rule = sh->fwd_rules; rule; rule = rule->next) {
        if (rule->listen_sock == INVALID_SOCKET) continue;
        for (int k = 0; k < 256; k++) {
            SOCKET cs = accept(rule->listen_sock, NULL, NULL);
            if (cs == INVALID_SOCKET) {
                int e = WSAGetLastError();
                if (e == WSAEINTR) continue;
                break;
            }
            if (sh->fwd_conn_count >= FWD_MAX_CONNS) {
                closesocket(cs);
                break;
            }
            BOOL nodelay = TRUE;
            setsockopt(cs, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof nodelay);
            FwdConn *c = fwd_conn_new_locked(sh, rule, cs, NULL,
                                             rule->type == PLEX_FWD_DYNAMIC ? FC_SOCKS : FC_NEED_OPEN);
            if (rule->type != PLEX_FWD_DYNAMIC) {
                str_copy(c->target_host, sizeof c->target_host, rule->host);
                c->target_port = rule->target_port;
            }
        }
    }

    /* Accept incoming connections on remote forwarding listeners. */
    for (FwdRuleAct *rule = sh->fwd_rules; rule; rule = rule->next) {
        if (!rule->remote_listener) continue;
        for (int k = 0; k < 8; k++) {
            LIBSSH2_CHANNEL *ch = libssh2_channel_forward_accept(rule->remote_listener);
            if (!ch) break;
            if (sh->fwd_conn_count >= FWD_MAX_CONNS) {
                libssh2_channel_free(ch);
                continue;
            }
            libssh2_channel_set_blocking(ch, 0);
            FwdConn *c = fwd_conn_new_locked(sh, rule, INVALID_SOCKET, ch, FC_LOCAL_CONNECT);
            str_copy(c->target_host, sizeof c->target_host, rule->host);
            c->target_port = rule->target_port;
            SOCKET tsock = INVALID_SOCKET;
            int cr = fwd_start_local_connect(c->target_host, c->target_port, &tsock);
            if (cr < 0) {
                c->dead = true;
            } else {
                BOOL nodelay = TRUE;
                setsockopt(tsock, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof nodelay);
                u_long nb = 1;
                ioctlsocket(tsock, FIONBIO, &nb);
                c->sock = tsock;
                c->ev = WSACreateEvent();
                if (c->ev == WSA_INVALID_EVENT ||
                    WSAEventSelect(tsock, c->ev, FD_READ | FD_WRITE | FD_CLOSE) != 0) {
                    if (c->ev != WSA_INVALID_EVENT) {
                        WSACloseEvent(c->ev);
                        c->ev = WSA_INVALID_EVENT;
                    }
                }
                if (cr == 0) {
                    c->state = FC_RELAY;
                } else {
                    c->state = FC_LOCAL_CONNECT;
                    c->deadline = now_ms() + 10000;
                }
            }
        }
    }

    FwdConn *opening = NULL;
    for (FwdConn *c = sh->fwd_conns; c; c = c->next) {
        if (c->state == FC_OPENING) {
            opening = c;
            break;
        }
    }

    FwdConn **pp = &sh->fwd_conns;
    while (*pp) {
        FwdConn *c = *pp;
        if (!c->dead && c->state == FC_SOCKS) {
            fwd_pump_socks_locked(c);
            fwd_flush_to_local_locked(c);
        }
        if (!c->dead && (c->state == FC_NEED_OPEN || c->state == FC_OPENING)) {
            fwd_pump_sock_read_locked(c);
            if (now_ms() > c->deadline) {
                fwd_fail_open_locked(c);
            } else if (!c->dead) {
                if (c->state == FC_NEED_OPEN && !opening) {
                    c->state = FC_OPENING;
                    opening = c;
                }
                if (c->state == FC_OPENING && c == opening) {
                    LIBSSH2_CHANNEL *ch = libssh2_channel_direct_tcpip_ex(sh->ssh, c->target_host, c->target_port,
                                                                          "127.0.0.1",
                                                                          c->rule ? c->rule->port : 0);
                    if (ch) {
                        libssh2_channel_set_blocking(ch, 0);
                        c->channel = ch;
                        if (c->rule && c->rule->type == PLEX_FWD_DYNAMIC) fwd_queue_socks_reply(c, true, 0);
                        c->state = FC_RELAY;
                        opening = NULL;
                    } else {
                        int e = libssh2_session_last_errno(sh->ssh);
                        if (e != LIBSSH2_ERROR_EAGAIN) {
                            fwd_fail_open_locked(c);
                            opening = NULL;
                        }
                    }
                }
            }
        }
        if (!c->dead && c->state == FC_LOCAL_CONNECT) {
            fd_set wfds, efds;
            FD_ZERO(&wfds);
            FD_ZERO(&efds);
            FD_SET(c->sock, &wfds);
            FD_SET(c->sock, &efds);
            struct timeval tv = {0, 0};
            int sr = select(0, NULL, &wfds, &efds, &tv);
            if (sr > 0) {
                int soerr = 0;
                int slen = sizeof soerr;
                getsockopt(c->sock, SOL_SOCKET, SO_ERROR, (char *)&soerr, &slen);
                if (soerr == 0 && FD_ISSET(c->sock, &wfds)) {
                    c->state = FC_RELAY;
                } else {
                    c->dead = true;
                }
            } else if (now_ms() > c->deadline) {
                c->dead = true;
            }
        }
        if (!c->dead && c->state == FC_RELAY && c->channel) {
            fwd_flush_to_remote_locked(c);
            fwd_pump_sock_read_locked(c);
            fwd_flush_to_remote_locked(c);
            fwd_pump_channel_read_locked(c);
            fwd_flush_to_local_locked(c);
            if (!c->dead) {
                if (c->sock_eof && !c->eof_sent && c->to_remote.off >= c->to_remote.len) {
                    int er = libssh2_channel_send_eof(c->channel);
                    if (er == 0) c->eof_sent = true;
                    else if (er != LIBSSH2_ERROR_EAGAIN) c->dead = true;
                }
                if (c->chan_eof && c->to_local.off >= c->to_local.len) c->dead = true;
            }
        }
        if (c->state == FC_CLOSING) {
            fwd_flush_to_local_locked(c);
            if (c->to_local.off >= c->to_local.len) c->dead = true;
            else if (now_ms() > c->deadline) c->dead = true;
        }
        if (c->dead) {
            if (opening == c) opening = NULL;
            *pp = c->next;
            c->next = NULL;
            fwd_conn_destroy_locked(sh, c);
            continue;
        }
        pp = &c->next;
    }
    LeaveCriticalSection(&sh->cs);
}

/* ---------------- Telnet ---------------- */

#define TEL_IAC 255
#define TEL_DONT 254
#define TEL_DO 253
#define TEL_WONT 252
#define TEL_WILL 251
#define TEL_SB 250
#define TEL_SE 240
#define TEL_OPT_BINARY 0
#define TEL_OPT_ECHO 1
#define TEL_OPT_SGA 3
#define TEL_OPT_TTYPE 24
#define TEL_OPT_NAWS 31

typedef struct {
    int state;
    unsigned char cmd;
    unsigned char sb[256];
    int sb_len;
} TelnetParser;

static void tel_append(OutBuf *o, const unsigned char *b, size_t n) {
    /* Escape 0xFF as 0xFF 0xFF in the data stream. */
    for (size_t i = 0; i < n; i++) {
        unsigned char c = b[i];
        ob_append(o, (const char *)&c, 1);
        if (c == TEL_IAC) {
            unsigned char ff = TEL_IAC;
            ob_append(o, (const char *)&ff, 1);
        }
    }
}

static void tel_cmd(OutBuf *o, unsigned char cmd, unsigned char opt) {
    unsigned char t[3] = {TEL_IAC, cmd, opt};
    ob_append(o, (const char *)t, 3);
}

static void tel_sb(OutBuf *o, const unsigned char *payload, size_t n) {
    unsigned char hdr[2] = {TEL_IAC, TEL_SB};
    ob_append(o, (const char *)hdr, 2);
    tel_append(o, payload, n);
    unsigned char end[2] = {TEL_IAC, TEL_SE};
    ob_append(o, (const char *)end, 2);
}

static void tel_send_naws(OutBuf *o, int cols, int rows) {
    if (cols < 1) cols = 1;
    if (cols > 9999) cols = 9999;
    if (rows < 1) rows = 1;
    if (rows > 9999) rows = 9999;
    unsigned char p[5];
    p[0] = TEL_OPT_NAWS;
    p[1] = (unsigned char)((cols >> 8) & 0xFF);
    p[2] = (unsigned char)(cols & 0xFF);
    p[3] = (unsigned char)((rows >> 8) & 0xFF);
    p[4] = (unsigned char)(rows & 0xFF);
    tel_sb(o, p, sizeof p);
}

static void tel_handle_neg(OutBuf *o, unsigned char cmd, unsigned char opt, int cols, int rows) {
    if (cmd == TEL_DO) {
        if (opt == TEL_OPT_NAWS) {
            tel_cmd(o, TEL_WILL, opt);
            tel_send_naws(o, cols, rows);
        } else if (opt == TEL_OPT_TTYPE || opt == TEL_OPT_SGA || opt == TEL_OPT_BINARY) {
            tel_cmd(o, TEL_WILL, opt);
        } else {
            tel_cmd(o, TEL_WONT, opt);
        }
    } else if (cmd == TEL_WILL) {
        if (opt == TEL_OPT_ECHO || opt == TEL_OPT_SGA || opt == TEL_OPT_BINARY) tel_cmd(o, TEL_DO, opt);
        else tel_cmd(o, TEL_DONT, opt);
    }
}

static void tel_handle_sb(OutBuf *o, const unsigned char *sb, int len) {
    if (len >= 2 && sb[0] == TEL_OPT_TTYPE && sb[1] == 1) {
        static const char term[] = "xterm-256color";
        unsigned char p[2 + sizeof term - 1 + 1];
        p[0] = TEL_OPT_TTYPE;
        p[1] = 0; /* IS */
        memcpy(p + 2, term, sizeof term - 1);
        p[2 + sizeof term - 1] = 0;
        tel_sb(o, p, sizeof term + 1);
    }
}

typedef struct {
    Session *s;
    OutBuf *out;
    uint64_t last_progress_ms;
    uint64_t speed_last_ms;
    uint64_t speed_last_done;
    double speed_bps;
} ZmodemIo;

static void zm_reset_scan(Session *s);
static void zm_flush_stale_scan(Session *s, StrBuf *tmp, OutBuf *out);
static void ssh_emit_term(Session *s, const char *data, size_t len, StrBuf *tmp, OutBuf *out);
static void ssh_emit_term_utf8(Session *s, const char *data, size_t len, StrBuf *tmp, OutBuf *out);
static void zm_finish_and_notify(Session *s);
static bool zm_settle_finished(Session *s);
static void zm_check_fin_timeout(Session *s);
static void zm_process_stream(Session *s, const unsigned char *data, size_t len, StrBuf *tmp, OutBuf *out,
                              ZmodemIo *io);
static void zm_poll_upload_req(Session *s, OutBuf *out);

static void tel_emit(Session *s, const char *data, size_t n, OutBuf *out, StrBuf *tmp) {
    if (!n) return;
    logger_feed(s->logger, data, n);
    term_feed(s->term, data, n);
    char title[512];
    if (term_take_title(s->term, title, sizeof title)) post_event(s, SEV_TITLE, 0, 0, title);
    if (term_take_bell(s->term)) post_event(s, SEV_BELL, 0, 0, NULL);
    post_term_cmd_events(s);
    pcmd_on_output(s);
    sb_clear(tmp);
    term_drain_output(s->term, tmp);
    if (tmp->len) ob_append(out, tmp->data, tmp->len);
    mark_dirty(s);
}

static void start_auto_log(Session *s) {
    if (!(s->log_auto && !s->log_prompt_path)) return;
    char path[1024] = "", lerr[256] = "";
    char full[1024];
    build_log_path(s->log_dir, s->log_template, s->profile.name, full, sizeof full);
    if (logger_start_path(s->logger, full, s->profile.name, s->profile.host, s->log_overwrite, s->log_timestamps,
                          s->log_raw, path, sizeof path, lerr, sizeof lerr)) {
        post_event(s, SEV_LOG, 1, 0, path);
    } else {
        post_event(s, SEV_LOG, 0, 0, lerr);
    }
}

/* ---------------- Logon script (Expect/Send + script on connect) ---------------- */

typedef struct {
    Session *s;
    OutBuf *out;
    int enc_index;
} LoginSendCtx;

static void login_send_out(void *ctx, const char *data, size_t len) {
    LoginSendCtx *lc = (LoginSendCtx *)ctx;
    if (!lc || !lc->out || !data || !len) return;
    if (lc->enc_index <= 0) {
        ob_append(lc->out, data, len);
        return;
    }
    StrBuf enc;
    sb_init(&enc);
    plex_encode_utf8(lc->enc_index, data, len, &enc);
    if (enc.len) ob_append(lc->out, enc.data, enc.len);
    sb_free(&enc);
}

static void login_script_begin(Session *s) {
    login_matcher_reset(&s->login, &s->profile);
    free(s->login_script_text);
    s->login_script_text = NULL;
    s->login_script_pos = NULL;
    s->login_script_active = false;
    if (!s->profile.use_init_script || !s->profile.script_path[0]) return;
    size_t len = 0;
    char *txt = login_script_read_file(s->profile.script_path, &len);
    if (!txt) {
        char msg[768];
        snprintf(msg, sizeof msg, "无法读取登录脚本：%s", s->profile.script_path);
        post_event(s, SEV_NOTICE, 0, 0, msg);
        return;
    }
    s->login_script_text = txt;
    s->login_script_pos = txt;
    s->login_script_active = true;
    s->login_script_next_ms = now_ms() + 300;
}

static void login_script_feed(Session *s, const char *data, size_t len, OutBuf *out) {
    if (!s->profile.use_expect_send || s->profile.expect_send_count <= 0) return;
    LoginSendCtx ctx = {s, out, session_encoding_index(s)};
    login_matcher_feed(&s->login, &s->profile, data, len, login_send_out, &ctx);
}

static bool login_script_tick(Session *s, OutBuf *out) {
    if (!s->login_script_active) return false;
    if (s->zm) return true;
    uint64_t now = now_ms();
    if (now < s->login_script_next_ms) return true;
    char line[1024];
    if (!login_script_next_command(&s->login_script_pos, line, sizeof line)) {
        s->login_script_active = false;
        return false;
    }
    size_t n = strlen(line);
    LoginSendCtx ctx = {s, out, session_encoding_index(s)};
    login_send_out(&ctx, line, n);
    login_send_out(&ctx, "\r", 1);
    s->login_script_next_ms = now + 150;
    return true;
}

static void run_telnet(Session *s, SOCKET sock, int *end_state, char *end_text, size_t end_cap) {
    u_long nb = 1;
    ioctlsocket(sock, FIONBIO, &nb);
    OutBuf out = {0};
    StrBuf tmp;
    sb_init(&tmp);
    TelnetParser tp;
    memset(&tp, 0, sizeof tp);
    int cols = 80, rows = 24;
    term_get_size(s->term, &rows, &cols);

    set_state(s, SS_OPENING, NULL);
    tel_cmd(&out, TEL_WILL, TEL_OPT_NAWS);
    tel_cmd(&out, TEL_WILL, TEL_OPT_TTYPE);
    tel_cmd(&out, TEL_WILL, TEL_OPT_SGA);
    tel_send_naws(&out, cols, rows);

    InterlockedExchange(&s->connected, 1);
    set_state(s, SS_CONNECTED, NULL);
    start_auto_log(s);
    login_script_begin(s);
    ZmodemIo zio;
    zio.s = s;
    zio.out = &out;
    zio.last_progress_ms = 0;
    zio.speed_last_ms = 0;
    zio.speed_last_done = 0;
    zio.speed_bps = 0.0;
    s->zm_scanning = true;
    zm_reset_scan(s);
    s->zm_suppress_until = 0;
    s->zm_done_posted = false;
    s->zm_drain_last_ms = 0;
    s->zm_fin_oo_since = 0;

    char rbuf[16384];
    char data[4096];
    int dlen = 0;
    *end_state = SS_DISCONNECTED;
    end_text[0] = 0;

    while (!is_cancelled(s)) {
        for (;;) {
            int n = recv(sock, rbuf, (int)sizeof rbuf, 0);
            if (n > 0) {
                for (int i = 0; i < n; i++) {
                    unsigned char b = (unsigned char)rbuf[i];
                    switch (tp.state) {
                        case 0:
                            if (b == TEL_IAC) {
                                tp.state = 1;
                            } else {
                                data[dlen++] = (char)b;
                                if (dlen == (int)sizeof data) {
                                    if (tp.state == 0) {
                                        zm_process_stream(s, (const unsigned char *)data, (size_t)dlen, &tmp, &out, &zio);
                                        dlen = 0;
                                    }
                                }
                            }
                            break;
                        case 1:
                            if (b == TEL_IAC) {
                                data[dlen++] = (char)TEL_IAC;
                                if (dlen == (int)sizeof data) {
                                    zm_process_stream(s, (const unsigned char *)data, (size_t)dlen, &tmp, &out, &zio);
                                    dlen = 0;
                                }
                                tp.state = 0;
                            } else if (b == TEL_WILL || b == TEL_WONT || b == TEL_DO || b == TEL_DONT) {
                                tp.cmd = b;
                                tp.state = 2;
                            } else if (b == TEL_SB) {
                                tp.sb_len = 0;
                                tp.state = 3;
                            } else {
                                tp.state = 0;
                            }
                            break;
                        case 2:
                            tel_handle_neg(&out, tp.cmd, b, cols, rows);
                            tp.state = 0;
                            break;
                        case 3:
                            if (b == TEL_IAC) {
                                tp.state = 4;
                            } else if (tp.sb_len < (int)sizeof tp.sb) {
                                tp.sb[tp.sb_len++] = b;
                            }
                            break;
                        case 4:
                            if (b == TEL_SE) {
                                tel_handle_sb(&out, tp.sb, tp.sb_len);
                                tp.state = 0;
                            } else if (b == TEL_IAC) {
                                if (tp.sb_len < (int)sizeof tp.sb) tp.sb[tp.sb_len++] = TEL_IAC;
                                tp.state = 3;
                            } else {
                                tp.state = 3;
                            }
                            break;
                        default:
                            tp.state = 0;
                            break;
                    }
                    if (dlen == (int)sizeof data) {
                        zm_process_stream(s, (const unsigned char *)data, (size_t)dlen, &tmp, &out, &zio);
                        dlen = 0;
                    }
                }
                if (dlen) {
                    zm_process_stream(s, (const unsigned char *)data, (size_t)dlen, &tmp, &out, &zio);
                    dlen = 0;
                }
                if (out.len - out.off > 131072) break;
                continue;
            }
            if (n == 0) {
                *end_state = SS_DISCONNECTED;
                str_copy(end_text, end_cap, "远端已关闭连接");
                goto done;
            }
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK) break;
            if (is_cancelled(s)) break;
            *end_state = SS_FAILED;
            snprintf(end_text, end_cap, "读取远端数据失败 (Winsock 错误 %d)", e);
            goto done;
        }

        if (s->zm && zmodem_role(s->zm) == 1) {
            while (out.len - out.off < 131072 && zmodem_pump(s->zm)) {}
            zm_settle_finished(s);
        }
        if (s->zm && zmodem_draining(s->zm) && s->zm_drain_last_ms &&
            now_ms() - s->zm_drain_last_ms >= 2000) {
            zmodem_stop_drain(s->zm);
            zm_settle_finished(s);
        }
        zm_check_fin_timeout(s);
        zm_flush_stale_scan(s, &tmp, &out);

        bool rp = false;
        int rcols = 0, rrows = 0;
        EnterCriticalSection(&s->cs);
        if (s->resize_pending) {
            rp = true;
            rcols = s->resize_cols;
            rrows = s->resize_rows;
            s->resize_pending = false;
        }
        LeaveCriticalSection(&s->cs);
        if (rp) {
            cols = rcols;
            rows = rrows;
            tel_send_naws(&out, cols, rows);
        }

        bool zm_abort_req = false;
        EnterCriticalSection(&s->cs);
        if (s->input_len) {
            if (s->zm) {
                if (memchr(s->input, 0x03, s->input_len)) zm_abort_req = true;
                s->input_len = 0;
            } else {
                pcmd_on_input(s, s->input, s->input_len);
                tel_append(&out, (const unsigned char *)s->input, s->input_len);
                s->input_len = 0;
            }
        }
        LeaveCriticalSection(&s->cs);
        if (zm_abort_req && s->zm && !zmodem_finished(s->zm)) {
            zmodem_abort(s->zm, "已取消 ZMODEM 传输");
            zm_settle_finished(s);
        }
        zm_poll_upload_req(s, &out);
        login_script_tick(s, &out);
        pcmd_tick(s);

        while (out.off < out.len) {
            size_t rem = out.len - out.off;
            if (rem > 65536) rem = 65536;
            int wn = send(sock, out.data + out.off, (int)rem, 0);
            if (wn > 0) {
                out.off += (size_t)wn;
                if (out.off == out.len) {
                    out.off = 0;
                    out.len = 0;
                }
            } else {
                int e = WSAGetLastError();
                if (e == WSAEWOULDBLOCK) break;
                if (is_cancelled(s)) break;
                *end_state = SS_FAILED;
                snprintf(end_text, end_cap, "发送数据失败 (Winsock 错误 %d)", e);
                goto done;
            }
        }
        WaitForSingleObject(s->wake_event, (out.off < out.len || (s->zm && zmodem_role(s->zm) == 1)) ? 2 : 12);
    }
    *end_state = SS_DISCONNECTED;
    str_copy(end_text, end_cap, "已断开连接");

done:
    if (s->zm) {
        if (zmodem_waiting_fin_oo(s->zm)) zmodem_finish_fin_oo(s->zm);
        if (!zmodem_finished(s->zm)) zmodem_abort(s->zm, "连接已关闭，ZMODEM 传输已中止");
        Zmodem *z = s->zm;
        s->zm = NULL;
        InterlockedExchange(&s->zm_busy, 0);
        if (!s->zm_done_posted) {
            post_zmodem_event(s, PLEX_ZMODEM_EV_DONE, zmodem_succeeded(z) ? 1 : 0, zmodem_message(z), NULL, 0, 0, 0);
        }
        s->zm_done_posted = false;
        s->zm_drain_last_ms = 0;
        s->zm_fin_oo_since = 0;
        zmodem_destroy(z);
    }
    if (is_cancelled(s) && *end_state == SS_FAILED) {
        *end_state = SS_DISCONNECTED;
        str_copy(end_text, end_cap, "已断开连接");
    }
    free(out.data);
    sb_free(&tmp);
}

/* ---------------- Serial ---------------- */

static bool serial_is_pipe(const char *path) {
    return path && _strnicmp(path, "\\\\.\\pipe\\", 9) == 0;
}

static bool serial_dev_path(const char *port, wchar_t *out, size_t cap) {
    char full[320];
    if (port[0] == '\\' || port[0] == '/') str_copy(full, sizeof full, port);
    else _snprintf(full, sizeof full, "\\\\.\\%s", port);
    full[sizeof full - 1] = 0;
    wchar_t *w = utf8_to_wide(full);
    if (!w) return false;
    wcsncpy(out, w, cap - 1);
    out[cap - 1] = 0;
    free(w);
    return true;
}

static bool serial_io_error_is_disconnect(DWORD e) {
    return e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED || e == ERROR_HANDLE_EOF ||
           e == ERROR_OPERATION_ABORTED || e == ERROR_DEVICE_REMOVED || e == ERROR_GEN_FAILURE;
}

static bool serial_write_all(Session *s, HANDLE h, HANDLE wev, const char *data, size_t len, DWORD *errcode,
                             bool *cancelled) {
    *errcode = 0;
    *cancelled = false;
    size_t off = 0;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > 4096) chunk = 4096;
        OVERLAPPED ov;
        memset(&ov, 0, sizeof ov);
        ov.hEvent = wev;
        ResetEvent(wev);
        DWORD n = 0;
        BOOL ok = WriteFile(h, data + off, (DWORD)chunk, &n, &ov);
        if (!ok) {
            DWORD e = GetLastError();
            if (e != ERROR_IO_PENDING) {
                *errcode = e;
                return false;
            }
            HANDLE waits[2] = {wev, s->cancel_event};
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (w == WAIT_OBJECT_0) {
                if (!GetOverlappedResult(h, &ov, &n, FALSE)) {
                    DWORD e2 = GetLastError();
                    if (e2 == ERROR_OPERATION_ABORTED) *cancelled = true;
                    else *errcode = e2;
                    return false;
                }
            } else {
                CancelIoEx(h, &ov);
                WaitForSingleObject(wev, 500);
                DWORD n2 = 0;
                GetOverlappedResult(h, &ov, &n2, FALSE);
                *cancelled = true;
                return false;
            }
        }
        if (n == 0) {
            *errcode = ERROR_WRITE_FAULT;
            return false;
        }
        off += n;
    }
    return true;
}

static void run_serial(Session *s, int *end_state, char *end_text, size_t end_cap) {
    const Profile *pr = &s->profile;
    char port[128];
    str_copy(port, sizeof port, pr->serial_port[0] ? pr->serial_port : "COM1");
    char *ps = port;
    while (*ps == ' ' || *ps == '\t') ps++;
    if (ps != port) memmove(port, ps, strlen(ps) + 1);
    size_t plen = strlen(port);
    while (plen > 0 && (port[plen - 1] == ' ' || port[plen - 1] == '\t')) port[--plen] = 0;
    if (!port[0]) str_copy(port, sizeof port, "COM1");

    *end_state = SS_DISCONNECTED;
    end_text[0] = 0;
    set_state(s, SS_OPENING, NULL);

    bool pipe = serial_is_pipe(port);
    wchar_t wpath[384];
    if (!serial_dev_path(port, wpath, sizeof wpath / sizeof wpath[0])) {
        *end_state = SS_FAILED;
        str_copy(end_text, end_cap, "串口端口路径无效");
        return;
    }
    HANDLE h = CreateFileW(wpath, GENERIC_READ | GENERIC_WRITE, pipe ? (FILE_SHARE_READ | FILE_SHARE_WRITE) : 0, NULL,
                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        *end_state = SS_FAILED;
        _snprintf(end_text, end_cap, "无法打开串口 %s (Windows 错误 %lu)", port, (unsigned long)e);
        end_text[end_cap - 1] = 0;
        return;
    }

    if (!pipe) {
        SetupComm(h, 8192, 8192);
        DCB dcb;
        memset(&dcb, 0, sizeof dcb);
        dcb.DCBlength = sizeof dcb;
        if (!GetCommState(h, &dcb)) {
            DWORD e = GetLastError();
            CloseHandle(h);
            *end_state = SS_FAILED;
            _snprintf(end_text, end_cap, "无法读取串口 %s 配置 (Windows 错误 %lu)", port, (unsigned long)e);
            end_text[end_cap - 1] = 0;
            return;
        }
        int baud = pr->serial_baud > 0 ? pr->serial_baud : 9600;
        int bits = (pr->serial_data_bits >= 5 && pr->serial_data_bits <= 8) ? pr->serial_data_bits : 8;
        dcb.BaudRate = (DWORD)baud;
        dcb.ByteSize = (BYTE)bits;
        dcb.StopBits = pr->serial_stop_bits == 1 ? ONE5STOPBITS
                      : (pr->serial_stop_bits == 2 ? TWOSTOPBITS : ONESTOPBIT);
        switch (pr->serial_parity) {
            case 1: dcb.Parity = ODDPARITY; break;
            case 2: dcb.Parity = EVENPARITY; break;
            case 3: dcb.Parity = MARKPARITY; break;
            case 4: dcb.Parity = SPACEPARITY; break;
            default: dcb.Parity = NOPARITY; break;
        }
        dcb.fParity = pr->serial_parity != 0;
        dcb.fBinary = TRUE;
        dcb.fOutxCtsFlow = pr->serial_flow == 1;
        dcb.fRtsControl = pr->serial_flow == 1 ? RTS_CONTROL_HANDSHAKE : RTS_CONTROL_ENABLE;
        dcb.fOutX = pr->serial_flow == 2;
        dcb.fInX = pr->serial_flow == 2;
        dcb.fDtrControl = DTR_CONTROL_ENABLE;
        if (!SetCommState(h, &dcb)) {
            DWORD e = GetLastError();
            CloseHandle(h);
            *end_state = SS_FAILED;
            _snprintf(end_text, end_cap, "无法配置串口 %s (Windows 错误 %lu)", port, (unsigned long)e);
            end_text[end_cap - 1] = 0;
            return;
        }
        COMMTIMEOUTS ct;
        memset(&ct, 0, sizeof ct);
        ct.ReadIntervalTimeout = MAXDWORD;
        ct.ReadTotalTimeoutMultiplier = 0;
        ct.ReadTotalTimeoutConstant = 100;
        ct.WriteTotalTimeoutMultiplier = 0;
        ct.WriteTotalTimeoutConstant = 3000;
        SetCommTimeouts(h, &ct);
        PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
    }

    HANDLE rre = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE rwe = CreateEventW(NULL, TRUE, FALSE, NULL);
    OutBuf out = {0};
    StrBuf tmp;
    sb_init(&tmp);

    InterlockedExchange(&s->connected, 1);
    set_state(s, SS_CONNECTED, NULL);
    start_auto_log(s);
    login_script_begin(s);

    ZmodemIo zio;
    zio.s = s;
    zio.out = &out;
    zio.last_progress_ms = 0;
    zio.speed_last_ms = 0;
    zio.speed_last_done = 0;
    zio.speed_bps = 0.0;
    s->zm_scanning = true;
    zm_reset_scan(s);
    s->zm_suppress_until = 0;
    s->zm_done_posted = false;
    s->zm_drain_last_ms = 0;
    s->zm_fin_oo_since = 0;

    OVERLAPPED rdov;
    memset(&rdov, 0, sizeof rdov);
    bool rd_pending = false;
    char rbuf[8192];

    while (!is_cancelled(s)) {
        bool got = false;
        DWORD got_len = 0;
        DWORD io_err = 0;
        bool io_failed = false;

        if (rd_pending) {
            if (WaitForSingleObject(rre, 0) == WAIT_OBJECT_0) {
                DWORD n = 0;
                BOOL ok = GetOverlappedResult(h, &rdov, &n, FALSE);
                rd_pending = false;
                if (ok) {
                    if (n > 0) {
                        got = true;
                        got_len = n;
                    }
                } else {
                    io_err = GetLastError();
                    if (io_err == ERROR_OPERATION_ABORTED && is_cancelled(s)) break;
                    io_failed = true;
                }
            }
        } else {
            memset(&rdov, 0, sizeof rdov);
            rdov.hEvent = rre;
            ResetEvent(rre);
            DWORD n = 0;
            BOOL ok = ReadFile(h, rbuf, sizeof rbuf, &n, &rdov);
            if (ok) {
                if (n > 0) {
                    got = true;
                    got_len = n;
                }
            } else {
                DWORD e = GetLastError();
                if (e == ERROR_IO_PENDING) rd_pending = true;
                else {
                    io_err = e;
                    io_failed = true;
                }
            }
        }

        if (io_failed) {
            if (is_cancelled(s)) break;
            if (serial_io_error_is_disconnect(io_err)) {
                *end_state = SS_DISCONNECTED;
                _snprintf(end_text, end_cap, "串口设备已断开 (Windows 错误 %lu)", (unsigned long)io_err);
            } else {
                *end_state = SS_FAILED;
                _snprintf(end_text, end_cap, "读取串口失败 (Windows 错误 %lu)", (unsigned long)io_err);
            }
            end_text[end_cap - 1] = 0;
            goto done;
        }

        if (got) {
            zm_process_stream(s, (const unsigned char *)rbuf, got_len, &tmp, &out, &zio);
        }

        if (s->zm && zmodem_role(s->zm) == 1) {
            while (out.len - out.off < 131072 && zmodem_pump(s->zm)) {}
            zm_settle_finished(s);
        }
        if (s->zm && zmodem_draining(s->zm) && s->zm_drain_last_ms &&
            now_ms() - s->zm_drain_last_ms >= 2000) {
            zmodem_stop_drain(s->zm);
            zm_settle_finished(s);
        }
        zm_check_fin_timeout(s);
        zm_flush_stale_scan(s, &tmp, &out);

        bool zm_abort_req = false;
        EnterCriticalSection(&s->cs);
        if (s->input_len) {
            if (s->zm) {
                if (memchr(s->input, 0x03, s->input_len)) zm_abort_req = true;
                s->input_len = 0;
            } else {
                pcmd_on_input(s, s->input, s->input_len);
                ob_append(&out, s->input, s->input_len);
                s->input_len = 0;
            }
        }
        LeaveCriticalSection(&s->cs);
        if (zm_abort_req && s->zm && !zmodem_finished(s->zm)) {
            zmodem_abort(s->zm, "已取消 ZMODEM 传输");
            zm_settle_finished(s);
        }
        zm_poll_upload_req(s, &out);
        login_script_tick(s, &out);
        pcmd_tick(s);

        if (out.len > out.off) {
            DWORD werr = 0;
            bool wc = false;
            if (!serial_write_all(s, h, rwe, out.data + out.off, out.len - out.off, &werr, &wc)) {
                if (wc || is_cancelled(s)) break;
                if (serial_io_error_is_disconnect(werr)) {
                    *end_state = SS_DISCONNECTED;
                    _snprintf(end_text, end_cap, "串口设备已断开 (Windows 错误 %lu)", (unsigned long)werr);
                } else {
                    *end_state = SS_FAILED;
                    _snprintf(end_text, end_cap, "发送串口数据失败 (Windows 错误 %lu)", (unsigned long)werr);
                }
                end_text[end_cap - 1] = 0;
                goto done;
            }
            out.off = 0;
            out.len = 0;
        }

        HANDLE waits[3];
        DWORD nw = 0;
        if (rd_pending) waits[nw++] = rre;
        waits[nw++] = s->wake_event;
        waits[nw++] = s->cancel_event;
        WaitForMultipleObjects(nw, waits, FALSE, 10);
    }
    *end_state = SS_DISCONNECTED;
    str_copy(end_text, end_cap, "已断开连接");

done:
    if (rd_pending) {
        CancelIoEx(h, &rdov);
        WaitForSingleObject(rre, 500);
        DWORD n = 0;
        GetOverlappedResult(h, &rdov, &n, FALSE);
        rd_pending = false;
    }
    InterlockedExchange(&s->connected, 0);
    if (s->zm) {
        if (zmodem_waiting_fin_oo(s->zm)) zmodem_finish_fin_oo(s->zm);
        if (!zmodem_finished(s->zm)) zmodem_abort(s->zm, "连接已关闭，ZMODEM 传输已中止");
        Zmodem *z = s->zm;
        s->zm = NULL;
        InterlockedExchange(&s->zm_busy, 0);
        if (!s->zm_done_posted) {
            post_zmodem_event(s, PLEX_ZMODEM_EV_DONE, zmodem_succeeded(z) ? 1 : 0, zmodem_message(z), NULL, 0, 0, 0);
        }
        s->zm_done_posted = false;
        s->zm_drain_last_ms = 0;
        s->zm_fin_oo_since = 0;
        zmodem_destroy(z);
    }
    if (is_cancelled(s) && *end_state == SS_FAILED) {
        *end_state = SS_DISCONNECTED;
        str_copy(end_text, end_cap, "已断开连接");
    }
    if (rre) CloseHandle(rre);
    if (rwe) CloseHandle(rwe);
    CloseHandle(h);
    free(out.data);
    sb_free(&tmp);
}

/* ---------------- ZMODEM integration ---------------- */

static void zm_cb_emit(void *ctx, const char *data, size_t len) {
    ZmodemIo *io = (ZmodemIo *)ctx;
    if (io && io->out) ob_append(io->out, data, len);
}

static const char *zm_short_name(const char *path) {
    const char *base = path ? path : "";
    for (const char *p = base; *p; p++) {
        if (*p == '/' || *p == '\\') base = p + 1;
    }
    return base;
}

static void zm_format_speed(char *out, size_t cap, double bps) {
    if (bps >= 1048576.0) _snprintf(out, cap, "%.2f MB/s", bps / 1048576.0);
    else if (bps >= 1024.0) _snprintf(out, cap, "%.2f KB/s", bps / 1024.0);
    else _snprintf(out, cap, "%.0f B/s", bps);
    out[cap - 1] = 0;
}

static void zm_cb_progress(void *ctx, const char *filename, uint64_t done, uint64_t total, int sending) {
    ZmodemIo *io = (ZmodemIo *)ctx;
    if (!io || !io->s) return;
    uint64_t now = now_ms();
    if (done < io->speed_last_done) {
        io->speed_last_done = 0;
        io->speed_bps = 0.0;
        io->speed_last_ms = now;
    }
    if (io->speed_last_ms == 0) {
        io->speed_last_ms = now;
        io->speed_last_done = done;
    }
    uint64_t dt = now - io->speed_last_ms;
    if (dt >= 100) {
        uint64_t db = done >= io->speed_last_done ? done - io->speed_last_done : 0;
        double inst = (double)db * 1000.0 / (double)dt;
        if (io->speed_bps <= 0.0) io->speed_bps = inst;
        else io->speed_bps = io->speed_bps * 0.6 + inst * 0.4;
        io->speed_last_ms = now;
        io->speed_last_done = done;
    }
    bool at_end = total == 0 || done >= total;
    if (!at_end && now - io->last_progress_ms < 100) return;
    io->last_progress_ms = now;
    const char *base = zm_short_name(filename);
    if (!base[0]) base = "file";
    int pct = total ? (int)((done * 100ULL) / total) : 100;
    if (pct > 100) pct = 100;
    char spd[32];
    zm_format_speed(spd, sizeof spd, io->speed_bps);
    char message[256];
    _snprintf(message, sizeof message, "ZMODEM %s %s  %d%%  %s", sending ? "上传" : "下载", base, pct, spd);
    message[sizeof message - 1] = 0;
    post_zmodem_event(io->s, PLEX_ZMODEM_EV_PROGRESS, sending ? 1 : 0, message, base, done, total,
                      (uint64_t)io->speed_bps);
}

static void zm_post_done(Session *s, Zmodem *z) {
    bool ok = zmodem_succeeded(z);
    const char *msg = zmodem_message(z);
    if (!msg || !msg[0]) msg = ok ? "ZMODEM 传输完成" : "ZMODEM 传输失败";
    post_zmodem_event(s, PLEX_ZMODEM_EV_DONE, ok ? 1 : 0, msg, NULL, 0, 0, 0);
}

static void zm_reset_scan(Session *s) {
    s->zm_scan_state = 0;
    s->zm_scan_len = 0;
    s->zm_scan_since = 0;
}

/* A held ZMODEM candidate (for example a lone '*') must not stay buffered
   forever: once no follow-up bytes arrive within the short hold window, send
   it to the terminal so ordinary text appears immediately. */
#define PLEX_ZM_SCAN_HOLD_MS 100

static void zm_flush_stale_scan(Session *s, StrBuf *tmp, OutBuf *out) {
    if (!s || s->zm || s->zm_scan_state == 0 || s->zm_scan_len == 0) {
        if (s && !s->zm) s->zm_scan_since = 0;
        return;
    }
    uint64_t now = now_ms();
    if (!s->zm_scan_since) {
        s->zm_scan_since = now;
        return;
    }
    if (now - s->zm_scan_since < PLEX_ZM_SCAN_HOLD_MS) return;
    unsigned char held[sizeof s->zm_scan_buf];
    size_t held_len = s->zm_scan_len;
    memcpy(held, s->zm_scan_buf, held_len);
    zm_reset_scan(s);
    ssh_emit_term(s, (const char *)held, held_len, tmp, out);
}

static void zm_notify_done_once(Session *s) {
    if (!s->zm || s->zm_done_posted) return;
    s->zm_done_posted = true;
    zm_post_done(s, s->zm);
}

static void zm_finish_and_notify(Session *s) {
    if (!s->zm) return;
    zm_notify_done_once(s);
    Zmodem *z = s->zm;
    s->zm = NULL;
    InterlockedExchange(&s->zm_busy, 0);
    s->zm_done_posted = false;
    s->zm_drain_last_ms = 0;
    s->zm_fin_oo_since = 0;
    zmodem_destroy(z);
}

/* Called after the receiver/sender reports finished. A failed receiver keeps
   draining the remaining peer ZMODEM bytes instead of releasing them to the
   terminal; the DONE event is still posted immediately. */
static bool zm_settle_finished(Session *s) {
    if (!s->zm || !zmodem_finished(s->zm)) return false;
    if (zmodem_draining(s->zm)) {
        zm_notify_done_once(s);
        s->zm_drain_last_ms = now_ms();
        return false;
    }
    zm_finish_and_notify(s);
    return true;
}

/* A receiver that replied ZFIN waits for the peer's final "OO". lrzsz `sz`
   flushes "OO" and immediately tcflush()es on a pty, occasionally dropping
   it; do not leave the transfer pending forever if it never arrives. */
static void zm_check_fin_timeout(Session *s) {
    if (!s->zm) {
        s->zm_fin_oo_since = 0;
        return;
    }
    if (!zmodem_waiting_fin_oo(s->zm)) {
        s->zm_fin_oo_since = 0;
        return;
    }
    uint64_t now = now_ms();
    if (!s->zm_fin_oo_since) {
        s->zm_fin_oo_since = now;
    } else if (now - s->zm_fin_oo_since >= 500) {
        zmodem_finish_fin_oo(s->zm);
        zm_settle_finished(s);
    }
}

static void ssh_emit_term_utf8(Session *s, const char *data, size_t len, StrBuf *tmp, OutBuf *out) {
    if (!len) return;
    s->sii_last_out_ms = now_ms();
    if (shell_intro_filter_active(&s->sii_filter)) {
        sb_clear(&s->sii_clean);
        shell_intro_filter_feed(&s->sii_filter, data, len, &s->sii_clean);
        if (s->sii_clean.len == 0) return;
        data = s->sii_clean.data;
        len = s->sii_clean.len;
    }
    login_script_feed(s, data, len, out);
    logger_feed(s->logger, data, len);
    term_feed(s->term, data, len);
    char title[512];
    if (term_take_title(s->term, title, sizeof title)) post_event(s, SEV_TITLE, 0, 0, title);
    if (term_take_bell(s->term)) post_event(s, SEV_BELL, 0, 0, NULL);
    post_term_cmd_events(s);
    pcmd_on_output(s);
    term_drain_output(s->term, tmp);
    if (tmp->len) {
        ob_append(out, tmp->data, tmp->len);
        sb_clear(tmp);
    }
    mark_dirty(s);
}

/* Decode raw remote bytes from the session's terminal encoding into UTF-8
   before shell-integration filtering, login scripts, logging and libvterm. */
static void ssh_emit_term(Session *s, const char *data, size_t len, StrBuf *tmp, OutBuf *out) {
    if (!len) return;
    int enc_idx = session_encoding_index(s);
    if (s->dec.index != enc_idx) plex_decoder_reset(&s->dec, enc_idx);
    if (enc_idx <= 0) {
        ssh_emit_term_utf8(s, data, len, tmp, out);
        return;
    }
    sb_clear(&s->dec_out);
    plex_decode(&s->dec, data, len, &s->dec_out);
    if (s->dec_out.len) ssh_emit_term_utf8(s, s->dec_out.data, s->dec_out.len, tmp, out);
}

/* Release withheld bytes if a partial echo match stalls or the filter times out. */
static void sii_pump_timeout(Session *s, StrBuf *tmp, OutBuf *out) {
    if (!shell_intro_filter_active(&s->sii_filter)) return;
    uint64_t now = now_ms();
    bool expired = shell_intro_filter_expired(&s->sii_filter, now);
    bool stale = shell_intro_filter_partial(&s->sii_filter) && s->sii_last_out_ms &&
                 now - s->sii_last_out_ms >= 250;
    if (!expired && !stale) return;
    sb_clear(&s->sii_clean);
    shell_intro_filter_flush(&s->sii_filter, &s->sii_clean);
    if (s->sii_clean.len) ssh_emit_term_utf8(s, s->sii_clean.data, s->sii_clean.len, tmp, out);
}

static void zm_send_cancel_now(Session *s, OutBuf *out) {
    unsigned char cancel[ZMODEM_CANCEL_LEN];
    zmodem_cancel_bytes(cancel);
    ob_append(out, (const char *)cancel, sizeof cancel);
    s->zm_suppress_until = now_ms() + 1500;
}

/* Run the remote `rz` command requested by dragging files onto the terminal.
   The queued file list is consumed when the peer's ZRINIT arrives. */
static void zm_poll_upload_req(Session *s, OutBuf *out) {
    bool req = false;
    bool busy = false;
    EnterCriticalSection(&s->cs);
    if (s->zm_upload_req) {
        req = true;
        s->zm_upload_req = false;
        if (s->zm) {
            busy = true;
            s->zm_upload_files[0] = 0;
            s->zm_upload_ts = 0;
        }
    }
    LeaveCriticalSection(&s->cs);
    if (!req || busy) return;
    ob_append(out, "rz\r", 3);
}

static void zm_start_transfer(Session *s, int kind, const unsigned char *frame, size_t frame_len, StrBuf *tmp,
                              OutBuf *out, ZmodemIo *io) {
    /* kind: 0 = ZRQINIT (peer sends files to us), 1 = ZRINIT (peer wants our files). */
    zm_reset_scan(s);
    if (s->cfg && !s->cfg->zmodem_enabled) {
        ssh_emit_term(s, (const char *)frame, frame_len, tmp, out);
        return;
    }
    if (now_ms() < s->zm_suppress_until) return;
    s->zm_dir[0] = 0;
    char answer[8192];
    answer[0] = 0;
    bool ok = false;
    if (kind == 0) {
        char defdir[512];
        if (s->cfg) config_effective_zmodem_dir(s->cfg, defdir, sizeof defdir);
        else config_default_zmodem_dir(defdir, sizeof defdir);
        wchar_t *wdef = utf8_to_wide(defdir);
        if (wdef) {
            win_ensure_dir(wdef);
            free(wdef);
        }
        char text[1024];
        _snprintf(text, sizeof text, "远端正在发送文件，请选择保存目录（取消将拒绝传输）：\n%s", defdir);
        text[sizeof text - 1] = 0;
        ok = prompt_request(s, PROMPT_ZMODEM_DIR, "ZMODEM 下载", text, defdir, false, answer, sizeof answer, NULL);
        if (ok) {
            if (!answer[0]) str_copy(answer, sizeof answer, defdir);
            wchar_t *wdir = utf8_to_wide(answer);
            if (wdir) {
                win_ensure_dir(wdir);
                free(wdir);
            }
        }
    } else {
        char updef[512] = "";
        bool have_pending = false;
        EnterCriticalSection(&s->cs);
        if (s->zm_upload_files[0] && now_ms() - s->zm_upload_ts <= 15000) {
            str_copy(answer, sizeof answer, s->zm_upload_files);
            have_pending = answer[0] != 0;
        }
        s->zm_upload_files[0] = 0;
        s->zm_upload_ts = 0;
        LeaveCriticalSection(&s->cs);
        if (have_pending) {
            ok = true;
        } else {
            if (s->cfg) config_effective_zmodem_upload_dir(s->cfg, updef, sizeof updef);
            ok = prompt_request(s, PROMPT_ZMODEM_FILES, "ZMODEM 上传",
                                "远端正在等待接收文件，请选择要上传的本地文件（可多选）：", updef, false, answer,
                                sizeof answer, NULL);
        }
    }
    if (is_cancelled(s)) return;
    if (!ok) {
        zm_send_cancel_now(s, out);
        post_zmodem_event(s, PLEX_ZMODEM_EV_DONE, 0, "已取消 ZMODEM 传输", NULL, 0, 0, 0);
        return;
    }
    ZmodemCallbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.ctx = io;
    cb.emit = zm_cb_emit;
    cb.progress = zm_cb_progress;
    io->last_progress_ms = 0;
    io->speed_last_ms = 0;
    io->speed_last_done = 0;
    io->speed_bps = 0.0;
    if (kind == 0) {
        str_copy(s->zm_dir, sizeof s->zm_dir, answer);
        s->zm = zmodem_receiver_create(&cb, answer);
        s->zm_done_posted = false;
        s->zm_drain_last_ms = 0;
        s->zm_fin_oo_since = 0;
        post_zmodem_event(s, PLEX_ZMODEM_EV_START, 0, "ZMODEM 下载中...", NULL, 0, 0, 0);
    } else {
        char *paths[256];
        int count = 0;
        char *p = answer;
        while (*p && count < 256) {
            char *nl = strchr(p, '\n');
            if (nl) *nl = 0;
            if (*p) paths[count++] = p;
            if (!nl) break;
            p = nl + 1;
        }
        if (count == 0) {
            zm_send_cancel_now(s, out);
            post_zmodem_event(s, PLEX_ZMODEM_EV_DONE, 0, "未选择文件，已取消 ZMODEM 传输", NULL, 0, 0, 0);
            return;
        }
        s->zm = zmodem_sender_create(&cb, (const char *const *)paths, count);
        s->zm_done_posted = false;
        s->zm_drain_last_ms = 0;
        s->zm_fin_oo_since = 0;
        post_zmodem_event(s, PLEX_ZMODEM_EV_START, 1, "ZMODEM 上传中...", NULL, 0, 0, 0);
    }
    if (!s->zm) {
        post_zmodem_event(s, PLEX_ZMODEM_EV_DONE, 0, "无法启动 ZMODEM 传输", NULL, 0, 0, 0);
        return;
    }
    InterlockedExchange(&s->zm_busy, 1);
    zmodem_feed(s->zm, frame, frame_len);
    zm_settle_finished(s);
}

static void zm_process_stream(Session *s, const unsigned char *data, size_t len, StrBuf *tmp, OutBuf *out,
                              ZmodemIo *io) {
    size_t i = 0;
    while (i < len) {
        if (s->zm) {
            size_t used = zmodem_feed(s->zm, data + i, len - i);
            i += used;
            if (zmodem_draining(s->zm)) s->zm_drain_last_ms = now_ms();
            if (zm_settle_finished(s)) continue; /* leftover belongs to the terminal stream */
            if (zmodem_role(s->zm) == 1) {
                while (out->len - out->off < 131072 && zmodem_pump(s->zm)) {}
                zm_settle_finished(s);
            }
            if (i < len && used == 0) break; /* defensive: never spin */
            continue;
        }
        if (!s->zm_scanning) {
            ssh_emit_term(s, (const char *)(data + i), len - i, tmp, out);
            return;
        }
        unsigned char b = data[i];
        bool reprocess = false;
        switch (s->zm_scan_state) {
            case 0:
                if (b == '*') {
                    s->zm_scan_buf[0] = b;
                    s->zm_scan_len = 1;
                    s->zm_scan_state = 1;
                    i++;
                } else {
                    ssh_emit_term(s, (const char *)(data + i), 1, tmp, out);
                    i++;
                }
                break;
            case 1: /* one or more '*' */
                if (b == '*') {
                    if (s->zm_scan_len < sizeof s->zm_scan_buf) s->zm_scan_buf[s->zm_scan_len++] = b;
                    i++;
                } else if (b == 0x18) {
                    if (s->zm_scan_len < sizeof s->zm_scan_buf) s->zm_scan_buf[s->zm_scan_len++] = b;
                    s->zm_scan_state = 2;
                    i++;
                } else {
                    reprocess = true;
                }
                break;
            case 2: /* after ZDLE */
                if (b == 'B') {
                    if (s->zm_scan_len < sizeof s->zm_scan_buf) s->zm_scan_buf[s->zm_scan_len++] = b;
                    s->zm_scan_state = 3;
                    i++;
                } else {
                    reprocess = true;
                }
                break;
            case 3: /* after 'B' */
                if (b == '0') {
                    if (s->zm_scan_len < sizeof s->zm_scan_buf) s->zm_scan_buf[s->zm_scan_len++] = b;
                    s->zm_scan_state = 4;
                    i++;
                } else {
                    reprocess = true;
                }
                break;
            case 4: /* after "B0": expect '0' (ZRQINIT) or '1' (ZRINIT) */
                if (b == '0' || b == '1') {
                    if (s->zm_scan_len < sizeof s->zm_scan_buf) s->zm_scan_buf[s->zm_scan_len++] = b;
                    int kind = (b == '1') ? 1 : 0;
                    unsigned char frame[sizeof s->zm_scan_buf];
                    size_t frame_len = s->zm_scan_len;
                    memcpy(frame, s->zm_scan_buf, frame_len);
                    zm_reset_scan(s);
                    zm_start_transfer(s, kind, frame, frame_len, tmp, out, io);
                    i++;
                    continue;
                }
                reprocess = true;
                break;
            default:
                zm_reset_scan(s);
                break;
        }
        if (reprocess) {
            if (s->zm_scan_len) {
                ssh_emit_term(s, (const char *)s->zm_scan_buf, s->zm_scan_len, tmp, out);
                s->zm_scan_len = 0;
            }
            s->zm_scan_state = 0;
            s->zm_scan_since = 0;
            if (b == '*') {
                s->zm_scan_buf[0] = b;
                s->zm_scan_len = 1;
                s->zm_scan_state = 1;
            } else {
                ssh_emit_term(s, (const char *)(data + i), 1, tmp, out);
            }
            i++;
        }
    }
    if (s->zm_scan_state != 0 && s->zm_scan_len > 0) {
        if (!s->zm_scan_since) s->zm_scan_since = now_ms();
    } else {
        s->zm_scan_since = 0;
    }
}

static void shared_close_channel(SshShared *sh, LIBSSH2_CHANNEL *channel) {
    if (!sh || !channel) return;
    EnterCriticalSection(&sh->cs);
    if (sh->ssh) {
        libssh2_session_set_timeout(sh->ssh, 500);
        libssh2_session_set_blocking(sh->ssh, 1);
        DWORD short_to = 500;
        if (sh->sock != INVALID_SOCKET) {
            setsockopt(sh->sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&short_to, sizeof short_to);
            setsockopt(sh->sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&short_to, sizeof short_to);
        }
        libssh2_channel_send_eof(channel);
        libssh2_channel_close(channel);
        libssh2_channel_free(channel);
        if (!InterlockedCompareExchange(&sh->dead, 0, 0)) {
            DWORD normal_to = 20000;
            if (sh->sock != INVALID_SOCKET) {
                setsockopt(sh->sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&normal_to, sizeof normal_to);
                setsockopt(sh->sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&normal_to, sizeof normal_to);
            }
            libssh2_session_set_timeout(sh->ssh, 0);
            libssh2_session_set_blocking(sh->ssh, 0);
        }
    }
    LeaveCriticalSection(&sh->cs);
}

static LIBSSH2_CHANNEL *shared_open_channel(Session *s, SshShared *sh, char *err, size_t err_cap, int *end_state) {
    LIBSSH2_CHANNEL *channel = NULL;
    int trows = 0, tcols = 0;
    term_get_size(s->term, &trows, &tcols);
    EnterCriticalSection(&sh->cs);
    if (InterlockedCompareExchange(&sh->dead, 0, 0)) {
        *end_state = sh->dead_state ? sh->dead_state : SS_DISCONNECTED;
        str_copy(err, err_cap, sh->dead_text[0] ? sh->dead_text : "连接已断开");
        LeaveCriticalSection(&sh->cs);
        return NULL;
    }
    LIBSSH2_SESSION *ssh = sh->ssh;
    if (!ssh) {
        *end_state = SS_DISCONNECTED;
        str_copy(err, err_cap, "连接已断开");
        LeaveCriticalSection(&sh->cs);
        return NULL;
    }
    libssh2_session_set_timeout(ssh, 3000);
    libssh2_session_set_blocking(ssh, 1);
    channel = libssh2_channel_open_session(ssh);
    if (!channel) {
        char *em = ssh_errmsg(ssh);
        *end_state = SS_FAILED;
        snprintf(err, err_cap, "无法打开 SSH 会话通道: %s", em ? em : "未知错误");
        free(em);
        goto fail;
    }
    if (libssh2_channel_request_pty_ex(channel, "xterm-256color", (unsigned int)strlen("xterm-256color"), NULL, 0,
                                       tcols, trows, 0, 0) != 0) {
        char *em = ssh_errmsg(ssh);
        *end_state = SS_FAILED;
        snprintf(err, err_cap, "远端拒绝分配终端 (pty-req): %s", em ? em : "未知错误");
        free(em);
        goto fail_free;
    }
    if (s->profile.forward_x11) {
        const char *disp = s->profile.x11_display[0] ? s->profile.x11_display : PLEX_X11_DISPLAY_DEFAULT;
        X11Display xd;
        char xerr[128] = "";
        if (!x11_parse_display(disp, &xd, xerr, sizeof xerr)) {
            *end_state = SS_FAILED;
            snprintf(err, err_cap, "X11 转发配置无效: %s", xerr[0] ? xerr : "X DISPLAY 格式无效");
            goto fail_free;
        }
        str_copy(sh->x11_display, sizeof sh->x11_display, disp);
        if (libssh2_channel_x11_req_ex(channel, 0, NULL, NULL, xd.screen) != 0) {
            char *em = ssh_errmsg(ssh);
            *end_state = SS_FAILED;
            snprintf(err, err_cap, "远端拒绝 X11 转发请求: %s", em ? em : "未知错误");
            free(em);
            goto fail_free;
        }
    }
    if (libssh2_channel_shell(channel) != 0) {
        char *em = ssh_errmsg(ssh);
        *end_state = SS_FAILED;
        snprintf(err, err_cap, "无法启动远端 shell: %s", em ? em : "未知错误");
        free(em);
        goto fail_free;
    }
    libssh2_session_set_timeout(ssh, 0);
    libssh2_session_set_blocking(ssh, 0);
    LeaveCriticalSection(&sh->cs);
    return channel;
fail_free:
    libssh2_channel_free(channel);
    channel = NULL;
fail:
    libssh2_session_set_timeout(ssh, 0);
    libssh2_session_set_blocking(ssh, 0);
    LeaveCriticalSection(&sh->cs);
    return NULL;
}

static unsigned __stdcall worker_main(void *arg) {
    Session *s = (Session *)arg;
    LIBSSH2_SESSION *ssh = NULL;
    LIBSSH2_CHANNEL *channel = NULL;
    SOCKET sock = INVALID_SOCKET;
    SshShared *sh = NULL;
    char err[768] = "";
    int end_state = SS_DISCONNECTED;
    char end_text[768] = "";
    OutBuf out = {0};
    StrBuf tmp = {0};
    sb_init(&tmp);
    char rbuf[32768];

    if (s->shared_pre) {
        /* Duplicated SSH channel on an existing shared connection. */
        sh = s->shared;
        if (!sh) {
            end_state = SS_FAILED;
            str_copy(end_text, sizeof end_text, "共享 SSH 连接不可用");
            goto cleanup;
        }
        set_state(s, SS_OPENING, NULL);
        channel = shared_open_channel(s, sh, err, sizeof err, &end_state);
        if (!channel) {
            str_copy(end_text, sizeof end_text, err);
            goto cleanup;
        }
        if (is_cancelled(s)) {
            end_state = SS_DISCONNECTED;
            str_copy(end_text, sizeof end_text, "已断开连接");
            goto cleanup;
        }
        InterlockedExchange(&s->connected, 1);
        set_state(s, SS_CONNECTED, NULL);
        start_auto_log(s);
        login_script_begin(s);
        goto connected;
    }

    if (s->profile.protocol == PLEX_PROTO_SERIAL) {
        run_serial(s, &end_state, end_text, sizeof end_text);
        goto cleanup;
    }

    set_state(s, SS_CONNECTING, NULL);
    sock = tcp_connect(s, err, sizeof err);
    if (sock == INVALID_SOCKET) {
        if (is_cancelled(s)) {
            end_state = SS_DISCONNECTED;
            str_copy(end_text, sizeof end_text, "已断开连接");
        } else {
            end_state = SS_FAILED;
            str_copy(end_text, sizeof end_text, err);
        }
        goto cleanup;
    }
    if (is_cancelled(s)) {
        end_state = SS_DISCONNECTED;
        str_copy(end_text, sizeof end_text, "已断开连接");
        goto cleanup;
    }

    if (s->profile.protocol == PLEX_PROTO_TELNET) {
        run_telnet(s, sock, &end_state, end_text, sizeof end_text);
        goto cleanup;
    }

    set_state(s, SS_HANDSHAKING, NULL);
    ssh = libssh2_session_init();
    if (!ssh) {
        end_state = SS_FAILED;
        str_copy(end_text, sizeof end_text, "无法初始化 SSH 会话");
        goto cleanup;
    }
    libssh2_session_set_blocking(ssh, 1);
    libssh2_session_callback_set2(ssh, LIBSSH2_CALLBACK_X11, (libssh2_cb_generic *)x11_open_callback);
    if (libssh2_session_handshake(ssh, sock) != 0) {
        if (is_cancelled(s)) {
            end_state = SS_DISCONNECTED;
            str_copy(end_text, sizeof end_text, "已断开连接");
        } else {
            char *em = ssh_errmsg(ssh);
            end_state = SS_FAILED;
            snprintf(end_text, sizeof end_text, "SSH 握手失败: %s", em ? em : "未知错误");
            free(em);
        }
        goto cleanup;
    }

    /* Host key verification */
    size_t keylen = 0;
    int keytype = 0;
    const char *hostkey = libssh2_session_hostkey(ssh, &keylen, &keytype);
    if (!hostkey || keylen == 0) {
        end_state = SS_FAILED;
        str_copy(end_text, sizeof end_text, "无法获取服务器主机密钥");
        goto cleanup;
    }
    const char *algo = hostkey_algo(keytype);
    char fingerprint[128] = "";
    KhResult kh = known_hosts_check(s->profile.host, s->profile.port, (const unsigned char *)hostkey, keylen, algo,
                                    fingerprint, sizeof fingerprint);
    if (kh == KH_UNKNOWN) {
        set_state(s, SS_HOSTKEY, NULL);
        char title[128], text[768];
        snprintf(title, sizeof title, "确认主机密钥 - %s", s->profile.host);
        snprintf(text, sizeof text,
                 "首次连接到此服务器，尚未保存它的主机密钥。\n\n"
                 "主机：%s:%d\n算法：%s\n指纹：%s\n\n"
                 "请确认该指纹与服务器管理员提供的一致。是否信任并继续连接？",
                 s->profile.host, s->profile.port, algo, fingerprint);
        bool trust = false;
        bool ok = prompt_request(s, PROMPT_HOSTKEY, title, text, fingerprint, true, NULL, 0, &trust);
        if (!ok || !trust) {
            if (is_cancelled(s)) {
                end_state = SS_DISCONNECTED;
                str_copy(end_text, sizeof end_text, "已断开连接");
            } else {
                end_state = SS_FAILED;
                str_copy(end_text, sizeof end_text, "未信任服务器主机密钥，连接已取消");
            }
            goto cleanup;
        }
        char kerr[128] = "";
        if (!known_hosts_add(s->profile.host, s->profile.port, (const unsigned char *)hostkey, keylen, algo, kerr,
                             sizeof kerr)) {
            end_state = SS_FAILED;
            snprintf(end_text, sizeof end_text, "无法保存主机密钥: %s", kerr);
            goto cleanup;
        }
    } else if (kh == KH_MISMATCH) {
        end_state = SS_FAILED;
        snprintf(end_text, sizeof end_text,
                 "主机密钥不匹配！\n\n%s:%d 当前提供的主机密钥 (%s) 指纹为:\n%s\n\n"
                 "这与 known_hosts 中记录的密钥不一致，可能正在遭受中间人攻击，连接已中止。",
                 s->profile.host, s->profile.port, algo, fingerprint);
        goto cleanup;
    } else if (kh == KH_ERROR) {
        end_state = SS_FAILED;
        str_copy(end_text, sizeof end_text, "校验服务器主机密钥时出错");
        goto cleanup;
    }

    set_state(s, SS_AUTHENTICATING, NULL);
    if (!do_authenticate(s, ssh, err, sizeof err)) {
        if (is_cancelled(s)) {
            end_state = SS_DISCONNECTED;
            str_copy(end_text, sizeof end_text, "已断开连接");
        } else {
            end_state = SS_FAILED;
            str_copy(end_text, sizeof end_text, err);
        }
        goto cleanup;
    }
    if (is_cancelled(s)) {
        end_state = SS_DISCONNECTED;
        str_copy(end_text, sizeof end_text, "已断开连接");
        goto cleanup;
    }
    /* Authentication callbacks may have stored Session* in abstract; clear it
       until the shared transport is published (x11 callback uses SshShared). */
    *libssh2_session_abstract(ssh) = NULL;

    set_state(s, SS_OPENING, NULL);
    channel = libssh2_channel_open_session(ssh);
    if (!channel) {
        char *em = ssh_errmsg(ssh);
        end_state = SS_FAILED;
        snprintf(end_text, sizeof end_text, "无法打开 SSH 会话通道: %s", em ? em : "未知错误");
        free(em);
        goto cleanup;
    }
    int trows = 0, tcols = 0;
    term_get_size(s->term, &trows, &tcols);
    if (libssh2_channel_request_pty_ex(channel, "xterm-256color", (unsigned int)strlen("xterm-256color"), NULL, 0,
                                       tcols, trows, 0, 0) != 0) {
        char *em = ssh_errmsg(ssh);
        end_state = SS_FAILED;
        snprintf(end_text, sizeof end_text, "远端拒绝分配终端 (pty-req): %s", em ? em : "未知错误");
        free(em);
        goto cleanup;
    }
    if (s->profile.forward_x11) {
        const char *disp = s->profile.x11_display[0] ? s->profile.x11_display : PLEX_X11_DISPLAY_DEFAULT;
        X11Display xd;
        char xerr[128] = "";
        if (!x11_parse_display(disp, &xd, xerr, sizeof xerr)) {
            end_state = SS_FAILED;
            snprintf(end_text, sizeof end_text, "X11 转发配置无效: %s", xerr[0] ? xerr : "X DISPLAY 格式无效");
            goto cleanup;
        }
        if (libssh2_channel_x11_req_ex(channel, 0, NULL, NULL, xd.screen) != 0) {
            char *em = ssh_errmsg(ssh);
            end_state = SS_FAILED;
            snprintf(end_text, sizeof end_text, "远端拒绝 X11 转发请求: %s", em ? em : "未知错误");
            free(em);
            goto cleanup;
        }
    }
    if (libssh2_channel_shell(channel) != 0) {
        char *em = ssh_errmsg(ssh);
        end_state = SS_FAILED;
        snprintf(end_text, sizeof end_text, "无法启动远端 shell: %s", em ? em : "未知错误");
        free(em);
        goto cleanup;
    }

    libssh2_session_set_blocking(ssh, 0);
    libssh2_keepalive_config(ssh, 1, 30);
    sh = shared_create(ssh, sock);
    if (s->profile.x11_display[0]) str_copy(sh->x11_display, sizeof sh->x11_display, s->profile.x11_display);
    *libssh2_session_abstract(ssh) = sh;
    sock = INVALID_SOCKET;
    ssh = NULL;
    publish_sock(s, INVALID_SOCKET);
    EnterCriticalSection(&s->cs);
    s->shared = sh;
    LeaveCriticalSection(&s->cs);
    InterlockedExchange(&s->connected, 1);
    set_state(s, SS_CONNECTED, NULL);

    start_auto_log(s);
    login_script_begin(s);

connected:
    s->sii_allowed = s->profile.cmd_detect_mode == PLEX_CMD_DETECT_OSC133;
    s->sii_sent = false;
    s->sii_connect_ms = now_ms();
    s->sii_last_out_ms = 0;
    shell_intro_filter_reset(&s->sii_filter);
    prompt_detect_reset(&s->pcmd);
    fwd_apply_profile_rules(s, sh);
    ZmodemIo zio;
    zio.s = s;
    zio.out = &out;
    zio.last_progress_ms = 0;
    zio.speed_last_ms = 0;
    zio.speed_last_done = 0;
    zio.speed_bps = 0.0;
    s->zm_scanning = true;
    zm_reset_scan(s);
    s->zm_suppress_until = 0;

    uint64_t last_keepalive = now_ms();
    while (!is_cancelled(s)) {
        bool progress = false;

        {
            bool dead = false;
            int dstate = SS_DISCONNECTED;
            char dtext[768] = "";
            EnterCriticalSection(&sh->cs);
            if (InterlockedCompareExchange(&sh->dead, 0, 0)) {
                dead = true;
                dstate = sh->dead_state ? sh->dead_state : SS_FAILED;
                str_copy(dtext, sizeof dtext, sh->dead_text[0] ? sh->dead_text : "连接已断开");
            }
            LeaveCriticalSection(&sh->cs);
            if (dead) {
                end_state = dstate;
                str_copy(end_text, sizeof end_text, dtext);
                goto loop_done;
            }
        }

        /* 1. Drain remote output. */
        for (;;) {
            ssize_t n = 0;
            bool have_data = false;
            int read_err = 0;
            char err_text[768] = "";
            EnterCriticalSection(&sh->cs);
            if (InterlockedCompareExchange(&sh->dead, 0, 0)) {
                read_err = 4;
                end_state = sh->dead_state ? sh->dead_state : SS_FAILED;
                str_copy(err_text, sizeof err_text, sh->dead_text[0] ? sh->dead_text : "连接已断开");
            } else {
                n = libssh2_channel_read(channel, rbuf, sizeof rbuf);
                if (n > 0) {
                    have_data = true;
                } else if (n == LIBSSH2_ERROR_EAGAIN) {
                    read_err = 0;
                } else if (n == 0) {
                    /* Non-blocking libssh2_channel_read() returns 0 once the remote
                       sent EOF or closed the channel. Do not gate this on
                       libssh2_channel_eof(): it masks EOF while any unread packet
                       (for example EXTENDED_DATA/stderr) is still queued, which
                       leaves the session stuck after the remote shell exits. */
                    read_err = 1;
                } else {
                    read_err = 2;
                    if (!is_cancelled(s)) {
                        char *em = ssh_errmsg(sh->ssh);
                        end_state = SS_FAILED;
                        snprintf(err_text, sizeof err_text, "读取远端数据失败: %s", em ? em : "未知错误");
                        free(em);
                        shared_mark_dead_locked(sh, SS_FAILED, err_text);
                    }
                }
            }
            LeaveCriticalSection(&sh->cs);
            if (have_data) {
                progress = true;
                zm_process_stream(s, (const unsigned char *)rbuf, (size_t)n, &tmp, &out, &zio);
                if (out.len - out.off > 131072) break;
                continue;
            }
            if (read_err == 0) break;
            if (read_err == 1) {
                end_state = SS_DISCONNECTED;
                str_copy(end_text, sizeof end_text, "远端已关闭连接");
                goto loop_done;
            }
            if (read_err == 4) {
                str_copy(end_text, sizeof end_text, err_text);
                goto loop_done;
            }
            if (!is_cancelled(s)) {
                end_state = SS_FAILED;
                str_copy(end_text, sizeof end_text, err_text);
            }
            goto loop_done;
        }

        /* 1b. Drive outgoing ZMODEM data. */
        if (s->zm && zmodem_role(s->zm) == 1) {
            while (out.len - out.off < 131072 && zmodem_pump(s->zm)) progress = true;
            zm_settle_finished(s);
        }

        /* 1c. Stop discarding if remote stopped sending mid-drain. */
        if (s->zm && zmodem_draining(s->zm) && s->zm_drain_last_ms &&
            now_ms() - s->zm_drain_last_ms >= 2000) {
            zmodem_stop_drain(s->zm);
            zm_settle_finished(s);
        }
        zm_check_fin_timeout(s);
        zm_flush_stale_scan(s, &tmp, &out);
        sii_pump_timeout(s, &tmp, &out);

        /* 2. Queue resize requests. */
        bool rp = false;
        int rcols = 0, rrows = 0;
        unsigned rgen = 0;
        EnterCriticalSection(&s->cs);
        if (s->resize_pending) {
            rp = true;
            rcols = s->resize_cols;
            rrows = s->resize_rows;
            rgen = s->resize_gen;
        }
        LeaveCriticalSection(&s->cs);
        if (rp) {
            int rr;
            EnterCriticalSection(&sh->cs);
            if (InterlockedCompareExchange(&sh->dead, 0, 0)) rr = LIBSSH2_ERROR_SOCKET_DISCONNECT;
            else rr = libssh2_channel_request_pty_size_ex(channel, rcols, rrows, 0, 0);
            LeaveCriticalSection(&sh->cs);
            if (rr == 0) {
                EnterCriticalSection(&s->cs);
                if (s->resize_gen == rgen) s->resize_pending = false;
                LeaveCriticalSection(&s->cs);
                progress = true;
            } else if (rr != LIBSSH2_ERROR_EAGAIN) {
                EnterCriticalSection(&s->cs);
                if (s->resize_gen == rgen) s->resize_pending = false;
                LeaveCriticalSection(&s->cs);
            }
        }

        /* 3. Send queued input (suppressed while ZMODEM is active). */
        bool zm_abort_req = false;
        EnterCriticalSection(&s->cs);
        if (s->input_len) {
            if (s->zm) {
                if (memchr(s->input, 0x03, s->input_len)) zm_abort_req = true;
                s->input_len = 0;
            } else {
                pcmd_on_input(s, s->input, s->input_len);
                ob_append(&out, s->input, s->input_len);
                s->input_len = 0;
                progress = true;
            }
        }
        LeaveCriticalSection(&s->cs);
        if (zm_abort_req && s->zm && !zmodem_finished(s->zm)) {
            zmodem_abort(s->zm, "已取消 ZMODEM 传输");
            zm_settle_finished(s);
            progress = true;
        }

        /* 2b. One-time OSC 133 shell integration bootstrap for interactive SSH shells. */
        if (s->sii_allowed && !s->sii_sent && !s->login_script_active && !s->zm) {
            uint64_t now = now_ms();
            bool user_typed = InterlockedCompareExchange(&s->sii_user_input, 0, 0) != 0;
            if (user_typed) {
                s->sii_sent = true;
            } else {
                /* Wait for the shell prompt to appear so we do not inject while
                   the remote shell is still loading (its input queue would be
                   echoed by the tty and then again by the line editor). */
                bool prompt_ready = term_cursor_line_has_text(s->term);
                bool idle_prompt = s->sii_last_out_ms &&
                                   now >= s->sii_last_out_ms + 180 &&
                                   now >= s->sii_connect_ms + 180;
                bool idle_fallback = s->sii_last_out_ms
                                         ? now >= s->sii_last_out_ms + 2500
                                         : now >= s->sii_connect_ms + 3000;
                if ((prompt_ready && idle_prompt) || idle_fallback) {
                    size_t clen = strlen(PLEX_SHELL_INTEGRATION_CMD);
                    ob_append(&out, " ", 1);
                    ob_append(&out, PLEX_SHELL_INTEGRATION_CMD, clen);
                    ob_append(&out, "\r", 1);
                    shell_intro_filter_begin(&s->sii_filter, PLEX_SHELL_INTEGRATION_CMD, now, 5000);
                    s->sii_sent = true;
                    progress = true;
                }
            }
        }
        zm_poll_upload_req(s, &out);
        login_script_tick(s, &out);
        pcmd_tick(s);
        while (out.off < out.len) {
            ssize_t wn = 0;
            int wr = 0; /* 0 = EAGAIN/would block, 1 = wrote data, 2 = fatal */
            char werr[768] = "";
            EnterCriticalSection(&sh->cs);
            if (InterlockedCompareExchange(&sh->dead, 0, 0)) {
                wr = 2;
                if (!is_cancelled(s)) {
                    end_state = sh->dead_state ? sh->dead_state : SS_FAILED;
                    str_copy(werr, sizeof werr, sh->dead_text[0] ? sh->dead_text : "连接已断开");
                }
            } else {
                wn = libssh2_channel_write(channel, out.data + out.off, out.len - out.off);
                if (wn > 0) {
                    wr = 1;
                } else if (wn == LIBSSH2_ERROR_EAGAIN || wn == 0) {
                    wr = 0;
                } else {
                    wr = 2;
                    if (!is_cancelled(s)) {
                        char *em = ssh_errmsg(sh->ssh);
                        end_state = SS_FAILED;
                        snprintf(werr, sizeof werr, "发送数据失败: %s", em ? em : "未知错误");
                        free(em);
                        shared_mark_dead_locked(sh, SS_FAILED, werr);
                    }
                }
            }
            LeaveCriticalSection(&sh->cs);
            if (wr == 1) {
                out.off += (size_t)wn;
                progress = true;
                if (out.off == out.len) {
                    out.off = 0;
                    out.len = 0;
                }
            } else if (wr == 0) {
                break;
            } else {
                if (!is_cancelled(s)) {
                    end_state = SS_FAILED;
                    str_copy(end_text, sizeof end_text, werr[0] ? werr : "发送数据失败");
                }
                goto loop_done;
            }
        }

        /* 4. Keepalive. */
        fwd_pump_shared(sh);
        x11_pump_shared(sh);
        if (now_ms() - last_keepalive >= 1000) {
            last_keepalive = now_ms();
            bool ka_dead = false;
            bool ka_fail = false;
            EnterCriticalSection(&sh->cs);
            if (InterlockedCompareExchange(&sh->dead, 0, 0)) {
                ka_dead = true;
                end_state = sh->dead_state ? sh->dead_state : SS_FAILED;
                str_copy(end_text, sizeof end_text, sh->dead_text[0] ? sh->dead_text : "连接已断开");
            } else {
                uint64_t now = now_ms();
                if (now - sh->last_keepalive >= 1000) {
                    sh->last_keepalive = now;
                    int next = 0;
                    int kr = libssh2_keepalive_send(sh->ssh, &next);
                    if (kr < 0 && libssh2_session_last_errno(sh->ssh) != LIBSSH2_ERROR_EAGAIN) {
                        ka_fail = true;
                        if (!is_cancelled(s)) {
                            end_state = SS_FAILED;
                            str_copy(end_text, sizeof end_text, "连接已断开（Keepalive 失败）");
                            shared_mark_dead_locked(sh, SS_FAILED, end_text);
                        }
                    }
                }
            }
            LeaveCriticalSection(&sh->cs);
            if (ka_dead) goto loop_done;
            if (ka_fail) {
                if (!is_cancelled(s)) goto loop_done;
            }
        }

        bool pending_out = out.off < out.len || rp || (s->zm && zmodem_role(s->zm) == 1);
        (void)progress;
        HANDLE waits[64];
        DWORD nw = 0;
        waits[nw++] = s->wake_event;
        waits[nw++] = s->cancel_event;
        bool truncated = false;
        EnterCriticalSection(&sh->cs);
        nw += shared_collect_wait_handles_locked(sh, waits + nw, 64 - nw, &truncated);
        LONG shared_refs = sh->refs;
        bool fwd_active = sh->fwd_conns != NULL;
        LeaveCriticalSection(&sh->cs);
        DWORD wait_ms;
        if (s->zm) wait_ms = 50;
        else if (pending_out || truncated || shared_refs > 1 || fwd_active) wait_ms = 5;
        else if (s->zm_scan_state != 0) wait_ms = 10;
        else if ((s->sii_allowed && !s->sii_sent) || shell_intro_filter_active(&s->sii_filter)) wait_ms = 20;
        else if (s->login_script_active) wait_ms = 20;
        else wait_ms = 200;
        unsigned pcmd_wait = 0;
        if (prompt_detect_wait_ms(&s->pcmd, now_ms(), &pcmd_wait) && pcmd_wait < wait_ms) wait_ms = pcmd_wait;
        WaitForMultipleObjects(nw, waits, FALSE, wait_ms);
        shared_clear_net_events(sh);
    }
    end_state = SS_DISCONNECTED;
    if (end_text[0] == 0) str_copy(end_text, sizeof end_text, "已断开连接");

loop_done:
    InterlockedExchange(&s->connected, 0);
    if (is_cancelled(s) && end_state == SS_FAILED) {
        end_state = SS_DISCONNECTED;
        str_copy(end_text, sizeof end_text, "已断开连接");
    }

cleanup:
    InterlockedExchange(&s->connected, 0);
    if (end_text[0] == 0) str_copy(end_text, sizeof end_text, "已断开连接");
    if (s->zm) {
        if (zmodem_waiting_fin_oo(s->zm)) zmodem_finish_fin_oo(s->zm);
        if (!zmodem_finished(s->zm)) zmodem_abort(s->zm, "连接已关闭，ZMODEM 传输已中止");
        Zmodem *z = s->zm;
        s->zm = NULL;
        InterlockedExchange(&s->zm_busy, 0);
        if (!s->zm_done_posted) {
            post_zmodem_event(s, PLEX_ZMODEM_EV_DONE, zmodem_succeeded(z) ? 1 : 0, zmodem_message(z), NULL, 0, 0, 0);
        }
        s->zm_done_posted = false;
        s->zm_drain_last_ms = 0;
        s->zm_fin_oo_since = 0;
        zmodem_destroy(z);
    }
    logger_stop(s->logger);
    free(out.data);
    sb_free(&tmp);
    /* Notify the UI before the best-effort SSH teardown so a slow or
       half-closed server can never leave the window stuck in "connected". */
    set_state(s, end_state, end_text);
    if (sh) {
        shared_close_channel(sh, channel);
        channel = NULL;
        EnterCriticalSection(&s->cs);
        if (s->shared == sh) s->shared = NULL;
        LeaveCriticalSection(&s->cs);
        publish_sock(s, INVALID_SOCKET);
        shared_release(sh);
        sh = NULL;
        sock = INVALID_SOCKET;
        ssh = NULL;
    }
    if (ssh) {
        /* Bound blocking libssh2 waits (default timeout 0 waits forever). */
        libssh2_session_set_timeout(ssh, 500);
        libssh2_session_set_blocking(ssh, 1);
        DWORD short_to = 500;
        SOCKET cs2 = current_sock(s);
        if (cs2 != INVALID_SOCKET) {
            setsockopt(cs2, SOL_SOCKET, SO_RCVTIMEO, (const char *)&short_to, sizeof short_to);
            setsockopt(cs2, SOL_SOCKET, SO_SNDTIMEO, (const char *)&short_to, sizeof short_to);
        }
        if (channel) {
            libssh2_channel_send_eof(channel);
            libssh2_channel_close(channel);
            libssh2_channel_free(channel);
            channel = NULL;
        }
        libssh2_session_disconnect_ex(ssh, SSH_DISCONNECT_BY_APPLICATION, "bye", "en");
        libssh2_session_free(ssh);
        ssh = NULL;
    }
    sock = current_sock(s);
    if (sock != INVALID_SOCKET) {
        publish_sock(s, INVALID_SOCKET);
        closesocket(sock);
    }
    return 0;
}
