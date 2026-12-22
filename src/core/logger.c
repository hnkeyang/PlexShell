#include "core/logger.h"
#include "core/config.h"
#include "core/style.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define LOG_MAX_CELLS 16384

typedef struct {
    uint32_t ch;
    uint32_t fg;
    uint32_t bg;
    uint16_t flags;
} LogCell;

typedef struct {
    uint32_t fg;
    uint32_t bg;
    uint16_t flags;
} SgrState;

enum {
    P_NORMAL = 0,
    P_ESC,
    P_CSI,
    P_OSC,
    P_OSC_ESC,
    P_STR,
    P_STR_ESC,
    P_CHARSET
};

struct Logger {
    CRITICAL_SECTION cs;
    FILE *fp;
    char path[1024];
    int format;
    bool timestamps;
    bool raw;
    bool raw_line_start;
    bool active;

    LogCell *cells;
    int len;
    int cap;
    int cursor;

    SgrState sgr;
    int state;
    char csi[96];
    int csi_len;

    unsigned char u8[4];
    int u8_have;
    int u8_need;
};

static void sgr_reset(SgrState *s) {
    s->fg = PLEX_COLOR_DEFAULT;
    s->bg = PLEX_COLOR_DEFAULT;
    s->flags = 0;
}

static void sanitize_name(const char *in, char *out, size_t cap) {
    if (cap == 0) return;
    size_t j = 0;
    if (!in || !in[0]) in = "session";
    for (size_t i = 0; in[i] && j + 1 < cap; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c < 0x20 || strchr("<>:\"/\\|?*", c)) {
            out[j++] = '_';
        } else {
            out[j++] = (char)c;
        }
    }
    while (j > 0 && (out[j - 1] == ' ' || out[j - 1] == '.')) j--;
    out[j] = 0;
    if (j == 0) snprintf(out, cap, "session");
}

void logger_expand_template(const char *tmpl, const char *session_name, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!tmpl || !tmpl[0]) tmpl = PLEX_LOG_DEFAULT_TEMPLATE;
    char safe[160];
    sanitize_name(session_name ? session_name : "", safe, sizeof safe);
    char year[16], month[8], day[8], tim[16];
    format_time_str(year, sizeof year, "%Y");
    format_time_str(month, sizeof month, "%m");
    format_time_str(day, sizeof day, "%d");
    format_time_str(tim, sizeof tim, "%H%M%S");
    size_t j = 0;
    for (size_t i = 0; tmpl[i] && j + 1 < cap;) {
        if (tmpl[i] == '%') {
            char c = tmpl[i + 1];
            const char *rep = NULL;
            if (c == 'n') rep = safe;
            else if (c == 'Y') rep = year;
            else if (c == 'm') rep = month;
            else if (c == 'd') rep = day;
            else if (c == 't') rep = tim;
            if (rep) {
                for (size_t k = 0; rep[k] && j + 1 < cap; k++) out[j++] = rep[k];
                i += 2;
                continue;
            }
            if (c == '%') {
                out[j++] = '%';
                i += 2;
                continue;
            }
            out[j++] = tmpl[i++];
            continue;
        }
        out[j++] = tmpl[i++];
    }
    out[j] = 0;
    if (j == 0) str_copy(out, cap, "session.log");
}

int logger_format_from_path(const char *path) {
    if (!path) return PLEX_LOG_TXT;
    const char *slash = strrchr(path, '\\');
    const char *slash2 = strrchr(path, '/');
    if (slash2 && (!slash || slash2 > slash)) slash = slash2;
    const char *base = slash ? slash + 1 : path;
    const char *dot = strrchr(base, '.');
    if (dot && (str_ieq(dot, ".html") || str_ieq(dot, ".htm"))) return PLEX_LOG_HTML;
    return PLEX_LOG_TXT;
}

Logger *logger_create(void) {
    Logger *l = xcalloc(1, sizeof *l);
    InitializeCriticalSection(&l->cs);
    sgr_reset(&l->sgr);
    l->state = P_NORMAL;
    return l;
}

