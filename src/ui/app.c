#include "ui/app.h"
#include "core/logger.h"
#include "core/util.h"
#include "core/encoding.h"
#include "core/xftp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

App g_app;

/* ---------------- small helpers ---------------- */

static int group_index_of(Group *g) {
    if (!g) return -1;
    for (int i = 0; i < g_app.group_count; i++) {
        if (g_app.groups[i] == g) return i;
    }
    return -1;
}

static int tab_index_in_group(Group *g, Tab *tab) {
    if (!g || !tab) return -1;
    for (int i = 0; i < g->tab_count; i++) {
        if (g->tabs[i] == tab) return i;
    }
    return -1;
}

static GroupNode *group_node_new_leaf(Group *g) {
    GroupNode *n = xcalloc(1, sizeof *n);
    n->leaf = true;
    n->group = g;
    n->ratio = 0.5f;
    return n;
}

static GroupNode *group_node_new_split(int dir, GroupNode *a, GroupNode *b) {
    GroupNode *n = xcalloc(1, sizeof *n);
    n->leaf = false;
    n->dir = dir;
    n->ratio = 0.5f;
    n->a = a;
    n->b = b;
    n->splitter = CreateWindowExW(0, L"PlexSplitter", L"", WS_CHILD | WS_VISIBLE, 0, 0, 6, 6, g_app.main, NULL,
                                  g_app.inst, n);
    return n;
}

static void group_node_free(GroupNode *n) {
    if (!n) return;
    if (!n->leaf) {
        if (n->splitter) DestroyWindow(n->splitter);
        group_node_free(n->a);
        group_node_free(n->b);
    }
    free(n);
}

static GroupNode **group_leaf_link(GroupNode **link, Group *g) {
    GroupNode *n = *link;
    if (!n) return NULL;
    if (n->leaf) return n->group == g ? link : NULL;
    GroupNode **r = group_leaf_link(&n->a, g);
    if (r) return r;
    return group_leaf_link(&n->b, g);
}

static GroupNode *group_leaf_node(Group *g) {
    if (!g) return NULL;
    GroupNode **link = group_leaf_link(&g_app.group_root, g);
    return link ? *link : NULL;
}

static bool group_remove_leaf(GroupNode **link, Group *g) {
    GroupNode *n = *link;
    if (!n || n->leaf) return false;
    if (n->a && n->a->leaf && n->a->group == g) {
        GroupNode *b = n->b;
        if (n->splitter) DestroyWindow(n->splitter);
        free(n->a);
        free(n);
        *link = b;
        return true;
    }
    if (n->b && n->b->leaf && n->b->group == g) {
        GroupNode *a = n->a;
        if (n->splitter) DestroyWindow(n->splitter);
        free(n->b);
        free(n);
        *link = a;
        return true;
    }
    return group_remove_leaf(&n->a, g) || group_remove_leaf(&n->b, g);
}

static Group *group_create_new(void) {
    if (g_app.group_count >= PLEX_MAX_GROUPS) return NULL;
    Group *g = xcalloc(1, sizeof *g);
    if (!g) return NULL;
    g->id = ++g_app.next_group_id;
    g->active_tab = -1;
    g->tabbar = group_tabbar_create(g);
    if (!g->tabbar) {
        free(g);
        return NULL;
    }
    g_app.groups[g_app.group_count++] = g;
    if (g_app.active_group < 0) g_app.active_group = g_app.group_count - 1;
    return g;
}

/* Remove a group from the flat list and free it. When remove_from_tree is true
   its leaf is also removed from the workspace split tree. */
static void group_destroy(Group *g, bool remove_from_tree) {
    if (!g) return;
    if (remove_from_tree && g_app.group_root) {
        if (g_app.group_root->leaf && g_app.group_root->group == g) {
            free(g_app.group_root);
            g_app.group_root = NULL;
        } else {
            group_remove_leaf(&g_app.group_root, g);
        }
    }
    if (g->tabbar) group_tabbar_destroy(g);
    int gi = group_index_of(g);
    if (gi >= 0) {
        for (int i = gi; i < g_app.group_count - 1; i++) g_app.groups[i] = g_app.groups[i + 1];
        g_app.group_count--;
        g_app.groups[g_app.group_count] = NULL;
        if (g_app.active_group == gi) {
            g_app.active_group = gi < g_app.group_count ? gi : g_app.group_count - 1;
        } else if (g_app.active_group > gi) {
            g_app.active_group--;
        }
    }
    free(g);
}

