#include "ui/app.h"
#include "ui/filebrowser.h"
#include "ui/notify.h"
#include "core/keymap.h"
#include "core/ping.h"
#include "core/style.h"
#include "core/util.h"
#include "term/term.h"

#include <imm.h>
#include <shellapi.h>
#include <windowsx.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <vterm_keycodes.h>

static const wchar_t *PANE_CLASS = L"PlexPane";

static void pane_refresh_frame(Pane *p);

/* ---------------- local shell ---------------- */

static bool pane_showing_local(Pane *p) {
    return p && p->local_term && (!p->session || p->state == SS_DISCONNECTED || p->state == SS_FAILED);
}

Term *pane_display_term(Pane *p) {
    if (!p) return NULL;
    if (pane_showing_local(p)) return p->local_term;
    if (p->session) return session_term(p->session);
    return p->local_term;
}

static void local_prompt_text(char *out, size_t cap) {
    wchar_t cwd[MAX_PATH];
    wchar_t drive_ch = L'c';
    DWORD n = GetCurrentDirectoryW(MAX_PATH, cwd);
    if (n > 0 && cwd[0]) drive_ch = cwd[0];
    if (drive_ch >= L'A' && drive_ch <= L'Z') drive_ch = (wchar_t)(drive_ch - L'A' + L'a');
    int d = (drive_ch < 127) ? (int)drive_ch : 'c';
    snprintf(out, cap, "[%c:\\~]$ ", d);
}

static void local_out(Pane *p, const char *s, size_t len) {
    if (!p || !p->local_term || !s || len == 0) return;
    term_feed(p->local_term, s, len);
}

static void local_puts(Pane *p, const char *s) {
    if (s) local_out(p, s, strlen(s));
}

static int cp_display_width(uint32_t cp) {
    if (cp == 0) return 0;
    if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) return 0;
    if ((cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) || (cp >= 0xAC00 && cp <= 0xD7A3) ||
        (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
        (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x20000 && cp <= 0x3FFFD)) {
        return 2;
    }
    return 1;
}

static int utf8_display_width(const char *s, int bytes) {
    int w = 0;
    int i = 0;
    while (i < bytes) {
        uint32_t cp = 0;
        int n = utf8_decode_one(s + i, (size_t)(bytes - i), &cp);
        if (n <= 0) {
            i++;
            w++;
            continue;
        }
        w += cp_display_width(cp);
        i += n;
    }
    return w;
}

static int utf8_prev_pos(const char *s, int pos) {
    if (pos <= 0) return 0;
    pos--;
    while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80) pos--;
    return pos;
}

static int utf8_next_pos(const char *s, int len, int pos) {
    if (pos >= len) return len;
    pos++;
    while (pos < len && ((unsigned char)s[pos] & 0xC0) == 0x80) pos++;
    return pos;
}

static void local_print_prompt(Pane *p) {
    char prompt[64];
    local_prompt_text(prompt, sizeof prompt);
    local_puts(p, prompt);
    pane_invalidate(p);
}

static void local_reset_line(Pane *p) {
    p->local_len = 0;
    p->local_pos = 0;
    p->local_line[0] = 0;
}

static void local_password_append_cp(Pane *p, uint32_t cp) {
    if (!p || !p->pw_retry) return;
    char tmp[4];
    int n = utf8_encode(cp, tmp);
    if (n <= 0) return;
    if (p->pw_retry_len + n >= (int)sizeof p->pw_retry_buf) return;
    memcpy(p->pw_retry_buf + p->pw_retry_len, tmp, (size_t)n);
    p->pw_retry_len += n;
    p->pw_retry_buf[p->pw_retry_len] = 0;
}

static void local_password_backspace(Pane *p) {
    if (!p || !p->pw_retry || p->pw_retry_len <= 0) return;
    int prev = utf8_prev_pos(p->pw_retry_buf, p->pw_retry_len);
    SecureZeroMemory(p->pw_retry_buf + prev, (size_t)(p->pw_retry_len - prev));
    p->pw_retry_len = prev;
    p->pw_retry_buf[prev] = 0;
}

static void local_password_begin(Pane *p) {
    if (!p || !p->local_term) return;
    p->pw_retry = true;
    p->pw_retry_len = 0;
    p->pw_retry_buf[0] = 0;
    p->high_surrogate = 0;
    local_reset_line(p);
    p->local_hist_pos = -1;
    p->scroll_offset = 0;
    p->sel_active = false;
    p->dragging = false;
    p->sel_anchor_set = false;
    local_puts(p, "\r\nPermission denied, please try again.\r\n");
    char prompt[320];
    const char *u = p->profile.username[0] ? p->profile.username : "user";
    const char *h = p->profile.host[0] ? p->profile.host : "";
    _snprintf(prompt, sizeof prompt, "%s@%s's password: ", u, h);
    prompt[sizeof prompt - 1] = 0;
    local_puts(p, prompt);
    pane_invalidate(p);
}

static void local_password_cancel(Pane *p) {
    if (!p || !p->pw_retry) return;
    p->pw_retry = false;
    SecureZeroMemory(p->pw_retry_buf, sizeof p->pw_retry_buf);
    p->pw_retry_len = 0;
    p->high_surrogate = 0;
    local_puts(p, "^C\r\n");
    local_reset_line(p);
    p->local_hist_pos = -1;
    local_print_prompt(p);
    pane_invalidate(p);
}

static void local_password_submit(Pane *p) {
    if (!p || !p->pw_retry) return;
    p->pw_retry = false;
    local_puts(p, "\r\n");
    SecureZeroMemory(p->pw_override, sizeof p->pw_override);
    int n = p->pw_retry_len;
    if (n > (int)sizeof p->pw_override - 1) n = (int)sizeof p->pw_override - 1;
    memcpy(p->pw_override, p->pw_retry_buf, (size_t)n);
    p->pw_override[n] = 0;
    p->pw_override_pending = true;
    SecureZeroMemory(p->pw_retry_buf, sizeof p->pw_retry_buf);
    p->pw_retry_len = 0;
    p->high_surrogate = 0;
    Profile *prof = xcalloc(1, sizeof *prof);
    if (!prof) {
        p->pw_override_pending = false;
        SecureZeroMemory(p->pw_override, sizeof p->pw_override);
        local_print_prompt(p);
        pane_invalidate(p);
        return;
    }
    profile_copy(prof, &p->profile);
    App_ConnectPane(p, prof);
    free(prof);
    pane_invalidate(p);
}

static void local_redraw(Pane *p) {
    if (!p || !p->local_term) return;
    char prompt[64];
    local_prompt_text(prompt, sizeof prompt);
    StrBuf sb;
    sb_init(&sb);
    sb_append_str(&sb, "\r\x1b[K");
    sb_append_str(&sb, prompt);
    sb_append(&sb, p->local_line, (size_t)p->local_len);
    int tail = utf8_display_width(p->local_line + p->local_pos, p->local_len - p->local_pos);
    if (tail > 0) sb_appendf(&sb, "\x1b[%dD", tail);
    term_feed(p->local_term, sb.data, sb.len);
    sb_free(&sb);
    pane_invalidate(p);
}

static void local_insert_utf8(Pane *p, const char *s, int n) {
    if (!p || n <= 0) return;
    if (p->local_len + n >= (int)sizeof p->local_line) return;
    memmove(p->local_line + p->local_pos + n, p->local_line + p->local_pos, (size_t)(p->local_len - p->local_pos));
    memcpy(p->local_line + p->local_pos, s, (size_t)n);
    p->local_len += n;
    p->local_pos += n;
    p->local_line[p->local_len] = 0;
}

static void local_insert_cp(Pane *p, uint32_t cp) {
    if (!p || !pane_showing_local(p)) return;
    if (p->pw_retry) {
        local_password_append_cp(p, cp);
        return;
    }
    char tmp[4];
    int n = utf8_encode(cp, tmp);
    if (n <= 0) return;
    local_insert_utf8(p, tmp, n);
    local_redraw(p);
    if (p->scroll_offset != 0) {
        p->scroll_offset = 0;
        pane_invalidate(p);
    }
}

static void local_history_add(Pane *p, const char *line) {
    if (!line || !line[0]) return;
    if (p->local_hist_count > 0 && strcmp(p->local_hist[p->local_hist_count - 1], line) == 0) return;
    if (p->local_hist_count >= 32) {
        memmove(p->local_hist[0], p->local_hist[1], sizeof p->local_hist[0] * 31);
        p->local_hist_count = 31;
    }
    str_copy(p->local_hist[p->local_hist_count++], sizeof p->local_hist[0], line);
}

static void local_history_prev(Pane *p) {
    if (p->local_hist_count == 0) return;
    if (p->local_hist_pos < 0) {
        str_copy(p->local_hist_saved, sizeof p->local_hist_saved, p->local_line);
        p->local_hist_pos = p->local_hist_count;
    }
    if (p->local_hist_pos > 0) p->local_hist_pos--;
    str_copy(p->local_line, sizeof p->local_line, p->local_hist[p->local_hist_pos]);
    p->local_len = (int)strlen(p->local_line);
    p->local_pos = p->local_len;
    local_redraw(p);
}

static void local_history_next(Pane *p) {
    if (p->local_hist_pos < 0) return;
    if (p->local_hist_pos < p->local_hist_count - 1) {
        p->local_hist_pos++;
        str_copy(p->local_line, sizeof p->local_line, p->local_hist[p->local_hist_pos]);
    } else {
        p->local_hist_pos = -1;
        str_copy(p->local_line, sizeof p->local_line, p->local_hist_saved);
    }
    p->local_len = (int)strlen(p->local_line);
    p->local_pos = p->local_len;
    local_redraw(p);
}

static void local_clear_term(Pane *p) {
    if (!p || !p->local_term) return;
    term_destroy(p->local_term);
    int rows = p->rows > 0 ? p->rows : 24;
    int cols = p->cols > 0 ? p->cols : 80;
    p->local_term = term_create(rows, cols, g_app.cfg ? g_app.cfg->scrollback_lines : 2000);
    if (p->local_term) term_apply_theme_of(p->local_term, pane_theme(p));
    p->scroll_offset = 0;
    p->sel_active = false;
    p->dragging = false;
    p->sel_anchor_set = false;
}

static bool folder_seen(char folders[][128], int count, const char *f) {
    for (int j = 0; j < count; j++) {
        if (str_ieq(folders[j], f)) return true;
    }
    return false;
}

static void sb_append_padded(StrBuf *sb, const char *s, int width) {
    if (!s) s = "";
    sb_append_str(sb, s);
    int w = utf8_display_width(s, (int)strlen(s));
    for (int i = w; i < width; i++) sb_append_c(sb, ' ');
    sb_append_str(sb, "  ");
}

/* ---------------- local shell ping (ICMP, worker thread) ---------------- */

typedef struct {
    unsigned gen;
    bool done;
    char *text;
} LocalPingMsg;

typedef struct {
    HWND hwnd;
    HANDLE cancel;
    unsigned gen;
    PingOptions opts;
} LocalPingJob;

typedef struct {
    HWND hwnd;
    unsigned gen;
} LocalPingPost;

static void local_ping_post(HWND hwnd, unsigned gen, bool done, char *text) {
    if (!hwnd) {
        free(text);
        return;
    }
    LocalPingMsg *m = xcalloc(1, sizeof *m);
    if (!m) {
        free(text);
        return;
    }
    m->gen = gen;
    m->done = done;
    m->text = text;
    if (!PostMessageW(hwnd, PLEX_WM_LOCAL_PING, 0, (LPARAM)m)) {
        free(m->text);
        free(m);
    }
}

static void local_ping_line_cb(void *ctx, const char *text) {
    LocalPingPost *pp = (LocalPingPost *)ctx;
    if (!pp || !text) return;
    size_t n = strlen(text);
    char *copy = xmalloc(n + 1);
    if (!copy) return;
    memcpy(copy, text, n + 1);
    local_ping_post(pp->hwnd, pp->gen, false, copy);
}

static DWORD WINAPI local_ping_thread_proc(LPVOID arg) {
    LocalPingJob *job = (LocalPingJob *)arg;
    if (!job) return 0;
    LocalPingPost pp = {job->hwnd, job->gen};
    ping_run(&job->opts, job->cancel, local_ping_line_cb, &pp);
    if (job->cancel) CloseHandle(job->cancel);
    job->cancel = NULL;
    local_ping_post(job->hwnd, job->gen, true, NULL);
    free(job);
    return 0;
}

static void local_ping_abort(Pane *p) {
    if (!p) return;
    if (!p->local_ping_running && !p->local_ping_thread) return;
    p->local_ping_gen++;
    if (p->local_ping_cancel) SetEvent(p->local_ping_cancel);
    p->local_ping_cancel = NULL; /* owned and closed by the worker thread */
    if (p->local_ping_thread) {
        CloseHandle(p->local_ping_thread);
        p->local_ping_thread = NULL;
    }
    p->local_ping_running = false;
}

static bool local_cmd_ping(Pane *p, const char *args) {
    PingOptions opts;
    char err[320] = "";
    if (!ping_parse_args(args, &opts, err, sizeof err)) {
        local_puts(p, err);
        local_puts(p, "\r\n");
        return false;
    }
    if (p->local_ping_running) return false;
    HANDLE cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!cancel) {
        local_puts(p, "无法启动 ping。\r\n");
        return false;
    }
    LocalPingJob *job = xcalloc(1, sizeof *job);
    if (!job) {
        CloseHandle(cancel);
        local_puts(p, "无法启动 ping。\r\n");
        return false;
    }
    job->hwnd = p->hwnd;
    job->cancel = cancel;
    job->gen = p->local_ping_gen;
    job->opts = opts;
    DWORD tid = 0;
    HANDLE thread = CreateThread(NULL, 0, local_ping_thread_proc, job, 0, &tid);
    if (!thread) {
        free(job);
        CloseHandle(cancel);
        local_puts(p, "无法启动 ping。\r\n");
        return false;
    }
    p->local_ping_thread = thread;
    p->local_ping_cancel = cancel;
    p->local_ping_running = true;
    return true;
}

