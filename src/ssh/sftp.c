#include "ssh/sftp.h"
#include "core/sftp_util.h"
#include "core/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>


#define SFTP_XFER_CHUNK 32768
#define SFTP_BLOCK_TIMEOUT_MS 15000

static const char *sftp_error_text(unsigned long code) {
    switch (code) {
        case LIBSSH2_FX_NO_SUCH_FILE:
        case LIBSSH2_FX_NO_SUCH_PATH:
            return "文件或目录不存在";
        case LIBSSH2_FX_PERMISSION_DENIED:
        case LIBSSH2_FX_WRITE_PROTECT:
            return "权限不足";
        case LIBSSH2_FX_FILE_ALREADY_EXISTS:
            return "目标已存在";
        case LIBSSH2_FX_DIR_NOT_EMPTY:
            return "目录不为空";
        case LIBSSH2_FX_NOT_A_DIRECTORY:
            return "不是目录";
        case LIBSSH2_FX_OP_UNSUPPORTED:
            return "服务器不支持该操作";
        case LIBSSH2_FX_NO_SPACE_ON_FILESYSTEM:
        case LIBSSH2_FX_QUOTA_EXCEEDED:
            return "远端存储空间不足";
        case LIBSSH2_FX_CONNECTION_LOST:
        case LIBSSH2_FX_NO_CONNECTION:
            return "连接已断开";
        default:
            return "SFTP 操作失败";
    }
}

static void sftp_set_error(SftpConn *c, const char *what, char *err, size_t cap) {
    if (!err || cap == 0) return;
    unsigned long code = c && c->sftp ? libssh2_sftp_last_error(c->sftp) : 0;
    if (code != LIBSSH2_FX_OK) {
        snprintf(err, cap, "%s: %s (%lu)", what, sftp_error_text(code), code);
    } else {
        snprintf(err, cap, "%s: 未知错误", what);
    }
}

static bool sftp_begin(SftpConn *c, int timeout_ms, char *err, size_t cap) {
    if (!c || !c->sh) {
        if (err && cap) str_copy(err, cap, "未连接 SFTP");
        return false;
    }
    shared_lock(c->sh);
    if (shared_dead_locked(c->sh) || !shared_ssh_locked(c->sh)) {
        shared_unlock(c->sh);
        if (err && cap) str_copy(err, cap, "SSH 连接已断开");
        return false;
    }
    shared_enter_blocking_locked(c->sh, timeout_ms);
    return true;
}

static void sftp_end(SftpConn *c) {
    if (!c || !c->sh) return;
    shared_leave_blocking_locked(c->sh);
    shared_unlock(c->sh);
}

bool sftp_conn_is_dead(SftpConn *c) {
    if (!c || !c->sh) return true;
    shared_lock(c->sh);
    bool dead = shared_dead_locked(c->sh) || !shared_ssh_locked(c->sh);
    shared_unlock(c->sh);
    return dead;
}

void sftp_conn_close(SftpConn *c) {
    if (!c || !c->sftp) return;
    LIBSSH2_SFTP *sftp = c->sftp;
    c->sftp = NULL;
    if (!c->sh) return;
    shared_lock(c->sh);
    if (shared_ssh_locked(c->sh)) {
        shared_enter_blocking_locked(c->sh, 1000);
        libssh2_sftp_shutdown(sftp);
        shared_leave_blocking_locked(c->sh);
    }
    shared_unlock(c->sh);
}

void sftp_conn_free(SftpConn *c) {
    if (!c) return;
    sftp_conn_close(c);
    if (c->sh) session_shared_unref(c->sh);
    c->sh = NULL;
    free(c);
}

bool sftp_conn_open(SftpConn *c, char *err, size_t cap) {
    if (!c) {
        if (err && cap) str_copy(err, cap, "未连接 SFTP");
        return false;
    }
    if (c->sftp) return true;
    if (!sftp_begin(c, SFTP_BLOCK_TIMEOUT_MS, err, cap)) return false;
    c->sftp = libssh2_sftp_init(shared_ssh_locked(c->sh));
    if (!c->sftp) {
        if (err && cap) {
            LIBSSH2_SESSION *ssh = shared_ssh_locked(c->sh);
            int en = ssh ? libssh2_session_last_errno(ssh) : 0;
            if (en == LIBSSH2_ERROR_TIMEOUT) str_copy(err, cap, "初始化 SFTP 会话超时");
            else if (en == LIBSSH2_ERROR_AUTHENTICATION_FAILED) str_copy(err, cap, "SFTP 认证失败");
            else snprintf(err, cap, "无法初始化 SFTP 会话（远端可能未启用 sftp 子系统，错误 %d）", en);
        }
        sftp_end(c);
        return false;
    }
    sftp_end(c);
    return true;
}

