#ifndef PLEX_NOTIFY_H
#define PLEX_NOTIFY_H

#include "ui/app.h"

/* Bottom-right toast shown when a terminal's watched command finishes.
   Clicking it activates the owning pane's terminal. */
void notify_command_done(Pane *pane, const wchar_t *title, int exit_code, uint64_t duration_ms);
void notify_pane_destroyed(Pane *pane);
void notify_shutdown(void);

#endif
