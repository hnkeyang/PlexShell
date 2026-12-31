#include "ui/filebrowser.h"
#include "ssh/sftp.h"
#include "core/sftp_util.h"
#include "core/util.h"

#include <commctrl.h>
#include <commdlg.h>
#include <process.h>
#include <shlobj.h>
#include <shellapi.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windowsx.h>

#define FP_CLASS L"PlexFilePanel"
#define IDC_FP_PATH 4100
#define IDC_FP_LIST 4101
#define FP_TIMER_POLL 1
#define FP_MAX_EDITS 64
#define FP_BTN_COUNT 7

#define CLR_FP_BG RGB(243, 243, 243)
#define CLR_FP_BORDER RGB(190, 190, 190)
#define CLR_FP_TEXT RGB(30, 30, 30)
#define CLR_FP_DIM RGB(120, 120, 120)
#define CLR_FP_DIR RGB(20, 70, 160)
#define CLR_FP_SEL RGB(204, 228, 247)
#define CLR_FP_SEL_NOFOCUS RGB(225, 225, 225)
#define CLR_FP_ERR RGB(190, 30, 30)
#define CLR_FP_ACCENT RGB(58, 110, 165)
#define CLR_FP_HOVER_BG RGB(220, 235, 250)
#define CLR_FP_HOVER_BORDER RGB(134, 182, 232)

/* ---------------- worker jobs / messages ---------------- */

typedef enum {
    FJ_BIND = 1,
    FJ_LIST,
    FJ_DOWNLOAD,
    FJ_UPLOAD,
    FJ_MKDIR,
    FJ_DELETE,
    FJ_RENAME,
    FJ_EDIT_DOWNLOAD,
    FJ_EDIT_UPLOAD
} FJobKind;

typedef struct FJob {
    struct FJob *next;
    int kind;
    unsigned gen;
    char path[1024];
    char path2[1024];
    char remote[1024];
    char name[512];
    wchar_t lpath[1024];
    uint32_t expect_mtime;
    bool is_dir;
    uintptr_t tag; /* owning Session pointer at enqueue time */
    SftpConn *conn;
} FJob;

typedef enum {
    FM_LIST = 1,
    FM_LIST_ERR,
    FM_PROGRESS,
    FM_JOB_DONE,
    FM_JOB_ERR,
    FM_EDIT_READY
} FMsgType;

typedef struct FMsg {
    int type;
    int kind;
    unsigned gen;
    SftpEntry *entries;
    int count;
    char path[1024];
    char text[1024];
    char remote[1024];
    wchar_t local[1024];
    uint64_t mtime;
    uint64_t done;
    uint64_t total;
    uintptr_t tag;
} FMsg;

typedef struct {
    char remote[1024];
    wchar_t local[1024];
    uint64_t remote_mtime;
    uint64_t local_mtime;
    uint64_t local_size;
    uint64_t last_change_ms;
    bool dirty;
    bool uploading;
    bool pending;
    uintptr_t owner; /* Session that owns this remote path */
} EditFile;

typedef struct {
    HWND hwnd;
    HWND list;
    HWND path_edit;
    RECT btn_rc[FP_BTN_COUNT];
    RECT cancel_rc;

    SftpEntry *entries;
    int entry_count;
    char path[1024];
    unsigned gen;
    bool bound;
    bool loading;
    Pane *pane;
    Session *session;
    char profile_id[PLEX_PROFILE_ID_LEN];

    int hot_btn;
    bool hot_cancel;
    bool tracking;

    char status[1024];
    bool status_err;
    uint64_t last_edit_poll;

    bool xfer_active;
    int xfer_kind;
    char xfer_name[512];
    uint64_t xfer_done;
    uint64_t xfer_total;

    EditFile edits[FP_MAX_EDITS];
    int edit_count;
} FilePanel;

static FilePanel g_fp;

/* Worker state. */
static HANDLE g_w_thread = NULL;
static HANDLE g_w_wake = NULL;
static CRITICAL_SECTION g_w_cs;
static FJob *g_w_head = NULL;
static FJob *g_w_tail = NULL;
static volatile LONG g_w_quit = 0;
static volatile LONG g_w_cancel = 0;
static SftpConn *g_w_conn = NULL;
static HWND g_w_hwnd = NULL;
static bool g_w_cs_init = false;

static void fp_free_msg(FMsg *m) {
    if (!m) return;
    free(m->entries);
    free(m);
}

static void fp_post(FMsg *m) {
    HWND h = g_w_hwnd;
    if (!m) return;
    if (!h || !PostMessageW(h, PLEX_WM_SFTP_EVENT, 0, (LPARAM)m)) fp_free_msg(m);
}

static void fp_enqueue(FJob *j) {
    if (!j || !g_w_wake) {
        if (j && j->conn) sftp_conn_free(j->conn);
        free(j);
        return;
    }
    j->next = NULL;
    EnterCriticalSection(&g_w_cs);
    if (g_w_tail) g_w_tail->next = j;
    else g_w_head = j;
    g_w_tail = j;
    LeaveCriticalSection(&g_w_cs);
    SetEvent(g_w_wake);
}

typedef struct {
    int kind;
    char name[256];
    uint64_t last_ms;
} ProgCtx;

static void worker_progress(void *ctx, uint64_t done, uint64_t total) {
    ProgCtx *p = (ProgCtx *)ctx;
    uint64_t now = now_ms();
    if (done != total && now - p->last_ms < 80) return;
    p->last_ms = now;
    FMsg *m = xcalloc(1, sizeof *m);
    m->type = FM_PROGRESS;
    m->kind = p->kind;
    m->done = done;
    m->total = total;
    str_copy(m->text, sizeof m->text, p->name);
    fp_post(m);
}