bool sftp_realpath(SftpConn *c, const char *path, char *out, size_t cap, char *err, size_t ecap) {
    if (!out || cap == 0) return false;
    out[0] = 0;
    if (!sftp_conn_open(c, err, ecap)) return false;
    char in[1024];
    str_copy(in, sizeof in, path && path[0] ? path : ".");
    if (!sftp_begin(c, SFTP_BLOCK_TIMEOUT_MS, err, ecap)) return false;
    char buf[1024];
    memset(buf, 0, sizeof buf);
    int rc = libssh2_sftp_realpath(c->sftp, in, buf, sizeof buf - 1);
    if (rc <= 0) {
        sftp_set_error(c, "无法解析路径", err, ecap);
        sftp_end(c);
        sftp_conn_close(c);
        return false;
    }
    sftp_path_normalize(buf, out, cap);
    sftp_end(c);
    return true;
}

static int sftp_entry_cmp(const void *a, const void *b) {
    const SftpEntry *ea = (const SftpEntry *)a;
    const SftpEntry *eb = (const SftpEntry *)b;
    if (ea->is_dir != eb->is_dir) return ea->is_dir ? -1 : 1;
    return _stricmp(ea->name, eb->name);
}

bool sftp_list(SftpConn *c, const char *path, SftpEntry **out, int *count, char *err, size_t cap) {
    if (!out || !count) return false;
    *out = NULL;
    *count = 0;
    if (!sftp_conn_open(c, err, cap)) return false;
    char norm[1024];
    sftp_path_normalize(path && path[0] ? path : "/", norm, sizeof norm);
    if (!sftp_begin(c, SFTP_BLOCK_TIMEOUT_MS, err, cap)) return false;
    LIBSSH2_SFTP_HANDLE *h = libssh2_sftp_open_ex(c->sftp, norm, (unsigned int)strlen(norm), 0, 0,
                                                  LIBSSH2_SFTP_OPENDIR);
    if (!h) {
        sftp_set_error(c, "无法打开目录", err, cap);
        sftp_end(c);
        sftp_conn_close(c);
        return false;
    }
    SftpEntry *arr = NULL;
    int n = 0, capn = 0;
    bool failed = false;
    char name[512];
    char longentry[1024];
    for (;;) {
        LIBSSH2_SFTP_ATTRIBUTES attrs;
        memset(&attrs, 0, sizeof attrs);
        name[0] = 0;
        longentry[0] = 0;
        int rc = libssh2_sftp_readdir_ex(h, name, sizeof name, longentry, sizeof longentry, &attrs);
        if (rc == 0) break;
        if (rc < 0) {
            failed = true;
            break;
        }
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        if (n == capn) {
            capn = capn ? capn * 2 : 64;
            arr = xrealloc(arr, (size_t)capn * sizeof *arr);
        }
        SftpEntry *e = &arr[n++];
        memset(e, 0, sizeof *e);
        str_copy(e->name, sizeof e->name, name);
        e->size = (attrs.flags & LIBSSH2_SFTP_ATTR_SIZE) ? (uint64_t)attrs.filesize : 0;
        e->mtime = (attrs.flags & LIBSSH2_SFTP_ATTR_ACMODTIME) ? (uint32_t)attrs.mtime : 0;
        e->mode = (attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) ? (uint32_t)attrs.permissions : 0;
        e->is_dir = LIBSSH2_SFTP_S_ISDIR(attrs.permissions);
        e->is_link = LIBSSH2_SFTP_S_ISLNK(attrs.permissions);
        if (!(attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) && longentry[0]) {
            e->is_dir = longentry[0] == 'd';
            e->is_link = longentry[0] == 'l';
        }
    }
    libssh2_sftp_close_handle(h);
    if (failed) sftp_set_error(c, "读取目录失败", err, cap);
    sftp_end(c);
    if (failed) {
        free(arr);
        sftp_conn_close(c);
        return false;
    }
    if (n > 1) qsort(arr, (size_t)n, sizeof *arr, sftp_entry_cmp);
    *out = arr;
    *count = n;
    return true;
}

