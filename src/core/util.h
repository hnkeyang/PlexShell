#ifndef PLEX_UTIL_H
#define PLEX_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <wchar.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

void sb_init(StrBuf *sb);
void sb_free(StrBuf *sb);
void sb_clear(StrBuf *sb);
void sb_reserve(StrBuf *sb, size_t extra);
void sb_append(StrBuf *sb, const char *s, size_t len);
void sb_append_str(StrBuf *sb, const char *s);
void sb_append_c(StrBuf *sb, char c);
void sb_appendf(StrBuf *sb, const char *fmt, ...);
char *sb_take(StrBuf *sb);

void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t size);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrdup_n(const char *s, size_t n);

void str_copy(char *dst, size_t cap, const char *src);
bool str_ieq(const char *a, const char *b);
bool str_starts_with(const char *s, const char *prefix);

wchar_t *utf8_to_wide(const char *s);
char *wide_to_utf8(const wchar_t *s);
char *utf8_to_wide_buf(const char *s, wchar_t *buf, size_t cap);

void utf8_sanitize(char *s);
int utf8_encode(uint32_t cp, char *out);
int utf8_decode_one(const char *s, size_t len, uint32_t *cp);
size_t utf8_strlen(const char *s);

uint64_t now_ms(void);
void format_time_str(char *out, size_t cap, const char *fmt);

#ifdef _WIN32
wchar_t *win_get_appdata_dir(void);
wchar_t *win_get_localappdata_dir(void);
wchar_t *win_get_documents_dir(void);
bool win_ensure_dir(const wchar_t *dir);
bool win_atomic_write(const wchar_t *path, const void *data, size_t len);
#endif

#endif
