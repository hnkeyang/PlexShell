#include "term/term.h"
#include "core/config.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <vterm.h>
#include <vterm_keycodes.h>

typedef struct {
    PlexCell *cells;
    int cols;
    bool wrapped; /* best-effort: this line filled the width and likely soft-wraps into the next */
} PlexLine;

struct Term {
    CRITICAL_SECTION cs;
    VTerm *vt;
    VTermScreen *screen;
    VTermState *state;
    int rows;
    int cols;
    int sb_cap;
    PlexLine *sb;
    int sb_start;
    int sb_count;
    unsigned long long sb_pushed; /* total lines pushed into scrollback (monotonic) */

    int cursor_r;
    int cursor_c;
    bool cursor_visible;
    int cursor_shape;
    int mouse_mode;
    bool alt_screen;

    StrBuf title;
    bool title_dirty;
    StrBuf outbuf;
    bool bell;

    /* OSC 133 shell integration: scanner state and pending command events. */
    int osc_state;
    char osc_buf[96];
    size_t osc_len;
    TermCmdEvent cmd_events[16];
    int cmd_event_head;
    int cmd_event_count;
    bool cmd_running;
    uint64_t cmd_start_ms;
};

static uint32_t vcol_to_rgb(Term *t, const VTermColor *c, bool is_fg) {
    if (VTERM_COLOR_IS_DEFAULT_FG(c)) return PLEX_COLOR_DEFAULT;
    if (VTERM_COLOR_IS_DEFAULT_BG(c)) return PLEX_COLOR_DEFAULT;
    if (c->type & VTERM_COLOR_DEFAULT_MASK) {
        return PLEX_COLOR_DEFAULT;
    }
    VTermColor copy = *c;
    vterm_screen_convert_color_to_rgb(t->screen, &copy);
    if (!(copy.type & VTERM_COLOR_TYPE_MASK)) {
        return ((uint32_t)copy.rgb.red << 16) | ((uint32_t)copy.rgb.green << 8) | (uint32_t)copy.rgb.blue;
    }
    /* Conversion failed: fall back to the palette. */
    if (VTERM_COLOR_IS_INDEXED(&copy)) return plex_xterm256(copy.indexed.idx);
    (void)is_fg;
    return PLEX_COLOR_DEFAULT;
}

static void vcell_to_plex(Term *t, const VTermScreenCell *src, PlexCell *dst) {
    memset(dst, 0, sizeof *dst);
    uint16_t flags = 0;
    if (src->attrs.bold) flags |= PLEX_ATTR_BOLD;
    if (src->attrs.italic) flags |= PLEX_ATTR_ITALIC;
    if (src->attrs.underline) flags |= PLEX_ATTR_UNDERLINE;
    if (src->attrs.blink) flags |= PLEX_ATTR_BLINK;
    if (src->attrs.reverse) flags |= PLEX_ATTR_REVERSE;
    if (src->attrs.strike) flags |= PLEX_ATTR_STRIKE;
    if (src->attrs.conceal) flags |= PLEX_ATTR_CONCEAL;

    dst->fg = vcol_to_rgb(t, &src->fg, true);
    dst->bg = vcol_to_rgb(t, &src->bg, false);
    dst->flags = flags;

    /* libvterm marks the trailing half of a wide glyph with a (uint32_t)-1 sentinel
       (and width 1). Normalize it to width 0 so the rest of the code can skip it. */
    if (src->width <= 0 || src->chars[0] == 0xFFFFFFFFu) {
        dst->ch = 0;
        dst->width = 0;
        return;
    }
    uint32_t cp = src->chars[0];
    if (cp == 0) cp = ' ';
    /* Zero-width combining marks: libvterm keeps them in chars[1..]; phase 1 draws the base only. */
    dst->ch = cp;
    dst->width = src->width >= 2 ? 2 : 1;
    if (dst->width == 2) {
        dst->fg = dst->fg;
    }
}

static PlexLine *sb_at(Term *t, int index) {
    if (index < 0 || index >= t->sb_count) return NULL;
    return &t->sb[(t->sb_start + index) % t->sb_cap];
}

static void sb_clear_all(Term *t) {
    for (int i = 0; i < t->sb_count; i++) {
        PlexLine *l = sb_at(t, i);
        free(l->cells);
        l->cells = NULL;
    }
    t->sb_start = 0;
    t->sb_count = 0;
}

static int cb_damage(VTermRect rect, void *user) {
    (void)rect;
    (void)user;
    return 1;
}

static int cb_movecursor(VTermPos pos, VTermPos oldpos, int visible, void *user) {
    (void)oldpos;
    Term *t = (Term *)user;
    t->cursor_r = pos.row;
    t->cursor_c = pos.col;
    t->cursor_visible = visible != 0;
    return 1;
}

static int cb_settermprop(VTermProp prop, VTermValue *val, void *user) {
    Term *t = (Term *)user;
    switch (prop) {
        case VTERM_PROP_CURSORVISIBLE:
            t->cursor_visible = val->boolean != 0;
            break;
        case VTERM_PROP_ALTSCREEN:
            t->alt_screen = val->boolean != 0;
            break;
        case VTERM_PROP_CURSORSHAPE:
            t->cursor_shape = val->number;
            break;
        case VTERM_PROP_MOUSE:
            t->mouse_mode = val->number;
            break;
        case VTERM_PROP_TITLE:
            if (val->string.str) {
                if (val->string.initial) sb_clear(&t->title);
                sb_append(&t->title, val->string.str, val->string.len);
                if (val->string.final) t->title_dirty = true;
            }
            break;
        default:
            break;
    }
    return 1;
}

static int cb_bell(void *user) {
    Term *t = (Term *)user;
    t->bell = true;
    return 1;
}

static int cb_sb_pushline(int cols, const VTermScreenCell *cells, void *user) {
    Term *t = (Term *)user;
    if (cols <= 0 || !cells) return 1;
    if (t->sb_cap <= 0) return 1;
    PlexLine nl;
    nl.cols = cols;
    nl.cells = xcalloc((size_t)cols, sizeof(PlexCell));
    for (int i = 0; i < cols; i++) vcell_to_plex(t, &cells[i], &nl.cells[i]);
    /* Guess soft wrap: the last column carries a visible glyph. */
    const VTermScreenCell *last = &cells[cols - 1];
    nl.wrapped = last->width > 0 && last->chars[0] != 0 && last->chars[0] != ' ' && last->chars[0] != 0xFFFFFFFFu;
    if (t->sb_count == t->sb_cap) {
        PlexLine *old = sb_at(t, 0);
        free(old->cells);
        *old = nl;
        t->sb_start = (t->sb_start + 1) % t->sb_cap;
    } else {
        t->sb[(t->sb_start + t->sb_count) % t->sb_cap] = nl;
        t->sb_count++;
    }
    t->sb_pushed++;
    return 1;
}

