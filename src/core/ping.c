#include "core/ping.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_err(char *err, size_t cap, const char *msg) {
    if (err && cap) str_copy(err, cap, msg ? msg : "");
}

static bool ping_parse_int(const char *s, long min_v, long max_v, int *out) {
    if (!s || !*s) return false;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (!end || *end != 0 || v < min_v || v > max_v) return false;
    *out = (int)v;
    return true;
}

bool ping_parse_args(const char *args, PingOptions *out, char *err, size_t err_cap) {
    if (err && err_cap) err[0] = 0;
    if (!out) return false;
    memset(out, 0, sizeof *out);
    out->count = PLEX_PING_DEFAULT_COUNT;
    out->timeout_ms = PLEX_PING_DEFAULT_TIMEOUT_MS;
    if (!args) args = "";

    char toks[8][256];
    int nt = 0;
    const char *s = args;
    while (*s && nt < 8) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        int n = 0;
        while (*s && *s != ' ' && *s != '\t' && n < 255) toks[nt][n++] = *s++;
        toks[nt][n] = 0;
        nt++;
    }

    bool have_host = false;
    for (int i = 0; i < nt; i++) {
        const char *t = toks[i];
        if (t[0] == '-' || t[0] == '/') {
            const char *flag = t + 1;
            if (str_ieq(flag, "4")) continue;
            if (str_ieq(flag, "6")) {
                set_err(err, err_cap, "暂不支持 IPv6，请使用 IPv4 地址或主机名。");
                return false;
            }
            if (str_ieq(flag, "n") || str_ieq(flag, "c")) {
                int v = 0;
                if (i + 1 >= nt || !ping_parse_int(toks[i + 1], PLEX_PING_MIN_COUNT, PLEX_PING_MAX_COUNT, &v)) {
                    char msg[160];
                    snprintf(msg, sizeof msg, "无效的 Ping 次数（范围 %d-%d）。", PLEX_PING_MIN_COUNT,
                             PLEX_PING_MAX_COUNT);
                    set_err(err, err_cap, msg);
                    return false;
                }
                out->count = v;
                i++;
                continue;
            }
            if (str_ieq(flag, "w")) {
                int v = 0;
                if (i + 1 >= nt || !ping_parse_int(toks[i + 1], PLEX_PING_MIN_TIMEOUT_MS, PLEX_PING_MAX_TIMEOUT_MS, &v)) {
                    char msg[160];
                    snprintf(msg, sizeof msg, "无效的超时时间（范围 %d-%d 毫秒）。", PLEX_PING_MIN_TIMEOUT_MS,
                             PLEX_PING_MAX_TIMEOUT_MS);
                    set_err(err, err_cap, msg);
                    return false;
                }
                out->timeout_ms = v;
                i++;
                continue;
            }
            char msg[512];
            snprintf(msg, sizeof msg, "未知参数: %s（用法: ping [-n 次数] [-w 超时毫秒] <host>）", t);
            set_err(err, err_cap, msg);
            return false;
        }
        if (have_host) {
            set_err(err, err_cap, "参数过多（用法: ping [-n 次数] [-w 超时毫秒] <host>）");
            return false;
        }
        str_copy(out->host, sizeof out->host, t);
        have_host = true;
    }
    if (!have_host || !out->host[0]) {
        set_err(err, err_cap, "用法: ping [-n 次数] [-w 超时毫秒] <host>");
        return false;
    }
    return true;
}

static INIT_ONCE g_ping_wsa_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK ping_wsa_init(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    return TRUE;
}

static void ping_sleep(HANDLE cancel_event, DWORD total_ms) {
    DWORD waited = 0;
    while (waited < total_ms) {
        DWORD chunk = total_ms - waited;
        if (chunk > 50) chunk = 50;
        if (cancel_event) {
            if (WaitForSingleObject(cancel_event, chunk) == WAIT_OBJECT_0) return;
        } else {
            Sleep(chunk);
        }
        waited += chunk;
    }
}

static bool ping_cancelled(HANDLE cancel_event) {
    return cancel_event && WaitForSingleObject(cancel_event, 0) == WAIT_OBJECT_0;
}

