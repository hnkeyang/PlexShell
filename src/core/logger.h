#ifndef PLEX_LOGGER_H
#define PLEX_LOGGER_H

#include "core/util.h"

typedef struct Logger Logger;

Logger *logger_create(void);
void logger_destroy(Logger *l);

/* Starts a new log file. Returns false and fills err on failure. */
bool logger_start(Logger *l, const char *log_dir, const char *session_name, const char *host,
                  int format, bool timestamps, char *path_out, size_t path_cap, char *err, size_t err_cap);
void logger_stop(Logger *l);
bool logger_active(Logger *l);
void logger_feed(Logger *l, const char *data, size_t len);
void logger_copy_path(Logger *l, char *out, size_t cap);

#endif