static int cb_sb_popline(int cols, VTermScreenCell *cells, void *user) {
    (void)cols;
    (void)cells;
    (void)user;
    return 0;
}

static int cb_sb_clear(void *user) {
    (void)user;
    return 1;
}

static int cb_resize(int rows, int cols, void *user) {
    (void)rows;
    (void)cols;
    (void)user;
    return 1;
}

static void on_output(const char *s, size_t len, void *user) {
    Term *t = (Term *)user;
    sb_append(&t->outbuf, s, len);
}

Term *term_create(int rows, int cols, int scrollback_lines) {
    if (rows < 2) rows = 2;
    if (cols < 2) cols = 2;
    if (scrollback_lines < 0) scrollback_lines = 0;
    if (scrollback_lines > 50000) scrollback_lines = 50000;
    Term *t = xcalloc(1, sizeof *t);
    InitializeCriticalSection(&t->cs);
    sb_init(&t->title);
    sb_init(&t->outbuf);
    t->rows = rows;
    t->cols = cols;
    t->sb_cap = scrollback_lines;
    if (t->sb_cap > 0) t->sb = xcalloc((size_t)t->sb_cap, sizeof(PlexLine));
    t->cursor_visible = true;
    t->cursor_shape = VTERM_PROP_CURSORSHAPE_BLOCK;

    t->vt = vterm_new(rows, cols);
    if (!t->vt) abort();
    vterm_set_utf8(t->vt, 1);
    vterm_output_set_callback(t->vt, on_output, t);
    t->screen = vterm_obtain_screen(t->vt);
    t->state = vterm_obtain_state(t->vt);
    static const VTermScreenCallbacks cb = {
        .damage = cb_damage,
        .moverect = NULL,
        .movecursor = cb_movecursor,
        .settermprop = cb_settermprop,
        .bell = cb_bell,
        .resize = cb_resize,
        .sb_pushline = cb_sb_pushline,
        .sb_popline = cb_sb_popline,
        .sb_clear = cb_sb_clear,
    };
    vterm_screen_set_callbacks(t->screen, &cb, t);
    vterm_screen_enable_altscreen(t->screen, 1);
    vterm_screen_enable_reflow(t->screen, true);
    vterm_screen_set_damage_merge(t->screen, VTERM_DAMAGE_SCROLL);
    vterm_screen_reset(t->screen, 1);
    term_apply_theme(t);
    return t;
}

void term_apply_theme_of(Term *t, const PlexTheme *theme) {
    if (!t) return;
    if (!theme) theme = &g_theme;
    EnterCriticalSection(&t->cs);
    /* Align libvterm's 256-color palette and defaults with the pane's theme / logger palette. */
    for (int i = 0; i < 256; i++) {
        uint32_t c = plex_xterm256_in(theme, (uint32_t)i);
        VTermColor vc;
        vterm_color_rgb(&vc, (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c);
        vterm_state_set_palette_color(t->state, i, &vc);
    }
    VTermColor dfg, dbg;
    vterm_color_rgb(&dfg, (theme->fg >> 16) & 0xFF, (theme->fg >> 8) & 0xFF, theme->fg & 0xFF);
    vterm_color_rgb(&dbg, (theme->bg >> 16) & 0xFF, (theme->bg >> 8) & 0xFF, theme->bg & 0xFF);
    vterm_screen_set_default_colors(t->screen, &dfg, &dbg);
    LeaveCriticalSection(&t->cs);
}

void term_apply_theme(Term *t) {
    term_apply_theme_of(t, &g_theme);
}

void term_destroy(Term *t) {
    if (!t) return;
    sb_clear_all(t);
    free(t->sb);
    if (t->vt) vterm_free(t->vt);
    sb_free(&t->title);
    sb_free(&t->outbuf);
    DeleteCriticalSection(&t->cs);
    free(t);
}

static void term_osc_finish(Term *t);

static void term_scan_osc(Term *t, const unsigned char *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        unsigned char b = data[i];
        switch (t->osc_state) {
            case 0:
                if (b == 0x1b) t->osc_state = 1;
                else if (b == 0x9d) {
                    t->osc_state = 2;
                    t->osc_len = 0;
                }
                break;
            case 1:
                if (b == ']') {
                    t->osc_state = 2;
                    t->osc_len = 0;
                } else if (b != 0x1b) {
                    t->osc_state = 0;
                }
                break;
            case 2:
                if (b == 0x07 || b == 0x9c) {
                    term_osc_finish(t);
                    t->osc_state = 0;
                } else if (b == 0x1b) {
                    t->osc_state = 3;
                } else if (b == 0x18 || b == 0x1a) {
                    t->osc_state = 0;
                    t->osc_len = 0;
                } else if (t->osc_len + 1 < sizeof t->osc_buf) {
                    t->osc_buf[t->osc_len++] = (char)b;
                }
                break;
            case 3:
                if (b == '\\') {
                    term_osc_finish(t);
                    t->osc_state = 0;
                } else if (b == 0x1b) {
                    t->osc_state = 1;
                    t->osc_len = 0;
                } else {
                    t->osc_state = 0;
                    t->osc_len = 0;
                }
                break;
            default:
                t->osc_state = 0;
                break;
        }
    }
}

static void term_push_cmd_event(Term *t, int kind, int exit_code, uint64_t duration_ms) {
    if (t->cmd_event_count >= (int)(sizeof t->cmd_events / sizeof t->cmd_events[0])) {
        t->cmd_event_head = (t->cmd_event_head + 1) % (int)(sizeof t->cmd_events / sizeof t->cmd_events[0]);
        t->cmd_event_count--;
    }
    int idx = (t->cmd_event_head + t->cmd_event_count) % (int)(sizeof t->cmd_events / sizeof t->cmd_events[0]);
    t->cmd_events[idx].kind = kind;
    t->cmd_events[idx].exit_code = exit_code;
    t->cmd_events[idx].duration_ms = duration_ms;
    t->cmd_event_count++;
}

