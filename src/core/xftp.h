#ifndef PLEX_XFTP_H
#define PLEX_XFTP_H

#include "core/config.h"
#include "core/util.h"

/* External Xftp integration: write a temporary Xftp session (.xfp) carrying the
   encrypted password (no secret on the command line), then launch Xftp with the
   file path. Xftp 5+ recognizes the path argument and opens the SFTP session. */

/* Locate an installed Xftp executable (App Paths, NetSarang registry, Program Files). */
bool xftp_find_exe(wchar_t *out, size_t cap);

/* Build .xfp text for an SSH profile. password may be NULL to use the saved
   password from the profile; pass "" for no password. Returns false for
   non-SSH profiles or missing host. */
bool xftp_session_text(const Profile *p, const char *password, StrBuf *out);

/* Create a unique temporary .xfp under %TEMP%\PlexShell\xftp\<unique>\<name>.xfp.
   file_out is the .xfp path, dir_out is the unique directory to remove later. */
bool xftp_write_temp_session(const Profile *p, const char *password, wchar_t *file_out, size_t file_cap,
                             wchar_t *dir_out, size_t dir_cap, char *err, size_t err_cap);

/* Write the temporary .xfp and launch Xftp with it. On success cleanup_dir
   receives the temporary directory that should be removed after Xftp has read
   the session file (see xftp_remove_temp_dir). */
bool xftp_open_session(const Profile *p, const char *password, wchar_t *cleanup_dir, size_t cleanup_cap,
                       char *err, size_t err_cap);

/* Best-effort recursive removal of a temporary Xftp session directory. */
void xftp_remove_temp_dir(const wchar_t *dir);

/* Remove stale temporary session directories left by earlier crashed runs. */
void xftp_cleanup_stale(void);

/* Sanitize a session name into a valid .xfp file stem (Xftp tab title). */
void xftp_sanitize_name(const char *name, wchar_t *out, size_t cap);

#endif
