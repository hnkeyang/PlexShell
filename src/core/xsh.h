#ifndef PLEX_XSH_H
#define PLEX_XSH_H

#include "core/config.h"
#include "core/util.h"

#define PLEX_SESSION_FORMAT_VERSION "0.1.0"
#define PLEX_SESSION_DESCRIPTION "PlexShell session file"

#define XSH_LOAD_ERROR (-1)
#define XSH_LOAD_SKIP  0
#define XSH_LOAD_OK    1

/* Load an Xshell/PlexShell .xsh session file. Returns XSH_LOAD_SKIP for
   unsupported protocols (SERIAL/RLOGIN/...), XSH_LOAD_ERROR on I/O/parse
   failures, XSH_LOAD_OK on success. *id_added_out is set when a new stable
   session id had to be generated (caller may persist it). */
int xsh_profile_load(const wchar_t *path, Profile *p, bool *id_added_out);

/* Write a profile to .xsh. If seed_path is non-NULL and readable the existing
   document is patched in place (preserving unknown keys/lines); otherwise a
   fresh PlexShell/Xshell-compatible template is used. prefer_utf8 forces UTF-8
   output, otherwise ANSI (CP_ACP) is used unless characters are unrepresentable. */
bool xsh_profile_write(const wchar_t *path, const Profile *p, bool prefer_utf8, const wchar_t *seed_path, StrBuf *err);

/* Xshell-compatible password encryption (RC4 + SHA256 checksum, version 5.2
   key derivation from the current Windows user SID). Password is written to the
   standard [CONNECTION:AUTHENTICATION] Password=/Passphrase= fields. */
bool xsh_password_encrypt(const char *plain, char *b64_out, size_t cap);
bool xsh_password_decrypt(const char *b64, char *plain_out, size_t cap);
/* Explicit SID/user variants (mostly for tests / migration). */
bool xsh_password_decrypt_with(const char *b64, const char *sid, const char *user, char *plain_out, size_t cap);

bool xsh_name_is_valid(const char *name, StrBuf *err);
bool xsh_folder_is_valid(const char *folder, StrBuf *err);
void xsh_normalize_folder(char *folder, size_t cap);

#endif