static void fp_handle_job(FJob *j) {
    if (j->kind == FJ_BIND) {
        if (g_w_conn != j->conn) {
            if (g_w_conn) sftp_conn_free(g_w_conn);
            g_w_conn = j->conn;
            j->conn = NULL;
        } else if (j->conn) {
            sftp_conn_free(j->conn);
            j->conn = NULL;
        }
        return;
    }
    FMsg *m = xcalloc(1, sizeof *m);
    m->kind = j->kind;
    m->gen = j->gen;
    m->tag = j->tag;
    char err[768] = "";
    str_copy(m->remote, sizeof m->remote, j->remote[0] ? j->remote : j->path);
    if (!g_w_conn) {
        m->type = FM_JOB_ERR;
        str_copy(m->text, sizeof m->text, "未连接 SFTP");
        fp_post(m);
        return;
    }
    InterlockedExchange(&g_w_cancel, 0);
    ProgCtx pc;
    memset(&pc, 0, sizeof pc);
    pc.kind = j->kind;
    str_copy(pc.name, sizeof pc.name, j->name);

    if (j->kind == FJ_LIST) {
        char target[1024] = "";
        if (j->path[0]) {
            sftp_path_normalize(j->path, target, sizeof target);
        } else if (!sftp_realpath(g_w_conn, ".", target, sizeof target, err, sizeof err)) {
            m->type = FM_LIST_ERR;
            str_copy(m->text, sizeof m->text, err[0] ? err : "无法获取远端用户目录");
            fp_post(m);
            return;
        }
        SftpEntry *entries = NULL;
        int count = 0;
        if (!sftp_list(g_w_conn, target, &entries, &count, err, sizeof err)) {
            m->type = FM_LIST_ERR;
            str_copy(m->text, sizeof m->text, err[0] ? err : "无法读取目录");
            fp_post(m);
            return;
        }
        m->type = FM_LIST;
        m->entries = entries;
        m->count = count;
        str_copy(m->path, sizeof m->path, target);
        fp_post(m);
        return;
    }
    if (j->kind == FJ_EDIT_DOWNLOAD) {
        uint64_t mt = 0;
        if (sftp_download(g_w_conn, j->remote, j->lpath, &mt, worker_progress, &pc, &g_w_cancel, err, sizeof err)) {
            m->type = FM_EDIT_READY;
            m->mtime = mt;
            wcsncpy(m->local, j->lpath, 1023);
            m->local[1023] = 0;
            str_copy(m->path, sizeof m->path, j->remote);
        } else {
            m->type = FM_JOB_ERR;
            str_copy(m->text, sizeof m->text, err[0] ? err : "下载失败");
        }
        fp_post(m);
        return;
    }
    if (j->kind == FJ_DOWNLOAD) {
        uint64_t mt = 0;
        if (sftp_download(g_w_conn, j->remote, j->lpath, &mt, worker_progress, &pc, &g_w_cancel, err, sizeof err)) {
            m->type = FM_JOB_DONE;
            snprintf(m->text, sizeof m->text, "已下载: %s", j->name);
        } else {
            m->type = FM_JOB_ERR;
            str_copy(m->text, sizeof m->text, err[0] ? err : "下载失败");
        }
        fp_post(m);
        return;
    }
    if (j->kind == FJ_UPLOAD || j->kind == FJ_EDIT_UPLOAD) {
        bool edit = j->kind == FJ_EDIT_UPLOAD;
        if (sftp_upload(g_w_conn, j->lpath, j->remote, edit, j->expect_mtime, worker_progress, &pc, &g_w_cancel, err,
                        sizeof err)) {
            m->type = FM_JOB_DONE;
            if (edit) {
                snprintf(m->text, sizeof m->text, "已上传修改: %s", j->name);
                uint32_t mt = 0;
                if (sftp_stat_path(g_w_conn, j->remote, NULL, &mt, NULL, NULL, 0)) m->mtime = mt;
            } else {
                snprintf(m->text, sizeof m->text, "已上传: %s", j->name);
            }
        } else {
            m->type = FM_JOB_ERR;
            str_copy(m->text, sizeof m->text, err[0] ? err : "上传失败");
        }
        fp_post(m);
        return;
    }
    if (j->kind == FJ_MKDIR) {
        if (sftp_mkdir(g_w_conn, j->path, err, sizeof err)) {
            m->type = FM_JOB_DONE;
            snprintf(m->text, sizeof m->text, "已新建文件夹: %s", j->name);
        } else {
            m->type = FM_JOB_ERR;
            str_copy(m->text, sizeof m->text, err[0] ? err : "新建文件夹失败");
        }
        fp_post(m);
        return;
    }
    if (j->kind == FJ_DELETE) {
        if (sftp_remove(g_w_conn, j->path, j->is_dir, err, sizeof err)) {
            m->type = FM_JOB_DONE;
            snprintf(m->text, sizeof m->text, "已删除: %s", j->name);
        } else {
            m->type = FM_JOB_ERR;
            str_copy(m->text, sizeof m->text, err[0] ? err : "删除失败");
        }
        fp_post(m);
        return;
    }
    if (j->kind == FJ_RENAME) {
        if (sftp_rename(g_w_conn, j->path, j->path2, err, sizeof err)) {
            m->type = FM_JOB_DONE;
            snprintf(m->text, sizeof m->text, "已重命名: %s", j->name);
        } else {
            m->type = FM_JOB_ERR;
            str_copy(m->text, sizeof m->text, err[0] ? err : "重命名失败");
        }
        fp_post(m);
        return;
    }
    fp_free_msg(m);
}

static unsigned __stdcall fp_worker_main(void *arg) {
    (void)arg;
    for (;;) {
        WaitForSingleObject(g_w_wake, INFINITE);
        for (;;) {
            EnterCriticalSection(&g_w_cs);
            FJob *job = g_w_head;
            if (job) {
                g_w_head = job->next;
                if (!g_w_head) g_w_tail = NULL;
            }
            LeaveCriticalSection(&g_w_cs);
            if (!job) break;
            fp_handle_job(job);
            if (job->conn) sftp_conn_free(job->conn);
            free(job);
        }
        if (InterlockedCompareExchange(&g_w_quit, 0, 0)) break;
    }
    /* Drain any pending bind jobs so their shared refs are released. */
    for (;;) {
        EnterCriticalSection(&g_w_cs);
        FJob *job = g_w_head;
        g_w_head = job ? job->next : NULL;
        LeaveCriticalSection(&g_w_cs);
        if (!job) break;
        if (job->conn) sftp_conn_free(job->conn);
        free(job);
    }
    if (g_w_conn) {
        sftp_conn_free(g_w_conn);
        g_w_conn = NULL;
    }
    return 0;
}

/* ---------------- panel helpers ---------------- */

static int fp_s(int v) {
    int dpi = g_app.dpi > 0 ? g_app.dpi : 96;
    return MulDiv(v, dpi, 96);
}

static HFONT fp_font(void) {
    return g_app.font ? g_app.font : (HFONT)GetStockObject(DEFAULT_GUI_FONT);
}

static void fp_invalidate_footer(void) {
    if (g_fp.hwnd) InvalidateRect(g_fp.hwnd, NULL, FALSE);
}

static void fp_set_status(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    buf[sizeof buf - 1] = 0;
    str_copy(g_fp.status, sizeof g_fp.status, buf);
    g_fp.status_err = false;
    fp_invalidate_footer();
}

static void fp_set_status_err(const char *text) {
    str_copy(g_fp.status, sizeof g_fp.status, text && text[0] ? text : "操作失败");
    g_fp.status_err = true;
    fp_invalidate_footer();
}

static void fp_sync_path_edit(void) {
    if (!g_fp.path_edit) return;
    wchar_t *w = utf8_to_wide(g_fp.path);
    SetWindowTextW(g_fp.path_edit, w ? w : L"");
    free(w);
}

static void fp_clear_entries(void) {
    if (g_fp.list) {
        SendMessageW(g_fp.list, LB_RESETCONTENT, 0, 0);
        SendMessageW(g_fp.list, LB_SETCURSEL, (WPARAM)-1, 0);
    }
    free(g_fp.entries);
    g_fp.entries = NULL;
    g_fp.entry_count = 0;
}

static void fp_remove_edit_at(int i) {
    if (i < 0 || i >= g_fp.edit_count) return;
    DeleteFileW(g_fp.edits[i].local);
    for (int j = i; j + 1 < g_fp.edit_count; j++) g_fp.edits[j] = g_fp.edits[j + 1];
    g_fp.edit_count--;
}

static void fp_remove_edits_for(uintptr_t owner) {
    for (int i = g_fp.edit_count - 1; i >= 0; i--) {
        if (g_fp.edits[i].owner == owner) fp_remove_edit_at(i);
    }
}

