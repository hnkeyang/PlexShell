#ifndef PLEX_APP_H
#define PLEX_APP_H

#include "core/config.h"
#include "core/style.h"
#include "ssh/session.h"
#include "ui/resource.h"
#include <shellapi.h>

#define PLEX_MAX_TABS 32
#define PLEX_MAX_GROUPS 16
#define PLEX_MAX_TREE_NODES 32

/* Posted to the main window to close a pane's tab after the pane's own message
   handler has returned (destroying the pane synchronously from WM_KEYDOWN/WM_CHAR
   leaves the pane window proc touching freed memory). */
#define PLEX_WM_LOCAL_EXIT (WM_APP + 12)
#define PLEX_WM_LOCAL_PING (WM_APP + 13)

typedef struct Renderer Renderer;
typedef struct Pane Pane;
typedef struct Tab Tab;
typedef struct SplitNode SplitNode;
typedef struct Group Group;
typedef struct GroupNode GroupNode;
typedef struct App App;

typedef struct {
    int line0, col0; /* unified absolute start (inclusive) */
    int line1, col1; /* unified absolute end (inclusive) */
} FindHit;

struct Pane {
    Tab *tab;
    HWND hwnd;
    Session *session;
    Profile profile;
    bool has_profile;
    int pane_id;

    PlexFrame frame;
    int cols;
    int rows;
    float cell_w;
    float cell_h;
    int margin_x;
    int margin_y;
    int sb_width;
    int scroll_offset;
    unsigned long long sb_base; /* scrollback global base = term_scroll_seq - frame.sb_count */

    /* Selection in unified absolute coordinates, normalized (line0 <= line1). */
    bool sel_active;
    int sel_line0, sel_col0;
    int sel_line1, sel_col1;
    bool sel_anchor_set;
    int anchor_line, anchor_col;
    bool dragging;
    bool drag_moved;
    bool sb_dragging;
    int sb_drag_dy;

    int state;
    char state_text[1024];
    bool logging;
    char log_path[1024];
    wchar_t remote_title[256];
    bool zmodem_active;
    wchar_t zmodem_status[160];
    /* One-shot command-completion reminder (OSC 133 passive). */
    bool cmd_notify_armed;
    bool cmd_running;
    HWND zmodem_dlg;
    bool zmodem_dlg_receiving;
    bool zmodem_dlg_finished;
    bool zmodem_dlg_success;
    wchar_t zmodem_dlg_status[256];
    wchar_t zmodem_dlg_name[260];
    wchar_t zmodem_dlg_dir[1024];
    uint64_t zmodem_dlg_done;
    uint64_t zmodem_dlg_total;
    uint64_t zmodem_dlg_speed;

    /* Local shell (shown before connecting and after disconnect/failure). */
    Term *local_term;
    char local_line[1024];
    int local_len;
    int local_pos;
    char local_hist[32][512];
    int local_hist_count;
    int local_hist_pos;
    char local_hist_saved[512];
    bool local_need_greet;
    bool local_exit_pending;
    bool local_ping_running;
    unsigned local_ping_gen;
    HANDLE local_ping_thread;
    HANDLE local_ping_cancel;

    /* Password retry prompt shown in the local shell after a failed password auth. */
    bool pw_retry;
    char pw_retry_buf[512];
    int pw_retry_len;
    bool pw_override_pending;
    char pw_override[512];

    /* Terminal search state: query, flags and all hits for the current term. */
    FindHit *find_hits;
    int find_hit_count;
    int find_hit_cap;
    int find_hit_cur; /* index of current hit, -1 = none */
    char find_query[256];
    int find_flags;
    bool find_backward; /* last search direction (true = upward) */

    Renderer *renderer;
    int dpi;
    bool is_active;

    bool mouse_report_down;
    bool mouse_report_right;
    int mouse_last_row, mouse_last_col;
    bool swallow_char;
    wchar_t high_surrogate;
    int click_count;
    wchar_t comp[256];
    bool composing;
    uint64_t last_click_ms;
    int last_click_line, last_click_col;
    HFONT fallback_font; /* unused placeholder to keep struct ABI simple */
};