static bool sftp_stat_locked(SftpConn *c, const char *path, uint64_t *size, uint32_t *mtime, uint32_t *mode) {
    LIBSSH2_SFTP_ATTRIBUTES attrs;
    memset(&attrs, 0, sizeof attrs);
    if (libssh2_sftp_stat_ex(c->sftp, path, (unsigned int)strlen(path), LIBSSH2_SFTP_STAT, &attrs) != 0) return false;
    if (size) *size = (attrs.flags & LIBSSH2_SFTP_ATTR_SIZE) ? (uint64_t)attrs.filesize : 0;
    if (mtime) *mtime = (attrs.flags & LIBSSH2_SFTP_ATTR_ACMODTIME) ? (uint32_t)attrs.mtime : 0;
    if (mode) *mode = (attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) ? (uint32_t)attrs.permissions : 0;
    return true;
}

bool sftp_stat_path(SftpConn *c, const char *path, uint64_t *size, uint32_t *mtime, uint32_t *mode, char *err,
                    size_t cap) {
    if (!sftp_conn_open(c, err, cap)) return false;
    char norm[1024];
    sftp_path_normalize(path, norm, sizeof norm);
    if (!sftp_begin(c, SFTP_BLOCK_TIMEOUT_MS, err, cap)) return false;
    bool ok = sftp_stat_locked(c, norm, size, mtime, mode);
    if (!ok) sftp_set_error(c, "无法读取文件属性", err, cap);
    sftp_end(c);
    return ok;
}

static bool ensure_parent_dir_w(const wchar_t *filepath) {
    wchar_t dir[1024];
    wcsncpy(dir, filepath, 1023);
    dir[1023] = 0;
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (!slash) return true;
    *slash = 0;
    if (dir[0] == 0) return true;
    return win_ensure_dir(dir);
}

static bool local_write_all(HANDLE h, const unsigned char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        DWORD wn = 0;
        if (!WriteFile(h, buf + off, (DWORD)(len - off), &wn, NULL) || wn == 0) return false;
        off += wn;
    }
    return true;
}

