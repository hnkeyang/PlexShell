#include "core/keymap.h"
#include "ui/resource.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool token_is(const char *tok, const char *name) {
    return str_ieq(tok, name);
}

static int token_to_vk(const char *tok) {
    if (!tok || !tok[0]) return 0;
    size_t n = strlen(tok);
    if (n == 1) {
        char c = tok[0];
        if (c >= 'a' && c <= 'z') return c - 'a' + 'A';
        if (c >= 'A' && c <= 'Z') return c;
        if (c >= '0' && c <= '9') return c;
        if (c == '=') return VK_OEM_PLUS;
        if (c == '-') return VK_OEM_MINUS;
        if (c == ',') return VK_OEM_COMMA;
        if (c == '.') return VK_OEM_PERIOD;
        if (c == '/') return VK_OEM_2;
        if (c == '\\') return VK_OEM_5;
        if (c == ';') return VK_OEM_1;
        if (c == '\'') return VK_OEM_7;
        if (c == '[') return VK_OEM_4;
        if (c == ']') return VK_OEM_6;
        if (c == '`') return VK_OEM_3;
    }
    if (n >= 2 && (tok[0] == 'F' || tok[0] == 'f')) {
        int num = atoi(tok + 1);
        if (num >= 1 && num <= 12) return VK_F1 + (num - 1);
    }
    static const struct {
        const char *name;
        int vk;
    } names[] = {
        {"Tab", VK_TAB},        {"Insert", VK_INSERT},   {"Ins", VK_INSERT},
        {"Delete", VK_DELETE},  {"Del", VK_DELETE},      {"Home", VK_HOME},
        {"End", VK_END},        {"PgUp", VK_PRIOR},      {"PageUp", VK_PRIOR},
        {"Prior", VK_PRIOR},    {"PgDn", VK_NEXT},       {"PageDown", VK_NEXT},
        {"Next", VK_NEXT},      {"Left", VK_LEFT},       {"Right", VK_RIGHT},
        {"Up", VK_UP},          {"Down", VK_DOWN},       {"Space", VK_SPACE},
        {"Backspace", VK_BACK}, {"Back", VK_BACK},       {"Enter", VK_RETURN},
        {"Return", VK_RETURN},  {"Esc", VK_ESCAPE},      {"Escape", VK_ESCAPE},
        {"Plus", VK_OEM_PLUS},  {"Minus", VK_OEM_MINUS},{"Comma", VK_OEM_COMMA},
        {"Period", VK_OEM_PERIOD}, {"Slash", VK_OEM_2},  {"Backslash", VK_OEM_5},
        {"Semicolon", VK_OEM_1}, {"Quote", VK_OEM_7},    {"LBracket", VK_OEM_4},
        {"RBracket", VK_OEM_6}, {"Tilde", VK_OEM_3},     {"Oem102", VK_OEM_102},
        {"NumPlus", VK_ADD},    {"NumMinus", VK_SUBTRACT}, {"NumMul", VK_MULTIPLY},
        {"NumDiv", VK_DIVIDE},  {"NumDot", VK_DECIMAL},
    };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (token_is(tok, names[i].name)) return names[i].vk;
    }
    return 0;
}

bool keymap_parse_combo(const char *combo, int *vk, bool *ctrl, bool *shift, bool *alt) {
    if (!combo || !combo[0]) return false;
    bool mc = false, ms = false, ma = false;
    const char *key = NULL;
    const char *p = combo;
    char token[64];
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        const char *start = p;
        while (*p && *p != '+') p++;
        size_t len = (size_t)(p - start);
        if (len >= sizeof token) return false;
        memcpy(token, start, len);
        token[len] = 0;
        /* Trim trailing spaces on the token. */
        size_t tl = len;
        while (tl > 0 && (token[tl - 1] == ' ' || token[tl - 1] == '\t')) token[--tl] = 0;
        if (*p == '+') {
            if (!token[0]) return false;
            if (token_is(token, "Ctrl") || token_is(token, "Control")) mc = true;
            else if (token_is(token, "Shift")) ms = true;
            else if (token_is(token, "Alt")) ma = true;
            else if (key == NULL) {
                /* A literal '+' key may be written at the end; only accept as key when last. */
                if (strcmp(token, "+") == 0) key = "+";
                else return false;
            } else {
                return false;
            }
            p++;
        } else {
            if (key == NULL) key = token;
            else return false;
        }
    }
    if (!key || !key[0]) return false;
    int kv = token_to_vk(key);
    if (!kv) return false;
    if (vk) *vk = kv;
    if (ctrl) *ctrl = mc;
    if (shift) *shift = ms;
    if (alt) *alt = ma;
    return true;
}