static void term_osc_finish(Term *t) {
    t->osc_buf[t->osc_len] = 0;
    if (t->osc_len >= 5 && memcmp(t->osc_buf, "133;", 4) == 0) {
        const char *p = t->osc_buf + 4;
        if (p[0] == 'C' && (p[1] == 0 || p[1] == ';')) {
            if (!t->cmd_running) {
                t->cmd_running = true;
                t->cmd_start_ms = now_ms();
                term_push_cmd_event(t, TERM_CMD_EVENT_START, 0, 0);
            }
        } else if (p[0] == 'D' && (p[1] == 0 || p[1] == ';')) {
            if (t->cmd_running) {
                int code = -1;
                if (p[1] == ';') {
                    const char *q = p + 2;
                    bool neg = false;
                    if (*q == '-') {
                        neg = true;
                        q++;
                    }
                    if (*q >= '0' && *q <= '9') {
                        long v = 0;
                        while (*q >= '0' && *q <= '9') {
                            if (v < 100000000L) v = v * 10 + (*q - '0');
                            q++;
                        }
                        code = (int)(neg ? -v : v);
                    }
                }
                uint64_t now = now_ms();
                uint64_t dur = now >= t->cmd_start_ms ? now - t->cmd_start_ms : 0;
                t->cmd_running = false;
                term_push_cmd_event(t, TERM_CMD_EVENT_DONE, code, dur);
            }
        }
    }
    t->osc_len = 0;
}

void term_feed(Term *t, const char *data, size_t len) {
    if (!t || !data || !len) return;
    EnterCriticalSection(&t->cs);
    term_scan_osc(t, (const unsigned char *)data, len);
    size_t off = 0;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > 65536) chunk = 65536;
        vterm_input_write(t->vt, data + off, chunk);
        vterm_screen_flush_damage(t->screen);
        off += chunk;
    }
    LeaveCriticalSection(&t->cs);
}

void term_resize(Term *t, int rows, int cols) {
    if (!t) return;
    if (rows < 2) rows = 2;
    if (cols < 2) cols = 2;
    EnterCriticalSection(&t->cs);
    if (rows != t->rows || cols != t->cols) {
        t->rows = rows;
        t->cols = cols;
        vterm_set_size(t->vt, rows, cols);
        vterm_screen_flush_damage(t->screen);
        /* Cursor coordinates can be clamped by the resize. */
        VTermPos pos;
        vterm_state_get_cursorpos(t->state, &pos);
        t->cursor_r = pos.row;
        t->cursor_c = pos.col;
    }
    LeaveCriticalSection(&t->cs);
}

bool term_cursor_line_has_text(Term *t) {
    if (!t) return false;
    EnterCriticalSection(&t->cs);
    bool has = false;
    if (!t->alt_screen && t->rows > 0 && t->cols > 0) {
        VTermPos pos;
        vterm_state_get_cursorpos(t->state, &pos);
        if (pos.col > 0 && pos.row >= 0 && pos.row < t->rows) {
            int end = pos.col < t->cols ? pos.col : t->cols;
            for (int c = 0; c < end; c++) {
                VTermScreenCell vc;
                memset(&vc, 0, sizeof vc);
                VTermPos p = {pos.row, c};
                if (vterm_screen_get_cell(t->screen, p, &vc) && vc.chars[0] > ' ') {
                    has = true;
                    break;
                }
            }
        }
    }
    LeaveCriticalSection(&t->cs);
    return has;
}

void term_get_size(Term *t, int *rows, int *cols) {
    if (!t) {
        if (rows) *rows = 0;
        if (cols) *cols = 0;
        return;
    }
    EnterCriticalSection(&t->cs);
    if (rows) *rows = t->rows;
    if (cols) *cols = t->cols;
    LeaveCriticalSection(&t->cs);
}

void term_frame_init(PlexFrame *f) {
    memset(f, 0, sizeof *f);
}

void term_frame_free(PlexFrame *f) {
    free(f->cells);
    free(f->wrapped);
    memset(f, 0, sizeof *f);
}

static void ensure_frame(PlexFrame *f, int rows, int cols) {
    int need = rows * cols;
    if (need > f->cells_cap) {
        f->cells = xrealloc(f->cells, (size_t)need * sizeof(PlexCell));
        f->cells_cap = need;
    }
    if (rows > f->wrapped_cap) {
        f->wrapped = xrealloc(f->wrapped, (size_t)rows);
        f->wrapped_cap = rows;
    }
}

/* Unified virtual line access for the live (non-scrolled) view. */
static bool line_is_continuation_locked(Term *t, int sb_disp, int abs_line) {
    if (abs_line <= 0) return false;
    if (t->alt_screen) {
        if (abs_line >= t->rows) return false;
        const VTermLineInfo *li = vterm_state_get_lineinfo(t->state, abs_line);
        return li && li->continuation;
    }
    if (abs_line < sb_disp) {
        PlexLine *prev = sb_at(t, abs_line - 1);
        return prev && prev->wrapped;
    }
    int row = abs_line - sb_disp;
    if (row < 0 || row >= t->rows) return false;
    if (row == 0 && abs_line == sb_disp && sb_disp > 0) {
        PlexLine *prev = sb_at(t, sb_disp - 1);
        if (prev && prev->wrapped) return true;
    }
    const VTermLineInfo *li = vterm_state_get_lineinfo(t->state, row);
    return li && li->continuation;
}

