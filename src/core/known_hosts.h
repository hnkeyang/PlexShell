#ifndef PLEX_KNOWN_HOSTS_H
#define PLEX_KNOWN_HOSTS_H

#include "core/util.h"

typedef enum {
    KH_OK = 0,
    KH_UNKNOWN = 1,
    KH_MISMATCH = 2,
    KH_ERROR = 3
} KhResult;

/* Computes "SHA256:<base64-no-pad>" for a host key blob. Caller frees. */
char *known_hosts_fingerprint(const unsigned char *key, size_t keylen);
KhResult known_hosts_check(const char *host, int port, const unsigned char *key, size_t keylen,
                           const char *algo, char *fingerprint_out, size_t fp_cap);
bool known_hosts_add(const char *host, int port, const unsigned char *key, size_t keylen,
                     const char *algo, char *err, size_t err_cap);
wchar_t *known_hosts_file_path(void);

#endif
