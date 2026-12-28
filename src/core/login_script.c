#include "core/login_script.h"
#include "core/util.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static unsigned char ascii_lower(unsigned char c) {
    return (unsigned char)tolower(c);
}

static bool expect_suffix_match(const char *buf, size_t len, const char *needle) {
    size_t n = strlen(needle);
    if (n == 0 || n > len) return false;
    const char *start = buf + len - n;
    for (size_t i = 0; i < n; i++) {
        if (ascii_lower((unsigned char)start[i]) != ascii_lower((unsigned char)needle[i])) return false;
    }
    return true;
}

static bool rule_valid(const ExpectSendRule *r) {
    return r && r->expect[0] != 0;
}

void login_matcher_reset(LoginMatcher *m, const Profile *p) {
    if (!m) return;
    memset(m, 0, sizeof *m);
    if (!p || !p->use_expect_send || p->expect_send_count <= 0) {
        m->done = true;
        return;
    }
    int count = p->expect_send_count;
    if (count > PLEX_MAX_EXPECT_SEND) count = PLEX_MAX_EXPECT_SEND;
    size_t max_expect = 0;
    for (int i = 0; i < count; i++) {
        size_t n = strlen(p->expect_send[i].expect);
        if (n > max_expect) max_expect = n;
    }
    m->max_expect = max_expect;
    while (m->next_rule < count && !rule_valid(&p->expect_send[m->next_rule])) m->next_rule++;
    if (m->next_rule >= count) m->done = true;
}

static void emit_send(LoginSendFn send_fn, void *ctx, const char *text) {
    if (!send_fn || !text || !text[0]) return;
    size_t n = strlen(text);
    send_fn(ctx, text, n);
    if (text[n - 1] != '\r' && text[n - 1] != '\n') send_fn(ctx, "\r", 1);
}

void login_matcher_feed(LoginMatcher *m, const Profile *p, const char *data, size_t len, LoginSendFn send_fn,
                        void *ctx) {
    if (!m || !p || !data || !len || m->done) return;
    int count = p->expect_send_count;
    if (count > PLEX_MAX_EXPECT_SEND) count = PLEX_MAX_EXPECT_SEND;
    if (!p->use_expect_send || count <= 0) return;

    for (size_t i = 0; i < len; i++) {
        while (m->next_rule < count && !rule_valid(&p->expect_send[m->next_rule])) m->next_rule++;
        if (m->next_rule >= count) {
            m->done = true;
            m->len = 0;
            return;
        }
        if (m->max_expect == 0) m->max_expect = 1;
        if (m->len >= sizeof m->buf - 1) {
            size_t keep = m->max_expect > 1 ? m->max_expect - 1 : 1;
            if (keep > sizeof m->buf - 1) keep = sizeof m->buf - 1;
            memmove(m->buf, m->buf + m->len - keep, keep);
            m->len = keep;
        }
        m->buf[m->len++] = data[i];
        const ExpectSendRule *r = &p->expect_send[m->next_rule];
        if (expect_suffix_match(m->buf, m->len, r->expect)) {
            emit_send(send_fn, ctx, r->send);
            m->next_rule++;
            m->len = 0;
            while (m->next_rule < count && !rule_valid(&p->expect_send[m->next_rule])) m->next_rule++;
            if (m->next_rule >= count) {
                m->done = true;
                return;
            }
        }
    }
}

char *login_script_read_file(const char *path_utf8, size_t *len_out) {
    if (len_out) *len_out = 0;
    if (!path_utf8 || !path_utf8[0]) return NULL;
    wchar_t *wpath = utf8_to_wide(path_utf8);
    if (!wpath) return NULL;
    HANDLE h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 256 * 1024) {
        CloseHandle(h);
        return NULL;
    }
    size_t len = (size_t)sz.QuadPart;
    unsigned char *raw = xmalloc(len + 2);
    size_t got = 0;
    while (got < len) {
        DWORD rd = 0;
        if (!ReadFile(h, raw + got, (DWORD)(len - got), &rd, NULL) || rd == 0) break;
        got += rd;
    }
    CloseHandle(h);
    raw[got] = 0;
    raw[got + 1] = 0;

    char *out = NULL;
    size_t out_len = 0;
    if (got >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        size_t n = (got - 2) / 2;
        wchar_t *wbuf = xcalloc(n + 1, sizeof(wchar_t));
        if (n > 0) memcpy(wbuf, raw + 2, n * sizeof(wchar_t));
        wbuf[n] = 0;
        out = wide_to_utf8(wbuf);
        free(wbuf);
        out_len = out ? strlen(out) : 0;
    } else {
        size_t skip = (got >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) ? 3 : 0;
        out_len = got - skip;
        out = xmalloc(out_len + 1);
        if (out_len) memcpy(out, raw + skip, out_len);
        out[out_len] = 0;
    }
    free(raw);
    if (!out) return NULL;
    if (len_out) *len_out = out_len;
    return out;
}

bool login_script_next_command(const char **cursor, char *out, size_t cap) {
    if (!cursor || !out || cap == 0) return false;
    const char *p = *cursor;
    if (!p) return false;
    while (*p) {
        const char *line_start = p;
        const char *nl = strchr(p, '\n');
        const char *line_end = nl ? nl : p + strlen(p);
        const char *next = nl ? nl + 1 : line_end;

        const char *a = line_start;
        while (a < line_end && (*a == ' ' || *a == '\t' || *a == '\r')) a++;
        const char *b = line_end;
        while (b > a && (b[-1] == ' ' || b[-1] == '\t' || b[-1] == '\r')) b--;
        p = next;
        if (a == b) continue;
        if (*a == '#') continue;
        size_t n = (size_t)(b - a);
        if (n >= cap) n = cap - 1;
        memcpy(out, a, n);
        out[n] = 0;
        *cursor = p;
        return true;
    }
    *cursor = p;
    return false;
}
