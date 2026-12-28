#ifndef PLEX_LOGIN_SCRIPT_H
#define PLEX_LOGIN_SCRIPT_H

#include "core/config.h"

typedef void (*LoginSendFn)(void *ctx, const char *data, size_t len);

typedef struct {
    int next_rule;
    char buf[512];
    size_t len;
    size_t max_expect;
    bool done;
} LoginMatcher;

void login_matcher_reset(LoginMatcher *m, const Profile *p);
void login_matcher_feed(LoginMatcher *m, const Profile *p, const char *data, size_t len, LoginSendFn send_fn,
                        void *ctx);

/* Read a command script file (UTF-8 / UTF-8 BOM / UTF-16 LE BOM). Caller frees. */
char *login_script_read_file(const char *path_utf8, size_t *len_out);
/* Return the next non-empty, non-'#' line from *cursor; advances cursor. */
bool login_script_next_command(const char **cursor, char *out, size_t cap);

#endif