struct SplitNode {
    bool leaf;
    int dir; /* 0 = left/right (vertical divider), 1 = top/bottom (horizontal divider) */
    float ratio;
    SplitNode *a;
    SplitNode *b;
    Pane *pane;
    HWND splitter;
    RECT rect;
};

typedef struct {
    RECT rc[PLEX_MAX_TABS];
    RECT close_rc[PLEX_MAX_TABS];
    RECT plus_rc;
    RECT left_rc, right_rc;
    bool has_overflow;
    int scroll;
    int visible_count;
    int vis_index[PLEX_MAX_TABS];
} TabBarGeom;

struct Tab {
    int id;
    Group *group;
    HWND view;
    SplitNode *root;
    Pane *active;
    wchar_t title[256];
    bool title_from_remote;
    bool unread_output;
};

/* A group is a tiled region of the workspace with its own tab bar. It holds
   one or more terminal tabs (each tab hosts a single Pane). */
struct Group {
    int id;
    HWND tabbar;
    Tab *tabs[PLEX_MAX_TABS];
    int tab_count;
    int active_tab;
    int tab_scroll;
    int tab_hover;
    int tab_hover_close;
    bool tab_hover_plus;
    bool tab_hover_left;
    bool tab_hover_right;
    bool tab_tracking;
    HWND tab_tip;
    bool tab_tip_added[PLEX_MAX_TABS];
    RECT tab_tip_rc[PLEX_MAX_TABS];
    TabBarGeom geom;
    RECT rect; /* region assigned by layout (main client coordinates) */
};

/* Groups are arranged in a binary split tree (dir 0 = left/right, 1 = top/bottom). */
struct GroupNode {
    bool leaf;
    int dir;
    float ratio;
    GroupNode *a;
    GroupNode *b;
    Group *group;
    HWND splitter;
    RECT rect;
};

typedef struct {
    bool header;
    int profile;
    char folder[128];
} PanelRow;

struct App {
    HINSTANCE inst;
    HWND main;
    HWND toolbar;
    HWND linkbar;
    HWND panel;
    HWND filepanel;
    HWND status;
    HWND quickbar;

    Config *cfg;
    Group *groups[PLEX_MAX_GROUPS];
    int group_count;
    int active_group;
    GroupNode *group_root;
    int next_group_id;
    int next_tab_id;
    int next_pane_id;

    bool show_panel;
    bool show_filepanel;
    bool show_toolbar;
    bool show_tabbar;
    bool show_statusbar;
    bool show_quickcmd;
    bool closing;

    HMENU menu;
    HMENU menu_view;
    HMENU menu_tools;
    HFONT font;
    HFONT font_bold;
    HFONT font_icon;
    HICON icon;
    int dpi;

    /* session manager panel state */
    int panel_selected;
    int panel_scroll;
    PanelRow panel_rows[PLEX_MAX_PROFILES * 2];
    int panel_row_count;
    bool panel_has_focus;
};

extern App g_app;

