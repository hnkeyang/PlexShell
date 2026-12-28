#ifndef PLEX_X11_H
#define PLEX_X11_H

#include <stdbool.h>
#include <stddef.h>

#define PLEX_X11_DISPLAY_DEFAULT "localhost:0.0"

typedef struct {
    char host[256];
    int port;   /* TCP port of the local X server (6000 + display number) */
    int screen; /* screen number after the dot, 0 when omitted */
} X11Display;

/* Parse an X DISPLAY string such as "localhost:0.0" or "127.0.0.1:10.2".
   Empty host and "unix" map to localhost (Xming listens on TCP locally).
   Returns false and fills err on invalid input. */
bool x11_parse_display(const char *display, X11Display *out, char *err, size_t err_cap);

#endif
