#include "ssh/session.h"
#include "core/logger.h"
#include "core/known_hosts.h"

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
    char prompt_answer[512];

    /* One-shot password supplied by the UI (local shell retry prompt). */
    char pw_override[512];
    bool has_pw_override;
    volatile LONG pw_auth_failed;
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

Session *session_create(const Profile *profile, const Config *cfg, HWND notify) {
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
    return s;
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
    SecureZeroMemory(s->pw_override, sizeof s->pw_override);
    term_destroy(s->term);
    logger_destroy(s->logger);
    free(s->input);
    if (s->wake_event) CloseHandle(s->wake_event);
    if (s->cancel_event) CloseHandle(s->cancel_event);
    if (s->prompt_event) CloseHandle(s->prompt_event);
    DeleteCriticalSection(&s->cs);
    DeleteCriticalSection(&s->prompt_cs);
    free(s);
}

void session_send(Session *s, const char *data, size_t len) {
    if (!s || !data || !len) return;
    if (!InterlockedCompareExchange(&s->connected, 0, 0)) return;
    EnterCriticalSection(&s->cs);
    if (s->input_len + len > s->input_cap) {
        size_t ncap = s->input_cap ? s->input_cap : 4096;
        while (ncap < s->input_len + len) ncap *= 2;
        s->input = xrealloc(s->input, ncap);
        s->input_cap = ncap;
    }
    memcpy(s->input + s->input_len, data, len);
    s->input_len += len;
    LeaveCriticalSection(&s->cs);
    SetEvent(s->wake_event);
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

static SOCKET tcp_connect(Session *s, char *err, size_t err_cap) {
    char portstr[16];
    snprintf(portstr, sizeof portstr, "%d", s->profile.port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    struct addrinfo *res = NULL;
    int gai = getaddrinfo(s->profile.host, portstr, &hints, &res);
    if (gai != 0 || !res) {
        snprintf(err, err_cap, "无法解析主机名 \"%s\"", s->profile.host);
        return INVALID_SOCKET;
    }
    SOCKET result = INVALID_SOCKET;
    int last_err = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        if (is_cancelled(s)) break;
        SOCKET sock = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (sock == INVALID_SOCKET) {
            last_err = WSAGetLastError();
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
                        last_err = soerr;
                    }
                    break;
                }
            }
            if (!ok && !last_err && !is_cancelled(s)) last_err = WSAETIMEDOUT;
        } else {
            last_err = WSAGetLastError();
        }
        if (ok) {
            nb = 0;
            ioctlsocket(sock, FIONBIO, &nb);
            DWORD timeout = 20000;
            setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof timeout);
            setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof timeout);
            BOOL nodelay = TRUE;
            setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof nodelay);
            result = sock;
            break;
        }
        publish_sock(s, INVALID_SOCKET);
        closesocket(sock);
        if (is_cancelled(s)) break;
    }
    freeaddrinfo(res);
    if (result == INVALID_SOCKET && !is_cancelled(s)) {
        if (last_err == WSAETIMEDOUT) snprintf(err, err_cap, "连接 %s:%d 超时", s->profile.host, s->profile.port);
        else if (last_err == WSAECONNREFUSED) snprintf(err, err_cap, "连接被拒绝: %s:%d", s->profile.host, s->profile.port);
        else snprintf(err, err_cap, "无法连接 %s:%d (Winsock 错误 %d)", s->profile.host, s->profile.port, last_err);
    }
    return result;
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

static void tel_emit(Session *s, const char *data, size_t n, OutBuf *out, StrBuf *tmp) {
    if (!n) return;
    logger_feed(s->logger, data, n);
    term_feed(s->term, data, n);
    char title[512];
    if (term_take_title(s->term, title, sizeof title)) post_event(s, SEV_TITLE, 0, 0, title);
    if (term_take_bell(s->term)) post_event(s, SEV_BELL, 0, 0, NULL);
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
                                        tel_emit(s, data, (size_t)dlen, &out, &tmp);
                                        dlen = 0;
                                    }
                                }
                            }
                            break;
                        case 1:
                            if (b == TEL_IAC) {
                                data[dlen++] = (char)TEL_IAC;
                                if (dlen == (int)sizeof data) {
                                    tel_emit(s, data, (size_t)dlen, &out, &tmp);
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
                        tel_emit(s, data, (size_t)dlen, &out, &tmp);
                        dlen = 0;
                    }
                }
                if (dlen) {
                    tel_emit(s, data, (size_t)dlen, &out, &tmp);
                    dlen = 0;
                }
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

        EnterCriticalSection(&s->cs);
        if (s->input_len) {
            tel_append(&out, (const unsigned char *)s->input, s->input_len);
            s->input_len = 0;
        }
        LeaveCriticalSection(&s->cs);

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
        WaitForSingleObject(s->wake_event, out.off < out.len ? 2 : 12);
    }
    *end_state = SS_DISCONNECTED;
    str_copy(end_text, end_cap, "已断开连接");