/* app.c */
Pane *App_ActivePane(void);
Tab *App_ActiveTab(void);
Group *App_ActiveGroup(void);
int App_ActiveTabCount(void);
int App_TotalTabCount(void);
void App_Layout(void);
void App_RefreshChrome(void);
void App_OnPaneFocused(Pane *p);
void App_SetActiveTab(int index);
void App_SetActiveTabInGroup(Group *g, int index);
void App_ActivatePane(Pane *p);
Tab *App_NewEmptyTab(void);
Tab *App_NewEmptyTabInGroup(Group *g);
Tab *App_NewTabWithProfile(const Profile *profile, bool connect);
Pane *App_ConnectInActivePaneOrNewTab(const Profile *profile, bool connect);
void App_ConnectPane(Pane *p, const Profile *profile);
void App_DuplicateActiveTab(bool share_channel);
void App_SplitActive(int dir);
void App_ClosePane(Pane *p);
void App_CloseTabByIndex(int index, bool confirm);
void App_CloseTab(Tab *tab, bool confirm);
void App_LocalExit(Pane *p);
typedef struct {
    Group *group; /* target group: receives the tab or is split */
    int edge;     /* -1 = insert into group, 0 = left, 1 = right, 2 = top, 3 = bottom split */
    int index;    /* tab insertion index when edge < 0 */
    RECT preview; /* preview area in main-window client coordinates */
} TabDropTarget;
bool App_TabDropTarget(POINT screen_pt, TabDropTarget *out);
void App_DropTabAt(Tab *tab, POINT screen_pt);
void App_ForEachPaneAll(void (*fn)(Pane *, void *), void *ctx);
void App_CloseAllTabsForExit(void);
void App_SetPaneTitle(Pane *p, const char *utf8);
void App_ShowSessionDialog(int profile_index);
void App_ShowQuickConnectDialog(void);
void App_ToggleLog(Pane *p, bool show_errors);
void App_LogDefaultPath(const Profile *prof, const char *session_name, wchar_t *out, size_t cap);
void App_DisconnectPane(Pane *p);
void App_ReconnectPane(Pane *p);
bool App_OpenInXftp(Pane *p, wchar_t *cleanup_dir, size_t cleanup_cap);
void App_SaveConfig(void);
void App_UpdateWindowTitle(void);
void App_UpdateMenuChecks(void);
void App_PanelRebuild(void);
void App_PanelRefresh(void);
void App_StatusRefresh(void);
void App_ToolbarRefresh(void);
void App_TabbarRefresh(void);
bool App_AnySessionConnected(void);
int App_GetDpi(HWND hwnd);
void App_ForEachPane(Tab *tab, void (*fn)(Pane *, void *), void *ctx);
Pane *App_FirstPane(Tab *tab);
void App_PanesChanged(void);
void App_OnSessionLog(Pane *p, bool active, const char *path, const char *err);
void App_ApplyDpi(int dpi);
void App_ZoomFont(int delta);
void App_SetFontSize(int size);
void App_SetColorScheme(const char *id);
void App_SetEncoding(const char *id);
void App_SetFontFamily(const char *family);
int App_ActiveFontSize(void);
const char *App_ActiveFontFamily(void);
const char *App_ActiveEncoding(void);
void App_AddActiveSessionToLinks(void);
void App_AddProfileToLinks(int index);
void App_MoveLinkSession(int from_pos, int to_pos);
void App_DeleteProfile(int index);
const PlexTheme *pane_theme(Pane *p);
int pane_cursor_style(Pane *p);
void App_ApplyPaneAppearance(Pane *p);
void App_OnProfileUpdated(const Profile *np);
void App_PreviewProfileAppearance(const Profile *np);
void App_TriggerQuickCommand(int index);

/* pane.c */
bool pane_register_class(HINSTANCE inst);
Pane *pane_create(Tab *tab, HWND parent, int pane_id);
void pane_destroy(Pane *p);
void pane_connect(Pane *p, const Profile *profile);
bool pane_connect_shared(Pane *p, const Profile *profile, Session *source);
void pane_disconnect(Pane *p, bool user);
void pane_set_active_visual(Pane *p, bool active);
void pane_resize_now(Pane *p);
void pane_scroll_by(Pane *p, int delta);
void pane_handle_wheel(Pane *p, WPARAM wp, LPARAM lp);
void pane_handle_drop_files(Pane *p, HDROP drop);
void pane_copy(Pane *p);
void pane_paste(Pane *p);
void pane_select_all(Pane *p);
void pane_send_quick_cmd(Pane *p, const char *text, bool append_enter);
void pane_clear_selection(Pane *p);
bool pane_find(Pane *p, const char *query, int flags, bool backward, bool wrap);
bool pane_find_mark_all(Pane *p, const char *query, int flags);
bool pane_find_repeat(Pane *p, bool backward);
void pane_find_clear(Pane *p);
void pane_find_reset(Pane *p);
void pane_invalidate(Pane *p);
void pane_open_context_menu(Pane *p, int screen_x, int screen_y, HWND from_hwnd);
void pane_request_size(Pane *p);
Term *pane_display_term(Pane *p);