static const char *vk_to_token(int vk, char *buf, size_t cap) {
    if (vk >= 'A' && vk <= 'Z') {
        snprintf(buf, cap, "%c", (char)vk);
        return buf;
    }
    if (vk >= '0' && vk <= '9') {
        snprintf(buf, cap, "%c", (char)vk);
        return buf;
    }
    if (vk >= VK_F1 && vk <= VK_F12) {
        snprintf(buf, cap, "F%d", vk - VK_F1 + 1);
        return buf;
    }
    switch (vk) {
        case VK_TAB: return "Tab";
        case VK_INSERT: return "Insert";
        case VK_DELETE: return "Delete";
        case VK_HOME: return "Home";
        case VK_END: return "End";
        case VK_PRIOR: return "PgUp";
        case VK_NEXT: return "PgDn";
        case VK_LEFT: return "Left";
        case VK_RIGHT: return "Right";
        case VK_UP: return "Up";
        case VK_DOWN: return "Down";
        case VK_SPACE: return "Space";
        case VK_BACK: return "Backspace";
        case VK_RETURN: return "Enter";
        case VK_ESCAPE: return "Esc";
        case VK_OEM_PLUS: return "Plus";
        case VK_OEM_MINUS: return "Minus";
        case VK_OEM_COMMA: return "Comma";
        case VK_OEM_PERIOD: return "Period";
        case VK_OEM_2: return "Slash";
        case VK_OEM_5: return "Backslash";
        case VK_OEM_1: return "Semicolon";
        case VK_OEM_7: return "Quote";
        case VK_OEM_4: return "LBracket";
        case VK_OEM_6: return "RBracket";
        case VK_OEM_3: return "Tilde";
        case VK_OEM_102: return "Oem102";
        case VK_ADD: return "NumPlus";
        case VK_SUBTRACT: return "NumMinus";
        case VK_MULTIPLY: return "NumMul";
        case VK_DIVIDE: return "NumDiv";
        case VK_DECIMAL: return "NumDot";
        default: return NULL;
    }
}

void keymap_format_combo(int vk, bool ctrl, bool shift, bool alt, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    char keybuf[16];
    const char *key = vk_to_token(vk, keybuf, sizeof keybuf);
    if (!key) return;
    if (ctrl) {
        strncat(out, "Ctrl+", cap - strlen(out) - 1);
    }
    if (shift) {
        strncat(out, "Shift+", cap - strlen(out) - 1);
    }
    if (alt) {
        strncat(out, "Alt+", cap - strlen(out) - 1);
    }
    strncat(out, key, cap - strlen(out) - 1);
}

bool keymap_match(const char *combo, int vk, bool ctrl, bool shift, bool alt) {
    int cvk = 0;
    bool cc = false, cs = false, ca = false;
    if (!keymap_parse_combo(combo, &cvk, &cc, &cs, &ca)) return false;
    return cvk == vk && cc == ctrl && cs == shift && ca == alt;
}

