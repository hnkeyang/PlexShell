#ifndef PLEX_PING_H
#define PLEX_PING_H

#include "core/util.h"

#define PLEX_PING_DEFAULT_COUNT 4
#define PLEX_PING_DEFAULT_TIMEOUT_MS 1000
#define PLEX_PING_MIN_COUNT 1
#define PLEX_PING_MAX_COUNT 50
#define PLEX_PING_MIN_TIMEOUT_MS 100
#define PLEX_PING_MAX_TIMEOUT_MS 10000

typedef struct {
    char host[256];
    int count;      /* number of echo requests (1..PLEX_PING_MAX_COUNT) */
    int timeout_ms; /* per-request receive timeout */
} PingOptions;

/* Parse arguments of the local-shell ping command:
     ping [-n count | -c count] [-w timeout_ms] <host>
   Returns false and fills err (UTF-8, no trailing CRLF) on invalid input. */
bool ping_parse_args(const char *args, PingOptions *out, char *err, size_t err_cap);

/* Output callback receiving UTF-8 text chunks (lines already end with CRLF). */
typedef void (*PingLineFn)(void *ctx, const char *text);

/* Resolve host (IPv4) and send ICMP echo requests. Stops early when cancel_event
   is signaled. Returns true if at least one echo reply was received. */
bool ping_run(const PingOptions *opts, HANDLE cancel_event, PingLineFn on_line, void *ctx);

#endif
