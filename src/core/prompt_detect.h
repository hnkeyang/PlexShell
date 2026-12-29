#ifndef PLEX_PROMPT_DETECT_H
#define PLEX_PROMPT_DETECT_H

#include "core/util.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Prompt-matching command detector state (worker thread only).  The caller
   feeds user input bytes, reports whether the current cursor line matches a
   prompt pattern after each output chunk, and calls tick() from its loop. */
typedef struct {
    bool running;
    bool prompt_pending;
    bool typed_nonempty;
    bool last_cr;
    int esc_state; /* 0 normal, 1 after ESC, 2 inside CSI/SS3 */
    uint64_t start_ms;
    uint64_t match_ms;
    uint64_t delay_ms;
} PromptDetect;

typedef struct {
    bool start;       /* a new command started */
    bool done;        /* a pending command finished */
    uint64_t done_ms; /* runtime in milliseconds */
} PromptDetectEvent;

void prompt_detect_init(PromptDetect *d, int delay_sec);
void prompt_detect_reset(PromptDetect *d);
void prompt_detect_set_delay(PromptDetect *d, int delay_sec);
PromptDetectEvent prompt_detect_input(PromptDetect *d, const char *data, size_t len, uint64_t now);
PromptDetectEvent prompt_detect_output(PromptDetect *d, bool line_matches, uint64_t now);
PromptDetectEvent prompt_detect_tick(PromptDetect *d, uint64_t now);
/* When a prompt match is waiting for its confirmation delay, store the
   remaining time (at least 1 ms) in *out_ms and return true. */
bool prompt_detect_wait_ms(const PromptDetect *d, uint64_t now, unsigned *out_ms);

#endif