const KeymapAction *keymap_actions(int *count) {
    static const KeymapAction actions[] = {
        {IDM_FILE_NEW_SESSION, "文件", "新建会话"},
        {IDM_FILE_QUICK_CONNECT, "文件", "快速连接"},
        {IDM_FILE_PROPERTIES, "文件", "会话属性"},
        {IDM_FILE_EXIT, "文件", "退出"},
        {IDM_EDIT_COPY, "编辑", "复制"},
        {IDM_EDIT_PASTE, "编辑", "粘贴"},
        {IDM_EDIT_SELECT_ALL, "编辑", "全选"},
        {IDM_EDIT_FIND, "编辑", "查找"},
        {IDM_EDIT_FIND_NEXT, "编辑", "查找下一个"},
        {IDM_EDIT_FIND_PREV, "编辑", "向上查找"},
        {IDM_EDIT_FIND_CLEAR, "编辑", "清除查找标记"},
        {IDM_VIEW_PANEL, "查看", "会话"},
        {IDM_VIEW_TOOLBAR, "查看", "工具栏"},
        {IDM_VIEW_TABBAR, "查看", "标签栏"},
        {IDM_VIEW_STATUSBAR, "查看", "状态栏"},
        {IDM_VIEW_QUICKCMD, "查看", "快速命令栏"},
        {IDM_VIEW_SPLIT_H, "查看", "左右分屏"},
        {IDM_VIEW_SPLIT_V, "查看", "上下分屏"},
        {IDM_VIEW_CLOSE_PANE, "查看", "关闭窗格"},
        {IDM_VIEW_ZOOM_IN, "查看", "放大字体"},
        {IDM_VIEW_ZOOM_OUT, "查看", "缩小字体"},
        {IDM_VIEW_ZOOM_RESET, "查看", "重置字体大小"},
        {IDM_TOOLS_LOG, "工具", "日志记录"},
        {IDM_TOOLS_DISCONNECT, "工具", "断开连接"},
        {IDM_TOOLS_RECONNECT, "工具", "重新连接"},
        {IDM_TOOLS_OPTIONS, "工具", "选项"},
        {IDM_TOOLS_NOTIFY_DONE, "工具", "命令执行完成后提醒"},
        {IDM_QUICKCMD_BASE + 0, "快速命令", "触发快速命令 1"},
        {IDM_QUICKCMD_BASE + 1, "快速命令", "触发快速命令 2"},
        {IDM_QUICKCMD_BASE + 2, "快速命令", "触发快速命令 3"},
        {IDM_QUICKCMD_BASE + 3, "快速命令", "触发快速命令 4"},
        {IDM_QUICKCMD_BASE + 4, "快速命令", "触发快速命令 5"},
        {IDM_QUICKCMD_BASE + 5, "快速命令", "触发快速命令 6"},
        {IDM_QUICKCMD_BASE + 6, "快速命令", "触发快速命令 7"},
        {IDM_QUICKCMD_BASE + 7, "快速命令", "触发快速命令 8"},
        {IDM_QUICKCMD_BASE + 8, "快速命令", "触发快速命令 9"},
        {IDM_QUICKCMD_BASE + 9, "快速命令", "触发快速命令 10"},
        {IDM_QUICKCMD_BASE + 10, "快速命令", "触发快速命令 11"},
        {IDM_QUICKCMD_BASE + 11, "快速命令", "触发快速命令 12"},
        {IDM_TAB_NEW, "标签页", "新建标签页"},
        {IDM_TAB_CLOSE, "标签页", "关闭标签页"},
        {IDM_TAB_NEXT, "标签页", "下一个标签页"},
        {IDM_TAB_PREV, "标签页", "上一个标签页"},
        {IDM_TAB_GOTO, "标签页", "转到标签页"},
        {IDM_TAB_DUPLICATE, "标签页", "复制当前终端"},
        {IDM_TAB_DUPLICATE_CHANNEL, "标签页", "复制 SSH Channel"},
        {IDM_HELP_ABOUT, "帮助", "关于 PlexShell"},
    };
    if (count) *count = (int)(sizeof actions / sizeof actions[0]);
    return actions;
}

const KeymapAction *keymap_find_action(int cmd) {
    int count = 0;
    const KeymapAction *actions = keymap_actions(&count);
    for (int i = 0; i < count; i++) {
        if (actions[i].cmd == cmd) return &actions[i];
    }
    return NULL;
}

static void add_default(KeyBinding *list, int *count, const char *combo, int cmd, const char *param) {
    if (*count >= PLEX_MAX_KEYBINDS) return;
    KeyBinding *k = &list[(*count)++];
    memset(k, 0, sizeof *k);
    str_copy(k->combo, sizeof k->combo, combo);
    k->type = PLEX_KB_TYPE_MENU;
    k->action = cmd;
    if (param) str_copy(k->param, sizeof k->param, param);
}

