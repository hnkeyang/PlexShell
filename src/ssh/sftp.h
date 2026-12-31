#ifndef PLEX_SFTP_H
#define PLEX_SFTP_H

#include "ssh/session.h"

#include <libssh2.h>
#include <libssh2_sftp.h>

typedef struct SshShared SshShared;

/* An SFTP connection bound to a session's shared SSH transport. Holds one
   reference on SshShared; all libssh2 calls are serialized by sh->cs. */
typedef struct SftpConn {
    SshShared *sh;
    LIBSSH2_SFTP *sftp;
} SftpConn;

typedef struct {
    char name[512];
    uint64_t size;
    uint32_t mtime;
    uint32_t mode;
    bool is_dir;
    bool is_link;
} SftpEntry;

/* Take a shared-connection reference from a connected SSH session.
   Returns NULL when the session is not a connected SSH session. */
SftpConn *session_sftp_ref(Session *s);
void sftp_conn_free(SftpConn *c);

bool sftp_conn_open(SftpConn *c, char *err, size_t cap);
void sftp_conn_close(SftpConn *c);
bool sftp_conn_is_dead(SftpConn *c);

bool sftp_realpath(SftpConn *c, const char *path, char *out, size_t cap, char *err, size_t ecap);
bool sftp_list(SftpConn *c, const char *path, SftpEntry **out, int *count, char *err, size_t cap);
bool sftp_stat_path(SftpConn *c, const char *path, uint64_t *size, uint32_t *mtime, uint32_t *mode, char *err,
                    size_t cap);

typedef void (*SftpXferProgress)(void *ctx, uint64_t done, uint64_t total);
bool sftp_download(SftpConn *c, const char *remote, const wchar_t *local, uint64_t *out_mtime,
                   SftpXferProgress prog, void *ctx, volatile LONG *cancel, char *err, size_t cap);
bool sftp_upload(SftpConn *c, const wchar_t *local, const char *remote, bool check_conflict, uint32_t expect_mtime,
                 SftpXferProgress prog, void *ctx, volatile LONG *cancel, char *err, size_t cap);
bool sftp_mkdir(SftpConn *c, const char *path, char *err, size_t cap);
bool sftp_remove(SftpConn *c, const char *path, bool is_dir, char *err, size_t cap);
bool sftp_rename(SftpConn *c, const char *oldpath, const char *newpath, char *err, size_t cap);

/* Bridge implemented in session.c so this module can serialize libssh2 work
   on the shared transport without depending on its private layout. */
void shared_lock(SshShared *sh);
void shared_unlock(SshShared *sh);
bool shared_dead_locked(SshShared *sh);
void shared_mark_dead(SshShared *sh, int state, const char *text);
void shared_enter_blocking_locked(SshShared *sh, int timeout_ms);
void shared_leave_blocking_locked(SshShared *sh);
LIBSSH2_SESSION *shared_ssh_locked(SshShared *sh);
void session_shared_unref(SshShared *sh);

#endif
