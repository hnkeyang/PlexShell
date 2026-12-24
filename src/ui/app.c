#include "ui/app.h"
#include "core/logger.h"
#include "core/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

App g_app;

/* ---------------- small helpers ---------------- */

static int tab_index_of(Tab *tab) {
    for (int i = 0; i < g_app.tab_count; i++) {
        if (g_app.tabs[i] == tab) return i;
    }
    return -1;
}

static SplitNode *node_new_leaf(Pane *p) {
    SplitNode *n = xcalloc(1, sizeof *n);
    n->leaf = true;
    n->pane = p;
    n->ratio = 0.5f;
    return n;
}

static SplitNode *node_new_split(int dir, SplitNode *a, SplitNode *b, HWND parent) {
    SplitNode *n = xcalloc(1, sizeof *n);
    n->leaf = false;
    n->dir = dir;
    n->ratio = 0.5f;
    n->a = a;
    n->b = b;
    n->splitter = CreateWindowExW(0, L"PlexSplitter", L"", WS_CHILD | WS_VISIBLE, 0, 0, 6, 6, parent, NULL, g_app.inst, n);
    return n;
}

static void node_destroy(SplitNode *n, bool destroy_panes) {
    if (!n) return;
    if (!n->leaf) {
        if (n->splitter) DestroyWindow(n->splitter);
        node_destroy(n->a, destroy_panes);
        node_destroy(n->b, destroy_panes);
    } else if (destroy_panes && n->pane) {
        pane_destroy(n->pane);
    }
    free(n);
}

static SplitNode **find_leaf_link(SplitNode **link, Pane *p) {
    SplitNode *n = *link;
    if (!n) return NULL;
    if (n->leaf) return n->pane == p ? link : NULL;
    SplitNode **r = find_leaf_link(&n->a, p);
    if (r) return r;
    return find_leaf_link(&n->b, p);
}

static bool remove_leaf_node(SplitNode **link, Pane *p) {
    SplitNode *n = *link;
    if (!n || n->leaf) return false;
    if (n->a && n->a->leaf && n->a->pane == p) {
        SplitNode *b = n->b;
        if (n->splitter) DestroyWindow(n->splitter);
        free(n->a);
        free(n);
        *link = b;
        return true;
    }
    if (n->b && n->b->leaf && n->b->pane == p) {
        SplitNode *a = n->a;
        if (n->splitter) DestroyWindow(n->splitter);
        free(n->b);
        free(n);
        *link = a;
        return true;
    }
    return remove_leaf_node(&n->a, p) || remove_leaf_node(&n->b, p);
}

static int count_leaves(SplitNode *n) {
    if (!n) return 0;
    if (n->leaf) return 1;
    return count_leaves(n->a) + count_leaves(n->b);
}

static void node_for_each(SplitNode *n, void (*fn)(Pane *, void *), void *ctx) {
    if (!n) return;
    if (n->leaf) {
        if (n->pane) fn(n->pane, ctx);
    } else {
        node_for_each(n->a, fn, ctx);
        node_for_each(n->b, fn, ctx);
    }
}

static void node_visual(SplitNode *n, bool tab_active, Pane *active) {
    if (!n) return;
    if (n->leaf) {
        if (n->pane) pane_set_active_visual(n->pane, tab_active && n->pane == active);
    } else {
        node_visual(n->a, tab_active, active);
        node_visual(n->b, tab_active, active);
    }
}

static void update_visuals(void) {
    for (int i = 0; i < g_app.tab_count; i++) {
        Tab *tab = g_app.tabs[i];
        if (!tab) continue;
        node_visual(tab->root, i == g_app.active_tab, tab->active);
    }
}

static void sync_tab_title(Tab *tab) {
    if (!tab) return;
    /* Tab captions always use the session name; remote OSC 0/2 titles are kept
       on the pane but must not replace the configured session name. */
    if (tab->active && tab->active->has_profile) {
        wchar_t *wn = utf8_to_wide(tab->active->profile.name);
        _snwprintf(tab->title, 256, L"%ls", wn[0] ? wn : L"新会话");
        free(wn);
        tab->title[255] = 0;
    } else if (tab->active && tab->active->remote_title[0]) {
        wcsncpy(tab->title, tab->active->remote_title, 255);
        tab->title[255] = 0;
    } else {
        wcsncpy(tab->title, L"新会话", 255);
        tab->title[255] = 0;
    }
}

static bool node_any_connected(SplitNode *n) {
    if (!n) return false;
    if (n->leaf) return n->pane && n->pane->session && session_connected(n->pane->session);
    return node_any_connected(n->a) || node_any_connected(n->b);
}

