#ifndef PLEX_LOGGER_H
#define PLEX_LOGGER_H

#include "core/util.h"

typedef struct Logger Logger;

Logger *logger_create(void);
void logger_destroy(Logger *l);

/* Starts a new log file using the legacy dir/name scheme. Returns false and fills err on failure. */
bool logger_start(Logger *l, const char *log_dir, const char *session_name, const char *host,
                  int format, bool timestamps, char *path_out, size_t path_cap, char *err, size_t err_cap);
/* Starts a log file at an explicit path. Format is derived from the file extension (.html/.htm = HTML). */
bool logger_start_path(Logger *l, const char *path, const char *session_name, const char *host,
                       bool overwrite, bool timestamps, bool include_raw, char *path_out, size_t path_cap,
                       char *err, size_t err_cap);
void logger_stop(Logger *l);
bool logger_active(Logger *l);
void logger_feed(Logger *l, const char *data, size_t len);
void logger_copy_path(Logger *l, char *out, size_t cap);

/* Expands a log file name template (%n session, %Y year, %m month, %d day, %t time, %% literal). */
void logger_expand_template(const char *tmpl, const char *session_name, char *out, size_t cap);
/* Returns PLEX_LOG_HTML when the path ends in .html/.htm, otherwise PLEX_LOG_TXT. */
int logger_format_from_path(const char *path);

#endif
