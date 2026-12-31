#ifndef PLEX_SFTP_UTIL_H
#define PLEX_SFTP_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

/* POSIX remote path normalization (collapse //, resolve . and .., absolute). */
void sftp_path_normalize(const char *in, char *out, size_t cap);
void sftp_path_join(const char *dir, const char *name, char *out, size_t cap);
void sftp_path_parent(const char *path, char *out, size_t cap);
const char *sftp_path_basename(const char *path);

/* Display helpers for the file browser. */
void sftp_format_mode(uint32_t mode, char *out, size_t cap);
void sftp_format_size(uint64_t bytes, char *out, size_t cap);
void sftp_format_time(uint32_t mtime, char *out, size_t cap);

/* Locate an external editor for remote files. Returns 1 = configured path,
   2 = Notepad++ auto-detected, 0 = none found (caller falls back to the
   shell's file association). */
int sftp_editor_find(const char *configured_utf8, wchar_t *out, size_t cap);

/* Local working copy path for editing a remote file:
   %LOCALAPPDATA%\PlexShell\edit\<profile>\<hash>\<basename>. */
void sftp_edit_local_path(const char *profile_id, const char *remote_path, wchar_t *out, size_t cap);

/* Sanitize a single file name for local Windows filesystems (UTF-8 in/out). */
void sftp_sanitize_filename(const char *in, char *out, size_t cap);

#endif