static void write_html_header(Logger *l, const char *session, const char *host) {
    fprintf(l->fp, "<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\">\n");
    fprintf(l->fp, "<title>PlexShell log - %s</title>\n", session);
    fprintf(l->fp,
            "<style>body{background:#000;color:#d4d4d4;font-family:Consolas,'Cascadia Mono','Microsoft YaHei UI',monospace;"
            "font-size:13px;margin:8px 12px;}.line{white-space:pre-wrap;word-break:break-all;line-height:1.35;}"
            ".ts{color:#7a7a7a;}.hdr{color:#8ab4f8;margin-bottom:8px;}</style></head><body>\n");
    fprintf(l->fp, "<div class=\"hdr\">PlexShell log - %s (%s) - started ", session, host);
    char ts[64];
    format_time_str(ts, sizeof ts, "%Y-%m-%d %H:%M:%S");
    fprintf(l->fp, "%s</div>\n", ts);
}

static bool open_unique_file(Logger *l, const char *dir, const char *session, int format, char *err, size_t err_cap) {
    char safe[160];
    sanitize_name(session, safe, sizeof safe);
    char date[16], tim[16];
    format_time_str(date, sizeof date, "%Y%m%d");
    format_time_str(tim, sizeof tim, "%H%M%S");
    const char *ext = format == PLEX_LOG_HTML ? "html" : "txt";

    wchar_t wdir[MAX_PATH];
    utf8_to_wide_buf(dir, wdir, MAX_PATH);
    if (!win_ensure_dir(wdir)) {
        str_copy(err, err_cap, "无法创建日志目录");
        return false;
    }
    for (int attempt = 0; attempt < 100; attempt++) {
        if (attempt == 0) {
            snprintf(l->path, sizeof l->path, "%s\\%s_%s_%s.%s", dir, safe, date, tim, ext);
        } else {
            snprintf(l->path, sizeof l->path, "%s\\%s_%s_%s_%d.%s", dir, safe, date, tim, attempt, ext);
        }
        wchar_t wpath[MAX_PATH];
        utf8_to_wide_buf(l->path, wpath, MAX_PATH);
        HANDLE h = CreateFileW(wpath, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
            l->fp = _wfopen(wpath, L"wb");
            if (!l->fp) {
                DeleteFileW(wpath);
                str_copy(err, err_cap, "无法写入日志文件");
                return false;
            }
            return true;
        }
        if (GetLastError() != ERROR_FILE_EXISTS) {
            str_copy(err, err_cap, "无法创建日志文件");
            return false;
        }
    }
    str_copy(err, err_cap, "无法创建唯一的日志文件名");
    return false;
}

static void logger_begin_locked(Logger *l, int format, bool timestamps, bool raw, const char *session_name,
                                const char *host) {
    l->format = format;
    l->timestamps = timestamps;
    l->raw = raw;
    l->raw_line_start = true;
    l->len = 0;
    l->cursor = 0;
    l->state = P_NORMAL;
    l->csi_len = 0;
    l->u8_have = 0;
    l->u8_need = 0;
    sgr_reset(&l->sgr);
    if (format == PLEX_LOG_HTML) {
        write_html_header(l, session_name ? session_name : "", host ? host : "");
        if (raw) fputs("<pre style=\"white-space:pre-wrap;margin:0;\">\n", l->fp);
    }
    l->active = true;
}

bool logger_start(Logger *l, const char *log_dir, const char *session_name, const char *host,
                  int format, bool timestamps, char *path_out, size_t path_cap, char *err, size_t err_cap) {
    EnterCriticalSection(&l->cs);
    if (l->active) {
        if (path_out) str_copy(path_out, path_cap, l->path);
        LeaveCriticalSection(&l->cs);
        return true;
    }
    if (err && err_cap) err[0] = 0;
    l->fp = NULL;
    bool ok = open_unique_file(l, log_dir, session_name, format, err, err_cap);
    if (!ok) {
        LeaveCriticalSection(&l->cs);
        return false;
    }
    logger_begin_locked(l, format, timestamps, false, session_name, host);
    if (path_out) str_copy(path_out, path_cap, l->path);
    fflush(l->fp);
    LeaveCriticalSection(&l->cs);
    return true;
}