static void local_cmd_help(Pane *p) {
    local_puts(p,
               "可用命令:\r\n"
               "  list                列出保存的会话\r\n"
               "  ssh <host> [port]   直接连接主机（未指定的端口/用户名/密码等沿用名为 default 的会话，\r\n"
               "                      例如 ssh 192.168.23.6 或 ssh user@192.168.23.6 22）\r\n"
               "  telnet <host> [port] 使用 Telnet 协议连接主机（默认端口 23）\r\n"
               "  ping [-n 次数] <host> 测试主机是否可达（ICMP，默认 4 次；-w 可设超时毫秒）\r\n"
               "  open <名称|序号>    连接已保存的会话\r\n"
               "  clear               清除屏幕\r\n"
               "  new                 新建会话属性\r\n"
               "  reconnect           重新连接当前窗格的上次会话\r\n"
               "  quit, exit          关闭当前标签页（仅一个标签时关闭窗口）\r\n"
               "  Ctrl+D              退出本地 Shell（同 quit/exit）\r\n"
               "  help, ?             显示此帮助\r\n"
               "连接断开后会自动返回到本地 Shell。\r\n");
}

static void local_cmd_list(Pane *p) {
    Config *cfg = g_app.cfg;
    StrBuf sb;
    sb_init(&sb);
    sb_append_str(&sb, "Directory of PlexShell sessions\r\n\r\n");
    sb_append_str(&sb, "Name                 Host                    Protocol  User Name\r\n");
    sb_append_str(&sb, "--------------------------------------------------------------------\r\n");
    int n = cfg ? cfg->profile_count : 0;
    char folders[64][128];
    int fcount = 0;
    for (int i = 0; i < n; i++) {
        const char *f = cfg->profiles[i].folder;
        if (!f[0] || folder_seen(folders, fcount, f)) continue;
        if (fcount >= 64) break;
        str_copy(folders[fcount++], sizeof folders[0], f);
    }
    for (int j = 0; j < fcount; j++) {
        sb_appendf(&sb, "%s/\r\n", folders[j]);
    }
    if (fcount > 0) sb_append_str(&sb, "\r\n");
    if (n == 0) {
        sb_append_str(&sb, "(暂无保存的会话)\r\n");
    }
    for (int i = 0; i < n; i++) {
        const Profile *pr = &cfg->profiles[i];
        char hostbuf[320];
        int defport = pr->protocol == PLEX_PROTO_TELNET ? 23 : 22;
        if (pr->protocol == PLEX_PROTO_SERIAL) {
            str_copy(hostbuf, sizeof hostbuf, pr->serial_port[0] ? pr->serial_port : "COM1");
        } else if (pr->port && pr->port != defport) _snprintf(hostbuf, sizeof hostbuf, "%s:%d", pr->host, pr->port);
        else str_copy(hostbuf, sizeof hostbuf, pr->host);
        hostbuf[sizeof(hostbuf) - 1] = 0;
        sb_append_padded(&sb, pr->name[0] ? pr->name : "(未命名)", 20);
        sb_append_padded(&sb, hostbuf, 22);
        sb_append_padded(&sb, pr->protocol == PLEX_PROTO_TELNET ? "Telnet" : (pr->protocol == PLEX_PROTO_SERIAL ? "Serial" : "SSH"), 8);
        sb_append_str(&sb, pr->username[0] ? pr->username : "-");
        sb_append_str(&sb, "\r\n");
    }
    local_out(p, sb.data, sb.len);
    sb_free(&sb);
}

static const char *current_username(void) {
    static char name[128];
    if (name[0]) return name;
    wchar_t w[128];
    DWORD sz = (DWORD)(sizeof w / sizeof w[0]);
    if (GetUserNameW(w, &sz) && w[0]) {
        char *u = wide_to_utf8(w);
        if (u) {
            str_copy(name, sizeof name, u);
            free(u);
        }
    }
    if (!name[0]) str_copy(name, sizeof name, "root");
    return name;
}

static bool local_cmd_ssh(Pane *p, const char *args) {
    char toks[3][256];
    int nt = 0;
    const char *s = args;
    while (*s && nt < 3) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        int n = 0;
        while (*s && *s != ' ' && *s != '\t' && n < 255) toks[nt][n++] = *s++;
        toks[nt][n] = 0;
        nt++;
    }
    if (nt < 1 || nt > 2) {
        local_puts(p, "用法: ssh [user@]host [port]（未指定的参数沿用 default 会话）\r\n");
        return false;
    }
    char user[128] = "";
    char host[256] = "";
    const char *at = strrchr(toks[0], '@');
    if (at) {
        size_t ul = (size_t)(at - toks[0]);
        if (ul >= sizeof user) ul = sizeof user - 1;
        memcpy(user, toks[0], ul);
        user[ul] = 0;
        str_copy(host, sizeof host, at + 1);
    } else {
        str_copy(host, sizeof host, toks[0]);
    }
    if (!host[0]) {
        local_puts(p, "用法: ssh [user@]host [port]（未指定的参数沿用 default 会话）\r\n");
        return false;
    }
    Config *cfg = g_app.cfg;
    int def_idx = cfg ? config_find_profile_by_name(cfg, "default") : -1;
    int port = 22;
    if (def_idx >= 0 && cfg->profiles[def_idx].port >= 1 && cfg->profiles[def_idx].port <= 65535) {
        port = cfg->profiles[def_idx].port;
    }
    if (nt == 2) {
        char *end = NULL;
        long v = strtol(toks[1], &end, 10);
        if (!end || *end || v < 1 || v > 65535) {
            local_puts(p, "无效的端口号，端口范围应为 1-65535。\r\n");
            return false;
        }
        port = (int)v;
    }
    Profile *prof = xcalloc(1, sizeof *prof);
    if (!prof) return false;
    if (def_idx >= 0) {
        /* Inherit username, port, password and other settings from the "default" session. */
        profile_copy(prof, &cfg->profiles[def_idx]);
        str_copy(prof->host, sizeof prof->host, host);
        prof->port = port;
        if (!prof->username[0]) str_copy(prof->username, sizeof prof->username, current_username());
        prof->id[0] = 0;
        prof->folder[0] = 0;
    } else {
        profile_init_defaults(prof);
        str_copy(prof->host, sizeof prof->host, host);
        prof->port = port;
        str_copy(prof->username, sizeof prof->username, user[0] ? user : current_username());
        prof->auth_method = PLEX_AUTH_PASSWORD;
        prof->remember_password = false;
    }
    if (user[0]) str_copy(prof->username, sizeof prof->username, user);
    prof->protocol = PLEX_PROTO_SSH;
    _snprintf(prof->name, sizeof prof->name, "%s:%d", host, port);
    prof->name[sizeof(prof->name) - 1] = 0;
    App_ConnectPane(p, prof);
    free(prof);
    return true;
}

static bool local_cmd_telnet(Pane *p, const char *args) {
    char toks[2][256];
    int nt = 0;
    const char *s = args;
    for (; nt < 2; nt++) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        int n = 0;
        while (*s && *s != ' ' && *s != '\t' && n < 255) toks[nt][n++] = *s++;
        toks[nt][n] = 0;
    }
    if (nt < 1 || nt > 2 || !toks[0][0]) {
        local_puts(p, "用法: telnet <host> [port]（默认端口 23）\r\n");
        return false;
    }
    int port = 23;
    if (nt == 2) {
        char *end = NULL;
        long v = strtol(toks[1], &end, 10);
        if (!end || *end || v < 1 || v > 65535) {
            local_puts(p, "无效的端口号，端口范围应为 1-65535。\r\n");
            return false;
        }
        port = (int)v;
    }
    Profile *prof = xcalloc(1, sizeof *prof);
    if (!prof) return false;
    profile_init_defaults(prof);
    prof->protocol = PLEX_PROTO_TELNET;
    str_copy(prof->host, sizeof prof->host, toks[0]);
    prof->port = port;
    _snprintf(prof->name, sizeof prof->name, "%s:%d", toks[0], port);
    prof->name[sizeof(prof->name) - 1] = 0;
    App_ConnectPane(p, prof);
    free(prof);
    return true;
}

static bool local_cmd_open(Pane *p, const char *args) {
    char name[256] = "";
    int n = 0;
    while (*args == ' ' || *args == '\t') args++;
    while (*args && *args != ' ' && *args != '\t' && n < 255) name[n++] = *args++;
    name[n] = 0;
    if (!name[0]) {
        local_puts(p, "用法: open <会话名称|序号>\r\n");
        return false;
    }
    Config *cfg = g_app.cfg;
    if (!cfg || cfg->profile_count == 0) {
        local_puts(p, "没有保存的会话，请使用 new 创建或使用 ssh 直接连接。\r\n");
        return false;
    }
    int idx = -1;
    char *end = NULL;
    long num = strtol(name, &end, 10);
    if (end && *end == 0 && num >= 1 && num <= cfg->profile_count) {
        idx = (int)num - 1;
    } else {
        for (int i = 0; i < cfg->profile_count; i++) {
            if (str_ieq(cfg->profiles[i].name, name)) {
                idx = i;
                break;
            }
        }
    }
    if (idx < 0) {
        local_puts(p, "未找到会话: ");
        local_puts(p, name);
        local_puts(p, "\r\n");
        return false;
    }
    Profile *prof = xcalloc(1, sizeof *prof);
    if (!prof) return false;
    profile_copy(prof, &cfg->profiles[idx]);
    App_ConnectPane(p, prof);
    free(prof);
    return true;
}

static void local_request_exit(Pane *p) {
    if (!p || !p->hwnd) return;
    p->local_exit_pending = true;
    PostMessageW(g_app.main, PLEX_WM_LOCAL_EXIT, (WPARAM)p->hwnd, 0);
}

static void local_execute(Pane *p) {
    if (!p || !p->local_term || p->local_exit_pending || p->local_ping_running) return;
    char line[1024];
    memcpy(line, p->local_line, (size_t)p->local_len);
    line[p->local_len] = 0;
    local_puts(p, "\r\n");
    local_history_add(p, line);
    local_reset_line(p);
    p->local_hist_pos = -1;
    bool started = false;
    char *s = line;
    while (*s == ' ' || *s == '\t') s++;
    if (*s) {
        char *cmd = s;
        while (*s && *s != ' ' && *s != '\t') s++;
        if (*s) *s++ = 0;
        while (*s == ' ' || *s == '\t') s++;
        if (str_ieq(cmd, "help") || strcmp(cmd, "?") == 0) {
            local_cmd_help(p);
        } else if (str_ieq(cmd, "list") || str_ieq(cmd, "ls")) {
            local_cmd_list(p);
        } else if (str_ieq(cmd, "ssh")) {
            started = local_cmd_ssh(p, s);
        } else if (str_ieq(cmd, "telnet")) {
            started = local_cmd_telnet(p, s);
        } else if (str_ieq(cmd, "ping")) {
            started = local_cmd_ping(p, s);
        } else if (str_ieq(cmd, "open")) {
            started = local_cmd_open(p, s);
        } else if (str_ieq(cmd, "clear") || str_ieq(cmd, "cls")) {
            local_clear_term(p);
        } else if (str_ieq(cmd, "new")) {
            PostMessageW(g_app.main, WM_COMMAND, IDM_FILE_NEW_SESSION, 0);
        } else if (str_ieq(cmd, "reconnect")) {
            if (p->has_profile) {
                started = true;
                PostMessageW(g_app.main, WM_COMMAND, IDM_TOOLS_RECONNECT, 0);
            } else {
                local_puts(p, "没有可重新连接的会话。\r\n");
            }
        } else if (str_ieq(cmd, "quit") || str_ieq(cmd, "exit")) {
            local_request_exit(p);
            return;
        } else {
            local_puts(p, "未识别的命令: ");
            local_puts(p, cmd);
            local_puts(p, "\r\n输入 help 查看可用命令。\r\n");
        }
    }
    if (!started && p->local_term) local_print_prompt(p);
    pane_invalidate(p);
}

static void local_return(Pane *p, const char *msg) {
    if (!p || !p->local_term) return;
    p->pw_retry = false;
    SecureZeroMemory(p->pw_retry_buf, sizeof p->pw_retry_buf);
    p->pw_retry_len = 0;
    p->pw_override_pending = false;
    SecureZeroMemory(p->pw_override, sizeof p->pw_override);
    local_puts(p, "\r\n");
    if (msg && msg[0]) {
        char clean[1200];
        size_t n = 0;
        for (const char *q = msg; *q && n + 1 < sizeof clean; q++) {
            if (*q == '\r' || *q == '\n') {
                if (n == 0 || clean[n - 1] != ' ') clean[n++] = ' ';
            } else {
                clean[n++] = *q;
            }
        }
        clean[n] = 0;
        local_puts(p, clean);
        local_puts(p, "\r\n");
    }
    local_reset_line(p);
    p->local_hist_pos = -1;
    p->scroll_offset = 0;
    p->sel_active = false;
    p->dragging = false;
    p->sel_anchor_set = false;
    local_print_prompt(p);
    pane_invalidate(p);
}

static void local_greet(Pane *p) {
    local_puts(p, "PlexShell 本地 Shell。输入 help 查看可用命令，或双击左侧会话 / 输入 ssh 连接主机。\r\n");
    local_print_prompt(p);
}