static void fp_set_entries(SftpEntry *entries, int count, const char *path) {
    char selname[512] = "";
    LRESULT sel = g_fp.list ? SendMessageW(g_fp.list, LB_GETCURSEL, 0, 0) : LB_ERR;
    if (g_fp.entries && sel >= 0 && sel < g_fp.entry_count) {
        str_copy(selname, sizeof selname, g_fp.entries[sel].name);
    }
    free(g_fp.entries);
    g_fp.entries = entries;
    g_fp.entry_count = count;
    str_copy(g_fp.path, sizeof g_fp.path, path ? path : "/");
    if (g_fp.list) {
        SendMessageW(g_fp.list, WM_SETREDRAW, FALSE, 0);
        SendMessageW(g_fp.list, LB_RESETCONTENT, 0, 0);
        for (int i = 0; i < count; i++) {
            LRESULT idx = SendMessageW(g_fp.list, LB_ADDSTRING, 0, (LPARAM)L"");
            if (idx != LB_ERR) SendMessageW(g_fp.list, LB_SETITEMDATA, (WPARAM)idx, (LPARAM)i);
        }
        int nsel = -1;
        if (selname[0]) {
            for (int i = 0; i < count; i++) {
                if (strcmp(entries[i].name, selname) == 0) {
                    nsel = i;
                    break;
                }
            }
        }
        SendMessageW(g_fp.list, LB_SETCURSEL, (WPARAM)nsel, 0);
        SendMessageW(g_fp.list, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(g_fp.list, NULL, TRUE);
    }
    fp_sync_path_edit();
    InvalidateRect(g_fp.hwnd, NULL, FALSE);
}

static SftpEntry *fp_selected(void) {
    if (!g_fp.entries || !g_fp.list) return NULL;
    LRESULT sel = SendMessageW(g_fp.list, LB_GETCURSEL, 0, 0);
    if (sel < 0 || sel >= g_fp.entry_count) return NULL;
    return &g_fp.entries[sel];
}

static EditFile *fp_find_edit_owned(const char *remote, uintptr_t owner) {
    if (!remote) return NULL;
    for (int i = 0; i < g_fp.edit_count; i++) {
        if (g_fp.edits[i].owner == owner && strcmp(g_fp.edits[i].remote, remote) == 0) return &g_fp.edits[i];
    }
    return NULL;
}

static EditFile *fp_find_edit(const char *remote) {
    return fp_find_edit_owned(remote, (uintptr_t)g_fp.session);
}

static uint64_t fp_filetime64(FILETIME ft) {
    return ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

static bool fp_local_attrs(const wchar_t *path, uint64_t *mtime, uint64_t *size) {
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) return false;
    if (mtime) *mtime = fp_filetime64(fad.ftLastWriteTime);
    if (size) *size = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
    return true;
}

/* ---------------- worker commands ---------------- */

static void fp_bind_async(SftpConn *conn) {
    FJob *j = xcalloc(1, sizeof *j);
    j->kind = FJ_BIND;
    j->conn = conn;
    fp_enqueue(j);
}

static void fp_request_list(const char *path) {
    if (!g_fp.bound) return;
    g_fp.gen++;
    FJob *j = xcalloc(1, sizeof *j);
    j->kind = FJ_LIST;
    j->gen = g_fp.gen;
    str_copy(j->path, sizeof j->path, path ? path : "");
    fp_enqueue(j);
    g_fp.loading = true;
    fp_set_status("正在读取目录...");
}

static void fp_reset_state(void) {
    if (g_fp.bound) {
        InterlockedExchange(&g_w_cancel, 1);
        fp_bind_async(NULL);
        g_fp.bound = false;
    }
    g_fp.gen++;
    fp_clear_entries();
    g_fp.path[0] = 0;
    g_fp.loading = false;
    g_fp.xfer_active = false;
    g_fp.status[0] = 0;
    g_fp.status_err = false;
    if (g_fp.path_edit) SetWindowTextW(g_fp.path_edit, L"");
    if (g_fp.hwnd) InvalidateRect(g_fp.hwnd, NULL, FALSE);
}

static bool fp_pane_eligible(Pane *p) {
    if (!p || !p->has_profile || p->profile.protocol != PLEX_PROTO_SSH) return false;
    if (!p->session) return false;
    return session_connected(p->session);
}

static void fp_sync_binding(void) {
    if (!g_fp.hwnd || !IsWindowVisible(g_fp.hwnd)) return;
    Pane *p = App_ActivePane();
    if (!p) {
        if (g_fp.pane || g_fp.session || g_fp.bound) {
            fp_reset_state();
            g_fp.pane = NULL;
            g_fp.session = NULL;
        }
        return;
    }
    Session *s = p->session;
    if (p != g_fp.pane || s != g_fp.session) {
        fp_reset_state();
        g_fp.pane = p;
        g_fp.session = s;
        const char *pid = p->profile.id[0] ? p->profile.id : (p->profile.name[0] ? p->profile.name : "session");
        str_copy(g_fp.profile_id, sizeof g_fp.profile_id, pid);
        if (!fp_pane_eligible(p)) {
            if (p->has_profile && p->profile.protocol == PLEX_PROTO_SSH)
                fp_set_status("当前 SSH 会话未连接");
            else
                fp_set_status("文件浏览仅支持已连接的 SSH 会话");
            return;
        }
    }
    if (!fp_pane_eligible(p)) {
        if (g_fp.bound) {
            fp_reset_state();
            g_fp.pane = p;
            g_fp.session = s;
            fp_set_status("SSH 连接已断开");
        }
        return;
    }
    if (!g_fp.bound) {
        SftpConn *c = session_sftp_ref(s);
        if (!c) {
            fp_set_status("正在等待 SFTP 可用...");
            return;
        }
        fp_bind_async(c);
        g_fp.bound = true;
        g_fp.path[0] = 0;
        fp_request_list("");
    }
}

/* ---------------- edit tracking ---------------- */

static void fp_launch_editor(const wchar_t *local) {
    wchar_t exe[MAX_PATH];
    int kind = sftp_editor_find(g_app.cfg ? g_app.cfg->editor_path : NULL, exe, MAX_PATH);
    HINSTANCE r;
    if (kind != 0) {
        wchar_t args[1400];
        _snwprintf(args, 1400, L"\"%ls\"", local);
        args[1399] = 0;
        r = ShellExecuteW(g_fp.hwnd, L"open", exe, args, NULL, SW_SHOWNORMAL);
    } else {
        r = ShellExecuteW(g_fp.hwnd, L"open", local, NULL, NULL, SW_SHOWNORMAL);
    }
    if ((INT_PTR)r <= 32) {
        fp_set_status_err("无法启动外部编辑器");
    }
}

static EditFile *fp_add_edit(const char *remote, const wchar_t *local, uint64_t remote_mtime) {
    EditFile *e = fp_find_edit(remote);
    if (!e) {
        if (g_fp.edit_count >= FP_MAX_EDITS) return NULL;
        e = &g_fp.edits[g_fp.edit_count++];
        memset(e, 0, sizeof *e);
        str_copy(e->remote, sizeof e->remote, remote);
    }
    e->owner = (uintptr_t)g_fp.session;
    wcsncpy(e->local, local, 1023);
    e->local[1023] = 0;
    e->remote_mtime = remote_mtime;
    e->dirty = false;
    e->pending = false;
    e->uploading = false;
    fp_local_attrs(e->local, &e->local_mtime, &e->local_size);
    e->last_change_ms = 0;
    return e;
}

static void fp_start_edit_upload(EditFile *e, bool force) {
    if (!e || e->uploading || !g_fp.bound || !g_fp.session) return;
    if (e->owner != (uintptr_t)g_fp.session) return;
    e->uploading = true;
    e->pending = false;
    FJob *j = xcalloc(1, sizeof *j);
    j->kind = FJ_EDIT_UPLOAD;
    j->gen = g_fp.gen;
    j->tag = (uintptr_t)g_fp.session;
    str_copy(j->remote, sizeof j->remote, e->remote);
    str_copy(j->path, sizeof j->path, e->remote);
    wcsncpy(j->lpath, e->local, 1023);
    j->lpath[1023] = 0;
    j->expect_mtime = force ? 0 : (uint32_t)e->remote_mtime;
    str_copy(j->name, sizeof j->name, sftp_path_basename(e->remote));
    fp_enqueue(j);
    fp_set_status("正在上传修改: %s", sftp_path_basename(e->remote));
}

static void fp_poll_edits(void) {
    if (!g_fp.edit_count) return;
    uint64_t now = now_ms();
    bool auto_up = g_app.cfg ? g_app.cfg->file_auto_upload : true;
    for (int i = 0; i < g_fp.edit_count; i++) {
        EditFile *e = &g_fp.edits[i];
        if (e->uploading) continue;
        if (e->owner != (uintptr_t)g_fp.session) continue;
        uint64_t mt = 0, sz = 0;
        if (!fp_local_attrs(e->local, &mt, &sz)) continue;
        if (mt != e->local_mtime || sz != e->local_size) {
            e->local_mtime = mt;
            e->local_size = sz;
            e->dirty = true;
            e->pending = true;
            e->last_change_ms = now;
            continue;
        }
        if (e->dirty && e->pending && e->last_change_ms && now - e->last_change_ms >= 700) {
            if (auto_up) {
                fp_start_edit_upload(e, false);
            } else {
                const char *bn = sftp_path_basename(e->remote);
                char msg[512];
                snprintf(msg, sizeof msg, "文件已修改: %s（右键“上传修改”）", bn);
                if (strcmp(g_fp.status, msg) != 0) fp_set_status("%s", msg);
            }
        }
    }
}

/* ---------------- panel actions ---------------- */

static void fp_request_selected_open(void) {
    SftpEntry *e = fp_selected();
    if (!e) return;
    char remote[1024];
    sftp_path_join(g_fp.path, e->name, remote, sizeof remote);
    if (e->is_dir) {
        fp_request_list(remote);
        return;
    }
    EditFile *ex = fp_find_edit(remote);
    if (ex && fp_local_attrs(ex->local, NULL, NULL)) {
        fp_launch_editor(ex->local);
        fp_set_status("已打开编辑: %s", e->name);
        return;
    }
    wchar_t local[1024];
    sftp_edit_local_path(g_fp.profile_id, remote, local, 1024);
    FJob *j = xcalloc(1, sizeof *j);
    j->kind = FJ_EDIT_DOWNLOAD;
    j->gen = g_fp.gen;
    j->tag = (uintptr_t)g_fp.session;
    str_copy(j->remote, sizeof j->remote, remote);
    str_copy(j->path, sizeof j->path, remote);
    wcsncpy(j->lpath, local, 1023);
    j->lpath[1023] = 0;
    str_copy(j->name, sizeof j->name, e->name);
    fp_enqueue(j);
    g_fp.xfer_active = true;
    g_fp.xfer_kind = FJ_EDIT_DOWNLOAD;
    str_copy(g_fp.xfer_name, sizeof g_fp.xfer_name, e->name);
    g_fp.xfer_done = 0;
    g_fp.xfer_total = e->size;
    fp_set_status("正在下载以编辑: %s", e->name);
}

static void fp_go_up(void) {
    if (!g_fp.bound || !g_fp.path[0]) return;
    char parent[1024];
    sftp_path_parent(g_fp.path, parent, sizeof parent);
    if (strcmp(parent, g_fp.path) == 0) return;
    fp_request_list(parent);
}

static void fp_refresh(void) {
    if (!g_fp.bound) return;
    fp_request_list(g_fp.path);
}

static void fp_navigate_from_edit(void) {
    if (!g_fp.bound || !g_fp.path_edit) return;
    wchar_t wbuf[1024];
    GetWindowTextW(g_fp.path_edit, wbuf, 1024);
    wbuf[1023] = 0;
    char *u8 = wide_to_utf8(wbuf);
    if (!u8) return;
    for (char *p = u8; *p; p++) {
        if (*p == '\\') *p = '/';
    }
    while (*u8 == ' ') memmove(u8, u8 + 1, strlen(u8));
    if (!u8[0]) {
        free(u8);
        fp_request_list("");
        return;
    }
    char norm[1024];
    sftp_path_normalize(u8, norm, sizeof norm);
    free(u8);
    fp_request_list(norm);
}

static void fp_do_download(void) {
    SftpEntry *e = fp_selected();
    if (!e || e->is_dir || !g_fp.bound) return;
    wchar_t dir[MAX_PATH];
    dir[0] = 0;
    bool have_initial = false;
    if (g_app.cfg && g_app.cfg->sftp_download_dir[0]) {
        wchar_t *w = utf8_to_wide(g_app.cfg->sftp_download_dir);
        if (w && w[0]) {
            wcsncpy(dir, w, MAX_PATH - 1);
            dir[MAX_PATH - 1] = 0;
            have_initial = true;
        }
        free(w);
    }
    if (!have_initial) {
        if (FAILED(SHGetFolderPathW(g_fp.hwnd, CSIDL_PERSONAL, NULL, 0, dir))) dir[0] = 0;
    }
    if (!dialogs_browse_folder_initial(g_fp.hwnd, L"选择下载目录", dir[0] ? dir : NULL, dir, MAX_PATH)) return;
    if (g_app.cfg) {
        char *u8 = wide_to_utf8(dir);
        if (u8) {
            str_copy(g_app.cfg->sftp_download_dir, sizeof g_app.cfg->sftp_download_dir, u8);
            free(u8);
            App_SaveConfig();
        }
    }
    char safe[256];
    sftp_sanitize_filename(e->name, safe, sizeof safe);
    wchar_t *wname = utf8_to_wide(safe);
    if (!wname) return;
    wchar_t local[1024];
    _snwprintf(local, 1024, L"%ls\\%ls", dir, wname);
    local[1023] = 0;
    free(wname);
    if (GetFileAttributesW(local) != INVALID_FILE_ATTRIBUTES) {
        wchar_t msg[1200];
        _snwprintf(msg, 1200, L"本地文件已存在：\n%ls\n\n是否覆盖？", local);
        msg[1199] = 0;
        if (!dialogs_ask_confirm(g_fp.hwnd, L"下载文件", msg)) return;
    }
    char remote[1024];
    sftp_path_join(g_fp.path, e->name, remote, sizeof remote);
    FJob *j = xcalloc(1, sizeof *j);
    j->kind = FJ_DOWNLOAD;
    j->gen = g_fp.gen;
    j->tag = (uintptr_t)g_fp.session;
    str_copy(j->remote, sizeof j->remote, remote);
    str_copy(j->path, sizeof j->path, remote);
    wcsncpy(j->lpath, local, 1023);
    j->lpath[1023] = 0;
    str_copy(j->name, sizeof j->name, e->name);
    fp_enqueue(j);
    g_fp.xfer_active = true;
    g_fp.xfer_kind = FJ_DOWNLOAD;
    str_copy(g_fp.xfer_name, sizeof g_fp.xfer_name, e->name);
    g_fp.xfer_done = 0;
    g_fp.xfer_total = e->size;
    fp_set_status("正在下载: %s", e->name);
}

static bool fp_entry_exists(const char *name) {
    for (int i = 0; i < g_fp.entry_count; i++) {
        if (strcmp(g_fp.entries[i].name, name) == 0) return true;
    }
    return false;
}

static void fp_do_upload(void) {
    if (!g_fp.bound) return;
    wchar_t **paths = NULL;
    int n = 0;
    if (!dialogs_browse_files_initial(g_fp.hwnd, L"选择要上传的文件", NULL, &paths, &n)) return;
    int queued = 0;
    for (int i = 0; i < n; i++) {
        const wchar_t *wp = paths[i];
        const wchar_t *base = wcsrchr(wp, L'\\');
        base = base ? base + 1 : wp;
        char *name = wide_to_utf8(base);
        if (!name) continue;
        char remote[1024];
        sftp_path_join(g_fp.path, name, remote, sizeof remote);
        if (fp_entry_exists(name)) {
            wchar_t msg[900];
            wchar_t *wn = utf8_to_wide(name);
            _snwprintf(msg, 900, L"远端已存在 %ls，是否覆盖？", wn ? wn : L"");
            msg[899] = 0;
            free(wn);
            if (!dialogs_ask_confirm(g_fp.hwnd, L"上传文件", msg)) {
                free(name);
                continue;
            }
        }
        FJob *j = xcalloc(1, sizeof *j);
        j->kind = FJ_UPLOAD;
        j->gen = g_fp.gen;
    j->tag = (uintptr_t)g_fp.session;
        str_copy(j->remote, sizeof j->remote, remote);
        str_copy(j->path, sizeof j->path, remote);
        wcsncpy(j->lpath, wp, 1023);
        j->lpath[1023] = 0;
        str_copy(j->name, sizeof j->name, name);
        fp_enqueue(j);
        free(name);
        queued++;
    }
    for (int i = 0; i < n; i++) free(paths[i]);
    free(paths);
    if (queued > 0) {
        g_fp.xfer_active = true;
        g_fp.xfer_kind = FJ_UPLOAD;
        g_fp.xfer_name[0] = 0;
        g_fp.xfer_done = 0;
        g_fp.xfer_total = 0;
        fp_set_status("正在上传 %d 个文件...", queued);
    }
}

static void fp_do_mkdir(void) {
    if (!g_fp.bound) return;
    wchar_t name[256];
    if (!dialogs_ask_prompt(g_fp.hwnd, L"新建文件夹", L"请输入文件夹名称:", true, name, 256)) return;
    char *u8 = wide_to_utf8(name);
    if (!u8) return;
    size_t len = strlen(u8);
    while (len > 0 && (u8[len - 1] == ' ' || u8[len - 1] == '\t')) u8[--len] = 0;
    if (!u8[0] || strcmp(u8, ".") == 0 || strcmp(u8, "..") == 0 || strchr(u8, '/')) {
        fp_set_status_err("文件夹名称无效");
        free(u8);
        return;
    }
    char remote[1024];
    sftp_path_join(g_fp.path, u8, remote, sizeof remote);
    FJob *j = xcalloc(1, sizeof *j);
    j->kind = FJ_MKDIR;
    j->gen = g_fp.gen;
    j->tag = (uintptr_t)g_fp.session;
    str_copy(j->path, sizeof j->path, remote);
    str_copy(j->name, sizeof j->name, u8);
    fp_enqueue(j);
    free(u8);
    fp_set_status("正在新建文件夹...");
}

static void fp_do_delete(void) {
    SftpEntry *e = fp_selected();
    if (!e || !g_fp.bound) return;
    wchar_t *wn = utf8_to_wide(e->name);
    wchar_t msg[900];
    _snwprintf(msg, 900, e->is_dir ? L"确定要删除文件夹 %ls 吗？（仅空文件夹可删除）" : L"确定要删除文件 %ls 吗？",
               wn ? wn : L"");
    msg[899] = 0;
    free(wn);
    if (!dialogs_ask_confirm(g_fp.hwnd, L"删除", msg)) return;
    char remote[1024];
    sftp_path_join(g_fp.path, e->name, remote, sizeof remote);
    FJob *j = xcalloc(1, sizeof *j);
    j->kind = FJ_DELETE;
    j->gen = g_fp.gen;
    j->tag = (uintptr_t)g_fp.session;
    str_copy(j->path, sizeof j->path, remote);
    str_copy(j->name, sizeof j->name, e->name);
    j->is_dir = e->is_dir;
    fp_enqueue(j);
    fp_set_status("正在删除: %s", e->name);
}

static void fp_do_rename(void) {
    SftpEntry *e = fp_selected();
    if (!e || !g_fp.bound) return;
    wchar_t init[512];
    wchar_t *wn = utf8_to_wide(e->name);
    wcsncpy(init, wn ? wn : L"", 511);
    init[511] = 0;
    free(wn);
    wchar_t out[512];
    if (!dialogs_ask_prompt_init(g_fp.hwnd, L"重命名", L"新名称:", init, true, out, 512)) return;
    char *u8 = wide_to_utf8(out);
    if (!u8) return;
    size_t len = strlen(u8);
    while (len > 0 && (u8[len - 1] == ' ' || u8[len - 1] == '\t')) u8[--len] = 0;
    if (!u8[0] || strcmp(u8, ".") == 0 || strcmp(u8, "..") == 0 || strcmp(u8, e->name) == 0 || strchr(u8, '/')) {
        free(u8);
        return;
    }
    char oldp[1024], newp[1024];
    sftp_path_join(g_fp.path, e->name, oldp, sizeof oldp);
    sftp_path_join(g_fp.path, u8, newp, sizeof newp);
    FJob *j = xcalloc(1, sizeof *j);
    j->kind = FJ_RENAME;
    j->gen = g_fp.gen;
    j->tag = (uintptr_t)g_fp.session;
    str_copy(j->path, sizeof j->path, oldp);
    str_copy(j->path2, sizeof j->path2, newp);
    str_copy(j->name, sizeof j->name, u8);
    fp_enqueue(j);
    free(u8);
    fp_set_status("正在重命名...");
}

static void fp_do_upload_edit(void) {
    SftpEntry *e = fp_selected();
    if (!e || e->is_dir || !g_fp.bound) return;
    char remote[1024];
    sftp_path_join(g_fp.path, e->name, remote, sizeof remote);
    EditFile *ed = fp_find_edit(remote);
    if (!ed) {
        fp_set_status("该文件尚未打开编辑");
        return;
    }
    fp_start_edit_upload(ed, true);
}

static void fp_choose_editor(void) {
    wchar_t file[MAX_PATH];
    file[0] = 0;
    if (g_app.cfg && g_app.cfg->editor_path[0]) {
        wchar_t *w = utf8_to_wide(g_app.cfg->editor_path);
        if (w) {
            wcsncpy(file, w, MAX_PATH - 1);
            file[MAX_PATH - 1] = 0;
            free(w);
        }
    }
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = g_app.main;
    ofn.lpstrFilter = L"程序 (*.exe)\0*.exe\0所有文件 (*.*)\0*.*\0\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = L"选择外部编辑器";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (!GetOpenFileNameW(&ofn)) return;
    char *u8 = wide_to_utf8(file);
    if (u8 && g_app.cfg) {
        str_copy(g_app.cfg->editor_path, sizeof g_app.cfg->editor_path, u8);
        App_SaveConfig();
        fp_set_status("已设置外部编辑器");
    }
    free(u8);
}

static void fp_open_download_dir(void) {
    wchar_t dir[MAX_PATH];
    dir[0] = 0;
    if (g_app.cfg && g_app.cfg->sftp_download_dir[0]) {
        wchar_t *w = utf8_to_wide(g_app.cfg->sftp_download_dir);
        if (w) {
            wcsncpy(dir, w, MAX_PATH - 1);
            dir[MAX_PATH - 1] = 0;
            free(w);
        }
    }
    if (!dir[0]) {
        if (FAILED(SHGetFolderPathW(g_fp.hwnd, CSIDL_PERSONAL, NULL, 0, dir))) return;
    }
    ShellExecuteW(g_fp.hwnd, L"open", dir, NULL, NULL, SW_SHOWNORMAL);
}

static void fp_show_context_menu(int x, int y) {
    HMENU m = CreatePopupMenu();
    if (!m) return;
    bool bound = g_fp.bound;
    SftpEntry *e = fp_selected();
    bool has_sel = bound && e;
    bool edit_pending = false;
    if (has_sel && !e->is_dir) {
        char remote[1024];
        sftp_path_join(g_fp.path, e->name, remote, sizeof remote);
        EditFile *ed = fp_find_edit(remote);
        if (ed && ed->dirty && !ed->uploading) edit_pending = true;
    }
    AppendMenuW(m, MF_STRING | (bound ? 0 : MF_GRAYED), 1, L"刷新(&R)\tF5");
    AppendMenuW(m, MF_STRING | (bound ? 0 : MF_GRAYED), 2, L"上传文件(&U)...");
    AppendMenuW(m, MF_STRING | (has_sel && !e->is_dir ? 0 : MF_GRAYED), 3, L"下载(&D)...");
    AppendMenuW(m, MF_STRING | (has_sel && !e->is_dir ? 0 : MF_GRAYED), 4, L"编辑(&E)");
    AppendMenuW(m, MF_STRING | (has_sel ? 0 : MF_GRAYED), 5, L"重命名(&N)...");
    AppendMenuW(m, MF_STRING | (has_sel ? 0 : MF_GRAYED), 6, L"删除(&L)");
    AppendMenuW(m, MF_STRING | (bound ? 0 : MF_GRAYED), 7, L"新建文件夹(&F)...");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (edit_pending ? 0 : MF_GRAYED), 8, L"上传修改(&S)");
    AppendMenuW(m, MF_STRING, 9, L"选择外部编辑器(&C)...");
    AppendMenuW(m, MF_STRING, 10, L"打开下载文件夹(&O)");
    if (g_fp.bound && e && e->is_dir) {
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        AppendMenuW(m, MF_STRING, 11, L"进入文件夹(&I)");
    }
    int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, x, y, 0,
                                  g_app.main ? g_app.main : g_fp.hwnd, NULL);
    DestroyMenu(m);
    PostMessageW(g_app.main ? g_app.main : g_fp.hwnd, WM_NULL, 0, 0);
    switch (cmd) {
        case 1: fp_refresh(); break;
        case 2: fp_do_upload(); break;
        case 3: fp_do_download(); break;
        case 4: fp_request_selected_open(); break;
        case 5: fp_do_rename(); break;
        case 6: fp_do_delete(); break;
        case 7: fp_do_mkdir(); break;
        case 8: fp_do_upload_edit(); break;
        case 9: fp_choose_editor(); break;
        case 10: fp_open_download_dir(); break;
        case 11: fp_request_selected_open(); break;
        default: break;
    }
}