static bool open_explicit_file(char *path, size_t path_cap, bool overwrite, char *err, size_t err_cap) {
    char dir[1024];
    dir[0] = 0;
    const char *bs = strrchr(path, '\\');
    const char *fs = strrchr(path, '/');
    const char *slash = bs;
    if (fs && (!slash || fs > slash)) slash = fs;
    if (slash && slash > path) {
        size_t n = (size_t)(slash - path);
        if (n >= sizeof dir) n = sizeof dir - 1;
        memcpy(dir, path, n);
        dir[n] = 0;
        wchar_t wdir[MAX_PATH];
        utf8_to_wide_buf(dir, wdir, MAX_PATH);
        if (!win_ensure_dir(wdir)) {
            str_copy(err, err_cap, "无法创建日志目录");
            return false;
        }
    }
    if (overwrite) {
        wchar_t wpath[MAX_PATH];
        utf8_to_wide_buf(path, wpath, MAX_PATH);
        FILE *fp = _wfopen(wpath, L"wb");
        if (!fp) {
            str_copy(err, err_cap, "无法创建日志文件");
            return false;
        }
        /* Store the resulting file handle through a static-free trick below. */
        fclose(fp);
        return true;
    }
    const char *base = slash ? slash + 1 : path;
    const char *dot = strrchr(base, '.');
    size_t stem_len = dot ? (size_t)(dot - path) : strlen(path);
    for (int attempt = 0; attempt < 100; attempt++) {
        char cand[1024];
        if (attempt == 0) {
            str_copy(cand, sizeof cand, path);
        } else if (dot) {
            snprintf(cand, sizeof cand, "%.*s_%d%s", (int)stem_len, path, attempt, dot);
        } else {
            snprintf(cand, sizeof cand, "%s_%d", path, attempt);
        }
        wchar_t wpath[MAX_PATH];
        utf8_to_wide_buf(cand, wpath, MAX_PATH);
        HANDLE h = CreateFileW(wpath, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
            FILE *fp = _wfopen(wpath, L"wb");
            if (!fp) {
                DeleteFileW(wpath);
                str_copy(err, err_cap, "无法写入日志文件");
                return false;
            }
            fclose(fp);
            str_copy(path, path_cap, cand);
            return true;
        }
        if (GetLastError() != ERROR_FILE_EXISTS) {
            str_copy(err, err_cap, "无法创建日志文件");
            return false;
        }
    }
    str_copy(err, err_cap, "无法创建唯一的日志文件名");
    return false;
}

bool logger_start_path(Logger *l, const char *path, const char *session_name, const char *host,
                       bool overwrite, bool timestamps, bool include_raw, char *path_out, size_t path_cap,
                       char *err, size_t err_cap) {
    if (!l || !path || !path[0]) return false;
    EnterCriticalSection(&l->cs);
    if (l->active) {
        if (path_out) str_copy(path_out, path_cap, l->path);
        LeaveCriticalSection(&l->cs);
        return true;
    }
    if (err && err_cap) err[0] = 0;
    l->fp = NULL;
    char full[1024];
    str_copy(full, sizeof full, path);
    if (!open_explicit_file(full, sizeof full, overwrite, err, err_cap)) {
        LeaveCriticalSection(&l->cs);
        return false;
    }
    wchar_t wpath[MAX_PATH];
    utf8_to_wide_buf(full, wpath, MAX_PATH);
    l->fp = _wfopen(wpath, L"wb");
    if (!l->fp) {
        str_copy(err, err_cap, "无法写入日志文件");
        LeaveCriticalSection(&l->cs);
        return false;
    }
    str_copy(l->path, sizeof l->path, full);
    int format = logger_format_from_path(l->path);
    logger_begin_locked(l, format, timestamps, include_raw, session_name, host);
    if (path_out) str_copy(path_out, path_cap, l->path);
    fflush(l->fp);
    LeaveCriticalSection(&l->cs);
    return true;
}