void term_snapshot(Term *t, int scroll_offset, PlexFrame *f) {
    if (!t || !f) return;
    EnterCriticalSection(&t->cs);
    int rows = t->rows;
    int cols = t->cols;
    ensure_frame(f, rows, cols);
    bool alt = t->alt_screen;
    int sb_disp = alt ? 0 : t->sb_count;
    int total = sb_disp + rows;
    if (scroll_offset < 0) scroll_offset = 0;
    if (scroll_offset > sb_disp) scroll_offset = sb_disp;
    int top = total - rows - scroll_offset;

    PlexCell blank;
    memset(&blank, 0, sizeof blank);
    blank.ch = ' ';
    blank.fg = PLEX_COLOR_DEFAULT;
    blank.bg = PLEX_COLOR_DEFAULT;
    blank.width = 1;

    for (int r = 0; r < rows; r++) {
        int abs = top + r;
        PlexCell *dst = &f->cells[r * cols];
        for (int c = 0; c < cols; c++) dst[c] = blank;
        f->wrapped[r] = line_is_continuation_locked(t, sb_disp, abs) ? 1 : 0;
        if (!alt && abs < sb_disp) {
            PlexLine *l = sb_at(t, abs);
            if (l) {
                int n = l->cols < cols ? l->cols : cols;
                memcpy(dst, l->cells, (size_t)n * sizeof(PlexCell));
            }
        } else {
            int row = abs - sb_disp;
            if (row >= 0 && row < rows) {
                for (int c = 0; c < cols; c++) {
                    VTermPos pos = {row, c};
                    VTermScreenCell vc;
                    memset(&vc, 0, sizeof vc);
                    if (vterm_screen_get_cell(t->screen, pos, &vc)) {
                        vcell_to_plex(t, &vc, &dst[c]);
                    }
                }
            }
        }
    }

    bool cursor_visible = t->cursor_visible;
    VTermPos cpos = {t->cursor_r, t->cursor_c};
    vterm_state_get_cursorpos(t->state, &cpos);
    int live_cur_r = cpos.row;
    int live_cur_c = cpos.col;

    f->rows = rows;
    f->cols = cols;
    f->sb_count = sb_disp;
    f->total_lines = total;
    f->view_top = top;
    f->scroll_offset = scroll_offset;
    f->alt_screen = alt;
    f->cursor_col = live_cur_c;
    f->cursor_visible = cursor_visible;
    f->cursor_shape = t->cursor_shape;
    f->mouse_mode = t->mouse_mode;

    int cursor_abs = sb_disp + live_cur_r;
    int cr = cursor_abs - top;
    if (cursor_visible && !alt && scroll_offset != 0) {
        f->cursor_visible = false;
        f->cursor_row = live_cur_r;
    } else {
        f->cursor_row = alt ? live_cur_r : cr;
        if (cursor_visible && (f->cursor_row < 0 || f->cursor_row >= rows || live_cur_c >= cols)) {
            f->cursor_visible = false;
        }
    }
    LeaveCriticalSection(&t->cs);
}

void term_drain_output(Term *t, StrBuf *out) {
    if (!t || !out) return;
    EnterCriticalSection(&t->cs);
    if (t->outbuf.len) {
        sb_append(out, t->outbuf.data, t->outbuf.len);
        sb_clear(&t->outbuf);
    }
    LeaveCriticalSection(&t->cs);
}

void term_encode_paste_marker(Term *t, bool start, StrBuf *out) {
    if (!t || !out) return;
    EnterCriticalSection(&t->cs);
    if (start) vterm_keyboard_start_paste(t->vt);
    else vterm_keyboard_end_paste(t->vt);
    if (t->outbuf.len) {
        sb_append(out, t->outbuf.data, t->outbuf.len);
        sb_clear(&t->outbuf);
    }
    LeaveCriticalSection(&t->cs);
}

void term_encode_paste_text(Term *t, const wchar_t *text, StrBuf *out) {
    if (!t || !text || !out) return;
    for (size_t i = 0; text[i]; i++) {
        wchar_t ch = text[i];
        uint32_t cp = ch;
        if (ch >= 0xD800 && ch <= 0xDBFF && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
            cp = 0x10000 + (((uint32_t)ch - 0xD800) << 10) + ((uint32_t)text[i + 1] - 0xDC00);
            i++;
        } else if (ch == L'\r') {
            if (text[i + 1] == L'\n') i++;
            cp = L'\r';
        } else if (ch == L'\n') {
            cp = L'\r';
        }
        term_encode_unichar(t, cp, VTERM_MOD_NONE, out);
    }
}

void term_encode_key(Term *t, int vterm_key, int mods, StrBuf *out) {
    if (!t || !out) return;
    EnterCriticalSection(&t->cs);
    vterm_keyboard_key(t->vt, (VTermKey)vterm_key, (VTermModifier)mods);
    if (t->outbuf.len) {
        sb_append(out, t->outbuf.data, t->outbuf.len);
        sb_clear(&t->outbuf);
    }
    LeaveCriticalSection(&t->cs);
}

void term_encode_unichar(Term *t, uint32_t cp, int mods, StrBuf *out) {
    if (!t || !out) return;
    EnterCriticalSection(&t->cs);
    vterm_keyboard_unichar(t->vt, cp, (VTermModifier)mods);
    if (t->outbuf.len) {
        sb_append(out, t->outbuf.data, t->outbuf.len);
        sb_clear(&t->outbuf);
    }
    LeaveCriticalSection(&t->cs);
}

bool term_take_title(Term *t, char *out, size_t cap) {
    if (!t) return false;
    EnterCriticalSection(&t->cs);
    bool changed = t->title_dirty;
    if (changed) {
        t->title_dirty = false;
        if (out && cap) {
            str_copy(out, cap, t->title.data ? t->title.data : "");
            utf8_sanitize(out);
        }
    }
    LeaveCriticalSection(&t->cs);
    return changed;
}

bool term_take_bell(Term *t) {
    if (!t) return false;
    EnterCriticalSection(&t->cs);
    bool b = t->bell;
    t->bell = false;
    LeaveCriticalSection(&t->cs);
    return b;
}

bool term_take_cmd_event(Term *t, TermCmdEvent *out) {
    if (!t || !out) return false;
    EnterCriticalSection(&t->cs);
    bool have = t->cmd_event_count > 0;
    if (have) {
        *out = t->cmd_events[t->cmd_event_head];
        t->cmd_event_head = (t->cmd_event_head + 1) % (int)(sizeof t->cmd_events / sizeof t->cmd_events[0]);
        t->cmd_event_count--;
    }
    LeaveCriticalSection(&t->cs);
    return have;
}

int term_mouse_mode(Term *t) {
    int m;
    EnterCriticalSection(&t->cs);
    m = t->mouse_mode;
    LeaveCriticalSection(&t->cs);
    return m;
}

void term_mouse_move(Term *t, int row, int col, int mods, StrBuf *out) {
    if (!t) return;
    EnterCriticalSection(&t->cs);
    vterm_mouse_move(t->vt, row, col, (VTermModifier)mods);
    if (out && t->outbuf.len) {
        sb_append(out, t->outbuf.data, t->outbuf.len);
        sb_clear(&t->outbuf);
    }
    LeaveCriticalSection(&t->cs);
}

void term_mouse_button(Term *t, int button, bool pressed, int mods, StrBuf *out) {
    if (!t || !out) return;
    EnterCriticalSection(&t->cs);
    vterm_mouse_button(t->vt, button, pressed, (VTermModifier)mods);
    if (t->outbuf.len) {
        sb_append(out, t->outbuf.data, t->outbuf.len);
        sb_clear(&t->outbuf);
    }
    LeaveCriticalSection(&t->cs);
}

/* ---------- copy / selection ---------- */

