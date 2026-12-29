#ifndef PLEX_SHELL_INTEGRATION_H
#define PLEX_SHELL_INTEGRATION_H

#include "core/util.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One-line bootstrap sent to new interactive SSH shells.  It installs OSC 133
   command markers for bash (PS0 / PROMPT_COMMAND) and zsh
   (preexec_functions / precmd_functions), then clears the echoed line.  The
   caller prefixes a space so shells with HISTCONTROL=ignorespace do not record
   it in history. */
extern const char PLEX_SHELL_INTEGRATION_CMD[];

/* Streaming filter that removes the remote TTY echo of the bootstrap command
   (and its trailing CR/LF) from the terminal output stream.  Because the echo
   does not advance the cursor, the command's trailing "\r\033[K" clears the
   old prompt and the shell redraws a clean prompt in its place. */
typedef struct {
    char cmd[768];
    size_t cmd_len;
    size_t pos;
    int state; /* 0 idle, 1 matching command text, 2 skipping trailing newline */
    int nl;
    /* Readline echoes a wrapped line as "<last char>\r<last char>" so the
       character is repeated after the CR; drop that duplicate too. */
    int wrap_pending;
    unsigned char wrap_dup;
    int hold_pending;
    unsigned char hold_byte;
    uint64_t deadline_ms;
} ShellIntroFilter;

void shell_intro_filter_reset(ShellIntroFilter *f);
void shell_intro_filter_begin(ShellIntroFilter *f, const char *cmd, uint64_t now_ms, uint64_t timeout_ms);
bool shell_intro_filter_active(const ShellIntroFilter *f);
bool shell_intro_filter_partial(const ShellIntroFilter *f);
bool shell_intro_filter_expired(const ShellIntroFilter *f, uint64_t now_ms);
/* Append bytes to keep to `out`; may hold a partial candidate until the next
   call, shell_intro_filter_flush(), or timeout. */
void shell_intro_filter_feed(ShellIntroFilter *f, const char *data, size_t len, StrBuf *out);
/* Release any withheld bytes and stop filtering. */
void shell_intro_filter_flush(ShellIntroFilter *f, StrBuf *out);

#endif