static bool node_any_busy(SplitNode *n) {
    if (!n) return false;
    if (n->leaf) {
        Pane *p = n->pane;
        if (!p || !p->session) return false;
        return p->state != SS_IDLE && p->state != SS_DISCONNECTED && p->state != SS_FAILED;
    }
    return node_any_busy(n->a) || node_any_busy(n->b);
}

/* ---------------- query ---------------- */

Tab *App_ActiveTab(void) {
    if (g_app.active_tab < 0 || g_app.active_tab >= g_app.tab_count) return NULL;
    return g_app.tabs[g_app.active_tab];
}

Pane *App_ActivePane(void) {
    Tab *tab = App_ActiveTab();
    return tab ? tab->active : NULL;
}

Pane *App_FirstPane(Tab *tab) {
    if (!tab || !tab->root) return NULL;
    SplitNode *n = tab->root;
    while (!n || !n->leaf) {
        if (!n) return NULL;
        n = n->a ? n->a : n->b;
    }
    return n->pane;
}

void App_ForEachPane(Tab *tab, void (*fn)(Pane *, void *), void *ctx) {
    if (!tab || !tab->root || !fn) return;
    node_for_each(tab->root, fn, ctx);
}

bool App_AnySessionConnected(void) {
    for (int i = 0; i < g_app.tab_count; i++) {
        if (g_app.tabs[i] && node_any_connected(g_app.tabs[i]->root)) return true;
    }
    return false;
}

int App_GetDpi(HWND hwnd) {
    typedef UINT(WINAPI * GetDpiForWindowFn)(HWND);
    static GetDpiForWindowFn fn = NULL;
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        HMODULE user = GetModuleHandleW(L"user32.dll");
        if (user) fn = (GetDpiForWindowFn)(void *)GetProcAddress(user, "GetDpiForWindow");
    }
    if (fn) {
        UINT d = fn(hwnd ? hwnd : g_app.main);
        if (d >= 72) return (int)d;
    }
    HDC dc = GetDC(NULL);
    int d = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(NULL, dc);
    return d >= 72 ? d : 96;
}

/* ---------------- chrome refresh ---------------- */

void App_RefreshChrome(void) {
    chrome_refresh(&g_app);
}

void App_UpdateMenuChecks(void) {
    chrome_update_menu_checks(&g_app);
}

void App_Layout(void) {
    chrome_layout(&g_app);
}

void App_PanelRefresh(void) {
    if (g_app.panel) InvalidateRect(g_app.panel, NULL, FALSE);
}

void App_StatusRefresh(void) {
    if (g_app.status) InvalidateRect(g_app.status, NULL, FALSE);
}

void App_ToolbarRefresh(void) {
    if (g_app.toolbar) InvalidateRect(g_app.toolbar, NULL, FALSE);
}

void App_TabbarRefresh(void) {
    if (g_app.tabbar) InvalidateRect(g_app.tabbar, NULL, FALSE);
}

void App_SaveConfig(void) {
    if (g_app.cfg) config_save(g_app.cfg);
}

void App_TriggerQuickCommand(int index) {
    if (!g_app.cfg || index < 0 || index >= g_app.cfg->quick_cmd_count) return;
    Pane *p = App_ActivePane();
    if (!p) return;
    if (p->hwnd) SetFocus(p->hwnd);
    const QuickCmd *qc = &g_app.cfg->quick_cmds[index];
    pane_send_quick_cmd(p, qc->text, qc->enter);
}

void App_UpdateWindowTitle(void) {
    if (!g_app.main) return;
    wchar_t title[512];
    Tab *tab = App_ActiveTab();
    if (tab && tab->title[0]) {
        _snwprintf(title, 512, L"%ls - PlexShell", tab->title);
    } else {
        _snwprintf(title, 512, L"PlexShell");
    }
    title[511] = 0;
    SetWindowTextW(g_app.main, title);
}

static int folder_name_cmp(const void *a, const void *b) {
    const char *fa = (const char *)a;
    const char *fb = (const char *)b;
    if (fa[0] == 0 || fb[0] == 0) {
        if (fa[0] == 0 && fb[0] == 0) return 0;
        return fa[0] == 0 ? -1 : 1;
    }
    return _stricmp(fa, fb);
}