static int line_cells_locked(Term *t, int line_count_unused, int abs_line, int sb_disp, PlexCell *scratch,
                             int scratch_cap, int *out_cols) {
    (void)line_count_unused;
    if (t->alt_screen) {
        if (abs_line < 0 || abs_line >= t->rows) return 0;
        *out_cols = t->cols;
        for (int c = 0; c < t->cols && c < scratch_cap; c++) {
            VTermPos pos = {abs_line, c};
            VTermScreenCell vc;
            memset(&vc, 0, sizeof vc);
            vterm_screen_get_cell(t->screen, pos, &vc);
            vcell_to_plex(t, &vc, &scratch[c]);
        }
        return 1;
    }
    if (abs_line < sb_disp) {
        PlexLine *l = sb_at(t, abs_line);
        if (!l) return 0;
        int n = l->cols < scratch_cap ? l->cols : scratch_cap;
        memcpy(scratch, l->cells, (size_t)n * sizeof(PlexCell));
        *out_cols = n;
        return 1;
    }
    int row = abs_line - sb_disp;
    if (row < 0 || row >= t->rows) return 0;
    *out_cols = t->cols;
    for (int c = 0; c < t->cols && c < scratch_cap; c++) {
        VTermPos pos = {row, c};
        VTermScreenCell vc;
        memset(&vc, 0, sizeof vc);
        vterm_screen_get_cell(t->screen, pos, &vc);
        vcell_to_plex(t, &vc, &scratch[c]);
    }
    return 1;
}

static void append_cell_utf8(StrBuf *sb, uint32_t cp) {
    char tmp[4];
    int n = utf8_encode(cp ? cp : ' ', tmp);
    sb_append(sb, tmp, (size_t)n);
}

static void rstrip_spaces(StrBuf *sb) {
    while (sb->len > 0 && sb->data[sb->len - 1] == ' ') sb->data[--sb->len] = 0;
}

void term_logical_line_bounds(Term *t, int abs_line, int *first, int *last) {
    if (!t) return;
    EnterCriticalSection(&t->cs);
    int sb_disp = t->alt_screen ? 0 : t->sb_count;
    int total = sb_disp + t->rows;
    if (total <= 0) {
        LeaveCriticalSection(&t->cs);
        if (first) *first = 0;
        if (last) *last = 0;
        return;
    }
    if (abs_line < 0) abs_line = 0;
    if (abs_line >= total) abs_line = total - 1;
    int lo = abs_line;
    while (lo > 0 && line_is_continuation_locked(t, sb_disp, lo)) lo--;
    int hi = abs_line;
    while (hi + 1 < total && line_is_continuation_locked(t, sb_disp, hi + 1)) hi++;
    LeaveCriticalSection(&t->cs);
    if (first) *first = lo;
    if (last) *last = hi;
}

void term_copy_range(Term *t, int abs_start, int start_col, int abs_end, int end_col, StrBuf *out) {
    if (!t || !out) return;
    EnterCriticalSection(&t->cs);
    int sb_disp = t->alt_screen ? 0 : t->sb_count;
    int total = sb_disp + t->rows;
    if (abs_end < abs_start || (abs_end == abs_start && end_col < start_col)) {
        int tl = abs_start, tc = start_col;
        abs_start = abs_end;
        start_col = end_col;
        abs_end = tl;
        end_col = tc;
    }
    if (abs_start < 0) abs_start = 0;
    if (abs_end >= total) abs_end = total - 1;
    if (abs_start > abs_end) {
        LeaveCriticalSection(&t->cs);
        return;
    }
    int scratch_cap = t->cols > 0 ? t->cols : 1;
    PlexCell *scratch = xmalloc((size_t)scratch_cap * sizeof(PlexCell));
    StrBuf seg;
    sb_init(&seg);
    for (int line = abs_start; line <= abs_end; line++) {
        int cols = 0;
        if (!line_cells_locked(t, total, line, sb_disp, scratch, scratch_cap, &cols)) {
            seg.len = 0;
            continue;
        }
        int c0 = line == abs_start ? (start_col < 0 ? 0 : start_col) : 0;
        int c1 = line == abs_end ? (end_col >= cols ? cols - 1 : end_col) : cols - 1;
        if (c0 > cols - 1) c0 = cols - 1;
        if (c1 < c0) c1 = c0;
        seg.len = 0;
        for (int c = c0; c <= c1 && c < cols; c++) {
            PlexCell *cell = &scratch[c];
            if (cell->width == 0) continue;
            append_cell_utf8(&seg, cell->ch);
            if (cell->width == 2 && c + 1 <= c1) c++; /* consume the continuation column */
            else if (cell->width == 2) {
                /* The selection ended on the first half of a wide char; keep the char. */
            }
        }
        bool next_cont = (line < abs_end) && line_is_continuation_locked(t, sb_disp, line + 1);
        if (!next_cont) rstrip_spaces(&seg);
        sb_append(out, seg.data ? seg.data : "", seg.len);
        if (line < abs_end && !next_cont) sb_append_str(out, "\r\n");
    }
    sb_free(&seg);
    free(scratch);
    LeaveCriticalSection(&t->cs);
}

static bool word_char(uint32_t cp, const char *delims) {
    if (cp >= 0x80) return true;
    if (cp == ' ' || cp == '\t' || cp == 0) return false;
    for (const unsigned char *p = (const unsigned char *)delims; p && *p; p++) {
        if (*p >= 0x80) continue;
        if ((uint32_t)*p == cp) return false;
    }
    return true;
}

bool term_select_word_ex(Term *t, int abs_line, int col, const char *delims, int *sline, int *scol, int *eline,
                         int *ecol) {
    if (!t || !sline || !scol || !eline || !ecol) return false;
    if (!delims) delims = PLEX_WORD_DELIM_DEFAULT;
    EnterCriticalSection(&t->cs);
    int sb_disp = t->alt_screen ? 0 : t->sb_count;
    int total = sb_disp + t->rows;
    if (abs_line < 0 || abs_line >= total || col < 0 || col >= t->cols) {
        LeaveCriticalSection(&t->cs);
        return false;
    }
    PlexCell *scratch = xmalloc((size_t)t->cols * sizeof(PlexCell));
    int cols = 0;
    if (!line_cells_locked(t, total, abs_line, sb_disp, scratch, t->cols, &cols)) {
        free(scratch);
        LeaveCriticalSection(&t->cs);
        return false;
    }
    int s = col, e = col;
    if (!word_char(scratch[col].ch, delims)) {
        while (s > 0 && scratch[s - 1].ch == scratch[col].ch) s--;
        while (e < cols - 1 && scratch[e + 1].ch == scratch[col].ch) e++;
    } else {
        while (s > 0 && word_char(scratch[s - 1].ch, delims)) s--;
        while (e < cols - 1 && word_char(scratch[e + 1].ch, delims)) e++;
    }
    *sline = abs_line;
    *scol = s;
    *eline = abs_line;
    *ecol = e;
    free(scratch);
    LeaveCriticalSection(&t->cs);
    return true;
}

