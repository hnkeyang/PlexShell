#ifndef PLEX_STYLE_H
#define PLEX_STYLE_H

#include <stdint.h>

#define PLEX_COLOR_DEFAULT 0xFFFFFFFFu
#define PLEX_THEME_FG 0x00D4D4D4u
#define PLEX_THEME_BG 0x00000000u
#define PLEX_THEME_CURSOR 0x00D4D4D4u
#define PLEX_THEME_SELECTION_BG 0x003A6EA5u

enum {
    PLEX_ATTR_BOLD = 1 << 0,
    PLEX_ATTR_ITALIC = 1 << 1,
    PLEX_ATTR_UNDERLINE = 1 << 2,
    PLEX_ATTR_BLINK = 1 << 3,
    PLEX_ATTR_REVERSE = 1 << 4,
    PLEX_ATTR_STRIKE = 1 << 5,
    PLEX_ATTR_CONCEAL = 1 << 6
};

static const uint32_t PLEX_PALETTE[16] = {
    0x000000, 0xCD3131, 0x0DBC79, 0xE5E510, 0x2472C8, 0xBC3FBC, 0x11A8CD, 0xE5E5E5,
    0x666666, 0xF14C4C, 0x23D18B, 0xF5F543, 0x3B8EEA, 0xD670D6, 0x29B8DB, 0xFFFFFF
};

static inline uint32_t plex_xterm256(uint32_t idx) {
    if (idx < 16) return PLEX_PALETTE[idx];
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

static inline uint32_t plex_resolve_fg(uint32_t c) {
    return c == PLEX_COLOR_DEFAULT ? PLEX_THEME_FG : c;
}

static inline uint32_t plex_resolve_bg(uint32_t c) {
    return c == PLEX_COLOR_DEFAULT ? PLEX_THEME_BG : c;
}

#endif
