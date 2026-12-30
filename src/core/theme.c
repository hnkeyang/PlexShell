#include "core/style.h"

#include <stddef.h>
#include <string.h>

static const PlexTheme g_presets[] = {
    {
        "classic", L"默认深色 (Classic)",
        0x00D4D4D4, 0x00000000, 0x00D4D4D4, 0x003A6EA5, 0x00FFFFFF,
        {
            0x000000, 0xCD3131, 0x0DBC79, 0xE5E510, 0x2472C8, 0xBC3FBC, 0x11A8CD, 0xE5E5E5,
            0x666666, 0xF14C4C, 0x23D18B, 0xF5F543, 0x3B8EEA, 0xD670D6, 0x29B8DB, 0xFFFFFF
        }
    },
    {
        "xterm", L"XTerm",
        0x00E5E5E5, 0x00000000, 0x00E5E5E5, 0x003A6EA5, 0x00FFFFFF,
        {
            0x000000, 0xCD0000, 0x00CD00, 0xCDCD00, 0x0000EE, 0xCD00CD, 0x00CDCD, 0xE5E5E5,
            0x7F7F7F, 0xFF0000, 0x00FF00, 0xFFFF00, 0x5C5CFF, 0xFF00FF, 0x00FFFF, 0xFFFFFF
        }
    },
    {
        "campbell", L"Campbell",
        0x00CCCCCC, 0x000C0C0C, 0x00FFFFFF, 0x003A6EA5, 0x00FFFFFF,
        {
            0x0C0C0C, 0xC50F1F, 0x13A10E, 0xC19C00, 0x0037DA, 0x881798, 0x3A96DD, 0xCCCCCC,
            0x767676, 0xE74856, 0x16C60C, 0xF9F1A5, 0x3B78FF, 0xB4009E, 0x61D6D6, 0xF2F2F2
        }
    },
    {
        "solarized-dark", L"Solarized Dark",
        0x00839496, 0x00002B36, 0x0093A1A1, 0x00268BD2, 0x00FDF6E3,
        {
            0x073642, 0xDC322F, 0x859900, 0xB58900, 0x268BD2, 0xD33682, 0x2AA198, 0xEEE8D5,
            0x002B36, 0xCB4B16, 0x586E75, 0x657B83, 0x839496, 0x6C71C4, 0x93A1A1, 0xFDF6E3
        }
    },
    {
        "one-dark", L"One Dark",
        0x00ABB2BF, 0x00282C34, 0x00528BFF, 0x003E4451, 0x00FFFFFF,
        {
            0x282C34, 0xE06C75, 0x98C379, 0xE5C07B, 0x61AFEF, 0xC678DD, 0x56B6C2, 0xABB2BF,
            0x5C6370, 0xE06C75, 0x98C379, 0xE5C07B, 0x61AFEF, 0xC678DD, 0x56B6C2, 0xFFFFFF
        }
    },
    {
        "dracula", L"Dracula",
        0x00F8F8F2, 0x00282A36, 0x00F8F8F2, 0x0044475A, 0x00F8F8F2,
        {
            0x21222C, 0xFF5555, 0x50FA7B, 0xF1FA8C, 0xBD93F9, 0xFF79C6, 0x8BE9FD, 0xF8F8F2,
            0x6272A4, 0xFF6E6E, 0x69FF94, 0xFFFFA5, 0xD6ACFF, 0xFF92DF, 0xA4FFFF, 0xFFFFFF
        }
    },
    {
        "solarized-light", L"Solarized Light",
        0x00657B83, 0x00FDF6E3, 0x00586E75, 0x0093A1A1, 0x00FDF6E3,
        {
            0x073642, 0xDC322F, 0x859900, 0xB58900, 0x268BD2, 0xD33682, 0x2AA198, 0xEEE8D5,
            0x002B36, 0xCB4B16, 0x586E75, 0x657B83, 0x839496, 0x6C71C4, 0x93A1A1, 0xFDF6E3
        }
    },
    {
        "light", L"亮色 (Light)",
        0x001E1E1E, 0x00FFFFFF, 0x00000000, 0x003399FF, 0x00FFFFFF,
        {
            0x000000, 0xCD3131, 0x0DBC79, 0x949800, 0x0451A5, 0xBC05BC, 0x0598BC, 0x555555,
            0x666666, 0xCD3131, 0x14CE14, 0xB5BA00, 0x0451A5, 0xBC05BC, 0x0598BC, 0xA5A5A5
        }
    },
};

#define PLEX_THEME_COUNT ((int)(sizeof g_presets / sizeof g_presets[0]))

const PlexTheme *plex_theme_presets(int *count) {
    if (count) *count = PLEX_THEME_COUNT;
    return g_presets;
}

int plex_theme_find(const char *id) {
    if (!id || !id[0]) return 0;
    for (int i = 0; i < PLEX_THEME_COUNT; i++) {
        if (g_presets[i].id && strcmp(g_presets[i].id, id) == 0) return i;
    }
    return -1;
}

void plex_theme_set_index(int index) {
    if (index < 0 || index >= PLEX_THEME_COUNT) index = 0;
    g_theme = g_presets[index];
}

const PlexTheme *plex_theme_by_id(const char *id) {
    int idx = plex_theme_find(id);
    if (idx < 0) idx = 0;
    return &g_presets[idx];
}

int plex_theme_index(void) {
    for (int i = 0; i < PLEX_THEME_COUNT; i++) {
        if (g_presets[i].id && g_theme.id && strcmp(g_presets[i].id, g_theme.id) == 0) return i;
    }
    return 0;
}

void plex_theme_set(const char *id) {
    int idx = plex_theme_find(id);
    plex_theme_set_index(idx < 0 ? 0 : idx);
}

PlexTheme g_theme = {
    "classic", L"默认深色 (Classic)",
    0x00D4D4D4, 0x00000000, 0x00D4D4D4, 0x003A6EA5, 0x00FFFFFF,
    {
        0x000000, 0xCD3131, 0x0DBC79, 0xE5E510, 0x2472C8, 0xBC3FBC, 0x11A8CD, 0xE5E5E5,
        0x666666, 0xF14C4C, 0x23D18B, 0xF5F543, 0x3B8EEA, 0xD670D6, 0x29B8DB, 0xFFFFFF
    }
};