static void local_backspace(Pane *p) {
    if (p->local_pos <= 0) return;
    int prev = utf8_prev_pos(p->local_line, p->local_pos);
    int n = p->local_pos - prev;
    memmove(p->local_line + prev, p->local_line + p->local_pos, (size_t)(p->local_len - p->local_pos));
    p->local_len -= n;
    p->local_pos = prev;
    p->local_line[p->local_len] = 0;
    local_redraw(p);
}

static void local_delete(Pane *p) {
    if (p->local_pos >= p->local_len) return;
    int next = utf8_next_pos(p->local_line, p->local_len, p->local_pos);
    int n = next - p->local_pos;
    memmove(p->local_line + p->local_pos, p->local_line + next, (size_t)(p->local_len - next));
    p->local_len -= n;
    p->local_line[p->local_len] = 0;
    local_redraw(p);
}

static bool local_on_keydown(Pane *p, WPARAM vk) {
    if (p->local_exit_pending) return true;
    if (p->local_ping_running) {
        switch (vk) {
            case VK_RETURN:
            case VK_BACK:
            case VK_DELETE:
            case VK_LEFT:
            case VK_RIGHT:
            case VK_HOME:
            case VK_END:
            case VK_UP:
            case VK_DOWN:
            case VK_TAB:
            case VK_ESCAPE:
                return true;
            default:
                return false;
        }
    }
    if (p->pw_retry) {
        switch (vk) {
            case VK_RETURN:
                local_password_submit(p);
                return true;
            case VK_BACK:
                local_password_backspace(p);
                return true;
            case VK_ESCAPE:
                local_password_cancel(p);
                return true;
            case VK_DELETE:
            case VK_LEFT:
            case VK_RIGHT:
            case VK_HOME:
            case VK_END:
            case VK_UP:
            case VK_DOWN:
            case VK_TAB:
                return true;
            default:
                /* Printable keys must reach WM_CHAR so they are added to the password buffer. */
                return false;
        }
    }
    switch (vk) {
        case VK_RETURN:
            local_execute(p);
            return true;
        case VK_BACK:
            local_backspace(p);
            return true;
        case VK_DELETE:
            local_delete(p);
            return true;
        case VK_LEFT:
            if (p->local_pos > 0) {
                p->local_pos = utf8_prev_pos(p->local_line, p->local_pos);
                local_redraw(p);
            }
            return true;
        case VK_RIGHT:
            if (p->local_pos < p->local_len) {
                p->local_pos = utf8_next_pos(p->local_line, p->local_len, p->local_pos);
                local_redraw(p);
            }
            return true;
        case VK_HOME:
            p->local_pos = 0;
            local_redraw(p);
            return true;
        case VK_END:
            p->local_pos = p->local_len;
            local_redraw(p);
            return true;
        case VK_UP:
            local_history_prev(p);
            return true;
        case VK_DOWN:
            local_history_next(p);
            return true;
        case VK_TAB:
        case VK_ESCAPE:
            return true;
        default:
            return false;
    }
}

static void local_on_char(Pane *p, wchar_t ch) {
    if (ch == 0 || p->local_exit_pending) return;
    if (p->local_ping_running) {
        if (ch == 0x03 && p->local_ping_cancel) SetEvent(p->local_ping_cancel);
        return;
    }
    if (p->pw_retry) {
        if (ch >= 1 && ch < 0x20) {
            switch (ch) {
                case 0x03:
                case 0x04:
                    local_password_cancel(p);
                    break;
                case 0x08:
                    local_password_backspace(p);
                    break;
                case 0x15:
                    SecureZeroMemory(p->pw_retry_buf, sizeof p->pw_retry_buf);
                    p->pw_retry_len = 0;
                    break;
                case 0x0D:
                case 0x0A:
                    local_password_submit(p);
                    break;
                default:
                    break;
            }
            return;
        }
        uint32_t cp = (uint32_t)ch;
        if (ch >= 0xD800 && ch <= 0xDBFF) {
            p->high_surrogate = ch;
            return;
        }
        if (ch >= 0xDC00 && ch <= 0xDFFF && p->high_surrogate) {
            cp = 0x10000 + (((uint32_t)p->high_surrogate - 0xD800) << 10) + ((uint32_t)ch - 0xDC00);
            p->high_surrogate = 0;
        } else {
            p->high_surrogate = 0;
        }
        local_password_append_cp(p, cp);
        return;
    }
    if (ch >= 1 && ch < 0x20) {
        switch (ch) {
            case 0x01: /* Ctrl+A: move to line start */
                p->local_pos = 0;
                local_redraw(p);
                break;
            case 0x03: /* Ctrl+C */
                local_puts(p, "^C\r\n");
                local_reset_line(p);
                p->local_hist_pos = -1;
                local_print_prompt(p);
                break;
            case 0x04: /* Ctrl+D: exit local shell (like quit/exit) */
                local_request_exit(p);
                break;
            case 0x0C: /* Ctrl+L */
                local_clear_term(p);
                local_print_prompt(p);
                break;
            case 0x15: /* Ctrl+U */
                local_reset_line(p);
                local_redraw(p);
                break;
            case 0x08: /* Backspace */
                local_backspace(p);
                break;
            case 0x0D:
            case 0x0A:
                local_execute(p);
                break;
            default:
                break;
        }
        return;
    }
    uint32_t cp = (uint32_t)ch;
    if (ch >= 0xD800 && ch <= 0xDBFF) {
        p->high_surrogate = ch;
        return;
    }
    if (ch >= 0xDC00 && ch <= 0xDFFF && p->high_surrogate) {
        cp = 0x10000 + (((uint32_t)p->high_surrogate - 0xD800) << 10) + ((uint32_t)ch - 0xDC00);
        p->high_surrogate = 0;
    } else {
        p->high_surrogate = 0;
    }
    local_insert_cp(p, cp);
}

/* ---------------- terminal access helpers ---------------- */

static void pane_reset_frame(Pane *p) {
    if (!p) return;
    p->frame.rows = 0;
    p->frame.cols = 0;
}

static void pane_send_strbuf(Pane *p, StrBuf *out) {
    if (!p || !p->session || !out || out->len == 0) return;
    session_send(p->session, out->data, out->len);
}

static void pane_send_key(Pane *p, int vterm_key, int mods) {
    if (!p || !p->session) return;
    Term *t = session_term(p->session);
    if (!t) return;
    StrBuf out;
    sb_init(&out);
    term_encode_key(t, vterm_key, mods, &out);
    pane_send_strbuf(p, &out);
    sb_free(&out);
    if (p->scroll_offset != 0) {
        p->scroll_offset = 0;
        pane_invalidate(p);
    }
}

static void pane_send_unichar(Pane *p, uint32_t cp, int mods) {
    if (!p) return;
    if (pane_showing_local(p)) {
        local_insert_cp(p, cp);
        return;
    }
    if (!p->session) return;
    Term *t = session_term(p->session);
    if (!t) return;
    StrBuf out;
    sb_init(&out);
    term_encode_unichar(t, cp, mods, &out);
    pane_send_strbuf(p, &out);
    sb_free(&out);
    if (p->scroll_offset != 0) {
        p->scroll_offset = 0;
        pane_invalidate(p);
    }
}

static int key_mods(void) {
    int m = VTERM_MOD_NONE;
    if (GetKeyState(VK_SHIFT) & 0x8000) m |= VTERM_MOD_SHIFT;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= VTERM_MOD_CTRL;
    if (GetKeyState(VK_MENU) & 0x8000) m |= VTERM_MOD_ALT;
    return m;
}

static int mouse_mods(WPARAM wp) {
    int m = VTERM_MOD_NONE;
    if (wp & MK_SHIFT) m |= VTERM_MOD_SHIFT;
    if (wp & MK_CONTROL) m |= VTERM_MOD_CTRL;
    if (GetKeyState(VK_MENU) & 0x8000) m |= VTERM_MOD_ALT;
    return m;
}

static void pane_refresh_frame(Pane *p) {
    if (!p) return;
    Term *t = pane_display_term(p);
    if (!t) return;
    term_snapshot(t, p->scroll_offset, &p->frame);
    p->scroll_offset = p->frame.scroll_offset;
}

static void pane_cell_at(Pane *p, int x, int y, int *col, int *row) {
    float cw = p->cell_w > 1.0f ? p->cell_w : 8.0f;
    float ch = p->cell_h > 1.0f ? p->cell_h : 16.0f;
    int c = (int)((float)(x - p->margin_x) / cw);
    int r = (int)((float)(y - p->margin_y) / ch);
    if (c < 0) c = 0;
    if (r < 0) r = 0;
    int cols = p->cols > 0 ? p->cols : 1;
    int rows = p->rows > 0 ? p->rows : 1;
    if (c >= cols) c = cols - 1;
    if (r >= rows) r = rows - 1;
    if (col) *col = c;
    if (row) *row = r;
}

/* ---------------- clipboard ---------------- */

static bool clipboard_set_text(HWND owner, const char *utf8) {
    wchar_t *w = utf8_to_wide(utf8 ? utf8 : "");
    size_t n = (wcslen(w) + 1) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, n);
    bool ok = false;
    if (h) {
        void *dst = GlobalLock(h);
        if (dst) {
            memcpy(dst, w, n);
            GlobalUnlock(h);
        }
        if (OpenClipboard(owner)) {
            EmptyClipboard();
            if (SetClipboardData(CF_UNICODETEXT, h)) ok = true;
            else GlobalFree(h);
            CloseClipboard();
        } else {
            GlobalFree(h);
        }
    }
    free(w);
    return ok;
}

static wchar_t *clipboard_get_text(HWND owner) {
    if (!OpenClipboard(owner)) return NULL;
    wchar_t *result = NULL;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const wchar_t *src = (const wchar_t *)GlobalLock(h);
        if (src) {
            size_t len = wcslen(src) + 1;
            result = xmalloc(len * sizeof(wchar_t));
            memcpy(result, src, len * sizeof(wchar_t));
            GlobalUnlock(h);
        }
    }
    if (!result) {
        HANDLE ha = GetClipboardData(CF_TEXT);
        if (ha) {
            const char *src = (const char *)GlobalLock(ha);
            if (src) {
                result = utf8_to_wide(src);
                GlobalUnlock(ha);
            }
        }
    }
    CloseClipboard();
    return result;
}

/* ---------------- public pane API ---------------- */

void pane_invalidate(Pane *p) {
    if (p && p->hwnd) InvalidateRect(p->hwnd, NULL, FALSE);
}

void pane_set_active_visual(Pane *p, bool active) {
    if (!p) return;
    if (p->is_active == active) return;
    p->is_active = active;
    pane_invalidate(p);
}

void pane_clear_selection(Pane *p) {
    if (!p) return;
    if (p->sel_active || p->dragging) {
        p->sel_active = false;
        p->dragging = false;
        p->sel_anchor_set = false;
        pane_invalidate(p);
    }
}

void pane_copy(Pane *p) {
    if (!p || !p->sel_active) return;
    Term *t = pane_display_term(p);
    if (!t) return;
    StrBuf sb;
    sb_init(&sb);
    term_copy_range(t, p->sel_line0, p->sel_col0, p->sel_line1, p->sel_col1, &sb);
    clipboard_set_text(p->hwnd ? p->hwnd : g_app.main, sb.data ? sb.data : "");
    sb_free(&sb);
}

void pane_paste(Pane *p) {
    if (!p) return;
    if (!pane_showing_local(p) && (!p->session || !session_connected(p->session))) return;
    wchar_t *w = clipboard_get_text(p->hwnd ? p->hwnd : g_app.main);
    if (!w) return;
    if (pane_showing_local(p)) {
        for (size_t i = 0; w[i]; i++) {
            wchar_t ch = w[i];
            uint32_t cp = ch;
            if (ch >= 0xD800 && ch <= 0xDBFF && w[i + 1] >= 0xDC00 && w[i + 1] <= 0xDFFF) {
                cp = 0x10000 + (((uint32_t)ch - 0xD800) << 10) + ((uint32_t)w[i + 1] - 0xDC00);
                i++;
            }
            if (ch == L'\r' || ch == L'\n') {
                if (ch == L'\r' && w[i + 1] == L'\n') i++;
                if (p->pw_retry) {
                    local_password_submit(p);
                    break;
                }
                local_execute(p);
                if (!pane_showing_local(p)) break; /* command started a connection */
                continue;
            }
            if (cp < 0x20) continue;
            local_insert_cp(p, cp);
        }
        free(w);
        return;
    }
    Term *t = session_term(p->session);
    if (!t) {
        free(w);
        return;
    }
    StrBuf out;
    sb_init(&out);
    term_encode_paste_text(t, w, &out);
    pane_send_strbuf(p, &out);
    sb_free(&out);
    free(w);
    if (p->scroll_offset != 0) {
        p->scroll_offset = 0;
        pane_invalidate(p);
    }
}

void pane_send_quick_cmd(Pane *p, const char *text, bool append_enter) {
    if (!p || !text || !text[0]) return;
    size_t len = strlen(text);
    bool need_enter = append_enter;
    if (len > 0 && (text[len - 1] == '\r' || text[len - 1] == '\n')) need_enter = false;

    if (pane_showing_local(p)) {
        for (size_t i = 0; i < len;) {
            uint32_t cp = 0;
            int adv = utf8_decode_one(text + i, len - i, &cp);
            if (adv <= 0) {
                i++;
                continue;
            }
            i += (size_t)adv;
            if (cp == '\r' || cp == '\n') {
                if (cp == '\r' && i < len && text[i] == '\n') i++;
                if (p->pw_retry) {
                    local_password_submit(p);
                    break;
                }
                local_execute(p);
                if (!pane_showing_local(p)) return;
                continue;
            }
            if (cp < 0x20) continue;
            local_insert_cp(p, cp);
        }
        if (need_enter && pane_showing_local(p) && !p->pw_retry) local_execute(p);
        return;
    }

    if (!p->session || !session_connected(p->session)) return;
    Term *t = session_term(p->session);
    if (!t) return;
    StrBuf out;
    sb_init(&out);
    for (size_t i = 0; i < len;) {
        uint32_t cp = 0;
        int adv = utf8_decode_one(text + i, len - i, &cp);
        if (adv <= 0) {
            i++;
            continue;
        }
        i += (size_t)adv;
        if (cp == '\r') {
            if (i < len && text[i] == '\n') i++;
            cp = '\r';
        } else if (cp == '\n') {
            cp = '\r';
        }
        term_encode_unichar(t, cp, VTERM_MOD_NONE, &out);
    }
    if (need_enter) term_encode_unichar(t, '\r', VTERM_MOD_NONE, &out);
    pane_send_strbuf(p, &out);
    sb_free(&out);
    if (p->scroll_offset != 0) {
        p->scroll_offset = 0;
        pane_invalidate(p);
    }
}