static bool fp_btn_enabled(int i) {
    bool bound = g_fp.bound;
    SftpEntry *e = fp_selected();
    switch (i) {
        case 0:
            return bound && g_fp.path[0] && strcmp(g_fp.path, "/") != 0;
        case 1:
        case 2:
        case 5:
            return bound;
        case 3:
        case 4:
            return bound && e && !e->is_dir;
        case 6:
            return bound && e;
        default:
            return false;
    }
}

static void fp_btn_action(int i) {
    if (!fp_btn_enabled(i)) return;
    switch (i) {
        case 0: fp_go_up(); break;
        case 1: fp_refresh(); break;
        case 2: fp_do_upload(); break;
        case 3: fp_do_download(); break;
        case 4: fp_request_selected_open(); break;
        case 5: fp_do_mkdir(); break;
        case 6: fp_do_delete(); break;
        default: break;
    }
}

/* ---------------- panel layout / painting ---------------- */

static const wchar_t *const g_fp_btn_labels[FP_BTN_COUNT] = {L"上级", L"刷新", L"上传", L"下载", L"编辑", L"新建", L"删除"};

static void fp_layout(HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int m = fp_s(4);
    int row_h = fp_s(22);
    int y = m;
    if (g_fp.path_edit) {
        MoveWindow(g_fp.path_edit, m, y, w - m * 2, row_h, TRUE);
        SendMessageW(g_fp.path_edit, WM_SETFONT, (WPARAM)fp_font(), TRUE);
    }
    y += row_h + fp_s(3);
    int gap = fp_s(1);
    int bw = (w - m * 2 - gap * (FP_BTN_COUNT - 1)) / FP_BTN_COUNT;
    if (bw < 1) bw = 1;
    int x = m;
    for (int i = 0; i < FP_BTN_COUNT; i++) {
        SetRect(&g_fp.btn_rc[i], x, y, x + bw, y + row_h);
        x += bw + gap;
    }
    y += row_h + fp_s(3);
    int footer_h = fp_s(26);
    int list_h = h - y - footer_h - m;
    if (list_h < 10) list_h = 10;
    if (g_fp.list) {
        MoveWindow(g_fp.list, m, y, w - m * 2, list_h, TRUE);
        SendMessageW(g_fp.list, WM_SETFONT, (WPARAM)fp_font(), TRUE);
        SendMessageW(g_fp.list, LB_SETITEMHEIGHT, 0, (LPARAM)fp_s(19));
    }
    int fw = fp_s(42);
    SetRect(&g_fp.cancel_rc, w - m - fw, h - footer_h + fp_s(2), w - m, h - m);
    InvalidateRect(hwnd, NULL, FALSE);
}

