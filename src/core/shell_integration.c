#include "core/shell_integration.h"

#include <string.h>

const char PLEX_SHELL_INTEGRATION_CMD[] =
    "if [ -n \"$BASH_VERSION\" ]; then "
    "__plex_pc(){ local r=$?; printf '\\033]133;D;%d\\007' \"$r\"; return $r; }; "
    "PROMPT_COMMAND=\"__plex_pc${PROMPT_COMMAND:+;$PROMPT_COMMAND}\"; "
    "PS0='\\e]133;C\\a'\"$PS0\"; "
    "elif [ -n \"$ZSH_VERSION\" ]; then "
    "__plex_pc(){ local r=$?; printf '\\033]133;D;%d\\007' \"$r\"; }; "
    "__plex_pe(){ printf '\\033]133;C\\007'; }; "
    "precmd_functions+=(__plex_pc); preexec_functions+=(__plex_pe); "
    "fi; printf '\\r\\033[K'";

void shell_intro_filter_reset(ShellIntroFilter *f) {
    if (!f) return;
    f->cmd_len = 0;
    f->pos = 0;
    f->state = 0;
    f->nl = 0;
    f->wrap_pending = 0;
    f->wrap_dup = 0;
    f->hold_pending = 0;
    f->hold_byte = 0;
    f->deadline_ms = 0;
}

void shell_intro_filter_begin(ShellIntroFilter *f, const char *cmd, uint64_t now_ms, uint64_t timeout_ms) {
    if (!f) return;
    f->cmd[0] = 0;
    f->cmd_len = 0;
    size_t n = cmd ? strlen(cmd) : 0;
    if (n >= sizeof f->cmd) n = sizeof f->cmd - 1;
    if (n) memcpy(f->cmd, cmd, n);
    f->cmd[n] = 0;
    f->cmd_len = n;
    f->pos = 0;
    f->nl = 0;
    f->wrap_pending = 0;
    f->wrap_dup = 0;
    f->hold_pending = 0;
    f->hold_byte = 0;
    f->state = n ? 1 : 0;
    f->deadline_ms = now_ms + timeout_ms;
}

bool shell_intro_filter_active(const ShellIntroFilter *f) {
    return f && f->state != 0;
}

bool shell_intro_filter_partial(const ShellIntroFilter *f) {
    return f && f->state == 1 && f->pos > 0;
}

bool shell_intro_filter_expired(const ShellIntroFilter *f, uint64_t now_ms) {
    return f && f->state != 0 && now_ms >= f->deadline_ms;
}

static void filter_start_match(ShellIntroFilter *f) {
    if (f->cmd_len == 0) {
        f->state = 0;
        return;
    }
    f->pos = 1;
    if (f->pos >= f->cmd_len) {
        f->state = 2;
        f->pos = 0;
        f->nl = 0;
    }
}

void shell_intro_filter_feed(ShellIntroFilter *f, const char *data, size_t len, StrBuf *out) {
    if (!f || !data || !len) return;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)data[i];
        bool reprocess = true;
        while (reprocess) {
            reprocess = false;
            if (f->state == 1) {
                if (f->hold_pending) {
                    /* A wrap duplicate equal to the next expected command
                       character was ambiguous; resolve with this byte. */
                    f->hold_pending = 0;
                    if (c != f->hold_byte) {
                        f->pos++;
                        if (f->pos >= f->cmd_len) {
                            f->state = 2;
                            f->pos = 0;
                            f->nl = 0;
                        }
                        reprocess = true;
                        continue;
                    }
                    /* held byte was the duplicate; current byte is genuine. */
                }
                if (f->wrap_pending) {
                    /* Readline wraps lines as "<last char>\r<last char>": the
                       CR is followed by a repeat of the matched character. */
                    if (c == '\r' || c == '\n') continue;
                    f->wrap_pending = 0;
                    if (c == f->wrap_dup) {
                        if (f->pos < f->cmd_len && c == (unsigned char)f->cmd[f->pos]) {
                            /* Could be the duplicate or a genuine repeated char. */
                            f->hold_pending = 1;
                            f->hold_byte = c;
                        }
                        continue;
                    }
                }
                /* Some line editors emit CR/LF when a long echoed line wraps;
                   drop those too so the whole echo stays hidden. */
                if ((c == '\r' || c == '\n') && f->pos > 0) {
                    f->wrap_pending = 1;
                    f->wrap_dup = (unsigned char)f->cmd[f->pos - 1];
                    continue;
                }
                if (c == (unsigned char)f->cmd[f->pos]) {
                    f->pos++;
                    if (f->pos >= f->cmd_len) {
                        f->state = 2;
                        f->pos = 0;
                        f->nl = 0;
                    }
                    continue;
                }
                if (f->pos > 0) {
                    if (out) sb_append(out, f->cmd, f->pos);
                    f->pos = 0;
                }
                if (c == (unsigned char)f->cmd[0]) {
                    filter_start_match(f);
                    continue;
                }
                if (out) sb_append_c(out, (char)c);
            } else if (f->state == 2) {
                /* After one echo ends, keep watching for another copy until the
                   deadline (input queued before the shell line editor starts is
                   echoed once by the tty and again by readline/zle). */
                if (c == '\r') {
                    f->nl++;
                    if (f->nl >= 2) {
                        f->state = 1;
                        f->pos = 0;
                        f->nl = 0;
                        f->wrap_pending = 0;
                        f->hold_pending = 0;
                    }
                    continue;
                }
                if (c == '\n') {
                    f->state = 1;
                    f->pos = 0;
                    f->nl = 0;
                    f->wrap_pending = 0;
                    f->hold_pending = 0;
                    continue;
                }
                f->state = 1;
                f->pos = 0;
                f->nl = 0;
                f->wrap_pending = 0;
                f->hold_pending = 0;
                reprocess = true;
                continue;
            } else {
                if (out) sb_append_c(out, (char)c);
            }
        }
    }
}

void shell_intro_filter_flush(ShellIntroFilter *f, StrBuf *out) {
    if (!f) return;
    if (f->state == 1 && f->pos > 0 && out) {
        sb_append(out, f->cmd, f->pos);
        if (f->hold_pending) sb_append_c(out, (char)f->hold_byte);
    }
    f->state = 0;
    f->pos = 0;
    f->nl = 0;
    f->wrap_pending = 0;
    f->wrap_dup = 0;
    f->hold_pending = 0;
    f->hold_byte = 0;
}