void pane_select_all(Pane *p) {
    if (!p) return;
    pane_refresh_frame(p);
    if (p->frame.rows <= 0 || p->frame.cols <= 0) return;
    p->sel_line0 = p->frame.view_top;
    p->sel_col0 = 0;
    p->sel_line1 = p->frame.view_top + p->frame.rows - 1;
    p->sel_col1 = p->frame.cols - 1;
    p->sel_active = true;
    p->dragging = false;
    pane_invalidate(p);
    App_RefreshChrome();
}

/* ---------------- search ---------------- */

static void pane_find_clear_hits(Pane *p) {
    if (!p) return;
    free(p->find_hits);
    p->find_hits = NULL;
    p->find_hit_count = 0;
    p->find_hit_cap = 0;
    p->find_hit_cur = -1;
}

void pane_find_reset(Pane *p) {
    if (!p) return;
    pane_find_clear_hits(p);
    p->find_query[0] = 0;
    p->find_flags = 0;
}

void pane_find_clear(Pane *p) {
    if (!p) return;
    pane_find_reset(p);
    pane_invalidate(p);
}

static void pane_find_add_hit(Pane *p, int l0, int c0, int l1, int c1) {
    if (p->find_hit_count >= p->find_hit_cap) {
        int nc = p->find_hit_cap ? p->find_hit_cap * 2 : 32;
        p->find_hits = xrealloc(p->find_hits, (size_t)nc * sizeof(FindHit));
        p->find_hit_cap = nc;
    }
    FindHit *h = &p->find_hits[p->find_hit_count++];
    h->line0 = l0;
    h->col0 = c0;
    h->line1 = l1;
    h->col1 = c1;
}

/* Collects every match for query/flags in the currently displayed term. */
static bool pane_find_collect(Pane *p, const char *query, int flags) {
    pane_find_clear_hits(p);
    str_copy(p->find_query, sizeof p->find_query, query ? query : "");
    p->find_flags = flags;
    Term *t = pane_display_term(p);
    if (!t || !query || !query[0]) return false;
    pane_refresh_frame(p);
    int cols = p->frame.cols > 0 ? p->frame.cols : (p->cols > 0 ? p->cols : 1);
    int line = 0, col = 0;
    while (p->find_hit_count < 20000) {
        int l0 = 0, c0 = 0, l1 = 0, c1 = 0;
        if (!term_find(t, query, flags, line, col, false, false, &l0, &c0, &l1, &c1)) break;
        pane_find_add_hit(p, l0, c0, l1, c1);
        line = l1;
        col = c1 + 1;
        if (col >= cols) {
            line = l1 + 1;
            col = 0;
        }
    }
    return p->find_hit_count > 0;
}

static bool pos_ge(int l, int c, int sl, int sc) {
    return l > sl || (l == sl && c >= sc);
}

static bool pos_lt(int l, int c, int sl, int sc) {
    return l < sl || (l == sl && c < sc);
}

static void pane_find_reveal(Pane *p, const FindHit *h) {
    pane_refresh_frame(p);
    int rows = p->frame.rows;
    int total = p->frame.total_lines;
    if (rows <= 0 || total <= 0) return;
    int view_top = p->frame.view_top;
    if (h->line0 >= view_top && h->line1 <= view_top + rows - 1) return;
    int want_top = h->line0 - rows / 3;
    int max_top = total - rows;
    if (max_top < 0) max_top = 0;
    if (want_top + rows - 1 < h->line1) want_top = h->line1 - rows + 1;
    if (want_top > max_top) want_top = max_top;
    if (want_top < 0) want_top = 0;
    int sb = p->frame.sb_count;
    int off = max_top - want_top; /* total - rows == sb_count */
    if (off < 0) off = 0;
    if (off > sb) off = sb;
    p->scroll_offset = off;
    pane_refresh_frame(p);
}

bool pane_find(Pane *p, const char *query, int flags, bool backward, bool wrap) {
    if (!p) return false;
    if (!query || !query[0]) {
        pane_find_clear(p);
        return false;
    }
    p->find_backward = backward;
    bool same = p->find_hit_count > 0 && p->find_flags == flags && strcmp(p->find_query, query) == 0;
    if (!same) {
        if (!pane_find_collect(p, query, flags)) {
            pane_invalidate(p);
            return false;
        }
    }
    pane_refresh_frame(p);
    int rows = p->frame.rows > 0 ? p->frame.rows : 1;
    int cols = p->frame.cols > 0 ? p->frame.cols : (p->cols > 0 ? p->cols : 1);
    int view_top = p->frame.view_top;
    bool have_cur = p->find_hit_cur >= 0 && p->find_hit_cur < p->find_hit_count;
    int sl = view_top, sc = 0;
    if (have_cur) {
        const FindHit *cur = &p->find_hits[p->find_hit_cur];
        if (!backward) {
            sl = cur->line1;
            sc = cur->col1 + 1;
            if (sc >= cols) {
                sl = cur->line1 + 1;
                sc = 0;
            }
        } else {
            sl = cur->line0;
            sc = cur->col0;
        }
    } else if (backward) {
        sl = view_top + rows;
        sc = 0;
    }
    int idx = -1;
    if (!backward) {
        for (int i = 0; i < p->find_hit_count; i++) {
            if (pos_ge(p->find_hits[i].line0, p->find_hits[i].col0, sl, sc)) {
                idx = i;
                break;
            }
        }
        if (idx < 0 && wrap) idx = 0;
    } else {
        for (int i = p->find_hit_count - 1; i >= 0; i--) {
            if (pos_lt(p->find_hits[i].line0, p->find_hits[i].col0, sl, sc)) {
                idx = i;
                break;
            }
        }
        if (idx < 0 && wrap) idx = p->find_hit_count - 1;
    }
    if (idx < 0) return false;
    p->find_hit_cur = idx;
    pane_find_reveal(p, &p->find_hits[idx]);
    pane_invalidate(p);
    return true;
}

bool pane_find_mark_all(Pane *p, const char *query, int flags) {
    if (!p) return false;
    if (!query || !query[0]) {
        pane_find_clear(p);
        return false;
    }
    bool ok = pane_find_collect(p, query, flags);
    p->find_hit_cur = -1;
    pane_invalidate(p);
    return ok;
}

bool pane_find_repeat(Pane *p, bool backward) {
    if (!p || !p->find_query[0]) return false;
    return pane_find(p, p->find_query, p->find_flags, backward, true);
}

static void pane_find_shift(Pane *p, int shift) {
    if (!p || !p->find_hits || p->find_hit_count <= 0 || shift == 0) return;
    int w = 0;
    int new_cur = -1;
    for (int i = 0; i < p->find_hit_count; i++) {
        FindHit h = p->find_hits[i];
        h.line0 -= shift;
        h.line1 -= shift;
        if (h.line1 < 0) continue;
        if (h.line0 < 0) {
            h.line0 = 0;
            h.col0 = 0;
        }
        if (i == p->find_hit_cur) new_cur = w;
        p->find_hits[w++] = h;
    }
    p->find_hit_count = w;
    p->find_hit_cur = w > 0 ? new_cur : -1;
}

void pane_scroll_by(Pane *p, int delta) {
    if (!p || delta == 0) return;
    pane_refresh_frame(p);
    int sb = p->frame.sb_count;
    int n = p->scroll_offset + delta;
    if (n < 0) n = 0;
    if (n > sb) n = sb;
    if (n != p->scroll_offset) {
        p->scroll_offset = n;
        pane_invalidate(p);
    }
}