bool term_select_word(Term *t, int abs_line, int col, int *sline, int *scol, int *eline, int *ecol) {
    return term_select_word_ex(t, abs_line, col, NULL, sline, scol, eline, ecol);
}

unsigned long long term_scroll_seq(Term *t) {
    if (!t) return 0;
    EnterCriticalSection(&t->cs);
    unsigned long long v = t->sb_pushed;
    LeaveCriticalSection(&t->cs);
    return v;
}

/* ---------- search ---------- */

typedef struct {
    uint32_t cp;
    int line;
    int col;
    int w;
} SearchTok;

enum {
    RE_LIT = 0,
    RE_ANY,
    RE_CLASS,
    RE_BOL,
    RE_EOL
};

enum {
    RE_Q_ONE = 0,
    RE_Q_STAR,
    RE_Q_PLUS,
    RE_Q_OPT
};

#define RE_MAX_RANGES 16
#define RE_MAX_ATOMS 64
#define RE_MAX_BRANCHES 8

typedef struct {
    uint8_t kind;
    uint8_t quant;
    bool negate;
    uint32_t cp;
    uint32_t rng[RE_MAX_RANGES][2];
    int nrng;
} ReAtom;

typedef struct {
    ReAtom atoms[RE_MAX_ATOMS];
    int count;
} ReBranch;

typedef struct {
    ReBranch br[RE_MAX_BRANCHES];
    int nbranch;
    bool fold;
} RePattern;

static uint32_t fold_cp(uint32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    return cp;
}

static uint32_t swap_case_cp(uint32_t cp) {
    if (cp >= 'a' && cp <= 'z') return cp - 32;
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    return 0;
}

static ReAtom *re_new_atom(ReBranch *br) {
    if (br->count >= RE_MAX_ATOMS) return NULL;
    ReAtom *a = &br->atoms[br->count++];
    memset(a, 0, sizeof *a);
    a->quant = RE_Q_ONE;
    return a;
}

static void re_add_range(ReAtom *a, uint32_t lo, uint32_t hi) {
    if (a->nrng >= RE_MAX_RANGES) return;
    if (lo > hi) {
        uint32_t t = lo;
        lo = hi;
        hi = t;
    }
    a->rng[a->nrng][0] = lo;
    a->rng[a->nrng][1] = hi;
    a->nrng++;
}

static bool re_parse_class(const char *pat, size_t len, size_t *pos, ReAtom *a) {
    size_t i = *pos; /* right after '[' */
    a->kind = RE_CLASS;
    if (i < len && pat[i] == '^') {
        a->negate = true;
        i++;
    }
    bool first = true;
    while (i < len) {
        if (pat[i] == ']' && !first) {
            i++;
            *pos = i;
            return a->nrng > 0;
        }
        first = false;
        uint32_t lo = 0;
        int adv = utf8_decode_one(pat + i, len - i, &lo);
        if (adv <= 0) {
            i++;
            continue;
        }
        i += (size_t)adv;
        if (lo == '\\' && i < len) {
            uint32_t esc = 0;
            adv = utf8_decode_one(pat + i, len - i, &esc);
            if (adv > 0) {
                i += (size_t)adv;
                lo = esc;
            }
        }
        if (i < len && pat[i] == '-' && i + 1 < len && pat[i + 1] != ']') {
            i++;
            uint32_t hi = 0;
            adv = utf8_decode_one(pat + i, len - i, &hi);
            if (adv > 0) i += (size_t)adv;
            re_add_range(a, lo, hi);
        } else {
            re_add_range(a, lo, lo);
        }
    }
    return false; /* unterminated '[' */
}

static bool re_add_escape(ReBranch *br, uint32_t cp) {
    ReAtom *a = re_new_atom(br);
    if (!a) return false;
    if (cp == 'd' || cp == 'D') {
        a->kind = RE_CLASS;
        a->negate = cp == 'D';
        re_add_range(a, '0', '9');
        return true;
    }
    if (cp == 'w' || cp == 'W') {
        a->kind = RE_CLASS;
        a->negate = cp == 'W';
        re_add_range(a, 'a', 'z');
        re_add_range(a, 'A', 'Z');
        re_add_range(a, '0', '9');
        re_add_range(a, '_', '_');
        return true;
    }
    if (cp == 's' || cp == 'S') {
        a->kind = RE_CLASS;
        a->negate = cp == 'S';
        re_add_range(a, ' ', ' ');
        re_add_range(a, '\t', '\t');
        return true;
    }
    a->kind = RE_LIT;
    if (cp == 't') cp = '\t';
    else if (cp == 'n') cp = '\n';
    else if (cp == 'r') cp = '\r';
    a->cp = cp;
    return true;
}

static bool re_parse(const char *pat, bool fold, RePattern *out) {
    memset(out, 0, sizeof *out);
    out->fold = fold;
    out->nbranch = 1;
    size_t len = strlen(pat);
    size_t i = 0;
    int cur = 0;
    while (i < len) {
        if (cur >= RE_MAX_BRANCHES) return false;
        ReBranch *br = &out->br[cur];
        uint32_t cp = 0;
        int adv = utf8_decode_one(pat + i, len - i, &cp);
        if (adv <= 0) {
            i++;
            continue;
        }
        if (cp == '|') {
            out->nbranch++;
            cur++;
            i += (size_t)adv;
            continue;
        }
        if (cp == '*' || cp == '+' || cp == '?') {
            /* Quantifier applied to the previous atom. */
            if (br->count > 0) {
                ReAtom *prev = &br->atoms[br->count - 1];
                if (prev->kind != RE_BOL && prev->kind != RE_EOL) {
                    prev->quant = cp == '*' ? RE_Q_STAR : (cp == '+' ? RE_Q_PLUS : RE_Q_OPT);
                }
            }
            i += (size_t)adv;
            continue;
        }
        i += (size_t)adv;
        if (cp == '^' || cp == '$') {
            ReAtom *a = re_new_atom(br);
            if (!a) return false;
            a->kind = cp == '^' ? RE_BOL : RE_EOL;
            continue;
        }
        if (cp == '.') {
            ReAtom *a = re_new_atom(br);
            if (!a) return false;
            a->kind = RE_ANY;
            continue;
        }
        if (cp == '[') {
            ReAtom *a = re_new_atom(br);
            if (!a) return false;
            if (!re_parse_class(pat, len, &i, a)) return false;
            continue;
        }
        if (cp == '\\') {
            if (i >= len) {
                ReAtom *a = re_new_atom(br);
                if (!a) return false;
                a->kind = RE_LIT;
                a->cp = '\\';
                continue;
            }
            uint32_t esc = 0;
            adv = utf8_decode_one(pat + i, len - i, &esc);
            if (adv <= 0) {
                i++;
                continue;
            }
            i += (size_t)adv;
            if (!re_add_escape(br, esc)) return false;
            continue;
        }
        ReAtom *a = re_new_atom(br);
        if (!a) return false;
        a->kind = RE_LIT;
        a->cp = cp;
        if (fold && cp >= 'A' && cp <= 'Z') a->cp = cp + 32;
    }
    return out->nbranch > 0;
}