static void html_escape(FILE *fp, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        switch (s[i]) {
            case '&': fputs("&amp;", fp); break;
            case '<': fputs("&lt;", fp); break;
            case '>': fputs("&gt;", fp); break;
            case '"': fputs("&quot;", fp); break;
            default: fputc((unsigned char)s[i], fp); break;
        }
    }
}

static bool style_eq(const LogCell *c, const SgrState *s) {
    return c->fg == s->fg && c->bg == s->bg && c->flags == s->flags;
}

static void write_style_open(FILE *fp, const SgrState *s) {
    uint32_t fg = s->fg == PLEX_COLOR_DEFAULT ? PLEX_THEME_FG : s->fg;
    uint32_t bg = s->bg == PLEX_COLOR_DEFAULT ? PLEX_THEME_BG : s->bg;
    fputs("<span style=\"", fp);
    if (s->flags & PLEX_ATTR_REVERSE) {
        uint32_t t = fg;
        fg = bg;
        bg = t;
    }
    fprintf(fp, "color:#%06x;", fg & 0xFFFFFF);
    if (bg != PLEX_THEME_BG || s->fg != PLEX_COLOR_DEFAULT) {
        fprintf(fp, "background:#%06x;", bg & 0xFFFFFF);
    }
    if (s->flags & PLEX_ATTR_BOLD) fputs("font-weight:bold;", fp);
    if (s->flags & PLEX_ATTR_ITALIC) fputs("font-style:italic;", fp);
    if (s->flags & PLEX_ATTR_UNDERLINE) fputs("text-decoration:underline;", fp);
    if (s->flags & PLEX_ATTR_STRIKE) fputs("text-decoration:line-through;", fp);
    fputs("\">", fp);
}

static void flush_line(Logger *l, bool newline) {
    if (!l->fp) return;
    int len = l->len;
    if (l->format == PLEX_LOG_TXT) {
        StrBuf sb;
        sb_init(&sb);
        if (l->timestamps) {
            char ts[32];
            format_time_str(ts, sizeof ts, "%H:%M:%S");
            sb_appendf(&sb, "[%s] ", ts);
        }
        for (int i = 0; i < len; i++) {
            uint32_t cp = l->cells[i].ch;
            if (cp == 0) cp = ' ';
            char tmp[4];
            int n = utf8_encode(cp, tmp);
            sb_append(&sb, tmp, (size_t)n);
        }
        if (newline) sb_append_c(&sb, '\n');
        if (sb.len) fwrite(sb.data, 1, sb.len, l->fp);
        sb_free(&sb);
    } else {
        fputs("<div class=\"line\">", l->fp);
        if (l->timestamps) {
            char ts[32], body[64];
            format_time_str(ts, sizeof ts, "%H:%M:%S");
            snprintf(body, sizeof body, "[%s] ", ts);
            fputs("<span class=\"ts\">", l->fp);
            html_escape(l->fp, body, strlen(body));
            fputs("</span>", l->fp);
        }
        int i = 0;
        while (i < len) {
            SgrState st = {l->cells[i].fg, l->cells[i].bg, l->cells[i].flags};
            if (st.flags & PLEX_ATTR_CONCEAL) st.fg = st.bg == PLEX_COLOR_DEFAULT ? PLEX_THEME_BG : st.bg;
            int j = i + 1;
            while (j < len && style_eq(&l->cells[j], &st)) j++;
            StrBuf run;
            sb_init(&run);
            for (int k = i; k < j; k++) {
                uint32_t cp = l->cells[k].ch;
                if (cp == 0) cp = ' ';
                if (cp < 0x20 || cp == 0x7F) cp = ' ';
                char tmp[4];
                int n = utf8_encode(cp, tmp);
                sb_append(&run, tmp, (size_t)n);
            }
            if (st.fg == PLEX_COLOR_DEFAULT && st.bg == PLEX_COLOR_DEFAULT && st.flags == 0) {
                html_escape(l->fp, run.data ? run.data : "", run.len);
            } else {
                write_style_open(l->fp, &st);
                html_escape(l->fp, run.data ? run.data : "", run.len);
                fputs("</span>", l->fp);
            }
            sb_free(&run);
            i = j;
        }
        fputs("</div>\n", l->fp);
    }
    l->len = 0;
    l->cursor = 0;
    if (newline || l->format == PLEX_LOG_HTML) fflush(l->fp);
}

