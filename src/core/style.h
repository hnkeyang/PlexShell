#ifndef PLEX_STYLE_H
#define PLEX_STYLE_H

#include <stdint.h>

#define PLEX_COLOR_DEFAULT 0xFFFFFFFFu

/* Runtime terminal theme. The macros below keep the old call sites working while
   allowing the color scheme to be switched from settings without rebuilding. */
typedef struct {
    const char *id;
    const wchar_t *name;
    uint32_t fg;
    uint32_t bg;
    uint32_t cursor;
    uint32_t selection_bg;
    uint32_t selection_fg;
    uint32_t palette[16];
} PlexTheme;

extern PlexTheme g_theme;

#define PLEX_THEME_FG (g_theme.fg)
#define PLEX_THEME_BG (g_theme.bg)
#define PLEX_THEME_CURSOR (g_theme.cursor)
#define PLEX_THEME_SELECTION_BG (g_theme.selection_bg)
#define PLEX_THEME_SELECTION_FG (g_theme.selection_fg)
#define PLEX_PALETTE (g_theme.palette)

/* Built-in color schemes (returns a pointer to the preset table). */
const PlexTheme *plex_theme_presets(int *count);
int plex_theme_find(const char *id);
const PlexTheme *plex_theme_by_id(const char *id);
int plex_theme_index(void);
void plex_theme_set(const char *id);
void plex_theme_set_index(int index);

enum {
    PLEX_ATTR_BOLD = 1 << 0,
    PLEX_ATTR_ITALIC = 1 << 1,
    PLEX_ATTR_UNDERLINE = 1 << 2,
    PLEX_ATTR_BLINK = 1 << 3,
    PLEX_ATTR_REVERSE = 1 << 4,
    PLEX_ATTR_STRIKE = 1 << 5,
    PLEX_ATTR_CONCEAL = 1 << 6
};

static inline uint32_t plex_xterm256_in(const PlexTheme *th, uint32_t idx) {
    if (idx < 16) return th->palette[idx];
    if (idx < 232) {
        static const uint32_t levels[6] = {0, 95, 135, 175, 215, 255};
        uint32_t v = idx - 16;
        uint32_t r = levels[(v / 36) % 6];
        uint32_t g = levels[(v / 6) % 6];
        uint32_t b = levels[v % 6];
        return (r << 16) | (g << 8) | b;
    }
    if (idx < 256) {
        uint32_t g = 8 + (idx - 232) * 10;
        return (g << 16) | (g << 8) | g;
    }
    return 0x808080;
}

static inline uint32_t plex_xterm256(uint32_t idx) {
    return plex_xterm256_in(&g_theme, idx);
}

static inline uint32_t plex_resolve_fg_in(const PlexTheme *th, uint32_t c) {
    return c == PLEX_COLOR_DEFAULT ? th->fg : c;
}

static inline uint32_t plex_resolve_bg_in(const PlexTheme *th, uint32_t c) {
    return c == PLEX_COLOR_DEFAULT ? th->bg : c;
}

static inline uint32_t plex_resolve_fg(uint32_t c) {
    return plex_resolve_fg_in(&g_theme, c);
}

static inline uint32_t plex_resolve_bg(uint32_t c) {
    return plex_resolve_bg_in(&g_theme, c);
}

#endif
