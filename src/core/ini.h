#ifndef PLEX_INI_H
#define PLEX_INI_H

#include "core/util.h"

/* Line-preserving INI document used for both settings.ini (UTF-8, escaped
   values) and Xshell .xsh session files (ANSI/CP936 decoded to UTF-8, raw
   values). Unknown lines, sections and key order are preserved on rewrite. */
typedef struct IniDoc IniDoc;

IniDoc *ini_new(bool escape_values);
IniDoc *ini_parse(const char *text, size_t len, bool escape_values);
void ini_free(IniDoc *doc);

const char *ini_get(const IniDoc *doc, const char *section, const char *key);
bool ini_set(IniDoc *doc, const char *section, const char *key, const char *value);
bool ini_remove(IniDoc *doc, const char *section, const char *key);
bool ini_has_section(const IniDoc *doc, const char *section);

/* Serialize as CRLF-terminated text; when doc->escape_values is set, values are
   escaped (backslash / CR / LF). Caller frees the result. */
char *ini_serialize(const IniDoc *doc, size_t *len_out);

#endif