void logger_stop(Logger *l) {
    EnterCriticalSection(&l->cs);
    if (!l->fp) {
        l->active = false;
        LeaveCriticalSection(&l->cs);
        return;
    }
    if (l->len > 0) flush_line(l, false);
    if (l->format == PLEX_LOG_HTML) {
        if (l->raw) fputs("</pre>\n", l->fp);
        fputs("</body></html>\n", l->fp);
    }
    fflush(l->fp);
    fclose(l->fp);
    l->fp = NULL;
    l->active = false;
    l->raw = false;
    l->len = 0;
    l->cursor = 0;
    LeaveCriticalSection(&l->cs);
}

bool logger_active(Logger *l) {
    EnterCriticalSection(&l->cs);
    bool a = l->active;
    LeaveCriticalSection(&l->cs);
    return a;
}

void logger_copy_path(Logger *l, char *out, size_t cap) {
    EnterCriticalSection(&l->cs);
    if (out && cap) str_copy(out, cap, l->path);
    LeaveCriticalSection(&l->cs);
}

void logger_destroy(Logger *l) {
    if (!l) return;
    logger_stop(l);
    free(l->cells);
    DeleteCriticalSection(&l->cs);
    free(l);
}

/* ---------- ANSI tap ---------- */

static void put_cell(Logger *l, uint32_t cp) {
    if (l->cursor >= LOG_MAX_CELLS - 1) {
        flush_line(l, false);
    }
    if (l->cursor >= l->cap) {
        int ncap = l->cap ? l->cap * 2 : 256;
        while (ncap <= l->cursor) ncap *= 2;
        l->cells = xrealloc(l->cells, (size_t)ncap * sizeof(LogCell));
        l->cap = ncap;
    }
    l->cells[l->cursor].ch = cp;
    l->cells[l->cursor].fg = l->sgr.fg;
    l->cells[l->cursor].bg = l->sgr.bg;
    l->cells[l->cursor].flags = l->sgr.flags;
    l->cursor++;
    if (l->cursor > l->len) l->len = l->cursor;
}

static void log_control(Logger *l, unsigned char c) {
    switch (c) {
        case '\r':
            l->cursor = 0;
            break;
        case '\n':
            flush_line(l, true);
            break;
        case '\b':
            if (l->cursor > 0) l->cursor--;
            break;
        case '\t': {
            int next = ((l->cursor / 8) + 1) * 8;
            while (l->cursor < next) put_cell(l, ' ');
            break;
        }
        default:
            break;
    }
}

static uint32_t color256(uint32_t idx) {
    return idx < 256 ? plex_xterm256(idx) : 0x808080;
}