/* chrome.c */
bool chrome_register_classes(HINSTANCE inst);
void chrome_create(App *app);
void chrome_refresh(App *app);
void chrome_apply_fonts(App *app);
void chrome_layout(App *app);
void chrome_update_menu_checks(App *app);
HWND tabview_create(Tab *tab);
void tabview_layout(Tab *tab);
void tabview_destroy(Tab *tab);
HWND group_tabbar_create(Group *g);
void group_tabbar_destroy(Group *g);
void chrome_panel_click_profile(int profile_index, bool dbl);
int chrome_toolbar_height(void);
int chrome_linkbar_height(void);
int chrome_tabbar_height(void);
int chrome_status_height(void);
int chrome_quickbar_height(void);
int chrome_panel_width(void);
void chrome_scroll_panel(App *app, int delta);

/* render.c */
Renderer *renderer_create(HWND hwnd, const char *family, int font_pt, int dpi);
void renderer_destroy(Renderer *r);
void renderer_get_cell(Renderer *r, float *cell_w, float *cell_h);
void renderer_set_font(Renderer *r, const char *family, int font_pt, int dpi);
void renderer_paint(Pane *p);

/* dialogs.c */
void dialogs_show_session(HWND parent, int profile_index);
void dialogs_show_sessions(HWND parent);
void dialogs_show_session_in_folder(HWND parent, int profile_index, const char *folder);
void dialogs_show_quick(HWND parent);
void dialogs_show_find(HWND parent, Pane *p);
void dialogs_find_close(void);
void dialogs_find_close_for_pane(Pane *p);
bool dialogs_find_handle_msg(MSG *msg);
void dialogs_show_options(HWND parent);
bool dialogs_show_quickcmd(HWND parent, bool edit, QuickCmd *cmd);
void dialogs_show_font_popup(HWND owner, int screen_x, int screen_y);
bool dialogs_ask_prompt(HWND parent, const wchar_t *title, const wchar_t *text, bool echo, wchar_t *out, size_t cap);
bool dialogs_ask_prompt_init(HWND parent, const wchar_t *title, const wchar_t *text, const wchar_t *initial,
                             bool echo, wchar_t *out, size_t cap);
bool dialogs_ask_confirm(HWND parent, const wchar_t *title, const wchar_t *text);
void dialogs_create_folder(HWND parent, const char *parent_folder);
void dialogs_rename_folder(HWND parent, const char *rel);
void dialogs_delete_folder(HWND parent, const char *rel);
void dialogs_move_profile_to_folder(HWND parent, int profile_index);
bool dialogs_browse_key(HWND parent, wchar_t *path, size_t cap);
bool dialogs_browse_script(HWND parent, wchar_t *path, size_t cap);
bool dialogs_browse_logfile(HWND parent, const wchar_t *initial, wchar_t *out, size_t cap);
bool dialogs_browse_folder(HWND parent, wchar_t *path, size_t cap);
bool dialogs_browse_folder_titled(HWND parent, const wchar_t *title, wchar_t *path, size_t cap);
bool dialogs_browse_folder_initial(HWND parent, const wchar_t *title, const wchar_t *initial, wchar_t *path,
                                   size_t cap);
bool dialogs_browse_files_initial(HWND parent, const wchar_t *title, const wchar_t *initial_dir,
                                  wchar_t ***paths_out, int *count_out);
void dialogs_zmodem_start(Pane *p, bool receiving, const wchar_t *status, const wchar_t *dir);
void dialogs_zmodem_update(Pane *p, bool receiving, const wchar_t *name, uint64_t done, uint64_t total,
                           uint64_t speed, const wchar_t *dir);
void dialogs_zmodem_done(Pane *p, bool success, const wchar_t *status, const wchar_t *dir);
void dialogs_zmodem_close(Pane *p);

#endif
