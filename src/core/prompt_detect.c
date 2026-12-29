#include "core/prompt_detect.h"

#include <string.h>

#define PROMPT_DETECT_MIN_DELAY 0
#define PROMPT_DETECT_MAX_DELAY 30
#define PROMPT_DETECT_DEFAULT_DELAY 2

static uint64_t clamp_delay_ms(int sec) {
    if (sec < PROMPT_DETECT_MIN_DELAY) sec = PROMPT_DETECT_MIN_DELAY;
    if (sec > PROMPT_DETECT_MAX_DELAY) sec = PROMPT_DETECT_MAX_DELAY;
    return (uint64_t)sec * 1000ULL;
}

void prompt_detect_init(PromptDetect *d, int delay_sec) {
    if (!d) return;
    memset(d, 0, sizeof *d);
    d->delay_ms = clamp_delay_ms(delay_sec);
}

void prompt_detect_set_delay(PromptDetect *d, int delay_sec) {
    if (!d) return;
    d->delay_ms = clamp_delay_ms(delay_sec);
}

void prompt_detect_reset(PromptDetect *d) {
    if (!d) return;
    uint64_t delay = d->delay_ms;
    memset(d, 0, sizeof *d);
    d->delay_ms = delay;
}

static PromptDetectEvent event_done(PromptDetect *d) {
    PromptDetectEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.done = true;
    if (d->match_ms >= d->start_ms) ev.done_ms = d->match_ms - d->start_ms;
    d->running = false;
    d->prompt_pending = false;
    return ev;
}

static void event_newline(PromptDetect *d, uint64_t now, PromptDetectEvent *ev) {
    if (!d->running) {
        if (d->typed_nonempty) {
            d->running = true;
            d->prompt_pending = false;
            d->start_ms = now;
            d->match_ms = 0;
            d->typed_nonempty = false;
            ev->start = true;
        }
    } else {
        d->typed_nonempty = false;
    }
}

PromptDetectEvent prompt_detect_input(PromptDetect *d, const char *data, size_t len, uint64_t now) {
    PromptDetectEvent ev;
    memset(&ev, 0, sizeof ev);
    if (!d) return ev;
    if (d->prompt_pending) {
        ev = event_done(d);
        d->typed_nonempty = false;
    }
    if (!data || !len) return ev;
    for (size_t i = 0; i < len; i++) {
        unsigned char b = (unsigned char)data[i];
        if (d->esc_state == 1) {
            if (b == '[' || b == 'O') d->esc_state = 2;
            else d->esc_state = 0;
            d->last_cr = false;
            continue;
        }
        if (d->esc_state == 2) {
            if (b >= 0x40 && b <= 0x7e) d->esc_state = 0;
            d->last_cr = false;
            continue;
        }
        if (b == 0x1b) {
            d->esc_state = 1;
            d->last_cr = false;
            continue;
        }
        if (b == '\r') {
            d->last_cr = true;
            event_newline(d, now, &ev);
            continue;
        }
        if (b == '\n') {
            if (d->last_cr) {
                d->last_cr = false;
                continue;
            }
            event_newline(d, now, &ev);
            continue;
        }
        d->last_cr = false;
        if (b == 0x03 || b == 0x15) {
            /* Ctrl+C / Ctrl+U clear the current input line. */
            d->typed_nonempty = false;
        } else if (b >= 0x20 && b != 0x7f) {
            d->typed_nonempty = true;
        }
    }
    return ev;
}

PromptDetectEvent prompt_detect_output(PromptDetect *d, bool line_matches, uint64_t now) {
    PromptDetectEvent ev;
    memset(&ev, 0, sizeof ev);
    if (!d || !d->running) return ev;
    if (line_matches) {
        d->prompt_pending = true;
        d->match_ms = now;
    } else {
        d->prompt_pending = false;
        d->match_ms = 0;
    }
    return ev;
}

PromptDetectEvent prompt_detect_tick(PromptDetect *d, uint64_t now) {
    PromptDetectEvent ev;
    memset(&ev, 0, sizeof ev);
    if (!d || !d->running || !d->prompt_pending) return ev;
    if (now < d->match_ms + d->delay_ms) return ev;
    return event_done(d);
}

bool prompt_detect_wait_ms(const PromptDetect *d, uint64_t now, unsigned *out_ms) {
    if (!d || !d->running || !d->prompt_pending) return false;
    uint64_t deadline = d->match_ms + d->delay_ms;
    uint64_t rem = deadline > now ? deadline - now : 0;
    if (rem < 1) rem = 1;
    if (rem > 60000) rem = 60000;
    if (out_ms) *out_ms = (unsigned)rem;
    return true;
}