void pane_resize_now(Pane *p) {
    if (!p || !p->hwnd) return;
    RECT rc;
    GetClientRect(p->hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    float cw = p->cell_w > 1.0f ? p->cell_w : 8.0f;
    float ch = p->cell_h > 1.0f ? p->cell_h : 16.0f;
    int avail_w = w - p->margin_x - p->sb_width;
    int avail_h = h - 2 * p->margin_y;
    int cols = (int)((float)avail_w / cw);
    int rows = (int)((float)avail_h / ch);
    if (cols < 2) cols = 2;
    if (rows < 2) rows = 2;
    if (cols != p->cols || rows != p->rows) {
        bool had_size = p->cols > 0 && p->rows > 0;
        if (had_size) pane_find_clear_hits(p);
        p->cols = cols;
        p->rows = rows;
        if (p->session && had_size) session_resize(p->session, cols, rows);
        if (p->local_term && had_size) term_resize(p->local_term, rows, cols);
        if (p == App_ActivePane()) App_StatusRefresh();
    }
    if (p->local_term && p->local_need_greet) {
        p->local_need_greet = false;
        term_apply_theme_of(p->local_term, pane_theme(p));
        local_greet(p);
    }
    pane_invalidate(p);
}

void pane_request_size(Pane *p) {
    pane_resize_now(p);
}

static void pane_drain_events(Pane *p) {
    if (!p || !p->hwnd) return;
    MSG msg;
    while (PeekMessageW(&msg, p->hwnd, PLEX_WM_SESSION_EVENT, PLEX_WM_SESSION_EVENT, PM_REMOVE)) {
        free((void *)msg.lParam);
    }
}

void pane_disconnect(Pane *p, bool user) {
    if (!p) return;
    local_ping_abort(p);
    if (p->session) {
        session_disconnect(p->session);
    }
    (void)user;
    p->state = SS_DISCONNECTED;
    str_copy(p->state_text, sizeof p->state_text, "已断开连接");
    p->logging = false;
    p->log_path[0] = 0;
    p->mouse_report_down = false;
    p->mouse_report_right = false;
    p->pw_retry = false;
    SecureZeroMemory(p->pw_retry_buf, sizeof p->pw_retry_buf);
    p->pw_retry_len = 0;
    p->pw_override_pending = false;
    SecureZeroMemory(p->pw_override, sizeof p->pw_override);
    pane_drain_events(p);
    if (p->local_term) local_return(p, "已断开连接。");
    pane_invalidate(p);
}

static void pane_reset_for_connect(Pane *p, const Profile *prof) {
    local_ping_abort(p);
    if (p->session) {
    filebrowser_on_session_destroy(p->session);
        session_destroy(p->session);
        p->session = NULL;
    }
    pane_drain_events(p);
    p->pw_retry = false;
    SecureZeroMemory(p->pw_retry_buf, sizeof p->pw_retry_buf);
    p->pw_retry_len = 0;
    local_reset_line(p);
    p->local_hist_pos = -1;
    p->profile = *prof;
    p->has_profile = true;
    App_ApplyPaneAppearance(p);
    p->state = SS_CONNECTING;
    p->state_text[0] = 0;
    p->logging = false;
    p->log_path[0] = 0;
    p->remote_title[0] = 0;
    p->scroll_offset = 0;
    p->sel_active = false;
    p->dragging = false;
    p->sb_dragging = false;
    p->sel_anchor_set = false;
    p->mouse_report_down = false;
    p->mouse_report_right = false;
    p->swallow_char = false;
    p->composing = false;
    p->comp[0] = 0;
    p->high_surrogate = 0;
    p->click_count = 0;
    pane_find_reset(p);
    pane_reset_frame(p);
    if (p->tab) App_SetPaneTitle(p, "");
}

static void pane_attach_session(Pane *p, Session *s, bool apply_override) {
    p->session = s;
    if (p->session) {
        if (apply_override && p->pw_override_pending) session_set_password_override(p->session, p->pw_override);
        p->pw_override_pending = false;
        SecureZeroMemory(p->pw_override, sizeof p->pw_override);
        Term *st = session_term(p->session);
        if (st) term_apply_theme_of(st, pane_theme(p));
        if (p->cols >= 2 && p->rows >= 2) session_resize(p->session, p->cols, p->rows);
        session_start(p->session);
    } else {
        p->pw_override_pending = false;
        SecureZeroMemory(p->pw_override, sizeof p->pw_override);
        p->state = SS_FAILED;
        str_copy(p->state_text, sizeof p->state_text, "无法创建会话");
        if (p->local_term) local_return(p, "无法创建会话。");
    }
    pane_invalidate(p);
}

void pane_connect(Pane *p, const Profile *profile) {
    if (!p || !profile) return;
    Profile prof = *profile;
    pane_reset_for_connect(p, &prof);
    Session *ns = session_create(&prof, g_app.cfg, p->hwnd);
    pane_attach_session(p, ns, true);
}

bool pane_connect_shared(Pane *p, const Profile *profile, Session *source) {
    if (!p || !profile || !source) return false;
    Profile prof = *profile;
    Session *ns = session_create_shared(source, &prof, g_app.cfg, p->hwnd);
    if (!ns) return false;
    pane_reset_for_connect(p, &prof);
    pane_attach_session(p, ns, false);
    return true;
}

/* ---------------- selection ---------------- */

static void selection_update(Pane *p, int anchor_line, int anchor_col, int cur_line, int cur_col) {
    if (cur_line < anchor_line || (cur_line == anchor_line && cur_col < anchor_col)) {
        p->sel_line0 = cur_line;
        p->sel_col0 = cur_col;
        p->sel_line1 = anchor_line;
        p->sel_col1 = anchor_col;
    } else {
        p->sel_line0 = anchor_line;
        p->sel_col0 = anchor_col;
        p->sel_line1 = cur_line;
        p->sel_col1 = cur_col;
    }
    p->sel_active = true;
}

static void select_line_at(Pane *p, int abs_line) {
    if (!p->frame.cells || p->frame.cols <= 0) return;
    int first = abs_line;
    int last = abs_line;
    Term *t = pane_display_term(p);
    if (t) term_logical_line_bounds(t, abs_line, &first, &last);
    p->sel_line0 = first;
    p->sel_col0 = 0;
    p->sel_line1 = last;
    p->sel_col1 = p->frame.cols - 1;
    p->sel_active = true;
}

/* ---------------- mouse forwarding ---------------- */

static void mouse_report_press(Pane *p, int button, int row, int col, int mods, bool pressed) {
    if (!p || !p->session) return;
    Term *t = session_term(p->session);
    if (!t) return;
    StrBuf out;
    sb_init(&out);
    term_mouse_move(t, row, col, mods, &out);
    term_mouse_button(t, button, pressed, mods, &out);
    pane_send_strbuf(p, &out);
    sb_free(&out);
    p->mouse_last_row = row;
    p->mouse_last_col = col;
}

static void mouse_report_move(Pane *p, int row, int col, int mods) {
    if (!p || !p->session) return;
    Term *t = session_term(p->session);
    if (!t) return;
    StrBuf out;
    sb_init(&out);
    term_mouse_move(t, row, col, mods, &out);
    pane_send_strbuf(p, &out);
    sb_free(&out);
}

/* ---------------- keyboard ---------------- */

static int vk_to_vterm_key(WPARAM vk) {
    switch (vk) {
        case VK_RETURN: return VTERM_KEY_ENTER;
        case VK_TAB: return VTERM_KEY_TAB;
        case VK_BACK: return VTERM_KEY_BACKSPACE;
        case VK_ESCAPE: return VTERM_KEY_ESCAPE;
        case VK_UP: return VTERM_KEY_UP;
        case VK_DOWN: return VTERM_KEY_DOWN;
        case VK_LEFT: return VTERM_KEY_LEFT;
        case VK_RIGHT: return VTERM_KEY_RIGHT;
        case VK_INSERT: return VTERM_KEY_INS;
        case VK_DELETE: return VTERM_KEY_DEL;
        case VK_HOME: return VTERM_KEY_HOME;
        case VK_END: return VTERM_KEY_END;
        case VK_PRIOR: return VTERM_KEY_PAGEUP;
        case VK_NEXT: return VTERM_KEY_PAGEDOWN;
        default:
            if (vk >= VK_F1 && vk <= VK_F12) return VTERM_KEY_FUNCTION((int)(vk - VK_F1 + 1));
            return VTERM_KEY_NONE;
    }
}

static bool key_produces_char(WPARAM vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return true;
    if (vk >= VK_NUMPAD0 && vk <= VK_DIVIDE) return true;
    if (vk >= VK_OEM_1 && vk <= VK_OEM_3) return true;
    if (vk >= VK_OEM_4 && vk <= VK_OEM_8) return true;
    if (vk == VK_OEM_102) return true;
    switch (vk) {
        case VK_SPACE:
        case VK_RETURN:
        case VK_TAB:
        case VK_BACK:
        case VK_ESCAPE:
            return true;
        default:
            return false;
    }
}

static bool pane_try_keybindings(Pane *p, WPARAM vk, bool ctrl, bool shift, bool alt) {
    if (!g_app.cfg) return false;
    for (int i = 0; i < g_app.cfg->keybind_count && i < PLEX_MAX_KEYBINDS; i++) {
        const KeyBinding *kb = &g_app.cfg->keybinds[i];
        if (!keymap_match(kb->combo, (int)vk, ctrl, shift, alt)) continue;
        if (kb->type == PLEX_KB_TYPE_STRING) {
            pane_send_quick_cmd(p, kb->param, false);
            return true;
        }
        switch (kb->action) {
            case IDM_TAB_GOTO: {
                int n = atoi(kb->param);
                if (n >= 1 && n <= App_ActiveTabCount()) App_SetActiveTab(n - 1);
                break;
            }
            case IDM_VIEW_ZOOM_IN:
                App_ZoomFont(1);
                break;
            case IDM_VIEW_ZOOM_OUT:
                App_ZoomFont(-1);
                break;
            case IDM_VIEW_ZOOM_RESET:
                App_ZoomFont(0);
                break;
            case IDM_EDIT_COPY:
                pane_copy(p);
                break;
            case IDM_EDIT_PASTE:
                pane_paste(p);
                break;
            case IDM_EDIT_SELECT_ALL:
                pane_select_all(p);
                break;
            default:
                PostMessageW(g_app.main, WM_COMMAND, (WPARAM)kb->action, 0);
                break;
        }
        return true;
    }
    return false;
}

static bool pane_on_keydown(Pane *p, WPARAM vk, LPARAM lp) {
    (void)lp;
    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
    p->swallow_char = false;

    if (ctrl && alt) return false; /* AltGr: let WM_CHAR / WM_SYSCHAR deliver text */

    if (pane_try_keybindings(p, vk, ctrl, shift, alt)) {
        p->swallow_char = true;
        return true;
    }

    if (ctrl) {
        /* Ctrl+letter combos (including Ctrl+C / Ctrl+A): let TranslateMessage produce
           the control char in WM_CHAR so it is sent to the terminal. Users can bind a
           copy shortcut (e.g. Ctrl+C) in Options → Keymap if they prefer copy-on-Ctrl+C. */
        return false;
    }

    if (!alt && shift && (vk == VK_PRIOR || vk == VK_NEXT)) {
        int rows = p->rows > 0 ? p->rows : 24;
        pane_scroll_by(p, vk == VK_PRIOR ? rows : -rows);
        return true;
    }

    if (pane_showing_local(p)) {
        if (alt) return true; /* ignore Alt combos in the local shell */
        return local_on_keydown(p, vk);
    }

    int key = vk_to_vterm_key(vk);
    if (key != VTERM_KEY_NONE) {
        pane_send_key(p, key, key_mods());
        p->swallow_char = true;
        return true;
    }
    return false;
}

static bool pane_on_syskeydown(Pane *p, WPARAM vk, LPARAM lp) {
    bool alt = (lp & (1 << 29)) != 0 || (GetKeyState(VK_MENU) & 0x8000) != 0;
    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    if (!alt || ctrl) return false;
    if (vk == VK_F4 || vk == VK_MENU || vk == VK_SPACE || vk == VK_TAB || vk == VK_ESCAPE) return false;
    if (pane_try_keybindings(p, vk, ctrl, shift, alt)) {
        p->swallow_char = true;
        return true;
    }
    if (pane_showing_local(p)) {
        p->swallow_char = true;
        return true;
    }
    if (!p->session) return false;
    Term *t = session_term(p->session);
    if (!t) return false;
    BYTE ks[256];
    GetKeyboardState(ks);
    wchar_t buf[8];
    UINT scan = (UINT)((lp >> 16) & 0xFF);
    int n = ToUnicodeEx((UINT)vk, scan, ks, buf, 8, 0, GetKeyboardLayout(0));
    if (n <= 0) return false;
    StrBuf out;
    sb_init(&out);
    sb_append_c(&out, 0x1b);
    for (int i = 0; i < n; i++) {
        StrBuf tmp;
        sb_init(&tmp);
        term_encode_unichar(t, (uint32_t)buf[i], VTERM_MOD_NONE, &tmp);
        sb_append(&out, tmp.data, tmp.len);
        sb_free(&tmp);
    }
    pane_send_strbuf(p, &out);
    sb_free(&out);
    p->swallow_char = true;
    if (p->scroll_offset != 0) {
        p->scroll_offset = 0;
        pane_invalidate(p);
    }
    return true;
}

static void pane_on_char(Pane *p, wchar_t ch, LPARAM lp) {
    if (p->composing) return;
    if (p->swallow_char) {
        p->swallow_char = false;
        return;
    }
    if (pane_showing_local(p)) {
        local_on_char(p, ch);
        return;
    }
    if (!p->session) return;
    (void)lp;
    /* Control characters (Ctrl+letter / Ctrl+symbol, or Enter/Tab/Backspace/Esc if not already
       consumed in WM_KEYDOWN) are sent verbatim; printable text is encoded as UTF-8 by libvterm. */
    if (ch >= 1 && ch < 0x20) {
        pane_send_unichar(p, (uint32_t)ch, VTERM_MOD_NONE);
        return;
    }
    if (ch == 0) return;
    if (ch >= 0xD800 && ch <= 0xDBFF) {
        p->high_surrogate = ch;
        return;
    }
    uint32_t cp = (uint32_t)ch;
    if (ch >= 0xDC00 && ch <= 0xDFFF && p->high_surrogate) {
        cp = 0x10000 + (((uint32_t)p->high_surrogate - 0xD800) << 10) + ((uint32_t)ch - 0xDC00);
        p->high_surrogate = 0;
    } else {
        p->high_surrogate = 0;
    }
    pane_send_unichar(p, cp, VTERM_MOD_NONE);
}

/* ---------------- IME ---------------- */

static void pane_ime_update_pos(Pane *p) {
    if (!p || !p->hwnd) return;
    HIMC himc = ImmGetContext(p->hwnd);
    if (!himc) return;
    int row = 0, col = 0;
    if (p->frame.cells && p->frame.rows > 0 && p->frame.cols > 0) {
        row = p->frame.cursor_row;
        col = p->frame.cursor_col;
        if (row < 0 || row >= p->frame.rows) row = 0;
        if (col < 0 || col >= p->frame.cols) col = 0;
    }
    float cw = p->cell_w > 1.0f ? p->cell_w : 8.0f;
    float ch = p->cell_h > 1.0f ? p->cell_h : 16.0f;
    int x = p->margin_x + (int)(col * cw);
    int y = p->margin_y + (int)(row * ch);
    COMPOSITIONFORM cf;
    memset(&cf, 0, sizeof cf);
    cf.dwStyle = CFS_POINT;
    cf.ptCurrentPos.x = x;
    cf.ptCurrentPos.y = y;
    ImmSetCompositionWindow(himc, &cf);
    CANDIDATEFORM cand;
    memset(&cand, 0, sizeof cand);
    cand.dwIndex = 0;
    cand.dwStyle = CFS_CANDIDATEPOS;
    cand.ptCurrentPos.x = x;
    cand.ptCurrentPos.y = y + (int)ch;
    ImmSetCandidateWindow(himc, &cand);
    ImmReleaseContext(p->hwnd, himc);
}

static void pane_ime_commit(Pane *p, const wchar_t *text, int n) {
    for (int i = 0; i < n; i++) {
        wchar_t ch = text[i];
        uint32_t cp = (uint32_t)ch;
        if (ch >= 0xD800 && ch <= 0xDBFF && i + 1 < n && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
            cp = 0x10000 + (((uint32_t)ch - 0xD800) << 10) + ((uint32_t)text[i + 1] - 0xDC00);
            i++;
        }
        pane_send_unichar(p, cp, VTERM_MOD_NONE);
    }
}

static bool pane_on_ime_composition(Pane *p, LPARAM lp) {
    HIMC himc = ImmGetContext(p->hwnd);
    if (!himc) return false;
    if (lp & GCS_RESULTSTR) {
        LONG bytes = ImmGetCompositionStringW(himc, GCS_RESULTSTR, NULL, 0);
        if (bytes > 0 && pane_display_term(p)) {
            wchar_t *buf = xmalloc((size_t)bytes + sizeof(wchar_t));
            LONG got = ImmGetCompositionStringW(himc, GCS_RESULTSTR, buf, (DWORD)bytes);
            if (got > 0) pane_ime_commit(p, buf, (int)(got / (LONG)sizeof(wchar_t)));
            free(buf);
        }
        p->composing = false;
        p->comp[0] = 0;
    } else if (lp & GCS_COMPSTR) {
        LONG bytes = ImmGetCompositionStringW(himc, GCS_COMPSTR, NULL, 0);
        if (bytes > 0) {
            LONG cap = (LONG)((sizeof p->comp / sizeof p->comp[0]) - 1);
            LONG want = bytes / (LONG)sizeof(wchar_t);
            if (want > cap) want = cap;
            if (want > 0) {
                LONG got = ImmGetCompositionStringW(himc, GCS_COMPSTR, p->comp, (DWORD)(want * sizeof(wchar_t)));
                int n = got > 0 ? (int)(got / (LONG)sizeof(wchar_t)) : 0;
                p->comp[n] = 0;
            } else {
                p->comp[0] = 0;
            }
        } else {
            p->comp[0] = 0;
        }
        p->composing = true;
        pane_ime_update_pos(p);
    }
    ImmReleaseContext(p->hwnd, himc);
    pane_invalidate(p);
    return true;
}

/* ---------------- context menu ---------------- */

void pane_open_context_menu(Pane *p, int screen_x, int screen_y, HWND from_hwnd) {
    if (!p) return;
    Pane *ap = App_ActivePane();
    bool has_sel = p->sel_active;
    bool has_sess = p->session != NULL;
    bool conn = p->session && session_connected(p->session);
    bool local_active = pane_showing_local(p);
    bool busy = p->session && p->state != SS_IDLE && p->state != SS_DISCONNECTED && p->state != SS_FAILED;
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (has_sel ? 0 : MF_GRAYED), IDM_EDIT_COPY, L"复制(&C)\tCtrl+Insert / Ctrl+Shift+C");
    AppendMenuW(m, MF_STRING | (conn || local_active ? 0 : MF_GRAYED), IDM_EDIT_PASTE, L"粘贴(&P)\tShift+Insert");
    AppendMenuW(m, MF_STRING | (has_sel ? 0 : MF_GRAYED), IDM_EDIT_SELECT_ALL, L"全选(&A)\tCtrl+Shift+A");
    AppendMenuW(m, MF_STRING, IDM_EDIT_FIND, L"查找(&F)...\tCtrl+F");
    AppendMenuW(m, MF_STRING | (p->find_hit_count > 0 ? 0 : MF_GRAYED), IDM_EDIT_FIND_CLEAR, L"清除查找标记(&L)");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_TAB_NEW, L"新建标签页(&N)");
    AppendMenuW(m, MF_STRING | (ap ? 0 : MF_GRAYED), IDM_VIEW_SPLIT_H, L"左右分屏(&H)");
    AppendMenuW(m, MF_STRING | (ap ? 0 : MF_GRAYED), IDM_VIEW_SPLIT_V, L"上下分屏(&V)");
    AppendMenuW(m, MF_STRING, IDM_VIEW_CLOSE_PANE, L"关闭窗格(&W)");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (conn ? 0 : MF_GRAYED), IDM_TOOLS_LOG, p->logging ? L"停止日志记录(&L)" : L"开始日志记录(&L)");
    AppendMenuW(m, MF_STRING | ((conn || p->cmd_notify_armed) ? 0 : MF_GRAYED) | (p->cmd_notify_armed ? MF_CHECKED : 0),
                IDM_TOOLS_NOTIFY_DONE, L"命令执行完成后提醒(&N)");
    AppendMenuW(m, MF_STRING | (busy ? 0 : MF_GRAYED), IDM_TOOLS_DISCONNECT, L"断开连接(&D)");
    AppendMenuW(m, MF_STRING | (p->has_profile ? 0 : MF_GRAYED), IDM_TOOLS_RECONNECT, L"重新连接(&R)");
    bool xftp_ok = p->has_profile && p->profile.protocol == PLEX_PROTO_SSH && p->profile.host[0];
    AppendMenuW(m, MF_STRING | (xftp_ok ? 0 : MF_GRAYED), IDM_TOOLS_XFTP, L"用 Xftp 打开(&X)");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_TAB_CLOSE, L"关闭标签页(&C)");
    HWND owner = from_hwnd ? from_hwnd : (p->hwnd ? p->hwnd : g_app.main);
    SetForegroundWindow(owner);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, screen_x, screen_y, 0, owner,
                             NULL);
    DestroyMenu(m);
    PostMessageW(owner, WM_NULL, 0, 0);
    if (cmd) PostMessageW(g_app.main, WM_COMMAND, MAKEWPARAM(cmd, 0), 0);
    (void)has_sess;
}