static void group_detach_tab(Group *g, Tab *tab) {
    int ti = tab_index_in_group(g, tab);
    if (ti < 0) return;
    for (int i = ti; i < g->tab_count - 1; i++) g->tabs[i] = g->tabs[i + 1];
    g->tab_count--;
    g->tabs[g->tab_count] = NULL;
    if (g->active_tab == ti) g->active_tab = g->tab_count > 0 ? (ti < g->tab_count ? ti : g->tab_count - 1) : -1;
    else if (g->active_tab > ti) g->active_tab--;
    tab->group = NULL;
}

static void group_attach_tab(Group *g, Tab *tab, int index) {
    if (!g || !tab) return;
    if (index < 0 || index > g->tab_count) index = g->tab_count;
    for (int i = g->tab_count; i > index; i--) g->tabs[i] = g->tabs[i - 1];
    g->tabs[index] = tab;
    g->tab_count++;
    tab->group = g;
    if (g->active_tab < 0) g->active_tab = index;
    else if (g->active_tab >= index) g->active_tab++;
}

static SplitNode *node_new_leaf(Pane *p) {
    SplitNode *n = xcalloc(1, sizeof *n);
    n->leaf = true;
    n->pane = p;
    n->ratio = 0.5f;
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
    for (int gi = 0; gi < g_app.group_count; gi++) {
        Group *g = g_app.groups[gi];
        if (!g) continue;
        for (int ti = 0; ti < g->tab_count; ti++) {
            Tab *tab = g->tabs[ti];
            if (!tab) continue;
            node_visual(tab->root, gi == g_app.active_group && ti == g->active_tab, tab->active);
        }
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

Group *App_ActiveGroup(void) {
    if (g_app.group_count <= 0) return NULL;
    if (g_app.active_group < 0 || g_app.active_group >= g_app.group_count) return g_app.groups[0];
    return g_app.groups[g_app.active_group];
}

Tab *App_ActiveTab(void) {
    Group *g = App_ActiveGroup();
    if (!g || g->active_tab < 0 || g->active_tab >= g->tab_count) return NULL;
    return g->tabs[g->active_tab];
}

Pane *App_ActivePane(void) {
    Tab *tab = App_ActiveTab();
    return tab ? tab->active : NULL;
}

int App_ActiveTabCount(void) {
    Group *g = App_ActiveGroup();
    return g ? g->tab_count : 0;
}

int App_TotalTabCount(void) {
    int n = 0;
    for (int gi = 0; gi < g_app.group_count; gi++) {
        if (g_app.groups[gi]) n += g_app.groups[gi]->tab_count;
    }
    return n;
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

void App_ForEachPaneAll(void (*fn)(Pane *, void *), void *ctx) {
    if (!fn) return;
    for (int gi = 0; gi < g_app.group_count; gi++) {
        Group *g = g_app.groups[gi];
        if (!g) continue;
        for (int ti = 0; ti < g->tab_count; ti++) App_ForEachPane(g->tabs[ti], fn, ctx);
    }
}

bool App_AnySessionConnected(void) {
    for (int gi = 0; gi < g_app.group_count; gi++) {
        Group *g = g_app.groups[gi];
        if (!g) continue;
        for (int ti = 0; ti < g->tab_count; ti++) {
            if (g->tabs[ti] && node_any_connected(g->tabs[ti]->root)) return true;
        }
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
    for (int gi = 0; gi < g_app.group_count; gi++) {
        Group *g = g_app.groups[gi];
        if (g && g->tabbar) InvalidateRect(g->tabbar, NULL, FALSE);
    }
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
    int fs = (p && p->has_profile) ? p->profile.font_size : (g_app.cfg ? g_app.cfg->font_size : PLEX_FONT_SIZE_DEFAULT);
    if (fs < PLEX_FONT_SIZE_MIN) fs = PLEX_FONT_SIZE_MIN;
    if (fs > PLEX_FONT_SIZE_MAX) fs = PLEX_FONT_SIZE_MAX;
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
    App_ForEachPaneAll(pane_apply_metrics, &dpi);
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
    int cur = (ap && ap->has_profile) ? pane_font_size(ap) : g_app.cfg->font_size;
    App_SetFontSize(delta == 0 ? 9 : cur + delta);
}

void App_SetFontSize(int size) {
    if (!g_app.cfg) return;
    if (size < PLEX_FONT_SIZE_MIN) size = PLEX_FONT_SIZE_MIN;
    if (size > PLEX_FONT_SIZE_MAX) size = PLEX_FONT_SIZE_MAX;
    Pane *ap = App_ActivePane();
    if (ap && ap->has_profile) {
        if (size == pane_font_size(ap) && ap->profile.font_size == size) return;
        int idx = config_find_profile_by_id(g_app.cfg, ap->profile.id);
        if (idx >= 0) {
            Profile np = g_app.cfg->profiles[idx];
            np.font_size = size;
            StrBuf err;
            sb_init(&err);
            profile_update(g_app.cfg, idx, &np, &err);
            sb_free(&err);
        }
        ZoomCtx z = { ap->profile.id, size };
        App_ForEachPaneAll(pane_zoom_apply, &z);
        App_RefreshChrome();
        return;
    }
    if (size == g_app.cfg->font_size) return;
    g_app.cfg->font_size = size;
    ZoomCtx z = { NULL, size };
    App_ForEachPaneAll(pane_zoom_apply, &z);
    App_RefreshChrome();
    config_save(g_app.cfg);
}

int App_ActiveFontSize(void) {
    Pane *ap = App_ActivePane();
    if (ap) return pane_font_size(ap);
    int fs = g_app.cfg ? g_app.cfg->font_size : PLEX_FONT_SIZE_DEFAULT;
    if (fs < PLEX_FONT_SIZE_MIN) fs = PLEX_FONT_SIZE_MIN;
    if (fs > PLEX_FONT_SIZE_MAX) fs = PLEX_FONT_SIZE_MAX;
    return fs;
}

const char *App_ActiveFontFamily(void) {
    Pane *ap = App_ActivePane();
    if (ap) return pane_font_family(ap);
    if (g_app.cfg && g_app.cfg->font_family[0]) return g_app.cfg->font_family;
    return "Consolas";
}

typedef struct {
    const char *id; /* profile id; NULL = panes without a profile */
    const char *family;
} FamilyCtx;

static void pane_font_family_apply(Pane *p, void *ctx) {
    FamilyCtx *c = (FamilyCtx *)ctx;
    if (c->id) {
        if (!p->has_profile || strcmp(p->profile.id, c->id) != 0) return;
        str_copy(p->profile.font_family, sizeof p->profile.font_family, c->family);
    } else {
        if (p->has_profile) return;
    }
    App_ApplyPaneAppearance(p);
}

void App_SetFontFamily(const char *family) {
    if (!g_app.cfg) return;
    char fam[64];
    str_copy(fam, sizeof fam, family && family[0] ? family : "Consolas");
    Pane *ap = App_ActivePane();
    if (ap && ap->has_profile) {
        if (str_ieq(ap->profile.font_family, fam)) return;
        int idx = config_find_profile_by_id(g_app.cfg, ap->profile.id);
        if (idx >= 0) {
            Profile np = g_app.cfg->profiles[idx];
            str_copy(np.font_family, sizeof np.font_family, fam);
            StrBuf err;
            sb_init(&err);
            profile_update(g_app.cfg, idx, &np, &err);
            sb_free(&err);
        }
        FamilyCtx c = {ap->profile.id, fam};
        App_ForEachPaneAll(pane_font_family_apply, &c);
        App_RefreshChrome();
        return;
    }
    if (str_ieq(g_app.cfg->font_family, fam)) return;
    str_copy(g_app.cfg->font_family, sizeof g_app.cfg->font_family, fam);
    FamilyCtx c = {NULL, fam};
    App_ForEachPaneAll(pane_font_family_apply, &c);
    App_RefreshChrome();
    config_save(g_app.cfg);
}

const char *App_ActiveEncoding(void) {
    Pane *ap = App_ActivePane();
    if (ap && ap->has_profile && ap->profile.encoding[0]) return ap->profile.encoding;
    return "UTF-8";
}

typedef struct {
    const char *id; /* profile id; NULL = panes without a profile */
    const char *scheme;
} SchemeCtx;

static void pane_scheme_apply(Pane *p, void *ctx) {
    SchemeCtx *c = (SchemeCtx *)ctx;
    if (c->id) {
        if (!p->has_profile || strcmp(p->profile.id, c->id) != 0) return;
        str_copy(p->profile.color_scheme, sizeof p->profile.color_scheme, c->scheme);
    } else if (p->has_profile && p->profile.color_scheme[0]) {
        return; /* sessions with an explicit scheme keep it */
    }
    App_ApplyPaneAppearance(p);
}

void App_SetColorScheme(const char *id) {
    if (!g_app.cfg || !id || plex_theme_find(id) < 0) return;
    Pane *ap = App_ActivePane();
    if (ap && ap->has_profile) {
        const PlexTheme *cur = pane_theme(ap);
        if (cur && strcmp(cur->id, id) == 0) return;
        int idx = config_find_profile_by_id(g_app.cfg, ap->profile.id);
        if (idx >= 0) {
            Profile np = g_app.cfg->profiles[idx];
            str_copy(np.color_scheme, sizeof np.color_scheme, id);
            StrBuf err;
            sb_init(&err);
            profile_update(g_app.cfg, idx, &np, &err);
            sb_free(&err);
        }
        SchemeCtx c = {ap->profile.id, id};
        App_ForEachPaneAll(pane_scheme_apply, &c);
        App_RefreshChrome();
        return;
    }
    if (str_ieq(g_app.cfg->color_scheme, id)) return;
    str_copy(g_app.cfg->color_scheme, sizeof g_app.cfg->color_scheme, id);
    SchemeCtx c = {NULL, id};
    App_ForEachPaneAll(pane_scheme_apply, &c);
    App_RefreshChrome();
    config_save(g_app.cfg);
}

typedef struct {
    const char *id; /* profile id */
    const char *encoding;
} EncodingCtx;

static void pane_encoding_apply(Pane *p, void *ctx) {
    EncodingCtx *c = (EncodingCtx *)ctx;
    if (!p->has_profile || strcmp(p->profile.id, c->id) != 0) return;
    str_copy(p->profile.encoding, sizeof p->profile.encoding, c->encoding);
    if (p->session) session_set_encoding(p->session, c->encoding);
}

void App_SetEncoding(const char *id) {
    if (!g_app.cfg || !id) return;
    int ei = plex_encoding_find(id);
    if (ei < 0) return;
    Pane *ap = App_ActivePane();
    if (!ap || !ap->has_profile) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    const char *cur = ap->profile.encoding[0] ? ap->profile.encoding : "UTF-8";
    if (plex_encoding_find(cur) == ei) {
        if (ap->session) session_set_encoding(ap->session, plex_encoding_id(ei));
        return;
    }
    const char *canon = plex_encoding_id(ei);
    int idx = config_find_profile_by_id(g_app.cfg, ap->profile.id);
    if (idx >= 0) {
        Profile np = g_app.cfg->profiles[idx];
        str_copy(np.encoding, sizeof np.encoding, canon);
        StrBuf err;
        sb_init(&err);
        profile_update(g_app.cfg, idx, &np, &err);
        sb_free(&err);
    }
    EncodingCtx c = {ap->profile.id, canon};
    App_ForEachPaneAll(pane_encoding_apply, &c);
    App_RefreshChrome();
}

static void pane_profile_updated(Pane *p, void *ctx) {
    const Profile *np = (const Profile *)ctx;
    if (!p->has_profile || strcmp(p->profile.id, np->id) != 0) return;
    p->profile = *np;
    if (p->session) session_set_encoding(p->session, np->encoding);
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
    App_ForEachPaneAll(pane_profile_preview, (void *)np);
}

void App_OnProfileUpdated(const Profile *np) {
    if (!np) return;
    App_ForEachPaneAll(pane_profile_updated, (void *)np);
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
    config_sync_link_order(cfg);
    config_save(cfg);
    App_PanelRebuild();
    App_RefreshChrome();
}

/* ---------------- tabs / focus ---------------- */

void App_OnPaneFocused(Pane *p) {
    if (!p || !p->tab) return;
    Tab *tab = p->tab;
    Group *g = tab->group;
    int gi = group_index_of(g);
    int ti = tab_index_in_group(g, tab);
    if (gi < 0 || ti < 0) return;
    bool changed = false;
    if (tab->unread_output) {
        tab->unread_output = false;
        changed = true;
    }
    if (g_app.active_group != gi) {
        g_app.active_group = gi;
        changed = true;
    }
    if (g->active_tab != ti) {
        g->active_tab = ti;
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

void App_SetActiveTabInGroup(Group *g, int index) {
    int gi = group_index_of(g);
    if (gi < 0 || index < 0 || index >= g->tab_count) return;
    g_app.active_group = gi;
    g->active_tab = index;
    Tab *tab = g->tabs[index];
    if (!tab) return;
    tab->unread_output = false;
    Pane *p = tab->active ? tab->active : App_FirstPane(tab);
    tab->active = p;
    sync_tab_title(tab);
    App_Layout();
    update_visuals();
    App_RefreshChrome();
    App_UpdateWindowTitle();
    if (p) {
        if (p->hwnd) SetFocus(p->hwnd);
        App_OnPaneFocused(p);
    }
}

void App_SetActiveTab(int index) {
    App_SetActiveTabInGroup(App_ActiveGroup(), index);
}

void App_ActivatePane(Pane *p) {
    if (!p || !p->tab || !p->tab->group) return;
    Group *g = p->tab->group;
    int gi = group_index_of(g);
    int ti = tab_index_in_group(g, p->tab);
    if (gi < 0 || ti < 0) return;
    if (g_app.main && IsWindow(g_app.main)) {
        if (IsIconic(g_app.main)) ShowWindow(g_app.main, SW_RESTORE);
        else ShowWindow(g_app.main, SW_SHOW);
        SetForegroundWindow(g_app.main);
    }
    p->tab->active = p;
    App_SetActiveTabInGroup(g, ti);
}

static Tab *tab_create_in_group_at(Group *g, int insert_index) {
    if (!g || g->tab_count >= PLEX_MAX_TABS) return NULL;
    Tab *tab = xcalloc(1, sizeof *tab);
    if (!tab) return NULL;
    tab->id = ++g_app.next_tab_id;
    tab->group = g;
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
    int idx = insert_index;
    if (idx < 0 || idx > g->tab_count) idx = g->tab_count;
    for (int i = g->tab_count; i > idx; i--) g->tabs[i] = g->tabs[i - 1];
    g->tabs[idx] = tab;
    g->tab_count++;
    g->active_tab = idx;
    return tab;
}

static Tab *tab_create_in_group(Group *g) {
    return g ? tab_create_in_group_at(g, g->tab_count) : NULL;
}

static Tab *new_empty_tab_in_group_at(Group *g, int insert_index) {
    if (!g) return NULL;
    Tab *tab = tab_create_in_group_at(g, insert_index);
    if (!tab) return NULL;
    int ti = tab_index_in_group(g, tab);
    App_SetActiveTabInGroup(g, ti);
    return tab;
}

Tab *App_NewEmptyTabInGroup(Group *g) {
    if (!g) return NULL;
    return new_empty_tab_in_group_at(g, g->tab_count);
}

Tab *App_NewEmptyTab(void) {
    Group *g = App_ActiveGroup();
    if (!g) {
        g = group_create_new();
        if (!g) return NULL;
        if (!g_app.group_root) g_app.group_root = group_node_new_leaf(g);
        g_app.active_group = group_index_of(g);
    } else if (!g_app.group_root) {
        g_app.group_root = group_node_new_leaf(g);
    }
    return App_NewEmptyTabInGroup(g);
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
    if (tab && tab->group) {
        Group *g = tab->group;
        int gi = group_index_of(g);
        int ti = tab_index_in_group(g, tab);
        if (gi >= 0 && ti >= 0) {
            g_app.active_group = gi;
            g->active_tab = ti;
            tab->active = p;
        }
    }
    App_SetPaneTitle(p, "");
    App_Layout();
    update_visuals();
    App_RefreshChrome();
    App_UpdateWindowTitle();
    if (p->hwnd) SetFocus(p->hwnd);
}

/* Duplicate the active terminal in a new tab placed immediately to the right
   of the source tab. share_channel reuses the current SSH connection for a new
   channel; otherwise a fresh connection is made. Falls back to a fresh
   connection when sharing is unavailable. */
void App_DuplicateActiveTab(bool share_channel) {
    Tab *tab = App_ActiveTab();
    Group *g = tab ? tab->group : NULL;
    Pane *src = tab ? tab->active : NULL;
    if (!g || !src || !src->has_profile) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    int insert = tab_index_in_group(g, tab) + 1;
    Profile prof = src->profile;
    Session *source_session = src->session;
    if (share_channel && source_session && session_can_share(source_session)) {
        Tab *nt = new_empty_tab_in_group_at(g, insert);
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
    Tab *nt = new_empty_tab_in_group_at(g, insert);
    if (!nt) return;
    if (nt->active) App_ConnectPane(nt->active, &prof);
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
    Group *curg = App_ActiveGroup();
    Pane *cur = App_ActivePane();
    if (!curg || !cur || !g_app.group_root) return;
    if (g_app.group_count >= PLEX_MAX_GROUPS) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    GroupNode **link = group_leaf_link(&g_app.group_root, curg);
    if (!link) return;
    Group *ng = group_create_new();
    if (!ng) return;
    Tab *nt = tab_create_in_group(ng);
    if (!nt) {
        group_destroy(ng, false);
        return;
    }
    ng->active_tab = 0;
    GroupNode *old = *link;
    GroupNode *nl = group_node_new_leaf(ng);
    GroupNode *nn = group_node_new_split(dir, old, nl);
    if (!nn) {
        group_destroy(ng, false);
        return;
    }
    *link = nn;
    App_SetActiveTabInGroup(ng, 0);
    if (cur->has_profile && cur->session) {
        App_ConnectPane(nt->active, &cur->profile);
    }
    App_UpdateWindowTitle();
}

void App_ClosePane(Pane *p) {
    if (!p || !p->tab) return;
    App_CloseTab(p->tab, true);
}

void App_CloseTabByIndex(int index, bool confirm) {
    Group *g = App_ActiveGroup();
    if (!g || index < 0 || index >= g->tab_count) return;
    App_CloseTab(g->tabs[index], confirm);
}

void App_CloseTab(Tab *tab, bool confirm) {
    if (!tab) return;
    Group *g = tab->group;
    int gi = group_index_of(g);
    int ti = tab_index_in_group(g, tab);
    if (gi < 0 || ti < 0) return;
    if (confirm && !g_app.closing) {
        if (node_any_busy(tab->root)) {
            wchar_t msg[512];
            _snwprintf(msg, 512, L"标签页 \"%ls\" 中存在会话，确定要关闭吗？", tab->title);
            msg[511] = 0;
            if (MessageBoxW(g_app.main, msg, L"关闭标签页", MB_OKCANCEL | MB_ICONQUESTION) != IDOK) return;
        }
    }
    bool closing = g_app.closing;
    bool was_active_group = (gi == g_app.active_group);
    Group *old_active = App_ActiveGroup();
    group_detach_tab(g, tab);
    if (tab->root) node_destroy(tab->root, true);
    tab->root = NULL;
    tab->active = NULL;
    if (tab->view) tabview_destroy(tab);
    free(tab);
    if (closing) {
        if (g->tab_count == 0) group_destroy(g, g_app.group_root != NULL);
        return;
    }
    if (g->tab_count == 0 && g_app.group_count > 1) {
        group_remove_leaf(&g_app.group_root, g);
        group_destroy(g, false);
    }
    if (g_app.group_count > 0) {
        if (g_app.active_group < 0) g_app.active_group = 0;
        if (g_app.active_group >= g_app.group_count) g_app.active_group = g_app.group_count - 1;
    } else {
        g_app.active_group = -1;
    }
    App_Layout();
    update_visuals();
    Group *ag = App_ActiveGroup();
    if (ag && (was_active_group || ag != old_active)) {
        int ati = ag->active_tab;
        if (ati >= 0 && ati < ag->tab_count) {
            Tab *nt = ag->tabs[ati];
            if (nt->active) {
                if (nt->active->hwnd) SetFocus(nt->active->hwnd);
                App_OnPaneFocused(nt->active);
            }
        }
    }
    App_RefreshChrome();
    App_UpdateWindowTitle();
}

void App_LocalExit(Pane *p) {
    if (!p || !p->tab) return;
    if (App_TotalTabCount() > 1) {
        App_CloseTab(p->tab, true);
    } else {
        PostMessageW(g_app.main, WM_CLOSE, 0, 0);
    }
}

static int tabbar_insert_index(Group *g, int client_x) {
    if (!g) return 0;
    for (int i = 0; i < g->tab_count; i++) {
        const RECT *r = &g->geom.rc[i];
        if (IsRectEmpty(r)) continue;
        if (client_x < (r->left + r->right) / 2) return i;
    }
    return g->tab_count;
}

bool App_TabDropTarget(POINT screen_pt, TabDropTarget *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    out->edge = -1;
    out->index = -1;
    if (!g_app.group_root || !g_app.main) return false;
    RECT wr = g_app.group_root->rect;
    if (wr.right <= wr.left || wr.bottom <= wr.top) return false;
    POINT cp = screen_pt;
    ScreenToClient(g_app.main, &cp);
    /* Clamp to the workspace so the preview stays visible wherever the cursor goes. */
    POINT ep = cp;
    if (ep.x < wr.left) ep.x = wr.left;
    if (ep.x >= wr.right) ep.x = wr.right - 1;
    if (ep.y < wr.top) ep.y = wr.top;
    if (ep.y >= wr.bottom) ep.y = wr.bottom - 1;
    Group *g = NULL;
    for (int i = 0; i < g_app.group_count; i++) {
        Group *gi = g_app.groups[i];
        if (gi && PtInRect(&gi->rect, ep)) {
            g = gi;
            break;
        }
    }
    if (!g) return false;
    int dpi = g_app.dpi > 0 ? g_app.dpi : 96;
    bool on_tabbar = false;
    if (g->tabbar) {
        RECT tbrc;
        if (GetWindowRect(g->tabbar, &tbrc) && PtInRect(&tbrc, screen_pt)) on_tabbar = true;
    }
    if (on_tabbar) {
        POINT tp = screen_pt;
        ScreenToClient(g->tabbar, &tp);
        out->group = g;
        out->edge = -1;
        out->index = tabbar_insert_index(g, tp.x);
        RECT pr = g->rect;
        pr.top += chrome_tabbar_height();
        if (pr.bottom <= pr.top) pr = g->rect;
        out->preview = pr;
        return true;
    }
    int tb = chrome_tabbar_height();
    RECT term = g->rect;
    term.top += tb;
    if (term.bottom <= term.top) term = g->rect;
    int cx = (term.left + term.right) / 2;
    int cy = (term.top + term.bottom) / 2;
    int hw = (term.right - term.left) / 2;
    int hh = (term.bottom - term.top) / 2;
    int nx = hw > 0 ? (ep.x - cx) * 1000 / hw : 0;
    int ny = hh > 0 ? (ep.y - cy) * 1000 / hh : 0;
    int ax = nx < 0 ? -nx : nx;
    int ay = ny < 0 ? -ny : ny;
    int edge;
    if (ax >= ay) edge = nx < 0 ? 0 : 1;
    else edge = ny < 0 ? 2 : 3;
    int gap = MulDiv(6, dpi, 96);
    RECT pr = g->rect;
    int half_w = (pr.right - pr.left - gap) / 2;
    int half_h = (pr.bottom - pr.top - gap) / 2;
    if (half_w < 1) half_w = 1;
    if (half_h < 1) half_h = 1;
    RECT pv = pr;
    if (edge == 0) pv.right = pr.left + half_w;
    else if (edge == 1) pv.left = pr.right - half_w;
    else if (edge == 2) pv.bottom = pr.top + half_h;
    else pv.top = pr.bottom - half_h;
    out->group = g;
    out->edge = edge;
    out->preview = pv;
    return true;
}

static void drop_tab_to_edge(Tab *tab, Group *target, int edge) {
    Group *src = tab ? tab->group : NULL;
    if (!src || !target) return;
    if (src == target && src->tab_count <= 1) return;
    bool src_will_close = src != target && src->tab_count == 1;
    if (g_app.group_count >= PLEX_MAX_GROUPS && !src_will_close) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    group_detach_tab(src, tab);
    if (src->tab_count == 0 && g_app.group_count > 1) {
        group_remove_leaf(&g_app.group_root, src);
        group_destroy(src, false);
    }
    GroupNode **link = group_leaf_link(&g_app.group_root, target);
    if (!link) {
        group_attach_tab(target, tab, target->tab_count);
        return;
    }
    Group *ng = group_create_new();
    if (!ng) {
        group_attach_tab(target, tab, target->tab_count);
        return;
    }
    group_attach_tab(ng, tab, 0);
    ng->active_tab = 0;
    GroupNode *old = *link;
    GroupNode *nl = group_node_new_leaf(ng);
    GroupNode *nn = NULL;
    if (edge == 0) nn = group_node_new_split(0, nl, old);
    else if (edge == 1) nn = group_node_new_split(0, old, nl);
    else if (edge == 2) nn = group_node_new_split(1, nl, old);
    else nn = group_node_new_split(1, old, nl);
    if (!nn) {
        group_detach_tab(ng, tab);
        group_destroy(ng, false);
        group_attach_tab(target, tab, target->tab_count);
        return;
    }
    *link = nn;
    int ngi = group_index_of(ng);
    if (ngi >= 0) g_app.active_group = ngi;
    App_SetActiveTabInGroup(ng, 0);
    App_UpdateWindowTitle();
}

void App_DropTabAt(Tab *tab, POINT screen_pt) {
    if (!tab || !tab->group || !g_app.group_root) return;
    TabDropTarget t;
    if (!App_TabDropTarget(screen_pt, &t)) return;
    if (t.edge >= 0) {
        drop_tab_to_edge(tab, t.group, t.edge);
        return;
    }
    Group *src = tab->group;
    Group *target = t.group;
    if (!target) return;
    int insert = t.index >= 0 ? t.index : target->tab_count;
    if (target == src) {
        int old_index = tab_index_in_group(src, tab);
        if (old_index < 0) return;
        if (insert > old_index) insert--;
        if (insert < 0) insert = 0;
        if (insert > src->tab_count - 1) insert = src->tab_count - 1;
        if (insert == old_index) return;
        group_detach_tab(src, tab);
        group_attach_tab(src, tab, insert);
        App_SetActiveTabInGroup(src, insert);
        return;
    }
    group_detach_tab(src, tab);
    if (src->tab_count == 0 && g_app.group_count > 1) {
        group_remove_leaf(&g_app.group_root, src);
        group_destroy(src, false);
    }
    group_attach_tab(target, tab, insert);
    int tti = tab_index_in_group(target, tab);
    if (tti >= 0) App_SetActiveTabInGroup(target, tti);
    App_UpdateWindowTitle();
}

void App_CloseAllTabsForExit(void) {
    for (int gi = 0; gi < g_app.group_count; gi++) {
        Group *g = g_app.groups[gi];
        if (!g) continue;
        while (g->tab_count > 0) {
            Tab *tab = g->tabs[g->tab_count - 1];
            g->tab_count--;
            g->tabs[g->tab_count] = NULL;
            if (tab->root) node_destroy(tab->root, true);
            tab->root = NULL;
            tab->active = NULL;
            tab->group = NULL;
            if (tab->view) tabview_destroy(tab);
            free(tab);
        }
        if (g->tabbar) group_tabbar_destroy(g);
        free(g);
        g_app.groups[gi] = NULL;
    }
    g_app.group_count = 0;
    g_app.active_group = -1;
    group_node_free(g_app.group_root);
    g_app.group_root = NULL;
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

bool App_OpenInXftp(Pane *p, wchar_t *cleanup_dir, size_t cleanup_cap) {
    if (cleanup_dir && cleanup_cap) cleanup_dir[0] = 0;
    if (!p || !p->has_profile || p->profile.protocol != PLEX_PROTO_SSH || !p->profile.host[0]) {
        MessageBoxW(g_app.main, L"当前会话不是可用的 SSH 会话，无法用 Xftp 打开。", L"用 Xftp 打开",
                    MB_OK | MB_ICONINFORMATION);
        return false;
    }
    char pw[512] = "";
    /* Only forward a saved password for password-authenticated sessions; for
       public-key / keyboard-interactive sessions let Xftp prompt on its own. */
    if (p->profile.auth_method == PLEX_AUTH_PASSWORD && p->profile.remember_password) {
        if (!profile_get_password(&p->profile, pw, sizeof pw)) pw[0] = 0;
    }
    char err[512] = "";
    bool ok = xftp_open_session(&p->profile, pw, cleanup_dir, cleanup_cap, err, sizeof err);
    SecureZeroMemory(pw, sizeof pw);
    if (!ok) {
        wchar_t *we = utf8_to_wide(err[0] ? err : "无法用 Xftp 打开会话。");
        MessageBoxW(g_app.main, we ? we : L"无法用 Xftp 打开会话。", L"用 Xftp 打开", MB_OK | MB_ICONWARNING);
        free(we);
        return false;
    }
    return true;
}