static bool re_class_in(const ReAtom *a, uint32_t cp) {
    for (int i = 0; i < a->nrng; i++) {
        if (cp >= a->rng[i][0] && cp <= a->rng[i][1]) return true;
    }
    return false;
}

static bool re_class_match(const ReAtom *a, uint32_t cp, bool fold) {
    bool in = re_class_in(a, cp);
    if (!in && fold) {
        uint32_t alt = swap_case_cp(cp);
        if (alt) in = re_class_in(a, alt);
    }
    return a->negate ? !in : in;
}

static bool re_single(const ReAtom *a, const SearchTok *toks, int n, int pos, bool fold) {
    switch (a->kind) {
        case RE_BOL:
            return pos == 0;
        case RE_EOL:
            return pos == n;
        case RE_ANY:
            return pos < n;
        case RE_LIT: {
            if (pos >= n) return false;
            uint32_t c = toks[pos].cp;
            if (fold) return fold_cp(c) == fold_cp(a->cp);
            return c == a->cp;
        }
        case RE_CLASS: {
            if (pos >= n) return false;
            return re_class_match(a, toks[pos].cp, fold);
        }
        default:
            return false;
    }
}

static bool re_match_atoms(const ReBranch *br, int idx, const SearchTok *toks, int n, int pos, bool fold, int *end) {
    if (idx >= br->count) {
        *end = pos;
        return true;
    }
    const ReAtom *a = &br->atoms[idx];
    if (a->kind == RE_BOL || a->kind == RE_EOL) {
        if (!re_single(a, toks, n, pos, fold)) return false;
        return re_match_atoms(br, idx + 1, toks, n, pos, fold, end);
    }
    if (a->quant == RE_Q_ONE) {
        if (!re_single(a, toks, n, pos, fold)) return false;
        return re_match_atoms(br, idx + 1, toks, n, pos + 1, fold, end);
    }
    if (a->quant == RE_Q_OPT) {
        if (re_single(a, toks, n, pos, fold) && re_match_atoms(br, idx + 1, toks, n, pos + 1, fold, end)) return true;
        return re_match_atoms(br, idx + 1, toks, n, pos, fold, end);
    }
    int minrep = a->quant == RE_Q_PLUS ? 1 : 0;
    int cnt = 0;
    while (re_single(a, toks, n, pos + cnt, fold)) cnt++;
    for (int k = cnt; k >= minrep; k--) {
        if (re_match_atoms(br, idx + 1, toks, n, pos + k, fold, end)) return true;
    }
    return false;
}

static int re_match_here(const RePattern *pat, const SearchTok *toks, int n, int pos) {
    for (int b = 0; b < pat->nbranch; b++) {
        int end = -1;
        if (re_match_atoms(&pat->br[b], 0, toks, n, pos, pat->fold, &end)) return end;
    }
    return -1;
}

struct PlexPromptMatcher {
    RePattern *pats;
    int count;
};

PlexPromptMatcher *term_prompt_matcher_create(const char *const *patterns, int count) {
    if (!patterns || count <= 0) return NULL;
    PlexPromptMatcher *m = xcalloc(1, sizeof *m);
    m->pats = xcalloc((size_t)count, sizeof(RePattern));
    for (int i = 0; i < count; i++) {
        if (!patterns[i] || !patterns[i][0]) continue;
        RePattern pat;
        if (!re_parse(patterns[i], false, &pat)) continue;
        if (pat.nbranch <= 0 || pat.br[0].count == 0) continue;
        m->pats[m->count++] = pat;
    }
    if (m->count == 0) {
        free(m->pats);
        free(m);
        return NULL;
    }
    return m;
}

void term_prompt_matcher_destroy(PlexPromptMatcher *m) {
    if (!m) return;
    free(m->pats);
    free(m);
}

bool term_prompt_line_match(Term *t, const PlexPromptMatcher *m) {
    if (!t || !m || m->count == 0) return false;
    bool matched = false;
    EnterCriticalSection(&t->cs);
    if (!t->alt_screen && t->rows > 0 && t->cols > 0) {
        VTermPos pos;
        vterm_state_get_cursorpos(t->state, &pos);
        if (pos.row >= 0 && pos.row < t->rows) {
            SearchTok *toks = xmalloc((size_t)t->cols * sizeof(SearchTok));
            int n = 0;
            for (int c = 0; c < t->cols; c++) {
                VTermScreenCell vc;
                memset(&vc, 0, sizeof vc);
                VTermPos p = {pos.row, c};
                if (!vterm_screen_get_cell(t->screen, p, &vc)) break;
                if (vc.width <= 0 || vc.chars[0] == 0xFFFFFFFFu) continue;
                uint32_t cp = vc.chars[0];
                if (cp == 0) cp = ' ';
                toks[n].cp = cp;
                toks[n].line = pos.row;
                toks[n].col = c;
                toks[n].w = 1;
                n++;
            }
            while (n > 0 && (toks[n - 1].cp == ' ' || toks[n - 1].cp == '\t')) n--;
            if (n > 0) {
                for (int i = 0; i < m->count; i++) {
                    int end = re_match_here(&m->pats[i], toks, n, 0);
                    if (end == n) {
                        matched = true;
                        break;
                    }
                }
            }
            free(toks);
        }
    }
    LeaveCriticalSection(&t->cs);
    return matched;
}

typedef struct {
    const SearchTok *toks;
    int n;
    bool is_re;
    const RePattern *re;
    const uint32_t *qcps;
    int qn;
    bool fold;
} MatchCtx;