void App_PanelRebuild(void) {
    App *app = &g_app;
    Config *cfg = app->cfg;
    app->panel_row_count = 0;
    if (!cfg) return;
    char sel_id[PLEX_PROFILE_ID_LEN] = "";
    if (app->panel_selected >= 0 && app->panel_selected < cfg->profile_count) {
        str_copy(sel_id, sizeof sel_id, cfg->profiles[app->panel_selected].id);
    }
    char folders[PLEX_MAX_PROFILES][128];
    int folder_count = 0;
    str_copy(folders[folder_count++], sizeof folders[0], "");
    for (int i = 0; i < cfg->session_folder_count && folder_count < PLEX_MAX_PROFILES; i++) {
        if (!cfg->session_folders[i][0]) continue;
        bool found = false;
        for (int j = 0; j < folder_count; j++) {
            if (str_ieq(folders[j], cfg->session_folders[i])) {
                found = true;
                break;
            }
        }
        if (!found) str_copy(folders[folder_count++], sizeof folders[0], cfg->session_folders[i]);
    }
    for (int i = 0; i < cfg->profile_count; i++) {
        const char *f = cfg->profiles[i].folder;
        bool found = false;
        for (int j = 0; j < folder_count; j++) {
            if (str_ieq(folders[j], f)) {
                found = true;
                break;
            }
        }
        if (!found && folder_count < PLEX_MAX_PROFILES) str_copy(folders[folder_count++], sizeof folders[0], f);
    }
    if (folder_count > 1) qsort(folders, (size_t)folder_count, sizeof folders[0], folder_name_cmp);
    for (int j = 0; j < folder_count; j++) {
        if (app->panel_row_count >= PLEX_MAX_PROFILES * 2) break;
        PanelRow *h = &app->panel_rows[app->panel_row_count++];
        memset(h, 0, sizeof *h);
        h->header = true;
        h->profile = -1;
        str_copy(h->folder, sizeof h->folder, folders[j]);
        for (int i = 0; i < cfg->profile_count; i++) {
            if (app->panel_row_count >= PLEX_MAX_PROFILES * 2) break;
            if (str_ieq(cfg->profiles[i].folder, folders[j])) {
                PanelRow *r = &app->panel_rows[app->panel_row_count++];
                memset(r, 0, sizeof *r);
                r->header = false;
                r->profile = i;
                str_copy(r->folder, sizeof r->folder, cfg->profiles[i].folder);
            }
        }
    }
    if (sel_id[0]) {
        int ni = config_find_profile_by_id(cfg, sel_id);
        if (ni >= 0) app->panel_selected = ni;
    }
    if (cfg->profile_count == 0) app->panel_selected = -1;
    else if (app->panel_selected >= cfg->profile_count) app->panel_selected = cfg->profile_count - 1;
    else if (app->panel_selected < 0) app->panel_selected = 0;
    app->panel_scroll = 0;
    App_PanelRefresh();
    App_TabbarRefresh();
    App_ToolbarRefresh();
    App_StatusRefresh();
}

void App_PanesChanged(void) {
    update_visuals();
    App_RefreshChrome();
    App_UpdateWindowTitle();
}

/* ---------------- fonts / dpi ---------------- */