static void apply_sgr(Logger *l, const int *args, int n) {
    if (n == 0) {
        sgr_reset(&l->sgr);
        return;
    }
    for (int i = 0; i < n; i++) {
        int a = args[i];
        switch (a) {
            case 0: sgr_reset(&l->sgr); break;
            case 1: l->sgr.flags |= PLEX_ATTR_BOLD; break;
            case 3: l->sgr.flags |= PLEX_ATTR_ITALIC; break;
            case 4: l->sgr.flags |= PLEX_ATTR_UNDERLINE; break;
            case 5: case 6: l->sgr.flags |= PLEX_ATTR_BLINK; break;
            case 7: l->sgr.flags |= PLEX_ATTR_REVERSE; break;
            case 8: l->sgr.flags |= PLEX_ATTR_CONCEAL; break;
            case 9: l->sgr.flags |= PLEX_ATTR_STRIKE; break;
            case 21: case 22: l->sgr.flags &= ~(uint16_t)PLEX_ATTR_BOLD; break;
            case 23: l->sgr.flags &= ~(uint16_t)PLEX_ATTR_ITALIC; break;
            case 24: l->sgr.flags &= ~(uint16_t)PLEX_ATTR_UNDERLINE; break;
            case 25: l->sgr.flags &= ~(uint16_t)PLEX_ATTR_BLINK; break;
            case 27: l->sgr.flags &= ~(uint16_t)PLEX_ATTR_REVERSE; break;
            case 28: l->sgr.flags &= ~(uint16_t)PLEX_ATTR_CONCEAL; break;
            case 29: l->sgr.flags &= ~(uint16_t)PLEX_ATTR_STRIKE; break;
            case 30: case 31: case 32: case 33: case 34: case 35: case 36: case 37:
                l->sgr.fg = PLEX_PALETTE[a - 30];
                break;
            case 39: l->sgr.fg = PLEX_COLOR_DEFAULT; break;
            case 40: case 41: case 42: case 43: case 44: case 45: case 46: case 47:
                l->sgr.bg = PLEX_PALETTE[a - 40];
                break;
            case 49: l->sgr.bg = PLEX_COLOR_DEFAULT; break;
            case 90: case 91: case 92: case 93: case 94: case 95: case 96: case 97:
                l->sgr.fg = PLEX_PALETTE[8 + a - 90];
                break;
            case 100: case 101: case 102: case 103: case 104: case 105: case 106: case 107:
                l->sgr.bg = PLEX_PALETTE[8 + a - 100];
                break;
            case 38: case 48: {
                bool is_fg = a == 38;
                if (i + 1 < n && args[i + 1] == 5 && i + 2 < n) {
                    uint32_t col = color256((uint32_t)args[i + 2]);
                    if (is_fg) l->sgr.fg = col; else l->sgr.bg = col;
                    i += 2;
                } else if (i + 1 < n && args[i + 1] == 2 && i + 4 < n) {
                    uint32_t col = ((uint32_t)(args[i + 2] & 0xFF) << 16) | ((uint32_t)(args[i + 3] & 0xFF) << 8) |
                                   (uint32_t)(args[i + 4] & 0xFF);
                    if (is_fg) l->sgr.fg = col; else l->sgr.bg = col;
                    i += 4;
                } else {
                    i = n;
                }
                break;
            }
            default:
                break;
        }
    }
}

static void process_csi(Logger *l) {
    char *buf = l->csi;
    buf[l->csi_len] = 0;
    char final = l->csi_len ? buf[l->csi_len - 1] : 0;
    if (final != 'm') return;
    buf[l->csi_len - 1] = 0;
    if (buf[0] == '?') return;
    int args[32];
    int n = 0;
    char *p = buf;
    while (*p && n < 32) {
        if (*p == ';') {
            args[n++] = 0;
            p++;
            continue;
        }
        if (*p == ':') {
            /* Colon sub-parameters are not needed for our log palette; skip to next ';'. */
            while (*p && *p != ';') p++;
            if (*p == ';') p++;
            continue;
        }
        int v = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10 + (*p - '0');
            p++;
        }
        args[n++] = v;
        if (*p == ';') {
            p++;
        } else if (*p == ':') {
            while (*p && *p != ';') p++;
            if (*p == ';') p++;
        } else if (*p) {
            break;
        }
    }
    apply_sgr(l, args, n);
}

static void put_utf8_byte(Logger *l, unsigned char b) {
    if (l->u8_have == 0) {
        if (b < 0x80) {
            if (b >= 0x20 && b != 0x7F) put_cell(l, b);
            else if (b == 0x09 || b == 0x0A || b == 0x0D || b == 0x08) log_control(l, b);
            return;
        }
        if ((b & 0xE0) == 0xC0) {
            l->u8_need = 2;
            l->u8[0] = b;
            l->u8_have = 1;
        } else if ((b & 0xF0) == 0xE0) {
            l->u8_need = 3;
            l->u8[0] = b;
            l->u8_have = 1;
        } else if ((b & 0xF8) == 0xF0) {
            l->u8_need = 4;
            l->u8[0] = b;
            l->u8_have = 1;
        }
        return;
    }
    if ((b & 0xC0) != 0x80) {
        l->u8_have = 0;
        l->u8_need = 0;
        return;
    }
    l->u8[l->u8_have++] = b;
    if (l->u8_have >= l->u8_need) {
        uint32_t cp = 0;
        int k = utf8_decode_one((const char *)l->u8, (size_t)l->u8_have, &cp);
        if (k > 0 && cp >= 0x20 && cp != 0x7F) put_cell(l, cp);
        l->u8_have = 0;
        l->u8_need = 0;
    }
}