bool sftp_download(SftpConn *c, const char *remote, const wchar_t *local, uint64_t *out_mtime,
                   SftpXferProgress prog, void *ctx, volatile LONG *cancel, char *err, size_t cap) {
    if (!out_mtime) {
        uint64_t dummy = 0;
        out_mtime = &dummy;
    }
    *out_mtime = 0;
    if (!sftp_conn_open(c, err, cap)) return false;
    char norm[1024];
    sftp_path_normalize(remote, norm, sizeof norm);
    uint64_t total = 0;
    uint32_t mt = 0;
    uint32_t mode = 0;
    if (!sftp_begin(c, SFTP_BLOCK_TIMEOUT_MS, err, cap)) return false;
    bool have_stat = sftp_stat_locked(c, norm, &total, &mt, &mode);
    LIBSSH2_SFTP_HANDLE *h = NULL;
    if (have_stat) {
        h = libssh2_sftp_open_ex(c->sftp, norm, (unsigned int)strlen(norm), LIBSSH2_FXF_READ, 0,
                                 LIBSSH2_SFTP_OPENFILE);
        if (!h) sftp_set_error(c, "无法打开远端文件", err, cap);
    } else {
        /* The stat may fail on some servers; fall back to opening directly. */
        h = libssh2_sftp_open_ex(c->sftp, norm, (unsigned int)strlen(norm), LIBSSH2_FXF_READ, 0,
                                 LIBSSH2_SFTP_OPENFILE);
        if (!h) sftp_set_error(c, "无法打开远端文件", err, cap);
    }
    sftp_end(c);
    if (!h) {
        sftp_conn_close(c);
        return false;
    }
    if (!ensure_parent_dir_w(local)) {
        str_copy(err, cap, "无法创建本地目录");
        sftp_begin(c, 2000, NULL, 0);
        libssh2_sftp_close_handle(h);
        sftp_end(c);
        return false;
    }
    wchar_t part[1024];
    _snwprintf(part, 1024, L"%ls.part", local);
    part[1023] = 0;
    HANDLE fh = CreateFileW(part, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (fh == INVALID_HANDLE_VALUE) {
        snprintf(err, cap, "无法创建本地文件（错误 %lu）", (unsigned long)GetLastError());
        sftp_begin(c, 2000, NULL, 0);
        libssh2_sftp_close_handle(h);
        sftp_end(c);
        return false;
    }
    unsigned char *buf = xmalloc(SFTP_XFER_CHUNK);
    uint64_t done = 0;
    bool ok = true;
    bool cancelled = false;
    for (;;) {
        if (cancel && InterlockedCompareExchange(cancel, 1, 1)) {
            cancelled = true;
            ok = false;
            break;
        }
        if (!sftp_begin(c, SFTP_BLOCK_TIMEOUT_MS, err, cap)) {
            ok = false;
            break;
        }
        ssize_t rd = libssh2_sftp_read(h, (char *)buf, SFTP_XFER_CHUNK);
        if (rd < 0) {
            sftp_set_error(c, "读取远端文件失败", err, cap);
            sftp_end(c);
            ok = false;
            break;
        }
        sftp_end(c);
        if (rd == 0) break;
        if (!local_write_all(fh, buf, (size_t)rd)) {
            snprintf(err, cap, "写入本地文件失败（错误 %lu）", (unsigned long)GetLastError());
            ok = false;
            break;
        }
        done += (uint64_t)rd;
        if (total > 0 && done > total) total = done;
        if (prog) prog(ctx, done, total > 0 ? total : done);
    }
    free(buf);
    CloseHandle(fh);
    if (ok && !cancelled) {
        if (sftp_begin(c, 3000, NULL, 0)) {
            libssh2_sftp_close_handle(h);
            sftp_end(c);
        } else {
            cancelled = true;
            ok = false;
        }
    } else {
        if (sftp_begin(c, 2000, NULL, 0)) {
            libssh2_sftp_close_handle(h);
            sftp_end(c);
        }
    }
    if (!ok) {
        DeleteFileW(part);
        if (cancelled) str_copy(err, cap, "传输已取消");
        if (cancel && InterlockedCompareExchange(cancel, 1, 1)) str_copy(err, cap, "传输已取消");
        sftp_conn_close(c);
        return false;
    }
    if (!MoveFileExW(part, local, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        snprintf(err, cap, "无法写入本地文件（错误 %lu）", (unsigned long)GetLastError());
        DeleteFileW(part);
        return false;
    }
    *out_mtime = mt;
    if (prog) prog(ctx, done, done);
    return true;
}

bool sftp_upload(SftpConn *c, const wchar_t *local, const char *remote, bool check_conflict, uint32_t expect_mtime,
                 SftpXferProgress prog, void *ctx, volatile LONG *cancel, char *err, size_t cap) {
    if (!sftp_conn_open(c, err, cap)) return false;
    char norm[1024];
    sftp_path_normalize(remote, norm, sizeof norm);
    HANDLE fh = CreateFileW(local, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (fh == INVALID_HANDLE_VALUE) {
        snprintf(err, cap, "无法读取本地文件（错误 %lu）", (unsigned long)GetLastError());
        return false;
    }
    LARGE_INTEGER li;
    uint64_t total = 0;
    if (GetFileSizeEx(fh, &li)) total = (uint64_t)li.QuadPart;

    if (check_conflict) {
        uint32_t remote_mt = 0;
        bool have = false;
        if (sftp_begin(c, SFTP_BLOCK_TIMEOUT_MS, err, cap)) {
            have = sftp_stat_locked(c, norm, NULL, &remote_mt, NULL);
            sftp_end(c);
        }
        if (have && expect_mtime != 0 && remote_mt != expect_mtime) {
            CloseHandle(fh);
            str_copy(err, cap, "远端文件已被修改，未上传");
            return false;
        }
    }

    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s.plex_tmp", norm);
    LIBSSH2_SFTP_HANDLE *h = NULL;
    if (!sftp_begin(c, SFTP_BLOCK_TIMEOUT_MS, err, cap)) {
        CloseHandle(fh);
        return false;
    }
    h = libssh2_sftp_open_ex(c->sftp, tmp, (unsigned int)strlen(tmp),
                             LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | LIBSSH2_FXF_TRUNC, 0644, LIBSSH2_SFTP_OPENFILE);
    if (!h) sftp_set_error(c, "无法创建远端文件", err, cap);
    sftp_end(c);
    if (!h) {
        CloseHandle(fh);
        sftp_conn_close(c);
        return false;
    }
    unsigned char *buf = xmalloc(SFTP_XFER_CHUNK);
    uint64_t done = 0;
    bool ok = true;
    bool cancelled = false;
    for (;;) {
        if (cancel && InterlockedCompareExchange(cancel, 1, 1)) {
            cancelled = true;
            ok = false;
            break;
        }
        DWORD rn = 0;
        if (!ReadFile(fh, buf, SFTP_XFER_CHUNK, &rn, NULL)) {
            snprintf(err, cap, "读取本地文件失败（错误 %lu）", (unsigned long)GetLastError());
            ok = false;
            break;
        }
        if (rn == 0) break;
        if (!sftp_begin(c, SFTP_BLOCK_TIMEOUT_MS, err, cap)) {
            ok = false;
            break;
        }
        size_t off = 0;
        while (off < rn) {
            ssize_t wr = libssh2_sftp_write(h, (const char *)buf + off, (size_t)rn - off);
            if (wr <= 0) {
                sftp_set_error(c, "写入远端文件失败", err, cap);
                ok = false;
                break;
            }
            off += (size_t)wr;
        }
        sftp_end(c);
        if (!ok) break;
        done += rn;
        if (prog) prog(ctx, done, total > done ? total : done);
    }
    free(buf);
    CloseHandle(fh);
    if (sftp_begin(c, 3000, NULL, 0)) {
        libssh2_sftp_close_handle(h);
        sftp_end(c);
    }
    if (!ok) {
        if (sftp_begin(c, 3000, NULL, 0)) {
            libssh2_sftp_unlink_ex(c->sftp, tmp, (unsigned int)strlen(tmp));
            sftp_end(c);
        }
        if (cancelled || (cancel && InterlockedCompareExchange(cancel, 1, 1))) str_copy(err, cap, "传输已取消");
        sftp_conn_close(c);
        return false;
    }
    /* Replace the destination atomically when the server supports it. */
    bool renamed = false;
    if (sftp_begin(c, SFTP_BLOCK_TIMEOUT_MS, err, cap)) {
        int rc = libssh2_sftp_rename_ex(c->sftp, tmp, (unsigned int)strlen(tmp), norm, (unsigned int)strlen(norm),
                                        LIBSSH2_SFTP_RENAME_OVERWRITE | LIBSSH2_SFTP_RENAME_ATOMIC |
                                            LIBSSH2_SFTP_RENAME_NATIVE);
        if (rc != 0) {
            libssh2_sftp_unlink_ex(c->sftp, norm, (unsigned int)strlen(norm));
            rc = libssh2_sftp_rename_ex(c->sftp, tmp, (unsigned int)strlen(tmp), norm, (unsigned int)strlen(norm),
                                        0);
        }
        renamed = rc == 0;
        if (!renamed) sftp_set_error(c, "无法保存远端文件", err, cap);
        sftp_end(c);
    }
    if (!renamed) {
        if (sftp_begin(c, 2000, NULL, 0)) {
            libssh2_sftp_unlink_ex(c->sftp, tmp, (unsigned int)strlen(tmp));
            sftp_end(c);
        }
        return false;
    }
    if (prog) prog(ctx, done, done);
    return true;
}

bool sftp_mkdir(SftpConn *c, const char *path, char *err, size_t cap) {
    if (!sftp_conn_open(c, err, cap)) return false;
    char norm[1024];
    sftp_path_normalize(path, norm, sizeof norm);
    if (!sftp_begin(c, SFTP_BLOCK_TIMEOUT_MS, err, cap)) return false;
    int rc = libssh2_sftp_mkdir_ex(c->sftp, norm, (unsigned int)strlen(norm), 0755);
    if (rc != 0) sftp_set_error(c, "无法新建文件夹", err, cap);
    sftp_end(c);
    return rc == 0;
}

bool sftp_remove(SftpConn *c, const char *path, bool is_dir, char *err, size_t cap) {
    if (!sftp_conn_open(c, err, cap)) return false;
    char norm[1024];
    sftp_path_normalize(path, norm, sizeof norm);
    if (!sftp_begin(c, SFTP_BLOCK_TIMEOUT_MS, err, cap)) return false;
    int rc;
    if (is_dir) rc = libssh2_sftp_rmdir_ex(c->sftp, norm, (unsigned int)strlen(norm));
    else rc = libssh2_sftp_unlink_ex(c->sftp, norm, (unsigned int)strlen(norm));
    if (rc != 0) sftp_set_error(c, is_dir ? "无法删除目录" : "无法删除文件", err, cap);
    sftp_end(c);
    return rc == 0;
}

bool sftp_rename(SftpConn *c, const char *oldpath, const char *newpath, char *err, size_t cap) {
    if (!sftp_conn_open(c, err, cap)) return false;
    char a[1024];
    char b[1024];
    sftp_path_normalize(oldpath, a, sizeof a);
    sftp_path_normalize(newpath, b, sizeof b);
    if (!sftp_begin(c, SFTP_BLOCK_TIMEOUT_MS, err, cap)) return false;
    int rc = libssh2_sftp_rename_ex(c->sftp, a, (unsigned int)strlen(a), b, (unsigned int)strlen(b),
                                    LIBSSH2_SFTP_RENAME_OVERWRITE);
    if (rc != 0) sftp_set_error(c, "无法重命名", err, cap);
    sftp_end(c);
    return rc == 0;
}