/* ---------------- session events ---------------- */

static void pane_handle_event(Pane *p, SessionEvent *ev) {
    if (!p || !ev) return;
    switch (ev->type) {
        case SEV_TERM: {
            if (p->session) {
                bool had = p->frame.cells != NULL && p->frame.rows > 0;
                int old_sb = p->frame.sb_count;
                bool old_alt = p->frame.alt_screen;
                int old_off = p->scroll_offset;
                if (had) pane_refresh_frame(p);
                if (had && !old_alt && !p->frame.alt_screen) {
                    /* Absolute line numbers are stable while scrollback grows, but shift
                       down by the number of dropped lines once the scrollback is full.
                       Selection coordinates follow the same base so copied text stays
                       anchored to what the user selected. */
                    int delta = p->frame.sb_count - old_sb;
                    Term *et = p->session ? session_term(p->session) : NULL;
                    unsigned long long seq = et ? term_scroll_seq(et) : 0;
                    long long new_base = (long long)seq - (long long)p->frame.sb_count;
                    long long base_shift = new_base - (long long)p->sb_base;
                    long long seq_delta = base_shift + (long long)delta;
                    if (base_shift != 0 && p->sel_active) {
                        p->sel_line0 -= (int)base_shift;
                        p->sel_line1 -= (int)base_shift;
                        if (p->sel_anchor_set) p->anchor_line -= (int)base_shift;
                        if (p->sel_line1 < 0 || p->sel_line0 >= p->frame.total_lines) {
                            p->sel_active = false;
                            p->dragging = false;
                            p->sel_anchor_set = false;
                        }
                    }
                    if (base_shift != 0) pane_find_shift(p, (int)base_shift);
                    p->sb_base = (unsigned long long)new_base;
                    if (seq_delta > 0 && old_off > 0) {
                        int want = old_off + (int)seq_delta;
                        if (want > p->frame.sb_count) want = p->frame.sb_count;
                        p->scroll_offset = want;
                    }
                } else if (had && old_alt != p->frame.alt_screen) {
                    p->sel_active = false;
                    p->dragging = false;
                    p->sel_anchor_set = false;
                    p->scroll_offset = 0;
                    pane_find_clear_hits(p);
                }
                session_ack_update(p->session);
            }
            if (p->tab &&
                (p->tab != App_ActiveTab() || p->tab->group != App_ActiveGroup()) &&
                !p->tab->unread_output) {
                p->tab->unread_output = true;
                App_TabbarRefresh();
            }
            pane_invalidate(p);
            break;
        }
        case SEV_STATE: {
            int prev = p->state;
            p->state = ev->state;
            str_copy(p->state_text, sizeof p->state_text, ev->text);
            if (ev->state == SS_CONNECTED && prev != SS_CONNECTED) {
                p->zmodem_active = false;
                p->zmodem_status[0] = 0;
                p->cmd_notify_armed = false;
                p->cmd_running = false;
                p->scroll_offset = 0;
                p->sb_base = 0;
                p->sel_active = false;
                p->dragging = false;
                p->sel_anchor_set = false;
                pane_find_reset(p);
                pane_invalidate(p);
                if (p->has_profile && p->profile.log_auto && p->profile.log_prompt_path && p->session &&
                    !session_log_active(p->session)) {
                    App_ToggleLog(p, true);
                }
            }
            if (ev->state == SS_DISCONNECTED || ev->state == SS_FAILED) {
                p->zmodem_active = false;
                p->zmodem_status[0] = 0;
                p->cmd_notify_armed = false;
                p->cmd_running = false;
                p->logging = p->session && session_log_active(p->session);
                if (!p->logging) p->log_path[0] = 0;
                p->mouse_report_down = false;
                p->mouse_report_right = false;
                if (p->local_term && prev != SS_DISCONNECTED && prev != SS_FAILED && prev != SS_IDLE) {
                    bool pw_failed = ev->state == SS_FAILED && p->profile.auth_method == PLEX_AUTH_PASSWORD && p->session &&
                                     session_password_auth_failed(p->session);
                    if (pw_failed) {
                        local_password_begin(p);
                    } else {
                        char msg[1200];
                        if (ev->state == SS_FAILED) {
                            _snprintf(msg, sizeof msg, "连接失败: %s", ev->text[0] ? ev->text : "未知错误");
                        } else {
                            _snprintf(msg, sizeof msg, "%s", ev->text[0] ? ev->text : "已断开连接");
                        }
                        msg[sizeof(msg) - 1] = 0;
                        local_return(p, msg);
                    }
                }
            }
            App_RefreshChrome();
            break;
        }
        case SEV_PROMPT: {
            if (!p->session) break;
            SessionPrompt sp;
            memset(&sp, 0, sizeof sp);
            if (!session_prompt_get(p->session, &sp)) break;
            HWND owner = p->hwnd ? p->hwnd : g_app.main;
            if (sp.kind == PROMPT_ZMODEM_DIR) {
                wchar_t path[MAX_PATH];
                path[0] = 0;
                wchar_t *winit = sp.aux[0] ? utf8_to_wide(sp.aux) : NULL;
                bool ok = dialogs_browse_folder_initial(owner, L"选择 ZMODEM 下载目录", winit, path, MAX_PATH);
                free(winit);
                if (ok) {
                    char *ans = wide_to_utf8(path);
                    if (ans && ans[0] && g_app.cfg) {
                        char defdir[512];
                        config_default_zmodem_dir(defdir, sizeof defdir);
                        if (str_ieq(ans, defdir)) {
                            if (g_app.cfg->zmodem_dir[0]) {
                                g_app.cfg->zmodem_dir[0] = 0;
                                App_SaveConfig();
                            }
                        } else if (!str_ieq(g_app.cfg->zmodem_dir, ans)) {
                            str_copy(g_app.cfg->zmodem_dir, sizeof g_app.cfg->zmodem_dir, ans);
                            App_SaveConfig();
                        }
                    }
                    session_prompt_answer(p->session, true, false, ans ? ans : "");
                    free(ans);
                } else {
                    session_prompt_answer(p->session, false, false, NULL);
                }
                pane_invalidate(p);
                break;
            }
            if (sp.kind == PROMPT_ZMODEM_FILES) {
                wchar_t **files = NULL;
                int fcount = 0;
                wchar_t *winit = sp.aux[0] ? utf8_to_wide(sp.aux) : NULL;
                bool ok = dialogs_browse_files_initial(owner, L"选择要上传的文件（可多选）", winit, &files, &fcount);
                free(winit);
                if (ok && files && fcount > 0) {
                    /* Remember the directory of the first selected file for the next upload. */
                    if (g_app.cfg && files[0] && files[0][0]) {
                        wchar_t dircopy[1024];
                        wcsncpy(dircopy, files[0], 1023);
                        dircopy[1023] = 0;
                        wchar_t *s1 = wcsrchr(dircopy, L'\\');
                        wchar_t *s2 = wcsrchr(dircopy, L'/');
                        wchar_t *slash = (s2 && (!s1 || s2 > s1)) ? s2 : s1;
                        if (slash) {
                            if (slash == dircopy + 2 && dircopy[1] == L':') slash[1] = 0;
                            else if (slash != dircopy) *slash = 0;
                            char *diru = wide_to_utf8(dircopy);
                            if (diru && diru[0] && !str_ieq(diru, g_app.cfg->zmodem_upload_dir)) {
                                str_copy(g_app.cfg->zmodem_upload_dir, sizeof g_app.cfg->zmodem_upload_dir, diru);
                                App_SaveConfig();
                            }
                            free(diru);
                        }
                    }
                    StrBuf sb;
                    sb_init(&sb);
                    for (int i = 0; i < fcount; i++) {
                        char *u = wide_to_utf8(files[i]);
                        if (u) {
                            if (i > 0) sb_append_c(&sb, '\n');
                            sb_append_str(&sb, u);
                            free(u);
                        }
                    }
                    session_prompt_answer(p->session, true, false, sb.data ? sb.data : "");
                    sb_free(&sb);
                } else {
                    session_prompt_answer(p->session, false, false, NULL);
                }
                if (files) {
                    for (int i = 0; i < fcount; i++) free(files[i]);
                    free(files);
                }
                pane_invalidate(p);
                break;
            }
            wchar_t *wt = utf8_to_wide(sp.title);
            wchar_t *wx = utf8_to_wide(sp.text);
            wchar_t answer[512];
            answer[0] = 0;
            bool ok;
            if (sp.kind == PROMPT_HOSTKEY) ok = dialogs_ask_confirm(owner, wt, wx);
            else ok = dialogs_ask_prompt(owner, wt, wx, sp.echo, answer, 512);
            free(wt);
            free(wx);
            if (sp.kind == PROMPT_HOSTKEY) {
                session_prompt_answer(p->session, ok, ok, NULL);
            } else if (ok) {
                char *ans = wide_to_utf8(answer);
                session_prompt_answer(p->session, true, false, ans ? ans : "");
                if (ans) {
                    SecureZeroMemory(ans, strlen(ans));
                    free(ans);
                }
            } else {
                session_prompt_answer(p->session, false, false, NULL);
            }
            SecureZeroMemory(answer, sizeof answer);
            pane_invalidate(p);
            break;
        }
        case SEV_ZMODEM: {
            utf8_to_wide_buf(ev->text, p->zmodem_status, sizeof p->zmodem_status / sizeof p->zmodem_status[0]);
            p->zmodem_active = ev->code != PLEX_ZMODEM_EV_DONE;
            wchar_t wname[260] = L"";
            wchar_t wdir[1024] = L"";
            if (ev->zm_name[0]) utf8_to_wide_buf(ev->zm_name, wname, sizeof wname / sizeof wname[0]);
            if (ev->zm_dir[0]) utf8_to_wide_buf(ev->zm_dir, wdir, sizeof wdir / sizeof wdir[0]);
            if (ev->code == PLEX_ZMODEM_EV_START) {
                dialogs_zmodem_start(p, ev->state == 0, p->zmodem_status, wdir);
            } else if (ev->code == PLEX_ZMODEM_EV_PROGRESS) {
                dialogs_zmodem_update(p, ev->state == 0, wname, ev->zm_done, ev->zm_total, ev->zm_speed, wdir);
            } else if (ev->code == PLEX_ZMODEM_EV_DONE) {
                dialogs_zmodem_done(p, ev->state == 1, p->zmodem_status, wdir);
            }
            if (p == App_ActivePane()) App_StatusRefresh();
            break;
        }
        case SEV_TITLE:
            App_SetPaneTitle(p, ev->text);
            break;
        case SEV_BELL:
            MessageBeep(MB_OK);
            break;
        case SEV_CMD:
            if (ev->code == PLEX_CMD_EV_START) {
                p->cmd_running = true;
            } else if (ev->code == PLEX_CMD_EV_DONE) {
                p->cmd_running = false;
                if (p->cmd_notify_armed) {
                    p->cmd_notify_armed = false;
                    wchar_t title[256] = L"";
                    if (p->tab && p->tab->title[0]) {
                        wcsncpy(title, p->tab->title, 255);
                        title[255] = 0;
                    } else if (p->profile.name[0]) {
                        utf8_to_wide_buf(p->profile.name, title, 256);
                    } else if (p->profile.host[0]) {
                        utf8_to_wide_buf(p->profile.host, title, 256);
                    }
                    notify_command_done(p, title, ev->state, ev->cmd_ms);
                    if (p == App_ActivePane()) {
                        App_UpdateMenuChecks();
                        App_ToolbarRefresh();
                    }
                }
            }
            if (p == App_ActivePane()) App_StatusRefresh();
            break;
        case SEV_LOG:
            App_OnSessionLog(p, ev->state != 0, ev->state != 0 ? ev->text : NULL, ev->state != 0 ? NULL : ev->text);
            break;
        case SEV_NOTICE:
            /* Surface session notices (for example tunnel bind failures) in the
               status bar hint area without interrupting the terminal. */
            utf8_to_wide_buf(ev->text, p->zmodem_status, sizeof p->zmodem_status / sizeof p->zmodem_status[0]);
            if (p == App_ActivePane()) App_StatusRefresh();
            pane_invalidate(p);
            break;
        default:
            break;
    }
}