static bool search_word_ok(const SearchTok *toks, int n, int s, int e) {
    if (s > 0 && word_char(toks[s - 1].cp, PLEX_WORD_DELIM_DEFAULT) &&
        word_char(toks[s].cp, PLEX_WORD_DELIM_DEFAULT)) {
        return false;
    }
    if (e < n && word_char(toks[e].cp, PLEX_WORD_DELIM_DEFAULT) &&
        word_char(toks[e - 1].cp, PLEX_WORD_DELIM_DEFAULT)) {
        return false;
    }
    return true;
}

/* Returns exclusive end token index of a match starting at i, or -1. */
static int search_match_at(const MatchCtx *mc, int i, bool word) {
    int end = -1;
    if (mc->is_re) {
        end = re_match_here(mc->re, mc->toks, mc->n, i);
        if (end <= i) return -1;
    } else {
        if (i + mc->qn > mc->n) return -1;
        for (int k = 0; k < mc->qn; k++) {
            uint32_t c = mc->toks[i + k].cp;
            uint32_t q = mc->qcps[k];
            if (mc->fold) {
                c = fold_cp(c);
                q = fold_cp(q);
            }
            if (c != q) return -1;
        }
        end = i + mc->qn;
    }
    if (word && !search_word_ok(mc->toks, mc->n, i, end)) return -1;
    return end;
}

static int build_group_tokens(Term *t, int sb_disp, int gs, int ge, PlexCell *scratch, int scratch_cap,
                              SearchTok **toks_ptr, int *cap_ptr) {
    int n = 0;
    for (int line = gs; line <= ge; line++) {
        int cols = 0;
        if (!line_cells_locked(t, 0, line, sb_disp, scratch, scratch_cap, &cols)) continue;
        for (int c = 0; c < cols; c++) {
            PlexCell *cell = &scratch[c];
            if (cell->width == 0) continue;
            if (n >= *cap_ptr) {
                int nc = *cap_ptr * 2 + 32;
                *toks_ptr = xrealloc(*toks_ptr, (size_t)nc * sizeof(SearchTok));
                *cap_ptr = nc;
            }
            SearchTok *tk = &(*toks_ptr)[n++];
            tk->cp = cell->ch;
            tk->line = line;
            tk->col = c;
            tk->w = cell->width == 2 ? 2 : 1;
            if (cell->width == 2) c++; /* skip the continuation column */
        }
        if (line == ge) {
            while (n > 0 && (*toks_ptr)[n - 1].cp == ' ') n--;
        }
    }
    return n;
}

bool term_find(Term *t, const char *query, int flags, int start_line, int start_col, bool backward, bool wrap,
               int *out_line0, int *out_col0, int *out_line1, int *out_col1) {
    if (!t || !query || !query[0]) return false;
    bool fold = (flags & PLEX_FIND_CASE) == 0;
    bool is_re = (flags & PLEX_FIND_REGEX) != 0;
    bool word = (flags & PLEX_FIND_WORD) != 0;
    RePattern rep;
    uint32_t qcps[256];
    int qn = 0;
    if (is_re) {
        if (!re_parse(query, fold, &rep)) return false;
    } else {
        size_t qlen = strlen(query);
        size_t qi = 0;
        while (qi < qlen && qn < 255) {
            uint32_t cp = 0;
            int adv = utf8_decode_one(query + qi, qlen - qi, &cp);
            if (adv <= 0) {
                qi++;
                continue;
            }
            qi += (size_t)adv;
            qcps[qn++] = cp;
        }
        if (qn == 0) return false;
    }

    EnterCriticalSection(&t->cs);
    int sb_disp = t->alt_screen ? 0 : t->sb_count;
    int total = sb_disp + t->rows;
    if (total <= 0 || t->cols <= 0) {
        LeaveCriticalSection(&t->cs);
        return false;
    }
    int scratch_cap = t->cols;
    PlexCell *scratch = xmalloc((size_t)scratch_cap * sizeof(PlexCell));
    int cap = scratch_cap + 64;
    SearchTok *toks = xmalloc((size_t)cap * sizeof(SearchTok));
    MatchCtx mc;
    mc.is_re = is_re;
    mc.re = is_re ? &rep : NULL;
    mc.qcps = qcps;
    mc.qn = qn;
    mc.fold = fold;

    bool found = false;
    int fl0 = 0, fc0 = 0, fl1 = 0, fc1 = 0;
    int passes = wrap ? 2 : 1;
    for (int pass = 0; pass < passes && !found; pass++) {
        if (!backward) {
            for (int gs = 0; gs < total && !found;) {
                int ge = gs;
                while (ge + 1 < total && line_is_continuation_locked(t, sb_disp, ge + 1)) ge++;
                int n = build_group_tokens(t, sb_disp, gs, ge, scratch, scratch_cap, &toks, &cap);
                mc.toks = toks;
                mc.n = n;
                for (int i = 0; i < n && !found; i++) {
                    if (pass == 0) {
                        int l = toks[i].line, c = toks[i].col;
                        if (l < start_line || (l == start_line && c < start_col)) continue;
                    }
                    int end = search_match_at(&mc, i, word);
                    if (end <= i) continue;
                    fl0 = toks[i].line;
                    fc0 = toks[i].col;
                    fl1 = toks[end - 1].line;
                    fc1 = toks[end - 1].col + toks[end - 1].w - 1;
                    found = true;
                }
                gs = ge + 1;
            }
        } else {
            int ge = total - 1;
            while (ge >= 0 && !found) {
                int gs = ge;
                while (gs > 0 && line_is_continuation_locked(t, sb_disp, gs)) gs--;
                int n = build_group_tokens(t, sb_disp, gs, ge, scratch, scratch_cap, &toks, &cap);
                mc.toks = toks;
                mc.n = n;
                for (int i = n - 1; i >= 0 && !found; i--) {
                    if (pass == 0) {
                        int l = toks[i].line, c = toks[i].col;
                        if (!(l < start_line || (l == start_line && c < start_col))) continue;
                    }
                    int end = search_match_at(&mc, i, word);
                    if (end <= i) continue;
                    fl0 = toks[i].line;
                    fc0 = toks[i].col;
                    fl1 = toks[end - 1].line;
                    fc1 = toks[end - 1].col + toks[end - 1].w - 1;
                    found = true;
                }
                ge = gs - 1;
            }
        }
    }
    free(toks);
    free(scratch);
    LeaveCriticalSection(&t->cs);
    if (!found) return false;
    if (out_line0) *out_line0 = fl0;
    if (out_col0) *out_col0 = fc0;
    if (out_line1) *out_line1 = fl1;
    if (out_col1) *out_col1 = fc1;
    return true;
}