static void fp_paint(HWND hwnd, HDC dc) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    HBRUSH bg = CreateSolidBrush(CLR_FP_BG);
    FillRect(dc, &rc, bg);
    DeleteObject(bg);
    HPEN pen = CreatePen(PS_SOLID, 1, CLR_FP_BORDER);
    HGDIOBJ old_pen = SelectObject(dc, pen);
    MoveToEx(dc, 0, 0, NULL);
    LineTo(dc, 0, rc.bottom);
    SelectObject(dc, old_pen);
    DeleteObject(pen);

    HFONT of = (HFONT)SelectObject(dc, fp_font());
    SetBkMode(dc, TRANSPARENT);

    for (int i = 0; i < FP_BTN_COUNT; i++) {
        RECT r = g_fp.btn_rc[i];
        bool en = fp_btn_enabled(i);
        bool hot = en && g_fp.hot_btn == i;
        COLORREF fill = hot ? CLR_FP_HOVER_BG : RGB(247, 247, 247);
        COLORREF border = hot ? CLR_FP_HOVER_BORDER : RGB(205, 205, 205);
        HBRUSH b = CreateSolidBrush(fill);
        FillRect(dc, &r, b);
        DeleteObject(b);
        HPEN bp = CreatePen(PS_SOLID, 1, border);
        HGDIOBJ op = SelectObject(dc, bp);
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, r.left, r.top, r.right, r.bottom);
        SelectObject(dc, op);
        SelectObject(dc, ob);
        DeleteObject(bp);
        SetTextColor(dc, en ? CLR_FP_TEXT : RGB(165, 165, 165));
        DrawTextW(dc, g_fp_btn_labels[i], -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    int footer_h = fp_s(26);
    int m = fp_s(4);
    int top = rc.bottom - footer_h;
    RECT sep = {0, top, rc.right, top + 1};
    HBRUSH sb = CreateSolidBrush(CLR_FP_BORDER);
    FillRect(dc, &sep, sb);
    DeleteObject(sb);

    if (g_fp.xfer_active) {
        const char *verb = (g_fp.xfer_kind == FJ_UPLOAD || g_fp.xfer_kind == FJ_EDIT_UPLOAD ||
                            g_fp.xfer_kind == FJ_EDIT_DOWNLOAD)
                               ? (g_fp.xfer_kind == FJ_EDIT_DOWNLOAD ? "下载" : "上传")
                               : "下载";
        int pct = -1;
        if (g_fp.xfer_total > 0) pct = (int)((g_fp.xfer_done * 100) / g_fp.xfer_total);
        if (pct > 100) pct = 100;
        char line[768];
        if (g_fp.xfer_name[0]) {
            if (pct >= 0) snprintf(line, sizeof line, "%s %s %d%%", verb, g_fp.xfer_name, pct);
            else snprintf(line, sizeof line, "%s %s", verb, g_fp.xfer_name);
        } else {
            if (pct >= 0) snprintf(line, sizeof line, "%s %d%%", verb, pct);
            else snprintf(line, sizeof line, "%s...", verb);
        }
        RECT bar = {m, top + fp_s(4), rc.right - m, top + fp_s(8)};
        HBRUSH tb = CreateSolidBrush(RGB(220, 220, 220));
        FillRect(dc, &bar, tb);
        DeleteObject(tb);
        if (pct > 0) {
            RECT fill = bar;
            fill.right = bar.left + (bar.right - bar.left) * pct / 100;
            HBRUSH fb = CreateSolidBrush(CLR_FP_ACCENT);
            FillRect(dc, &fill, fb);
            DeleteObject(fb);
        }
        RECT tr = {m, top + fp_s(10), rc.right - m - fp_s(46), rc.bottom - fp_s(2)};
        SetTextColor(dc, CLR_FP_TEXT);
        DrawTextW(dc, L"", 0, &tr, 0);
        wchar_t *wl = utf8_to_wide(line);
        DrawTextW(dc, wl ? wl : L"", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        free(wl);
        RECT cr = g_fp.cancel_rc;
        HBRUSH cb = CreateSolidBrush(g_fp.hot_cancel ? CLR_FP_HOVER_BG : RGB(247, 247, 247));
        FillRect(dc, &cr, cb);
        DeleteObject(cb);
        HPEN cp = CreatePen(PS_SOLID, 1, g_fp.hot_cancel ? CLR_FP_HOVER_BORDER : RGB(205, 205, 205));
        HGDIOBJ op = SelectObject(dc, cp);
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, cr.left, cr.top, cr.right, cr.bottom);
        SelectObject(dc, op);
        SelectObject(dc, ob);
        DeleteObject(cp);
        SetTextColor(dc, CLR_FP_TEXT);
        DrawTextW(dc, L"取消", -1, &cr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        RECT tr = {m, top + fp_s(3), rc.right - m, rc.bottom - fp_s(3)};
        const char *shown = g_fp.status[0] ? g_fp.status : "就绪";
        SetTextColor(dc, g_fp.status_err ? CLR_FP_ERR : CLR_FP_DIM);
        wchar_t *wl = utf8_to_wide(shown);
        DrawTextW(dc, wl ? wl : L"", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        free(wl);
    }
    SelectObject(dc, of);
}

/* ---------------- subclass procs ---------------- */

static LRESULT CALLBACK fp_list_sub(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    (void)id;
    (void)ref;
    if (msg == WM_CONTEXTMENU) {
        int x = (short)GET_X_LPARAM(lp);
        int y = (short)GET_Y_LPARAM(lp);
        if (x == -1 && y == -1) {
            RECT r;
            GetWindowRect(h, &r);
            x = r.left + 12;
            y = r.top + 12;
        }
        POINT pt = {x, y};
        ScreenToClient(h, &pt);
        LRESULT idx = SendMessageW(h, LB_ITEMFROMPOINT, 0, MAKELPARAM((short)pt.x, (short)pt.y));
        if (HIWORD(idx) == 0) SendMessageW(h, LB_SETCURSEL, LOWORD(idx), 0);
        InvalidateRect(h, NULL, FALSE);
        fp_invalidate_footer();
        fp_show_context_menu(x, y);
        return 0;
    }
    if (msg == WM_KEYDOWN) {
        if (wp == VK_RETURN) {
            fp_request_selected_open();
            return 0;
        }
        if (wp == VK_BACK) {
            fp_go_up();
            return 0;
        }
        if (wp == VK_F5) {
            fp_refresh();
            return 0;
        }
        if (wp == VK_DELETE) {
            fp_do_delete();
            return 0;
        }
    }
    return DefSubclassProc(h, msg, wp, lp);
}

static LRESULT CALLBACK fp_edit_sub(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    (void)id;
    (void)ref;
    if (msg == WM_KEYDOWN) {
        if (wp == VK_RETURN) {
            fp_navigate_from_edit();
            return 0;
        }
        if (wp == VK_ESCAPE) {
            fp_sync_path_edit();
            if (g_fp.list) SetFocus(g_fp.list);
            return 0;
        }
    }
    return DefSubclassProc(h, msg, wp, lp);
}

/* ---------------- worker message handling ---------------- */

static void fp_handle_msg(FMsg *m) {
    if (!m) return;
    switch (m->type) {
        case FM_LIST:
            if (m->gen != g_fp.gen) break;
            g_fp.loading = false;
            g_fp.xfer_active = false;
            fp_set_entries(m->entries, m->count, m->path);
            m->entries = NULL;
            fp_set_status("%d 个项目", m->count);
            break;
        case FM_LIST_ERR:
            if (m->gen != g_fp.gen) break;
            g_fp.loading = false;
            g_fp.xfer_active = false;
            fp_set_status_err(m->text);
            break;
        case FM_PROGRESS:
            g_fp.xfer_active = true;
            g_fp.xfer_kind = m->kind;
            str_copy(g_fp.xfer_name, sizeof g_fp.xfer_name, m->text);
            g_fp.xfer_done = m->done;
            g_fp.xfer_total = m->total;
            fp_invalidate_footer();
            break;
        case FM_EDIT_READY: {
            g_fp.xfer_active = false;
            if (m->tag != (uintptr_t)g_fp.session || !g_fp.bound) {
                DeleteFileW(m->local);
                break;
            }
            EditFile *e = fp_add_edit(m->path, m->local, m->mtime);
            if (e) {
                fp_launch_editor(e->local);
                fp_set_status("已打开编辑: %s", sftp_path_basename(m->path));
            } else {
                fp_set_status_err("打开编辑的文件过多");
            }
            break;
        }
        case FM_JOB_DONE: {
            g_fp.xfer_active = false;
            if (m->kind == FJ_EDIT_UPLOAD) {
                EditFile *e = fp_find_edit_owned(m->remote, m->tag);
                if (e) {
                    e->uploading = false;
                    e->dirty = false;
                    e->pending = false;
                    if (m->mtime) e->remote_mtime = m->mtime;
                    fp_local_attrs(e->local, &e->local_mtime, &e->local_size);
                    char dir[1024];
                    sftp_path_parent(m->remote, dir, sizeof dir);
                    const char *base = sftp_path_basename(m->remote);
                    if (g_fp.entries && base && strcmp(dir, g_fp.path) == 0) {
                        bool changed = false;
                        for (int i = 0; i < g_fp.entry_count; i++) {
                            if (strcmp(g_fp.entries[i].name, base) != 0) continue;
                            g_fp.entries[i].size = e->local_size;
                            if (m->mtime) g_fp.entries[i].mtime = (uint32_t)m->mtime;
                            changed = true;
                            break;
                        }
                        if (changed && g_fp.list) InvalidateRect(g_fp.list, NULL, FALSE);
                    }
                }
                if (m->tag == (uintptr_t)g_fp.session) fp_set_status("%s", m->text);
            } else if (m->kind == FJ_DOWNLOAD) {
                fp_set_status("%s", m->text);
            } else {
                fp_set_status("%s", m->text);
                fp_request_list(g_fp.path);
            }
            break;
        }
        case FM_JOB_ERR:
            g_fp.xfer_active = false;
            if (m->kind == FJ_EDIT_UPLOAD) {
                EditFile *e = fp_find_edit_owned(m->remote, m->tag);
                if (e) {
                    e->uploading = false;
                    e->pending = false;
                }
            }
            if (m->tag == 0 || m->tag == (uintptr_t)g_fp.session) {
                if (m->kind == FJ_EDIT_UPLOAD && strstr(m->text, "远端文件已被修改")) {
                    char hint[1100];
                    snprintf(hint, sizeof hint, "%s（右键“上传修改”可强制覆盖）", m->text);
                    fp_set_status_err(hint);
                } else {
                    fp_set_status_err(m->text);
                }
            }
            break;
        default:
            break;
    }
    fp_free_msg(m);
}

/* ---------------- window proc ---------------- */

static void fp_open_selected(void) {
    fp_request_selected_open();
}

static LRESULT CALLBACK fp_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_fp.hwnd = hwnd;
            g_fp.hot_btn = -1;
            g_fp.list = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                                        WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_OWNERDRAWFIXED |
                                            LBS_NOINTEGRALHEIGHT | WS_TABSTOP,
                                        0, 0, 100, 100, hwnd, (HMENU)(INT_PTR)IDC_FP_LIST, g_app.inst, NULL);
            g_fp.path_edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0,
                                             0, 100, 100, hwnd, (HMENU)(INT_PTR)IDC_FP_PATH, g_app.inst, NULL);
            if (g_fp.list) SetWindowSubclass(g_fp.list, fp_list_sub, 1, 0);
            if (g_fp.path_edit) SetWindowSubclass(g_fp.path_edit, fp_edit_sub, 1, 0);
            SetTimer(hwnd, FP_TIMER_POLL, 300, NULL);
            return 0;
        }
        case WM_SIZE:
            fp_layout(hwnd);
            return 0;
        case PLEX_WM_SFTP_EVENT: {
            fp_handle_msg((FMsg *)lp);
            return 0;
        }
        case WM_TIMER:
            if (wp == FP_TIMER_POLL) {
                fp_sync_binding();
                uint64_t now = now_ms();
                if (now - g_fp.last_edit_poll >= 500) {
                    g_fp.last_edit_poll = now;
                    fp_poll_edits();
                }
                return 0;
            }
            break;
        case WM_SHOWWINDOW:
            if (wp) fp_sync_binding();
            return 0;
        case WM_SETFOCUS:
            if (g_fp.list) SetFocus(g_fp.list);
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            fp_paint(hwnd, dc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEMOVE: {
            int x = GET_X_LPARAM(lp);
            int y = GET_Y_LPARAM(lp);
            int hot = -1;
            for (int i = 0; i < FP_BTN_COUNT; i++) {
                if (PtInRect(&g_fp.btn_rc[i], (POINT){x, y})) {
                    hot = i;
                    break;
                }
            }
            bool hc = g_fp.xfer_active && PtInRect(&g_fp.cancel_rc, (POINT){x, y});
            if (hot != g_fp.hot_btn || hc != g_fp.hot_cancel) {
                g_fp.hot_btn = hot;
                g_fp.hot_cancel = hc;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            if (!g_fp.tracking) {
                TRACKMOUSEEVENT tme;
                tme.cbSize = sizeof tme;
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                tme.dwHoverTime = 0;
                TrackMouseEvent(&tme);
                g_fp.tracking = true;
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            g_fp.tracking = false;
            if (g_fp.hot_btn != -1 || g_fp.hot_cancel) {
                g_fp.hot_btn = -1;
                g_fp.hot_cancel = false;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN: {
            int x = GET_X_LPARAM(lp);
            int y = GET_Y_LPARAM(lp);
            if (g_fp.xfer_active && PtInRect(&g_fp.cancel_rc, (POINT){x, y})) {
                InterlockedExchange(&g_w_cancel, 1);
                fp_set_status("正在取消...");
                return 0;
            }
            for (int i = 0; i < FP_BTN_COUNT; i++) {
                if (PtInRect(&g_fp.btn_rc[i], (POINT){x, y})) {
                    fp_btn_action(i);
                    return 0;
                }
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK:
            return 0;
        case WM_MEASUREITEM: {
            MEASUREITEMSTRUCT *mis = (MEASUREITEMSTRUCT *)lp;
            if (mis && mis->CtlID == IDC_FP_LIST) {
                mis->itemHeight = (UINT)fp_s(19);
                return TRUE;
            }
            break;
        }
        case WM_DRAWITEM: {
            DRAWITEMSTRUCT *dis = (DRAWITEMSTRUCT *)lp;
            if (!dis || dis->CtlID != IDC_FP_LIST) return FALSE;
            if (dis->itemID == (UINT)-1) return TRUE;
            int idx = (int)dis->itemData;
            RECT r = dis->rcItem;
            bool sel = (dis->itemState & ODS_SELECTED) != 0;
            bool focused = GetFocus() == g_fp.list;
            HBRUSH bg = CreateSolidBrush(sel ? (focused ? CLR_FP_SEL : CLR_FP_SEL_NOFOCUS) : RGB(255, 255, 255));
            FillRect(dis->hDC, &r, bg);
            DeleteObject(bg);
            if (idx < 0 || idx >= g_fp.entry_count || !g_fp.entries) return TRUE;
            const SftpEntry *e = &g_fp.entries[idx];
            HFONT of = (HFONT)SelectObject(dis->hDC, fp_font());
            SetBkMode(dis->hDC, TRANSPARENT);
            SetTextColor(dis->hDC, e->is_dir ? CLR_FP_DIR : CLR_FP_TEXT);
            int s = fp_s(1);
            int time_w = fp_s(106);
            int size_w = fp_s(54);
            int pad = fp_s(4);
            RECT rn = r;
            rn.left += pad;
            rn.right = r.right - size_w - time_w - pad;
            if (rn.right < rn.left) rn.right = rn.left;
            wchar_t *wn = utf8_to_wide(e->name);
            DrawTextW(dis->hDC, wn ? wn : L"", -1, &rn, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            free(wn);
            char szbuf[64] = "";
            if (!e->is_dir) sftp_format_size(e->size, szbuf, sizeof szbuf);
            wchar_t *wsz = utf8_to_wide(szbuf);
            RECT rs = r;
            rs.left = r.right - time_w - size_w;
            rs.right = r.right - time_w - fp_s(3);
            SetTextColor(dis->hDC, CLR_FP_DIM);
            DrawTextW(dis->hDC, wsz ? wsz : L"", -1, &rs, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            free(wsz);
            char tbuf[64] = "";
            sftp_format_time(e->mtime, tbuf, sizeof tbuf);
            wchar_t *wt = utf8_to_wide(tbuf);
            RECT rt = r;
            rt.left = r.right - time_w + fp_s(1);
            rt.right = r.right - pad;
            DrawTextW(dis->hDC, wt ? wt : L"", -1, &rt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            free(wt);
            (void)s;
            SelectObject(dis->hDC, of);
            return TRUE;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id == IDC_FP_LIST && code == LBN_DBLCLK) {
                fp_open_selected();
                return 0;
            }
            if (id == IDC_FP_LIST && code == LBN_SELCHANGE) {
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            break;
        }
        case WM_NCDESTROY:
            if (g_fp.list) RemoveWindowSubclass(g_fp.list, fp_list_sub, 1);
            if (g_fp.path_edit) RemoveWindowSubclass(g_fp.path_edit, fp_edit_sub, 1);
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_DESTROY:
            KillTimer(hwnd, FP_TIMER_POLL);
            g_fp.hwnd = NULL;
            g_fp.list = NULL;
            g_fp.path_edit = NULL;
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---------------- public API ---------------- */

bool filebrowser_register_class(HINSTANCE inst) {
    (void)inst;
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = fp_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = FP_CLASS;
    if (RegisterClassExW(&wc)) return true;
    return GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

HWND filebrowser_create(HWND parent) {
    if (!g_w_wake) {
        if (!g_w_cs_init) {
            InitializeCriticalSection(&g_w_cs);
            g_w_cs_init = true;
        }
        g_w_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
        unsigned tid = 0;
        g_w_thread = (HANDLE)_beginthreadex(NULL, 0, fp_worker_main, NULL, 0, &tid);
    }
    g_w_hwnd = NULL;
    HWND hwnd = CreateWindowExW(0, FP_CLASS, L"", WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 100, 100, parent, NULL, g_app.inst,
                                NULL);
    if (hwnd) g_w_hwnd = hwnd;
    return hwnd;
}

int filebrowser_width(void) {
    if (!g_app.show_filepanel || !g_fp.hwnd) return 0;
    int w = MulDiv(320, g_app.dpi > 0 ? g_app.dpi : 96, 96);
    return w;
}

void filebrowser_toggle(void) {
    g_app.show_filepanel = !g_app.show_filepanel;
    if (g_app.cfg) g_app.cfg->show_filepanel = g_app.show_filepanel;
    App_SaveConfig();
    App_Layout();
    App_UpdateMenuChecks();
    App_RefreshChrome();
}

void filebrowser_on_session_destroy(Session *s) {
    if (!s) return;
    fp_remove_edits_for((uintptr_t)s);
    if (g_fp.session == s) {
        fp_reset_state();
        g_fp.pane = NULL;
        g_fp.session = NULL;
    }
}

void filebrowser_on_pane_destroy(Pane *p) {
    if (!p) return;
    if (p->session) filebrowser_on_session_destroy(p->session);
    if (g_fp.pane == p) {
        fp_reset_state();
        g_fp.pane = NULL;
        g_fp.session = NULL;
    }
}

void filebrowser_apply_fonts(void) {
    if (g_fp.hwnd) {
        if (g_fp.list) SendMessageW(g_fp.list, WM_SETFONT, (WPARAM)fp_font(), TRUE);
        if (g_fp.path_edit) SendMessageW(g_fp.path_edit, WM_SETFONT, (WPARAM)fp_font(), TRUE);
        fp_layout(g_fp.hwnd);
    }
}

void filebrowser_shutdown(void) {
    if (g_fp.hwnd) {
        KillTimer(g_fp.hwnd, FP_TIMER_POLL);
        g_fp.hwnd = NULL;
    }
    g_w_hwnd = NULL;
    bool exited = true;
    if (g_w_thread) {
        InterlockedExchange(&g_w_cancel, 1);
        InterlockedExchange(&g_w_quit, 1);
        if (g_w_wake) SetEvent(g_w_wake);
        exited = WaitForSingleObject(g_w_thread, 5000) == WAIT_OBJECT_0;
        CloseHandle(g_w_thread);
        g_w_thread = NULL;
    }
    if (!exited) {
        /* Worker still blocked in a network call; let the OS reclaim it at process exit. */
        fp_clear_entries();
        g_fp.edit_count = 0;
        return;
    }
    if (g_w_wake) {
        CloseHandle(g_w_wake);
        g_w_wake = NULL;
    }
    /* Drain jobs that were queued but never processed. */
    for (;;) {
        FJob *j = g_w_head;
        if (!j) break;
        g_w_head = j->next;
        if (j->conn) sftp_conn_free(j->conn);
        free(j);
    }
    g_w_tail = NULL;
    fp_clear_entries();
    g_fp.edit_count = 0;
    if (g_w_cs_init) {
        DeleteCriticalSection(&g_w_cs);
        g_w_cs_init = false;
    }
}