static void make_ui_fonts(int dpi) {
    if (g_app.font) {
        DeleteObject(g_app.font);
        g_app.font = NULL;
    }
    if (g_app.font_bold) {
        DeleteObject(g_app.font_bold);
        g_app.font_bold = NULL;
    }
    g_app.font_icon = NULL;
    int h = -MulDiv(9, dpi, 72);
    if (h > -10) h = -10;
    g_app.font = CreateFontW(h, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
    g_app.font_bold = CreateFontW(h, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                  CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
}

const PlexTheme *pane_theme(Pane *p) {
    const char *id = NULL;
    if (p && p->has_profile && p->profile.color_scheme[0]) id = p->profile.color_scheme;
    else if (g_app.cfg && g_app.cfg->color_scheme[0]) id = g_app.cfg->color_scheme;
    return plex_theme_by_id(id);
}

int pane_cursor_style(Pane *p) {
    int cs = (p && p->has_profile) ? p->profile.cursor_style : (g_app.cfg ? g_app.cfg->cursor_style : 0);
    return (cs < 0 || cs > 2) ? 0 : cs;
}

static const char *pane_font_family(Pane *p) {
    if (p && p->has_profile && p->profile.font_family[0]) return p->profile.font_family;
    if (g_app.cfg && g_app.cfg->font_family[0]) return g_app.cfg->font_family;
    return "Consolas";
}

static int pane_font_size(Pane *p) {
    int fs = (p && p->has_profile) ? p->profile.font_size : (g_app.cfg ? g_app.cfg->font_size : 9);
    if (fs < 6) fs = 6;
    if (fs > 32) fs = 32;
    return fs;
}

static void pane_apply_metrics(Pane *p, void *ctx) {
    int dpi = *(int *)ctx;
    p->dpi = dpi;
    p->margin_x = MulDiv(6, dpi, 96);
    p->margin_y = MulDiv(4, dpi, 96);
    p->sb_width = MulDiv(16, dpi, 96);
    const PlexTheme *th = pane_theme(p);
    if (p->session) {
        Term *t = session_term(p->session);
        if (t) term_apply_theme_of(t, th);
    }
    if (p->local_term) term_apply_theme_of(p->local_term, th);
    renderer_set_font(p->renderer, pane_font_family(p), pane_font_size(p), dpi);
    renderer_get_cell(p->renderer, &p->cell_w, &p->cell_h);
    if (p->cell_w < 1.0f) p->cell_w = 8.0f;
    if (p->cell_h < 1.0f) p->cell_h = 16.0f;
    pane_resize_now(p);
    if (p->hwnd) InvalidateRect(p->hwnd, NULL, FALSE);
}

void App_ApplyPaneAppearance(Pane *p) {
    if (!p) return;
    int dpi = g_app.dpi > 0 ? g_app.dpi : 96;
    pane_apply_metrics(p, &dpi);
}

void App_ApplyDpi(int dpi) {
    if (dpi < 72) dpi = 96;
    g_app.dpi = dpi;
    make_ui_fonts(dpi);
    for (int i = 0; i < g_app.tab_count; i++) {
        if (g_app.tabs[i]) App_ForEachPane(g_app.tabs[i], pane_apply_metrics, &dpi);
    }
    chrome_apply_fonts(&g_app);
    App_Layout();
}

typedef struct {
    const char *id; /* NULL = panes without a profile */
    int font_size;
} ZoomCtx;

static void pane_zoom_apply(Pane *p, void *ctx) {
    ZoomCtx *z = (ZoomCtx *)ctx;
    if (z->id) {
        if (!p->has_profile || strcmp(p->profile.id, z->id) != 0) return;
        p->profile.font_size = z->font_size;
    } else {
        if (p->has_profile) return;
    }
    App_ApplyPaneAppearance(p);
}

void App_ZoomFont(int delta) {
    if (!g_app.cfg) return;
    Pane *ap = App_ActivePane();
    if (ap && ap->has_profile) {
        int fs = delta == 0 ? 9 : pane_font_size(ap) + delta;
        if (fs < 6) fs = 6;
        if (fs > 32) fs = 32;
        if (fs == ap->profile.font_size) return;
        int idx = config_find_profile_by_id(g_app.cfg, ap->profile.id);
        if (idx >= 0) {
            Profile np = g_app.cfg->profiles[idx];
            np.font_size = fs;
            StrBuf err;
            sb_init(&err);
            profile_update(g_app.cfg, idx, &np, &err);
            sb_free(&err);
        }
        ZoomCtx z = { ap->profile.id, fs };
        for (int i = 0; i < g_app.tab_count; i++) {
            if (g_app.tabs[i]) App_ForEachPane(g_app.tabs[i], pane_zoom_apply, &z);
        }
        App_RefreshChrome();
        return;
    }
    int fs = delta == 0 ? 9 : g_app.cfg->font_size + delta;
    if (fs < 6) fs = 6;
    if (fs > 32) fs = 32;
    if (fs == g_app.cfg->font_size) return;
    g_app.cfg->font_size = fs;
    ZoomCtx z = { NULL, fs };
    for (int i = 0; i < g_app.tab_count; i++) {
        if (g_app.tabs[i]) App_ForEachPane(g_app.tabs[i], pane_zoom_apply, &z);
    }
    App_RefreshChrome();
    config_save(g_app.cfg);
}

static void pane_profile_updated(Pane *p, void *ctx) {
    const Profile *np = (const Profile *)ctx;
    if (!p->has_profile || strcmp(p->profile.id, np->id) != 0) return;
    p->profile = *np;
    App_ApplyPaneAppearance(p);
}

static void pane_profile_preview(Pane *p, void *ctx) {
    const Profile *np = (const Profile *)ctx;
    if (!p->has_profile || strcmp(p->profile.id, np->id) != 0) return;
    str_copy(p->profile.color_scheme, sizeof p->profile.color_scheme, np->color_scheme);
    str_copy(p->profile.font_family, sizeof p->profile.font_family, np->font_family);
    p->profile.font_size = np->font_size;
    p->profile.cursor_style = np->cursor_style;
    App_ApplyPaneAppearance(p);
}

void App_PreviewProfileAppearance(const Profile *np) {
    if (!np || !np->id[0]) return;
    for (int i = 0; i < g_app.tab_count; i++) {
        if (g_app.tabs[i]) App_ForEachPane(g_app.tabs[i], pane_profile_preview, (void *)np);
    }
}

void App_OnProfileUpdated(const Profile *np) {
    if (!np) return;
    for (int i = 0; i < g_app.tab_count; i++) {
        if (g_app.tabs[i]) App_ForEachPane(g_app.tabs[i], pane_profile_updated, (void *)np);
    }
    App_RefreshChrome();
}

/* ---------------- links bar ---------------- */

void App_DeleteProfile(int index) {
    Config *cfg = g_app.cfg;
    if (!cfg || index < 0 || index >= cfg->profile_count) return;
    wchar_t *wn = utf8_to_wide(cfg->profiles[index].name);
    wchar_t msg[512];
    _snwprintf(msg, 512, L"确定要删除会话 \"%ls\" 吗？", wn ? wn : L"");
    msg[511] = 0;
    free(wn);
    if (MessageBoxW(g_app.main, msg, L"删除会话", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    if (!profile_delete(cfg, index)) {
        MessageBoxW(g_app.main, L"无法删除会话文件（文件可能正被其他程序占用）。", L"删除会话", MB_OK | MB_ICONWARNING);
        return;
    }
    if (g_app.panel_selected >= cfg->profile_count) g_app.panel_selected = cfg->profile_count - 1;
    App_PanelRebuild();
    App_RefreshChrome();
}

static bool link_folder_is_links(const char *folder) {
    return folder && str_ieq(folder, "Links");
}

void App_AddProfileToLinks(int index) {
    Config *cfg = g_app.cfg;
    if (!cfg || index < 0 || index >= cfg->profile_count) return;
    char id[PLEX_PROFILE_ID_LEN];
    str_copy(id, sizeof id, cfg->profiles[index].id);
    StrBuf err;
    sb_init(&err);
    if (!sessions_add_to_links(cfg, index, &err)) {
        wchar_t *we = utf8_to_wide(err.data ? err.data : "无法添加到链接栏。");
        MessageBoxW(g_app.main, we, L"添加到链接栏", MB_OK | MB_ICONWARNING);
        free(we);
        sb_free(&err);
        return;
    }
    sb_free(&err);
    int ni = config_find_profile_by_id(cfg, id);
    if (ni >= 0) {
        g_app.panel_selected = ni;
        App_OnProfileUpdated(&cfg->profiles[ni]);
    }
    App_PanelRebuild();
    App_RefreshChrome();
}

void App_AddActiveSessionToLinks(void) {
    Config *cfg = g_app.cfg;
    Pane *p = App_ActivePane();
    if (!cfg || !p || !p->has_profile) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    int idx = p->profile.id[0] ? config_find_profile_by_id(cfg, p->profile.id) : -1;
    if (idx >= 0) {
        if (link_folder_is_links(cfg->profiles[idx].folder)) return;
        App_AddProfileToLinks(idx);
        return;
    }
    if (cfg->profile_count >= PLEX_MAX_PROFILES) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    Profile np = p->profile;
    if (!np.name[0]) str_copy(np.name, sizeof np.name, np.host[0] ? np.host : "会话");
    str_copy(np.folder, sizeof np.folder, "Links");
    if (config_find_profile_by_name_in_folder(cfg, np.name, "Links") >= 0) {
        char base[96];
        str_copy(base, sizeof base, np.name);
        for (int n = 2; n < 1000; n++) {
            snprintf(np.name, sizeof np.name, "%.90s (%d)", base, n);
            if (config_find_profile_by_name_in_folder(cfg, np.name, "Links") < 0) break;
        }
    }
    np.id[0] = 0;
    StrBuf err;
    sb_init(&err);
    bool added = profile_add(cfg, &np, &err);
    if (!added) {
        wchar_t *we = utf8_to_wide(err.data ? err.data : "无法添加到链接栏。");
        MessageBoxW(g_app.main, we, L"添加到链接栏", MB_OK | MB_ICONWARNING);
        free(we);
        sb_free(&err);
        return;
    }
    sb_free(&err);
    p->profile = np;
    g_app.panel_selected = config_find_profile_by_id(cfg, np.id);
    App_PanelRebuild();
    App_RefreshChrome();
}

void App_MoveLinkSession(int from_pos, int to_pos) {
    Config *cfg = g_app.cfg;
    if (!cfg) return;
    int slots[PLEX_MAX_PROFILES];
    int n = 0;
    for (int i = 0; i < cfg->profile_count; i++) {
        if (link_folder_is_links(cfg->profiles[i].folder)) slots[n++] = i;
    }
    if (from_pos < 0 || from_pos >= n || to_pos < 0 || to_pos >= n || from_pos == to_pos) return;
    Profile saved = cfg->profiles[slots[from_pos]];
    if (from_pos < to_pos) {
        for (int i = from_pos; i < to_pos; i++) cfg->profiles[slots[i]] = cfg->profiles[slots[i + 1]];
    } else {
        for (int i = from_pos; i > to_pos; i--) cfg->profiles[slots[i]] = cfg->profiles[slots[i - 1]];
    }
    cfg->profiles[slots[to_pos]] = saved;
    App_PanelRebuild();
    App_RefreshChrome();
}

/* ---------------- tabs / focus ---------------- */

void App_OnPaneFocused(Pane *p) {
    if (!p || !p->tab) return;
    Tab *tab = p->tab;
    int ti = tab_index_of(tab);
    if (ti < 0) return;
    bool changed = false;
    if (tab->unread_output) {
        tab->unread_output = false;
        changed = true;
    }
    if (g_app.active_tab != ti) {
        g_app.active_tab = ti;
        for (int i = 0; i < g_app.tab_count; i++) {
            Tab *t = g_app.tabs[i];
            if (t && t->view) ShowWindow(t->view, i == ti ? SW_SHOW : SW_HIDE);
        }
        changed = true;
    }
    if (tab->active != p) {
        tab->active = p;
        sync_tab_title(tab);
        changed = true;
    }
    if (changed) {
        App_Layout();
        update_visuals();
        App_UpdateWindowTitle();
    }
    App_RefreshChrome();
}

void App_SetActiveTab(int index) {
    if (index < 0 || index >= g_app.tab_count) return;
    g_app.active_tab = index;
    for (int i = 0; i < g_app.tab_count; i++) {
        Tab *t = g_app.tabs[i];
        if (t && t->view) ShowWindow(t->view, i == index ? SW_SHOW : SW_HIDE);
    }
    App_Layout();
    Tab *tab = g_app.tabs[index];
    if (tab) {
        tab->unread_output = false;
        Pane *p = tab->active ? tab->active : App_FirstPane(tab);
        tab->active = p;
        sync_tab_title(tab);
        update_visuals();
        if (p) {
            if (p->hwnd) SetFocus(p->hwnd);
            App_OnPaneFocused(p);
        }
    }
    App_RefreshChrome();
    App_UpdateWindowTitle();
}

Tab *App_NewEmptyTab(void) {
    if (g_app.tab_count >= PLEX_MAX_TABS) return NULL;
    Tab *tab = xcalloc(1, sizeof *tab);
    tab->id = ++g_app.next_tab_id;
    tab->view = tabview_create(tab);
    if (!tab->view) {
        free(tab);
        return NULL;
    }
    Pane *p = pane_create(tab, tab->view, ++g_app.next_pane_id);
    if (!p) {
        tabview_destroy(tab);
        free(tab);
        return NULL;
    }
    tab->root = node_new_leaf(p);
    tab->active = p;
    wcsncpy(tab->title, L"新会话", 255);
    tab->title[255] = 0;
    int idx = g_app.tab_count;
    g_app.tabs[g_app.tab_count++] = tab;
    g_app.active_tab = idx;
    App_SetActiveTab(idx);
    return tab;
}

Tab *App_NewTabWithProfile(const Profile *profile, bool connect) {
    if (!profile) return NULL;
    Tab *tab = App_NewEmptyTab();
    if (!tab) return NULL;
    if (connect) {
        App_ConnectPane(tab->active, profile);
    } else if (tab->active) {
        tab->active->profile = *profile;
        tab->active->has_profile = true;
        App_SetPaneTitle(tab->active, "");
    }
    return tab;
}

void App_ConnectPane(Pane *p, const Profile *profile) {
    if (!p || !profile) return;
    Profile prof = *profile;
    pane_connect(p, &prof);
    Tab *tab = p->tab;
    int ti = tab_index_of(tab);
    if (ti >= 0 && tab) {
        g_app.active_tab = ti;
        tab->active = p;
    }
    App_SetPaneTitle(p, "");
    update_visuals();
    App_RefreshChrome();
    App_UpdateWindowTitle();
    if (p->hwnd) SetFocus(p->hwnd);
}

/* Duplicate the active terminal in a new tab. share_channel reuses the
   current SSH connection for a new channel; otherwise a fresh connection is
   made. Falls back to a fresh connection when sharing is unavailable. */
void App_DuplicateActiveTab(bool share_channel) {
    Tab *tab = App_ActiveTab();
    Pane *src = tab ? tab->active : NULL;
    if (!src || !src->has_profile) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    Profile prof = src->profile;
    Session *source_session = src->session;
    if (share_channel && source_session && session_can_share(source_session)) {
        Tab *nt = App_NewEmptyTab();
        if (!nt) return;
        if (nt->active && pane_connect_shared(nt->active, &prof, source_session)) {
            App_SetPaneTitle(nt->active, "");
            update_visuals();
            App_RefreshChrome();
            App_UpdateWindowTitle();
            if (nt->active->hwnd) SetFocus(nt->active->hwnd);
            return;
        }
        if (nt->active) App_ConnectPane(nt->active, &prof);
        return;
    }
    App_NewTabWithProfile(&prof, true);
}

static bool pane_is_local_shell(Pane *p) {
    if (!p) return false;
    if (!p->session) return true;
    return p->state == SS_DISCONNECTED || p->state == SS_FAILED;
}

Pane *App_ConnectInActivePaneOrNewTab(const Profile *profile, bool connect) {
    Pane *ap = App_ActivePane();
    if (ap && pane_is_local_shell(ap)) {
        if (connect) App_ConnectPane(ap, profile);
        else {
            ap->profile = *profile;
            ap->has_profile = true;
            App_SetPaneTitle(ap, "");
        }
        return ap;
    }
    Tab *t = App_NewTabWithProfile(profile, connect);
    return t ? t->active : NULL;
}

void App_SplitActive(int dir) {
    Tab *tab = App_ActiveTab();
    if (!tab || !tab->active) return;
    Pane *cur = tab->active;
    SplitNode **link = find_leaf_link(&tab->root, cur);
    if (!link) return;
    if (count_leaves(tab->root) >= 16) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    Pane *np = pane_create(tab, tab->view, ++g_app.next_pane_id);
    if (!np) return;
    SplitNode *old = *link;
    SplitNode *nn = node_new_split(dir, old, node_new_leaf(np), tab->view);
    if (!nn) {
        pane_destroy(np);
        return;
    }
    *link = nn;
    tab->active = np;
    App_Layout();
    update_visuals();
    if (np->hwnd) SetFocus(np->hwnd);
    App_OnPaneFocused(np);
    if (cur->has_profile && cur->session) {
        App_ConnectPane(np, &cur->profile);
    }
    App_UpdateWindowTitle();
}

void App_ClosePane(Pane *p) {
    if (!p || !p->tab) return;
    Tab *tab = p->tab;
    if (tab->root && tab->root->leaf) {
        App_CloseTab(tab, true);
        return;
    }
    bool was_active = tab->active == p;
    if (!remove_leaf_node(&tab->root, p)) return;
    if (was_active) tab->active = NULL;
    pane_destroy(p);
    if (was_active) {
        tab->active = App_FirstPane(tab);
        sync_tab_title(tab);
    }
    App_Layout();
    update_visuals();
    if (tab->active) {
        if (tab->active->hwnd) SetFocus(tab->active->hwnd);
        App_OnPaneFocused(tab->active);
    }
    App_RefreshChrome();
    App_UpdateWindowTitle();
}

void App_CloseTabByIndex(int index, bool confirm) {
    if (index < 0 || index >= g_app.tab_count) return;
    App_CloseTab(g_app.tabs[index], confirm);
}

void App_CloseTab(Tab *tab, bool confirm) {
    int idx = tab_index_of(tab);
    if (idx < 0) return;
    if (confirm && !g_app.closing) {
        if (node_any_busy(tab->root)) {
            wchar_t msg[512];
            _snwprintf(msg, 512, L"标签页 \"%ls\" 中存在会话，确定要关闭吗？", tab->title);
            msg[511] = 0;
            if (MessageBoxW(g_app.main, msg, L"关闭标签页", MB_OKCANCEL | MB_ICONQUESTION) != IDOK) return;
        }
    }
    if (tab->root) node_destroy(tab->root, true);
    tab->root = NULL;
    tab->active = NULL;
    if (tab->view) tabview_destroy(tab);
    free(tab);
    for (int i = idx; i < g_app.tab_count - 1; i++) g_app.tabs[i] = g_app.tabs[i + 1];
    g_app.tab_count--;
    g_app.tabs[g_app.tab_count] = NULL;
    if (g_app.closing) return;
    if (g_app.tab_count == 0) {
        g_app.active_tab = -1;
    } else if (g_app.active_tab == idx) {
        g_app.active_tab = idx < g_app.tab_count ? idx : g_app.tab_count - 1;
    } else if (g_app.active_tab > idx) {
        g_app.active_tab--;
    }
    App_Layout();
    Tab *nt = App_ActiveTab();
    if (nt) {
        if (nt->view) ShowWindow(nt->view, SW_SHOW);
        if (nt->active && nt->active->hwnd) SetFocus(nt->active->hwnd);
        if (nt->active) App_OnPaneFocused(nt->active);
    }
    update_visuals();
    App_RefreshChrome();
    App_UpdateWindowTitle();
}

void App_SetPaneTitle(Pane *p, const char *utf8) {
    if (!p || !p->tab) return;
    wchar_t w[256];
    w[0] = 0;
    if (utf8 && utf8[0]) {
        utf8_to_wide_buf(utf8, w, 256);
    }
    wcscpy(p->remote_title, w);
    p->remote_title[255] = 0;
    Tab *tab = p->tab;
    tab->title_from_remote = w[0] != 0;
    if (tab->active == p) {
        sync_tab_title(tab);
        App_TabbarRefresh();
        App_UpdateWindowTitle();
    }
}

/* ---------------- session commands ---------------- */

void App_ShowSessionDialog(int profile_index) {
    dialogs_show_session(g_app.main, profile_index);
}

void App_ShowQuickConnectDialog(void) {
    dialogs_show_quick(g_app.main);
}

void App_LogDefaultPath(const Profile *prof, const char *session_name, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    char dir[512];
    config_effective_log_dir(g_app.cfg, prof, dir, sizeof dir);
    char tmpl[256];
    if (prof && prof->log_template[0]) str_copy(tmpl, sizeof tmpl, prof->log_template);
    else str_copy(tmpl, sizeof tmpl, PLEX_LOG_DEFAULT_TEMPLATE);
    char exp[300];
    logger_expand_template(tmpl, session_name && session_name[0] ? session_name : "session", exp, sizeof exp);
    char full[1024];
    if (strchr(exp, '\\') || strchr(exp, '/') || strchr(exp, ':')) {
        str_copy(full, sizeof full, exp);
    } else {
        snprintf(full, sizeof full, "%s\\%s", dir, exp);
    }
    utf8_to_wide_buf(full, out, cap);
}

void App_ToggleLog(Pane *p, bool show_errors) {
    if (!p || !p->session) {
        if (show_errors) {
            MessageBoxW(g_app.main, L"当前窗格没有可用的会话。", L"日志记录", MB_OK | MB_ICONINFORMATION);
        }
        return;
    }
    Session *s = p->session;
    if (!session_log_active(s)) {
        const Profile *prof = p->has_profile ? &p->profile : NULL;
        wchar_t defpath[1024];
        App_LogDefaultPath(prof, prof ? prof->name : "", defpath, 1024);
        /* Ensure the default logs directory exists so the dialog can start there. */
        wchar_t dircopy[1024];
        wcsncpy(dircopy, defpath, 1023);
        dircopy[1023] = 0;
        wchar_t *slash = wcsrchr(dircopy, L'\\');
        if (slash) {
            *slash = 0;
            if (dircopy[0]) win_ensure_dir(dircopy);
        }
        wchar_t chosen[1024];
        wcscpy(chosen, defpath);
        if (!dialogs_browse_logfile(g_app.main, chosen, chosen, 1024)) return;
        char *upath = wide_to_utf8(chosen);
        bool now_active = false;
        char path[1024] = "", err[512] = "";
        bool ok = session_log_start_path(s, upath ? upath : "", &now_active, path, sizeof path, err, sizeof err);
        free(upath);
        if (!ok) {
            if (show_errors && err[0]) {
                wchar_t *we = utf8_to_wide(err);
                MessageBoxW(g_app.main, we, L"日志记录", MB_OK | MB_ICONWARNING);
                free(we);
            }
        } else {
            p->logging = now_active;
            if (now_active && path[0]) str_copy(p->log_path, sizeof p->log_path, path);
            if (!now_active) p->log_path[0] = 0;
        }
    } else {
        bool now_active = false;
        char path[1024] = "";
        char err[512] = "";
        bool ok = session_log_toggle(s, false, &now_active, path, sizeof path, err, sizeof err);
        if (!ok) {
            if (show_errors && err[0]) {
                wchar_t *we = utf8_to_wide(err);
                MessageBoxW(g_app.main, we, L"日志记录", MB_OK | MB_ICONWARNING);
                free(we);
            }
        } else {
            p->logging = now_active;
            if (!now_active) p->log_path[0] = 0;
        }
    }
    App_RefreshChrome();
}

void App_OnSessionLog(Pane *p, bool active, const char *path, const char *err) {
    if (!p) return;
    p->logging = active;
    if (active && path) str_copy(p->log_path, sizeof p->log_path, path);
    if (!active) p->log_path[0] = 0;
    if (err && err[0]) {
        wchar_t *we = utf8_to_wide(err);
        wchar_t msg[600];
        _snwprintf(msg, 600, L"无法开始日志记录：%ls", we);
        msg[599] = 0;
        free(we);
        MessageBoxW(g_app.main, msg, L"日志记录", MB_OK | MB_ICONWARNING);
    }
    App_RefreshChrome();
}

void App_DisconnectPane(Pane *p) {
    if (!p || !p->session) return;
    pane_disconnect(p, true);
    update_visuals();
    App_RefreshChrome();
    App_UpdateWindowTitle();
}

void App_ReconnectPane(Pane *p) {
    if (!p || !p->has_profile) return;
    Profile prof = p->profile;
    App_ConnectPane(p, &prof);
}