static void raw_feed_locked(Logger *l, const char *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        unsigned char b = (unsigned char)data[i];
        if (b == 0) continue;
        if (l->raw_line_start && b != '\n' && b != '\r') {
            if (l->timestamps) {
                char ts[32], body[48];
                format_time_str(ts, sizeof ts, "%H:%M:%S");
                snprintf(body, sizeof body, "[%s] ", ts);
                if (l->format == PLEX_LOG_HTML) {
                    fputs("<span class=\"ts\">", l->fp);
                    html_escape(l->fp, body, strlen(body));
                    fputs("</span>", l->fp);
                } else {
                    fputs(body, l->fp);
                }
            }
            l->raw_line_start = false;
        }
        if (l->format == PLEX_LOG_HTML) {
            if (b != '\r') {
                char c = (char)b;
                html_escape(l->fp, &c, 1);
            }
        } else {
            fputc((int)b, l->fp);
        }
        if (b == '\n') {
            l->raw_line_start = true;
            if (l->format == PLEX_LOG_TXT) fflush(l->fp);
        }
    }
    if (l->format == PLEX_LOG_HTML) fflush(l->fp);
}

void logger_feed(Logger *l, const char *data, size_t len) {
    if (!l || !data || !len) return;
    EnterCriticalSection(&l->cs);
    if (!l->fp) {
        LeaveCriticalSection(&l->cs);
        return;
    }
    if (l->raw) {
        raw_feed_locked(l, data, len);
        LeaveCriticalSection(&l->cs);
        return;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char b = (unsigned char)data[i];
        switch (l->state) {
            case P_NORMAL:
                if (b == 0x1B) l->state = P_ESC;
                else put_utf8_byte(l, b);
                break;
            case P_ESC:
                if (b == '[') {
                    l->state = P_CSI;
                    l->csi_len = 0;
                } else if (b == ']') {
                    l->state = P_OSC;
                } else if (b == 'P' || b == '^' || b == '_' || b == 'X') {
                    l->state = P_STR;
                } else if (b == '(' || b == ')' || b == '*' || b == '+' || b == '#' || b == '%') {
                    l->state = P_CHARSET;
                } else if (b == 0x1B) {
                    l->state = P_ESC;
                } else {
                    l->state = P_NORMAL;
                }
                break;
            case P_CSI:
                if (b == 0x1B) {
                    l->state = P_ESC;
                } else if (b >= 0x40 && b <= 0x7E) {
                    if (l->csi_len < (int)sizeof l->csi - 1) l->csi[l->csi_len++] = (char)b;
                    process_csi(l);
                    l->state = P_NORMAL;
                } else if (l->csi_len < (int)sizeof l->csi - 1 && b >= 0x20) {
                    l->csi[l->csi_len++] = (char)b;
                }
                break;
            case P_OSC:
                if (b == 0x07) l->state = P_NORMAL;
                else if (b == 0x1B) l->state = P_OSC_ESC;
                break;
            case P_OSC_ESC:
                l->state = (b == '\\') ? P_NORMAL : P_OSC;
                break;
            case P_STR:
                if (b == 0x1B) l->state = P_STR_ESC;
                break;
            case P_STR_ESC:
                l->state = (b == '\\') ? P_NORMAL : P_STR;
                break;
            case P_CHARSET:
                l->state = P_NORMAL;
                break;
            default:
                l->state = P_NORMAL;
                break;
        }
    }
    LeaveCriticalSection(&l->cs);
}
