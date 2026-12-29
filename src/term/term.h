#ifndef PLEX_TERM_H
#define PLEX_TERM_H

#include "core/util.h"
#include "core/style.h"

typedef struct {
    uint32_t ch;
    uint32_t fg;
    uint32_t bg;
    uint16_t flags;
    uint8_t width; /* 0 = continuation cell of a wide char, 1 = normal, 2 = wide base */
    uint8_t reserved;
} PlexCell;

typedef struct {
    int rows;
    int cols;
    int sb_count;       /* scrollback lines visible in this frame (0 in alt screen) */
    int total_lines;    /* sb_count + rows */
    int view_top;       /* unified absolute index of first displayed line */
    int scroll_offset;
    PlexCell *cells;    /* rows * cols */
    int cells_cap;
    uint8_t *wrapped;   /* rows entries: 1 if row continues the previous physical line */
    int wrapped_cap;
    int cursor_row;
    int cursor_col;
    bool cursor_visible;
    int cursor_shape;
    int mouse_mode;
    bool alt_screen;
} PlexFrame;

typedef struct Term Term;

Term *term_create(int rows, int cols, int scrollback_lines);
void term_destroy(Term *t);

void term_feed(Term *t, const char *data, size_t len);
/* True when the live-screen cursor sits after visible text on its line
   (used to tell that an interactive shell prompt has been drawn). */
bool term_cursor_line_has_text(Term *t);

/* Compiled set of prompt regexes matched against the full trimmed cursor
   line of the live screen (used by prompt-matching command detection). */
typedef struct PlexPromptMatcher PlexPromptMatcher;
PlexPromptMatcher *term_prompt_matcher_create(const char *const *patterns, int count);
void term_prompt_matcher_destroy(PlexPromptMatcher *m);
bool term_prompt_line_match(Term *t, const PlexPromptMatcher *m);
void term_apply_theme(Term *t);
void term_apply_theme_of(Term *t, const PlexTheme *theme);
void term_resize(Term *t, int rows, int cols);
void term_get_size(Term *t, int *rows, int *cols);

void term_frame_init(PlexFrame *f);
void term_frame_free(PlexFrame *f);
void term_snapshot(Term *t, int scroll_offset, PlexFrame *f);

/* Appends terminal-generated replies (DA, focus, etc.) to out. */
void term_drain_output(Term *t, StrBuf *out);
void term_encode_paste_marker(Term *t, bool start, StrBuf *out);
void term_encode_paste_text(Term *t, const wchar_t *text, StrBuf *out);
void term_encode_key(Term *t, int vterm_key, int mods, StrBuf *out);
void term_encode_unichar(Term *t, uint32_t cp, int mods, StrBuf *out);

/* Returns true and fills title when the title changed since the last call. */
bool term_take_title(Term *t, char *out, size_t cap);
bool term_take_bell(Term *t);

/* Passive shell integration (OSC 133) command events. */
#define TERM_CMD_EVENT_START 1
#define TERM_CMD_EVENT_DONE 2
typedef struct {
    int kind;          /* TERM_CMD_EVENT_START / TERM_CMD_EVENT_DONE */
    int exit_code;     /* command exit status for DONE, -1 when unknown */
    uint64_t duration_ms;
} TermCmdEvent;
bool term_take_cmd_event(Term *t, TermCmdEvent *out);

/* Copy a range in unified absolute coordinates. Returns UTF-8 with CRLF between lines. */
void term_copy_range(Term *t, int abs_start, int start_col, int abs_end, int end_col, StrBuf *out);
/* Inclusive physical-line range of the logical line containing abs_line (follows soft wraps). */
void term_logical_line_bounds(Term *t, int abs_line, int *first, int *last);
bool term_select_word(Term *t, int abs_line, int col, int *sline, int *scol, int *eline, int *ecol);
unsigned long long term_scroll_seq(Term *t);
bool term_select_word_ex(Term *t, int abs_line, int col, const char *delims, int *sline, int *scol, int *eline,
                         int *ecol);

/* Text search in unified absolute coordinates (scrollback + live screen).
   flags: PLEX_FIND_CASE / PLEX_FIND_WORD / PLEX_FIND_REGEX.
   start_line/start_col is the position to search from: forward finds the first match
   starting at or after it, backward finds the last match starting before it.
   A match may span soft-wrapped physical lines; returned end column is inclusive. */
enum {
    PLEX_FIND_CASE = 1,
    PLEX_FIND_WORD = 2,
    PLEX_FIND_REGEX = 4
};

bool term_find(Term *t, const char *query, int flags, int start_line, int start_col, bool backward, bool wrap,
               int *out_line0, int *out_col0, int *out_line1, int *out_col1);

/* Mouse reporting via libvterm (only when remote enabled it). */
void term_mouse_move(Term *t, int row, int col, int mods, StrBuf *out);
void term_mouse_button(Term *t, int button, bool pressed, int mods, StrBuf *out);
int term_mouse_mode(Term *t);

#endif
