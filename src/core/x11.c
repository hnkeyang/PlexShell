#include "core/x11.h"
#include "core/util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool x11_parse_fail(char *err, size_t err_cap, const char *msg) {
    if (err && err_cap) str_copy(err, err_cap, msg);
    return false;
}

bool x11_parse_display(const char *display, X11Display *out, char *err, size_t err_cap) {
    if (err && err_cap) err[0] = 0;
    if (!out) return x11_parse_fail(err, err_cap, "X DISPLAY 参数无效。");
    memset(out, 0, sizeof *out);
    if (!display) return x11_parse_fail(err, err_cap, "X DISPLAY 不能为空。");

    char buf[256];
    while (*display && isspace((unsigned char)*display)) display++;
    size_t n = strlen(display);
    while (n > 0 && isspace((unsigned char)display[n - 1])) n--;
    if (n == 0) return x11_parse_fail(err, err_cap, "X DISPLAY 不能为空。");
    if (n >= sizeof buf) return x11_parse_fail(err, err_cap, "X DISPLAY 过长。");
    memcpy(buf, display, n);
    buf[n] = 0;

    const char *colon = NULL;
    const char *host_start = buf;
    size_t host_len = 0;
    if (buf[0] == '[') {
        char *close = strchr(buf, ']');
        if (!close || close[1] != ':') {
            return x11_parse_fail(err, err_cap, "X DISPLAY 格式无效，应为 主机:显示号.屏幕号（如 localhost:0.0）。");
        }
        host_start = buf + 1;
        host_len = (size_t)(close - (buf + 1));
        colon = close + 1;
    } else {
        colon = strrchr(buf, ':');
        if (!colon) {
            return x11_parse_fail(err, err_cap, "X DISPLAY 格式无效，应为 主机:显示号.屏幕号（如 localhost:0.0）。");
        }
        host_len = (size_t)(colon - buf);
        if (memchr(host_start, ':', host_len) != NULL) {
            return x11_parse_fail(err, err_cap, "X DISPLAY 的 IPv6 地址需要用方括号括起来（如 [::1]:0.0）。");
        }
    }

    const char *p = colon + 1;
    if (*p < '0' || *p > '9') {
        return x11_parse_fail(err, err_cap, "X DISPLAY 缺少显示号（如 localhost:0.0）。");
    }
    char *end = NULL;
    long dnum = strtol(p, &end, 10);
    if (end == p || dnum < 0 || dnum > 59535) {
        return x11_parse_fail(err, err_cap, "X DISPLAY 的显示号超出范围（0-59535）。");
    }
    int screen = 0;
    if (*end == '.') {
        const char *sp = end + 1;
        if (*sp < '0' || *sp > '9') {
            return x11_parse_fail(err, err_cap, "X DISPLAY 的屏幕号无效。");
        }
        char *send = NULL;
        long s = strtol(sp, &send, 10);
        if (send == sp || s < 0 || s > 32767 || *send) {
            return x11_parse_fail(err, err_cap, "X DISPLAY 的屏幕号无效。");
        }
        screen = (int)s;
        end = send;
    }
    if (*end) {
        return x11_parse_fail(err, err_cap, "X DISPLAY 格式无效，应为 主机:显示号.屏幕号（如 localhost:0.0）。");
    }

    /* Optional OpenSSH-style host/unix suffix. */
    const char *hs = host_start;
    const char *slash = memchr(hs, '/', host_len);
    if (slash) {
        const char *suf = slash + 1;
        size_t suflen = host_len - (size_t)(slash - hs) - 1;
        if (suflen == 4 && _strnicmp(suf, "unix", 4) == 0) host_len = (size_t)(slash - hs);
        else return x11_parse_fail(err, err_cap, "X DISPLAY 的主机名无效。");
    }
    char host[256];
    if (host_len == 0 || (host_len == 4 && _strnicmp(hs, "unix", 4) == 0)) {
        str_copy(host, sizeof host, "localhost");
    } else {
        if (host_len >= sizeof host) return x11_parse_fail(err, err_cap, "X DISPLAY 的主机名过长。");
        memcpy(host, hs, host_len);
        host[host_len] = 0;
    }
    str_copy(out->host, sizeof out->host, host);
    out->port = 6000 + (int)dnum;
    out->screen = screen;
    return true;
}