/* ---------------- mouse handling ---------------- */

static void mouse_select_drag(Pane *p, int x, int y, WPARAM wp) {
    (void)wp;
    if (!p->dragging || !p->sel_anchor_set) return;
    RECT crc;
    GetClientRect(p->hwnd, &crc);
    bool scrolled = false;
    if (y < p->margin_y) {
        pane_scroll_by(p, 1);
        scrolled = true;
    } else if (y >= crc.bottom - p->margin_y) {
        pane_scroll_by(p, -1);
        scrolled = true;
    }
    if (scrolled) pane_refresh_frame(p);
    if (!p->frame.cells || p->frame.rows <= 0) return;
    int col, row;
    pane_cell_at(p, x, y, &col, &row);
    if (y < p->margin_y) row = 0;
    if (y >= crc.bottom - p->margin_y) row = p->frame.rows - 1;
    int abs = p->frame.view_top + row;
    if (abs < 0) abs = 0;
    if (abs >= p->frame.total_lines) abs = p->frame.total_lines > 0 ? p->frame.total_lines - 1 : 0;
    if (abs != p->anchor_line || col != p->anchor_col) p->drag_moved = true;
    if (p->drag_moved) {
        selection_update(p, p->anchor_line, p->anchor_col, abs, col);
        pane_invalidate(p);
    }
}

static void pane_scroll_metrics(Pane *p, int client_h, int *thumb_h_out, float *travel_out, int *ty_out) {
    int rows = p->frame.rows > 0 ? p->frame.rows : 1;
    int sb = p->frame.sb_count;
    int total = sb + rows;
    float track_h = (float)(client_h > 0 ? client_h : 1);
    float th = track_h * (float)rows / (float)total;
    if (th < 28.0f) th = 28.0f;
    if (th > track_h) th = track_h;
    th = (float)(int)(th + 0.5f);
    float travel = track_h - th;
    if (travel < 0.0f) travel = 0.0f;
    float pos = sb > 0 ? (float)p->scroll_offset / (float)sb : 0.0f;
    if (thumb_h_out) *thumb_h_out = (int)th;
    if (travel_out) *travel_out = travel;
    if (ty_out) *ty_out = (int)(travel * (1.0f - pos) + 0.5f);
}

static uint64_t pane_dblclick_ms(void) {
    UINT t = GetDoubleClickTime();
    if (t < 100) t = 100;
    if (t > 1200) t = 1200;
    return (uint64_t)t;
}

static void pane_on_lbutton_down(Pane *p, WPARAM wp, LPARAM lp) {
    int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
    if (!pane_display_term(p)) {
        p->click_count = 0;
        return;
    }
    pane_refresh_frame(p);
    p->mouse_report_down = false;
    RECT crc;
    GetClientRect(p->hwnd, &crc);
    int mm = p->frame.mouse_mode;
    bool shift = (wp & MK_SHIFT) != 0;
    int col, row;
    pane_cell_at(p, x, y, &col, &row);
    if (mm && !shift) {
        mouse_report_press(p, 1, row, col, mouse_mods(wp), true);
        p->mouse_report_down = true;
        return;
    }
    if (!p->frame.alt_screen && x >= crc.right - p->sb_width) {
        if (p->frame.sb_count > 0) {
            int th = 0, ty = 0;
            float travel = 0.0f;
            pane_scroll_metrics(p, crc.bottom, &th, &travel, &ty);
            if (y >= ty && y < ty + th) {
                p->sb_dragging = true;
                p->sb_drag_dy = y - ty;
                SetCapture(p->hwnd);
                return;
            }
        }
        int page = p->rows > 1 ? p->rows - 1 : 1;
        pane_scroll_by(p, y < crc.bottom / 2 ? page : -page);
        return;
    }
    if (!p->frame.cells || p->frame.rows <= 0) return;
    int abs = p->frame.view_top + row;
    uint64_t now = now_ms();
    /* Windows only sends WM_LBUTTONDBLCLK on even clicks; the third press of a
       rapid click series arrives here as WM_LBUTTONDOWN. Extend the count and
       select the whole line. */
    if (p->click_count >= 2 && abs == p->last_click_line && now - p->last_click_ms < pane_dblclick_ms()) {
        p->click_count = 0;
        p->last_click_ms = now;
        p->last_click_line = abs;
        p->last_click_col = col;
        p->dragging = false;
        p->drag_moved = false;
        p->sel_anchor_set = false;
        select_line_at(p, abs);
        pane_invalidate(p);
        if (g_app.cfg && g_app.cfg->copy_on_select) pane_copy(p);
        App_RefreshChrome();
        return;
    }
    p->sel_anchor_set = true;
    p->anchor_line = abs;
    p->anchor_col = col;
    p->dragging = true;
    p->drag_moved = false;
    p->sel_active = false;
    p->last_click_ms = now;
    p->last_click_line = abs;
    p->last_click_col = col;
    p->click_count = 1;
    SetCapture(p->hwnd);
    pane_invalidate(p);
    App_RefreshChrome();
}

static void pane_on_lbutton_dblclk(Pane *p, WPARAM wp, LPARAM lp) {
    int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
    if (!pane_display_term(p)) return;
    pane_refresh_frame(p);
    if (!p->frame.cells || p->frame.rows <= 0) return;
    int col, row;
    pane_cell_at(p, x, y, &col, &row);
    int abs = p->frame.view_top + row;
    int mm = p->frame.mouse_mode;
    bool shift = (wp & MK_SHIFT) != 0;
    if (mm && !shift) {
        if (p->mouse_report_down) mouse_report_press(p, 1, row, col, mouse_mods(wp), false);
        mouse_report_press(p, 1, row, col, mouse_mods(wp), true);
        p->mouse_report_down = true;
        return;
    }
    uint64_t now = now_ms();
    if (abs == p->last_click_line && col == p->last_click_col && now - p->last_click_ms < pane_dblclick_ms()) {
        p->click_count++;
    } else {
        p->click_count = 1;
    }
    p->last_click_ms = now;
    p->last_click_line = abs;
    p->last_click_col = col;
    p->dragging = false;
    p->drag_moved = false;
    p->sel_anchor_set = false;
    if (p->click_count >= 3) {
        select_line_at(p, abs);
    } else {
        p->click_count = 2;
        Term *t = pane_display_term(p);
        int sl = abs, sc = col, el = abs, ec = col;
        const char *delims = g_app.cfg ? g_app.cfg->word_delimiters : NULL;
        if (t && term_select_word_ex(t, abs, col, delims, &sl, &sc, &el, &ec)) {
            p->sel_line0 = sl;
            p->sel_col0 = sc;
            p->sel_line1 = el;
            p->sel_col1 = ec;
            p->sel_active = true;
        } else {
            p->sel_line0 = abs;
            p->sel_col0 = col;
            p->sel_line1 = abs;
            p->sel_col1 = col;
            p->sel_active = true;
        }
    }
    pane_invalidate(p);
    if (p->sel_active && g_app.cfg && g_app.cfg->copy_on_select) pane_copy(p);
    App_RefreshChrome();
}

static void pane_on_lbutton_up(Pane *p, WPARAM wp, LPARAM lp) {
    int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
    bool had_capture = GetCapture() == p->hwnd;
    int col, row;
    pane_cell_at(p, x, y, &col, &row);
    if (!pane_display_term(p)) {
        p->dragging = false;
        p->sb_dragging = false;
        if (had_capture) ReleaseCapture();
        return;
    }
    pane_refresh_frame(p);
    if (p->mouse_report_down) {
        mouse_report_press(p, 1, row, col, mouse_mods(wp), false);
        p->mouse_report_down = false;
        if (had_capture) ReleaseCapture();
        return;
    }
    if (p->sb_dragging) {
        p->sb_dragging = false;
        if (had_capture) ReleaseCapture();
        return;
    }
    if (!p->dragging) {
        if (had_capture) ReleaseCapture();
        return;
    }
    /* Release capture only after handling the release: ReleaseCapture sends
       WM_CAPTURECHANGED synchronously, which clears p->dragging. */
    p->dragging = false;
    bool moved = p->drag_moved;
    bool had_sel = p->sel_active;
    if (had_sel && moved) {
        if (g_app.cfg && g_app.cfg->copy_on_select) pane_copy(p);
    } else if (!moved) {
        if (p->sel_active) {
            p->sel_active = false;
            pane_invalidate(p);
        }
    }
    p->sel_anchor_set = false;
    if (had_capture) ReleaseCapture();
    App_RefreshChrome();
}

static void pane_on_rbutton_down(Pane *p, WPARAM wp, LPARAM lp) {
    int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
    if (!pane_display_term(p)) return;
    pane_refresh_frame(p);
    int mm = p->frame.mouse_mode;
    bool shift = (wp & MK_SHIFT) != 0;
    if (mm && !shift) {
        int col, row;
        pane_cell_at(p, x, y, &col, &row);
        mouse_report_press(p, 3, row, col, mouse_mods(wp), true);
        p->mouse_report_right = true;
    }
}

static void pane_on_rbutton_up(Pane *p, WPARAM wp, LPARAM lp) {
    int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
    if (p->session) {
        pane_refresh_frame(p);
        int mm = p->frame.mouse_mode;
        bool shift = (wp & MK_SHIFT) != 0;
        if (mm && !shift && p->mouse_report_right) {
            int col, row;
            pane_cell_at(p, x, y, &col, &row);
            mouse_report_press(p, 3, row, col, mouse_mods(wp), false);
            p->mouse_report_right = false;
            return;
        }
    }
    p->mouse_report_right = false;
    int action = g_app.cfg ? g_app.cfg->mouse_right : 1;
    if (action == 0) return;
    if (action == 2) {
        pane_paste(p);
        return;
    }
    POINT sp;
    sp.x = x;
    sp.y = y;
    ClientToScreen(p->hwnd, &sp);
    pane_open_context_menu(p, sp.x, sp.y, p->hwnd);
}

static void pane_on_mousemove(Pane *p, WPARAM wp, LPARAM lp) {
    int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
    if (!pane_display_term(p)) return;
    pane_refresh_frame(p);
    if (p->sb_dragging) {
        if (p->frame.alt_screen || p->frame.sb_count <= 0) return;
        RECT crc;
        GetClientRect(p->hwnd, &crc);
        int th = 0, ty0 = 0;
        float travel = 0.0f;
        pane_scroll_metrics(p, crc.bottom, &th, &travel, &ty0);
        float ty = (float)(y - p->sb_drag_dy);
        if (ty < 0.0f) ty = 0.0f;
        if (ty > travel) ty = travel;
        float pos = travel > 0.0f ? 1.0f - ty / travel : 0.0f;
        int n = (int)(pos * (float)p->frame.sb_count + 0.5f);
        if (n < 0) n = 0;
        if (n > p->frame.sb_count) n = p->frame.sb_count;
        if (n != p->scroll_offset) {
            p->scroll_offset = n;
            pane_invalidate(p);
        }
        return;
    }
    int mm = p->frame.mouse_mode;
    bool shift = (wp & MK_SHIFT) != 0;
    if (mm && !shift && p->frame.rows > 0 && p->frame.cols > 0) {
        int col, row;
        pane_cell_at(p, x, y, &col, &row);
        mouse_report_move(p, row, col, mouse_mods(wp));
        return;
    }
    if (p->dragging && p->sel_anchor_set) {
        mouse_select_drag(p, x, y, wp);
    }
}

static void pane_on_mbutton(Pane *p, WPARAM wp, LPARAM lp, bool down) {
    int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
    if (!pane_display_term(p)) return;
    pane_refresh_frame(p);
    int mm = p->frame.mouse_mode;
    bool shift = (wp & MK_SHIFT) != 0;
    if (mm && !shift) {
        int col, row;
        pane_cell_at(p, x, y, &col, &row);
        mouse_report_press(p, 2, row, col, mouse_mods(wp), down);
        return;
    }
    if (!down) return;
    int action = g_app.cfg ? g_app.cfg->mouse_middle : 0;
    if (action == 1) {
        POINT sp;
        sp.x = x;
        sp.y = y;
        ClientToScreen(p->hwnd, &sp);
        pane_open_context_menu(p, sp.x, sp.y, p->hwnd);
    } else if (action == 2) {
        pane_paste(p);
    }
}