void keymap_set_defaults(KeyBinding *list, int *count) {
    if (!list || !count) return;
    *count = 0;
    add_default(list, count, "Ctrl+Shift+C", IDM_EDIT_COPY, "");
    add_default(list, count, "Ctrl+Shift+V", IDM_EDIT_PASTE, "");
    add_default(list, count, "Ctrl+Shift+A", IDM_EDIT_SELECT_ALL, "");
    add_default(list, count, "Ctrl+F", IDM_EDIT_FIND, "");
    add_default(list, count, "F3", IDM_EDIT_FIND_NEXT, "");
    add_default(list, count, "Shift+F3", IDM_EDIT_FIND_PREV, "");
    add_default(list, count, "Ctrl+Insert", IDM_EDIT_COPY, "");
    add_default(list, count, "Shift+Insert", IDM_EDIT_PASTE, "");
    add_default(list, count, "Ctrl+V", IDM_EDIT_PASTE, "");
    add_default(list, count, "Ctrl+T", IDM_TAB_NEW, "");
    add_default(list, count, "Ctrl+Shift+F4", IDM_TAB_CLOSE, "");
    add_default(list, count, "Ctrl+Tab", IDM_TAB_NEXT, "");
    add_default(list, count, "Ctrl+Shift+Tab", IDM_TAB_PREV, "");
    add_default(list, count, "Ctrl+Shift+R", IDM_TOOLS_RECONNECT, "");
    add_default(list, count, "Ctrl+Plus", IDM_VIEW_ZOOM_IN, "");
    add_default(list, count, "Ctrl+Minus", IDM_VIEW_ZOOM_OUT, "");
    add_default(list, count, "Ctrl+0", IDM_VIEW_ZOOM_RESET, "");
    add_default(list, count, "Ctrl+NumPlus", IDM_VIEW_ZOOM_IN, "");
    add_default(list, count, "Ctrl+NumMinus", IDM_VIEW_ZOOM_OUT, "");
    for (int n = 1; n <= 9; n++) {
        char combo[32];
        char param[8];
        _snprintf(combo, sizeof combo, "Alt+%d", n);
        combo[sizeof combo - 1] = 0;
        _snprintf(param, sizeof param, "%d", n);
        param[sizeof param - 1] = 0;
        add_default(list, count, combo, IDM_TAB_GOTO, param);
    }
    add_default(list, count, "Alt+0", IDM_TAB_GOTO, "10");
    add_default(list, count, "Alt+N", IDM_FILE_NEW_SESSION, "");
    add_default(list, count, "Alt+Q", IDM_FILE_QUICK_CONNECT, "");
    add_default(list, count, "Alt+P", IDM_FILE_PROPERTIES, "");
    add_default(list, count, "Alt+X", IDM_FILE_EXIT, "");
    add_default(list, count, "Alt+O", IDM_VIEW_PANEL, "");
    add_default(list, count, "Alt+T", IDM_VIEW_TOOLBAR, "");
    add_default(list, count, "Alt+B", IDM_VIEW_TABBAR, "");
    add_default(list, count, "Alt+U", IDM_VIEW_STATUSBAR, "");
    add_default(list, count, "Alt+K", IDM_VIEW_QUICKCMD, "");
    add_default(list, count, "Alt+H", IDM_VIEW_SPLIT_H, "");
    add_default(list, count, "Alt+V", IDM_VIEW_SPLIT_V, "");
    add_default(list, count, "Alt+W", IDM_VIEW_CLOSE_PANE, "");
    add_default(list, count, "Alt+L", IDM_TOOLS_LOG, "");
    add_default(list, count, "Alt+D", IDM_TOOLS_DISCONNECT, "");
    add_default(list, count, "Alt+R", IDM_TOOLS_RECONNECT, "");
    add_default(list, count, "Alt+A", IDM_HELP_ABOUT, "");
    for (int n = 1; n <= PLEX_MAX_QUICK_CMDS && n <= 12; n++) {
        char combo[32];
        _snprintf(combo, sizeof combo, "Ctrl+F%d", n);
        combo[sizeof combo - 1] = 0;
        add_default(list, count, combo, IDM_QUICKCMD_BASE + (n - 1), "");
    }
}
