#ifndef PLEX_KEYMAP_H
#define PLEX_KEYMAP_H

#include "core/config.h"

typedef struct {
    int cmd;
    const char *category;
    const char *name;
} KeymapAction;

/* Pure helpers shared by config defaults, the options UI and key dispatch. */
bool keymap_parse_combo(const char *combo, int *vk, bool *ctrl, bool *shift, bool *alt);
bool keymap_match(const char *combo, int vk, bool ctrl, bool shift, bool alt);
void keymap_format_combo(int vk, bool ctrl, bool shift, bool alt, char *out, size_t cap);
void keymap_set_defaults(KeyBinding *list, int *count);
const KeymapAction *keymap_actions(int *count);
const KeymapAction *keymap_find_action(int cmd);

#endif