static void pane_on_wheel(Pane *p, WPARAM wp, LPARAM lp) {
    POINT pt;
    pt.x = GET_X_LPARAM(lp);
    pt.y = GET_Y_LPARAM(lp);
    ScreenToClient(p->hwnd, &pt);
    int delta = GET_WHEEL_DELTA_WPARAM(wp);
    int state = GET_KEYSTATE_WPARAM(wp);
    bool ctrl = (state & MK_CONTROL) != 0 || (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (ctrl) {
        App_ZoomFont(delta > 0 ? 1 : -1);
        return;
    }
    Term *t = pane_display_term(p);
    if (!t) return;
    pane_refresh_frame(p);
    int mm = p->frame.mouse_mode;
    int notches = delta / WHEEL_DELTA;
    if (notches == 0) notches = delta > 0 ? 1 : -1;
    if (mm && !(state & MK_SHIFT)) {
        int col, row;
        pane_cell_at(p, (int)pt.x, (int)pt.y, &col, &row);
        int btn = notches > 0 ? 4 : 5;
        int n = notches > 0 ? notches : -notches;
        for (int i = 0; i < n; i++) {
            mouse_report_press(p, btn, row, col, mouse_mods(state), true);
            mouse_report_press(p, btn, row, col, mouse_mods(state), false);
        }
        return;
    }
    if (p->frame.alt_screen) {
        /* Alternate screen has no local scrollback: scroll the remote pager/editor
           with cursor keys, like xterm's alternateScroll. */
        if (p->session && (state & MK_SHIFT) == 0 && session_connected(p->session)) {
            int key = notches > 0 ? VTERM_KEY_UP : VTERM_KEY_DOWN;
            int n = (notches > 0 ? notches : -notches) * 3;
            StrBuf out;
            sb_init(&out);
            for (int i = 0; i < n; i++) term_encode_key(t, key, VTERM_MOD_NONE, &out);
            pane_send_strbuf(p, &out);
            sb_free(&out);
        }
        return;
    }
    pane_scroll_by(p, notches * 3);
}

void pane_handle_wheel(Pane *p, WPARAM wp, LPARAM lp) {
    if (p && p->hwnd) pane_on_wheel(p, wp, lp);
}

/* ---------------- drag-and-drop ZMODEM upload ---------------- */

void pane_handle_drop_files(Pane *p, HDROP drop) {
    if (!drop) return;
    UINT total = DragQueryFileW(drop, 0xFFFFFFFFu, NULL, 0);
    if (total == 0 || !p) {
        DragFinish(drop);
        return;
    }
    HWND owner = p->hwnd ? p->hwnd : g_app.main;
    if (!p->session || !session_connected(p->session) || p->state != SS_CONNECTED) {
        MessageBoxW(owner, L"请先连接到远端会话，再把文件拖到终端窗口进行上传。", L"ZMODEM 上传",
                    MB_OK | MB_ICONINFORMATION);
        DragFinish(drop);
        return;
    }
    if (g_app.cfg && !g_app.cfg->zmodem_enabled) {
        MessageBoxW(owner, L"ZMODEM 文件传输已禁用，请先在“工具 → 选项 → 常规”中启用。", L"ZMODEM 上传",
                    MB_OK | MB_ICONINFORMATION);
        DragFinish(drop);
        return;
    }
    if (session_zmodem_busy(p->session)) {
        MessageBoxW(owner, L"当前会话正在传输文件，请等待完成后再拖入。", L"ZMODEM 上传",
                    MB_OK | MB_ICONINFORMATION);
        DragFinish(drop);
        return;
    }
    StrBuf sb;
    sb_init(&sb);
    int skipped_dirs = 0;
    for (UINT i = 0; i < total; i++) {
        UINT len = DragQueryFileW(drop, i, NULL, 0);
        if (len == 0) continue;
        wchar_t *wpath = xcalloc((size_t)len + 1, sizeof(wchar_t));
        if (!wpath) continue;
        DragQueryFileW(drop, i, wpath, len + 1);
        DWORD attr = GetFileAttributesW(wpath);
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            skipped_dirs++;
            free(wpath);
            continue;
        }
        char *u = wide_to_utf8(wpath);
        free(wpath);
        if (u && u[0]) {
            if (sb.len > 0) sb_append_c(&sb, '\n');
            sb_append_str(&sb, u);
        }
        free(u);
    }
    DragFinish(drop);
    if (sb.len == 0) {
        sb_free(&sb);
        if (skipped_dirs > 0) {
            MessageBoxW(owner, L"不支持直接上传文件夹，请拖入文件。", L"ZMODEM 上传", MB_OK | MB_ICONINFORMATION);
        }
        return;
    }
    bool ok = session_zmodem_upload_files(p->session, sb.data ? sb.data : "");
    sb_free(&sb);
    if (!ok) {
        MessageBoxW(owner, L"无法开始 ZMODEM 上传（会话可能已断开或正在传输）。", L"ZMODEM 上传",
                    MB_OK | MB_ICONWARNING);
    }
}

/* ---------------- window procedure ---------------- */

static LRESULT CALLBACK pane_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Pane *p = (Pane *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return 0;
        }
        case WM_SIZE:
            if (p) pane_resize_now(p);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            if (!p) break;
            if (p->renderer) {
                PAINTSTRUCT ps;
                BeginPaint(hwnd, &ps);
                renderer_paint(p);
                EndPaint(hwnd, &ps);
            } else {
                PAINTSTRUCT ps;
                HDC dc = BeginPaint(hwnd, &ps);
                RECT rc;
                GetClientRect(hwnd, &rc);
                FillRect(dc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
                EndPaint(hwnd, &ps);
            }
            return 0;
        }
        case WM_SETFOCUS:
            if (p) App_OnPaneFocused(p);
            return 0;
        case WM_MOUSEACTIVATE:
            return MA_ACTIVATE;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                SetCursor(LoadCursorW(NULL, IDC_IBEAM));
                return TRUE;
            }
            break;
        case WM_KEYDOWN:
            if (p && pane_on_keydown(p, wp, lp)) p->swallow_char = key_produces_char(wp);
            return 0;
        case WM_SYSKEYDOWN:
            if (p && pane_on_syskeydown(p, wp, lp)) return 0;
            break;
        case WM_SYSCHAR: {
            if (p && p->swallow_char) {
                p->swallow_char = false;
                return 0;
            }
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0 || (lp & (1 << 29)) != 0;
            if (p && alt && ctrl) {
                if ((p->session || pane_showing_local(p)) && wp >= 0x20) pane_send_unichar(p, (uint32_t)wp, VTERM_MOD_NONE);
                return 0;
            }
            break;
        }
        case WM_CHAR:
            if (p) pane_on_char(p, (wchar_t)wp, lp);
            return 0;
        case WM_DROPFILES:
            if (p) pane_handle_drop_files(p, (HDROP)wp);
            else DragFinish((HDROP)wp);
            return 0;
        case WM_IME_SETCONTEXT:
            lp &= ~(LPARAM)ISC_SHOWUICOMPOSITIONWINDOW;
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_IME_STARTCOMPOSITION:
            if (p) {
                p->composing = true;
                p->comp[0] = 0;
                pane_ime_update_pos(p);
                pane_invalidate(p);
            }
            return 0;
        case WM_IME_COMPOSITION:
            if (p) pane_on_ime_composition(p, lp);
            return 0;
        case WM_IME_ENDCOMPOSITION:
            if (p) {
                p->composing = false;
                p->comp[0] = 0;
                pane_invalidate(p);
            }
            return 0;
        case WM_IME_CHAR:
            return 0;
        case WM_LBUTTONDOWN:
            if (p) {
                SetFocus(hwnd);
                App_OnPaneFocused(p);
                pane_on_lbutton_down(p, wp, lp);
            }
            return 0;
        case WM_LBUTTONDBLCLK:
            if (p) {
                SetFocus(hwnd);
                App_OnPaneFocused(p);
                pane_on_lbutton_dblclk(p, wp, lp);
            }
            return 0;
        case WM_LBUTTONUP:
            if (p) pane_on_lbutton_up(p, wp, lp);
            return 0;
        case WM_MOUSEMOVE:
            if (p) pane_on_mousemove(p, wp, lp);
            return 0;
        case WM_RBUTTONDOWN:
            if (p) {
                SetFocus(hwnd);
                App_OnPaneFocused(p);
                pane_on_rbutton_down(p, wp, lp);
            }
            return 0;
        case WM_RBUTTONUP:
            if (p) pane_on_rbutton_up(p, wp, lp);
            return 0;
        case WM_MBUTTONDOWN:
            if (p) pane_on_mbutton(p, wp, lp, true);
            return 0;
        case WM_MBUTTONUP:
            if (p) pane_on_mbutton(p, wp, lp, false);
            return 0;
        case WM_MOUSEWHEEL:
            if (p) pane_on_wheel(p, wp, lp);
            return 0;
        case WM_CONTEXTMENU: {
            if (!p) break;
            POINT sp;
            if (lp == (LPARAM)-1) {
                GetCursorPos(&sp);
            } else {
                sp.x = GET_X_LPARAM(lp);
                sp.y = GET_Y_LPARAM(lp);
            }
            pane_open_context_menu(p, sp.x, sp.y, hwnd);
            return 0;
        }
        case WM_CAPTURECHANGED:
            if (p) {
                p->dragging = false;
                p->sb_dragging = false;
            }
            return 0;
        case WM_DESTROY:
            if (p) SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return 0;
        case PLEX_WM_LOCAL_PING: {
            LocalPingMsg *m = (LocalPingMsg *)lp;
            if (m) {
                if (p && m->gen == p->local_ping_gen) {
                    if (m->text && pane_showing_local(p) && p->local_term) local_puts(p, m->text);
                    if (m->done && p->local_ping_running) {
                        p->local_ping_running = false;
                        p->local_ping_cancel = NULL; /* worker closed the event */
                        if (p->local_ping_thread) {
                            CloseHandle(p->local_ping_thread);
                            p->local_ping_thread = NULL;
                        }
                        if (pane_showing_local(p) && p->local_term) local_print_prompt(p);
                    }
                    if (m->text) pane_invalidate(p);
                }
                free(m->text);
                free(m);
            }
            return 0;
        }
        case PLEX_WM_SESSION_EVENT: {
            SessionEvent *ev = (SessionEvent *)lp;
            if (p && ev) pane_handle_event(p, ev);
            free(ev);
            return 0;
        }
        default:
            break;
    }
    if (msg == PLEX_WM_SESSION_EVENT) return 0;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool pane_register_class(HINSTANCE inst) {
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = pane_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_IBEAM);
    wc.hbrBackground = NULL;
    wc.lpszClassName = PANE_CLASS;
    if (RegisterClassExW(&wc)) return true;
    return GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

Pane *pane_create(Tab *tab, HWND parent, int pane_id) {
    Pane *p = xcalloc(1, sizeof *p);
    if (!p) return NULL;
    p->tab = tab;
    p->pane_id = pane_id;
    p->state = SS_IDLE;
    p->find_backward = true; /* Xshell's Find dialog defaults to "up" */
    p->dpi = g_app.dpi > 0 ? g_app.dpi : 96;
    p->margin_x = MulDiv(6, p->dpi, 96);
    p->margin_y = MulDiv(4, p->dpi, 96);
    p->sb_width = MulDiv(16, p->dpi, 96);
    p->hwnd = CreateWindowExW(0, PANE_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 100, 100,
                              parent, NULL, g_app.inst, p);
    if (!p->hwnd) {
        free(p);
        return NULL;
    }
    DragAcceptFiles(p->hwnd, TRUE);
    int font_pt = g_app.cfg ? g_app.cfg->font_size : 9;
    const char *font_family = g_app.cfg ? g_app.cfg->font_family : "Consolas";
    p->renderer = renderer_create(p->hwnd, font_family, font_pt, p->dpi);
    renderer_get_cell(p->renderer, &p->cell_w, &p->cell_h);
    if (p->cell_w < 1.0f) p->cell_w = 8.0f;
    if (p->cell_h < 1.0f) p->cell_h = 16.0f;
    p->cols = 0;
    p->rows = 0;
    pane_resize_now(p);
    int sb_lines = g_app.cfg ? g_app.cfg->scrollback_lines : 2000;
    p->local_term = term_create(p->rows > 0 ? p->rows : 24, p->cols > 0 ? p->cols : 80, sb_lines);
    if (p->local_term) {
        term_apply_theme_of(p->local_term, pane_theme(p));
        p->local_hist_pos = -1;
        /* Greeting is printed on the first real WM_SIZE so it is not garbled
           by libvterm reflow when the pane is resized from its 100x100 creation size. */
        p->local_need_greet = true;
    }
    return p;
}

void pane_destroy(Pane *p) {
    if (!p) return;
    local_ping_abort(p);
    filebrowser_on_pane_destroy(p);
    notify_pane_destroyed(p);
    dialogs_find_close_for_pane(p);
    dialogs_zmodem_close(p);
    if (p->session) {
        session_destroy(p->session);
        p->session = NULL;
    }
    if (p->local_term) {
        term_destroy(p->local_term);
        p->local_term = NULL;
    }
    /* Remove any events that were posted while the worker was shutting down. */
    if (p->hwnd) {
        MSG msg;
        while (PeekMessageW(&msg, p->hwnd, PLEX_WM_SESSION_EVENT, PLEX_WM_SESSION_EVENT, PM_REMOVE)) {
            free((void *)msg.lParam);
        }
        while (PeekMessageW(&msg, p->hwnd, PLEX_WM_LOCAL_PING, PLEX_WM_LOCAL_PING, PM_REMOVE)) {
            LocalPingMsg *m = (LocalPingMsg *)msg.lParam;
            if (m) {
                free(m->text);
                free(m);
            }
        }
        DestroyWindow(p->hwnd);
        p->hwnd = NULL;
    }
    if (p->renderer) {
        renderer_destroy(p->renderer);
        p->renderer = NULL;
    }
    term_frame_free(&p->frame);
    free(p->find_hits);
    free(p);
}