bool ping_run(const PingOptions *opts, HANDLE cancel_event, PingLineFn on_line, void *ctx) {
    if (!opts || !opts->host[0] || !on_line) return false;
    InitOnceExecuteOnce(&g_ping_wsa_once, ping_wsa_init, NULL, NULL);

    char line[512];
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    struct addrinfo *res = NULL;
    int gai = getaddrinfo(opts->host, NULL, &hints, &res);
    if (gai != 0 || !res) {
        snprintf(line, sizeof line, "Ping 请求找不到主机 %s。请检查该名称，然后重试。\r\n", opts->host);
        on_line(ctx, line);
        if (res) freeaddrinfo(res);
        return false;
    }

    const struct sockaddr_in *sa = (const struct sockaddr_in *)res->ai_addr;
    IPAddr addr = sa->sin_addr.s_addr;
    char ipbuf[64] = "";
    if (!inet_ntop(AF_INET, &sa->sin_addr, ipbuf, sizeof ipbuf)) str_copy(ipbuf, sizeof ipbuf, opts->host);

    int count = opts->count;
    if (count < PLEX_PING_MIN_COUNT) count = PLEX_PING_MIN_COUNT;
    if (count > PLEX_PING_MAX_COUNT) count = PLEX_PING_MAX_COUNT;
    int timeout_ms = opts->timeout_ms > 0 ? opts->timeout_ms : PLEX_PING_DEFAULT_TIMEOUT_MS;

    snprintf(line, sizeof line, "正在 Ping %s [%s] 具有 32 字节的数据:\r\n", opts->host, ipbuf);
    on_line(ctx, line);

    HANDLE icmp = IcmpCreateFile();
    if (icmp == INVALID_HANDLE_VALUE) {
        on_line(ctx, "无法创建 ICMP 句柄。\r\n");
        freeaddrinfo(res);
        return false;
    }

    struct {
        ICMP_ECHO_REPLY reply;
        unsigned char extra[64];
    } reply_buf;
    static const char payload[] = "abcdefghijklmnopqrstuvwabcdefghi";
    int sent = 0, received = 0;
    unsigned long min_ms = 0, max_ms = 0, sum_ms = 0;
    bool cancelled = false;

    for (int i = 0; i < count; i++) {
        if (ping_cancelled(cancel_event)) {
            cancelled = true;
            break;
        }
        memset(&reply_buf, 0, sizeof reply_buf);
        DWORD n = IcmpSendEcho(icmp, addr, (LPVOID)payload, (WORD)(sizeof payload - 1), NULL, &reply_buf,
                               sizeof reply_buf, (DWORD)timeout_ms);
        sent++;
        if (n > 0 && reply_buf.reply.Status == IP_SUCCESS) {
            unsigned long rtt = reply_buf.reply.RoundTripTime;
            received++;
            sum_ms += rtt;
            if (received == 1 || rtt < min_ms) min_ms = rtt;
            if (received == 1 || rtt > max_ms) max_ms = rtt;
            if (rtt == 0) {
                snprintf(line, sizeof line, "来自 %s 的回复: 字节=32 时间<1ms TTL=%u\r\n", ipbuf,
                         (unsigned)reply_buf.reply.Options.Ttl);
            } else {
                snprintf(line, sizeof line, "来自 %s 的回复: 字节=32 时间=%lums TTL=%u\r\n", ipbuf, rtt,
                         (unsigned)reply_buf.reply.Options.Ttl);
            }
            on_line(ctx, line);
        } else {
            DWORD st = (n > 0) ? reply_buf.reply.Status : GetLastError();
            if (st == IP_REQ_TIMED_OUT)
                on_line(ctx, "请求超时。\r\n");
            else if (st == IP_DEST_NET_UNREACHABLE)
                on_line(ctx, "无法访问目标网。\r\n");
            else if (st == IP_DEST_HOST_UNREACHABLE)
                on_line(ctx, "无法访问目标主机。\r\n");
            else if (st == IP_TTL_EXPIRED_TRANSIT)
                on_line(ctx, "传输中过期。\r\n");
            else {
                snprintf(line, sizeof line, "Ping 失败 (错误码 %lu)。\r\n", (unsigned long)st);
                on_line(ctx, line);
            }
        }
        if (i + 1 < count && !cancelled) {
            if (ping_cancelled(cancel_event)) {
                cancelled = true;
                break;
            }
            ping_sleep(cancel_event, 500);
            if (ping_cancelled(cancel_event)) {
                cancelled = true;
                break;
            }
        }
    }
    IcmpCloseHandle(icmp);
    freeaddrinfo(res);
    (void)cancelled;

    int lost = sent - received;
    int loss_pct = sent > 0 ? lost * 100 / sent : 0;
    snprintf(line, sizeof line,
             "\r\n%s 的 Ping 统计信息:\r\n    数据包: 已发送 = %d，已接收 = %d，丢失 = %d (%d%% 丢失)，\r\n", ipbuf,
             sent, received, lost, loss_pct);
    on_line(ctx, line);
    if (received > 0) {
        unsigned long avg = sum_ms / (unsigned long)received;
        snprintf(line, sizeof line,
                 "往返行程的估计时间(以毫秒为单位):\r\n    最短 = %lums，最长 = %lums，平均 = %lums\r\n", min_ms,
                 max_ms, avg);
        on_line(ctx, line);
    }
    return received > 0;
}