done:
    if (is_cancelled(s) && *end_state == SS_FAILED) {
        *end_state = SS_DISCONNECTED;
        str_copy(end_text, end_cap, "已断开连接");
    }
    free(out.data);
    sb_free(&tmp);
}

static unsigned __stdcall worker_main(void *arg) {
    Session *s = (Session *)arg;
    LIBSSH2_SESSION *ssh = NULL;
    LIBSSH2_CHANNEL *channel = NULL;
    SOCKET sock = INVALID_SOCKET;
    char err[768] = "";
    int end_state = SS_DISCONNECTED;
    char end_text[768] = "";
    OutBuf out = {0};
    StrBuf tmp = {0};
    sb_init(&tmp);
    char rbuf[32768];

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
    if (libssh2_channel_shell(channel) != 0) {
        char *em = ssh_errmsg(ssh);
        end_state = SS_FAILED;
        snprintf(end_text, sizeof end_text, "无法启动远端 shell: %s", em ? em : "未知错误");
        free(em);
        goto cleanup;
    }

    libssh2_session_set_blocking(ssh, 0);
    libssh2_keepalive_config(ssh, 1, 30);
    InterlockedExchange(&s->connected, 1);
    set_state(s, SS_CONNECTED, NULL);

    start_auto_log(s);

    uint64_t last_keepalive = now_ms();
    while (!is_cancelled(s)) {
        bool progress = false;

        /* 1. Drain remote output. */
        for (;;) {
            ssize_t n = libssh2_channel_read(channel, rbuf, sizeof rbuf);
            if (n > 0) {
                progress = true;
                logger_feed(s->logger, rbuf, (size_t)n);
                term_feed(s->term, rbuf, (size_t)n);
                char title[512];
                if (term_take_title(s->term, title, sizeof title)) {
                    post_event(s, SEV_TITLE, 0, 0, title);
                }
                if (term_take_bell(s->term)) post_event(s, SEV_BELL, 0, 0, NULL);
                term_drain_output(s->term, &tmp);
                if (tmp.len) {
                    ob_append(&out, tmp.data, tmp.len);
                    sb_clear(&tmp);
                }
                mark_dirty(s);
                if ((size_t)n < sizeof rbuf) continue;
            } else if (n == LIBSSH2_ERROR_EAGAIN) {
                break;
            } else if (n == 0) {
                /* Non-blocking libssh2_channel_read() returns 0 once the remote
                   sent EOF or closed the channel. Do not gate this on
                   libssh2_channel_eof(): it masks EOF while any unread packet
                   (for example EXTENDED_DATA/stderr) is still queued, which
                   leaves the session stuck after the remote shell exits. */
                end_state = SS_DISCONNECTED;
                str_copy(end_text, sizeof end_text, "远端已关闭连接");
                goto loop_done;
            } else {
                if (!is_cancelled(s)) {
                    char *em = ssh_errmsg(ssh);
                    end_state = SS_FAILED;
                    snprintf(end_text, sizeof end_text, "读取远端数据失败: %s", em ? em : "未知错误");
                    free(em);
                }
                goto loop_done;
            }
        }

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
            int rr = libssh2_channel_request_pty_size_ex(channel, rcols, rrows, 0, 0);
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

        /* 3. Send queued input. */
        EnterCriticalSection(&s->cs);
        if (s->input_len) {
            ob_append(&out, s->input, s->input_len);
            s->input_len = 0;
            progress = true;
        }
        LeaveCriticalSection(&s->cs);
        while (out.off < out.len) {
            ssize_t wn = libssh2_channel_write(channel, out.data + out.off, out.len - out.off);
            if (wn > 0) {
                out.off += (size_t)wn;
                progress = true;
                if (out.off == out.len) {
                    out.off = 0;
                    out.len = 0;
                }
            } else if (wn == LIBSSH2_ERROR_EAGAIN || wn == 0) {
                break;
            } else {
                if (!is_cancelled(s)) {
                    char *em = ssh_errmsg(ssh);
                    end_state = SS_FAILED;
                    snprintf(end_text, sizeof end_text, "发送数据失败: %s", em ? em : "未知错误");
                    free(em);
                }
                goto loop_done;
            }
        }

        /* 4. Keepalive. */
        if (now_ms() - last_keepalive >= 1000) {
            last_keepalive = now_ms();
            int next = 0;
            int kr = libssh2_keepalive_send(ssh, &next);
            if (kr < 0 && libssh2_session_last_errno(ssh) != LIBSSH2_ERROR_EAGAIN) {
                if (!is_cancelled(s)) {
                    end_state = SS_FAILED;
                    str_copy(end_text, sizeof end_text, "连接已断开（Keepalive 失败）");
                }
                goto loop_done;
            }
        }

        bool pending_out = out.off < out.len || rp;
        (void)progress;
        WaitForSingleObject(s->wake_event, pending_out ? 2 : 12);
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
    logger_stop(s->logger);
    free(out.data);
    sb_free(&tmp);
    /* Notify the UI before the best-effort SSH teardown so a slow or
       half-closed server can never leave the window stuck in "connected". */
    set_state(s, end_state, end_text);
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
