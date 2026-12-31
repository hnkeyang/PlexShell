#ifndef PLEX_FILEBROWSER_H
#define PLEX_FILEBROWSER_H

#include "ui/app.h"

#define PLEX_WM_SFTP_EVENT (WM_APP + 14)

bool filebrowser_register_class(HINSTANCE inst);
HWND filebrowser_create(HWND parent);
int filebrowser_width(void);
void filebrowser_toggle(void);
void filebrowser_on_pane_destroy(Pane *p);
void filebrowser_on_session_destroy(Session *s);
void filebrowser_apply_fonts(void);
void filebrowser_shutdown(void);

#endif
