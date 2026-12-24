#include "core/ini.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *raw;       /* raw line text (for section / comment / blank lines) */
    bool is_key;
    char *section;   /* owning section (NULL when before the first section) */
    char *key;
    char *value;
} IniLine;

struct IniDoc {
    IniLine *lines;
    int count;
    int cap;
    bool escape_values;
};

static bool ci_eq(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static char *trim_dup(const char *s, size_t n) {
    while (n > 0 && (unsigned char)s[0] <= ' ') {
        s++;
        n--;
    }
    while (n > 0 && (unsigned char)s[n - 1] <= ' ') n--;
    char *out = xmalloc(n + 1);
    memcpy(out, s, n);
    out[n] = 0;
    return out;
}

static char *escape_value(const char *v) {
    StrBuf sb;
    sb_init(&sb);
    for (const char *p = v ? v : ""; *p; p++) {
        if (*p == '\\') sb_append_str(&sb, "\\\\");
        else if (*p == '\n') sb_append_str(&sb, "\\n");
        else if (*p == '\r') sb_append_str(&sb, "\\r");
        else sb_append_c(&sb, *p);
    }
    return sb_take(&sb);
}

static char *unescape_value(const char *v) {
    StrBuf sb;
    sb_init(&sb);
    for (const char *p = v ? v : ""; *p; p++) {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'n') sb_append_c(&sb, '\n');
            else if (*p == 'r') sb_append_c(&sb, '\r');
            else if (*p == '\\') sb_append_c(&sb, '\\');
            else {
                sb_append_c(&sb, '\\');
                sb_append_c(&sb, *p);
            }
        } else {
            sb_append_c(&sb, *p);
        }
    }
    return sb_take(&sb);
}

static IniLine *doc_add(IniDoc *doc) {
    if (doc->count >= doc->cap) {
        doc->cap = doc->cap ? doc->cap * 2 : 32;
        doc->lines = xrealloc(doc->lines, (size_t)doc->cap * sizeof(IniLine));
    }
    IniLine *l = &doc->lines[doc->count++];
    memset(l, 0, sizeof *l);
    return l;
}

static void doc_insert(IniDoc *doc, int at, const IniLine *line) {
    if (doc->count >= doc->cap) {
        doc->cap = doc->cap ? doc->cap * 2 : 32;
        doc->lines = xrealloc(doc->lines, (size_t)doc->cap * sizeof(IniLine));
    }
    if (at < 0) at = 0;
    if (at > doc->count) at = doc->count;
    if (at < doc->count) {
        memmove(&doc->lines[at + 1], &doc->lines[at], (size_t)(doc->count - at) * sizeof(IniLine));
    }
    doc->lines[at] = *line;
    doc->count++;
}

static void line_free(IniLine *l) {
    free(l->raw);
    free(l->section);
    free(l->key);
    free(l->value);
    memset(l, 0, sizeof *l);
}

IniDoc *ini_new(bool escape_values) {
    IniDoc *doc = xcalloc(1, sizeof *doc);
    doc->escape_values = escape_values;
    return doc;
}

IniDoc *ini_parse(const char *text, size_t len, bool escape_values) {
    IniDoc *doc = ini_new(escape_values);
    if (!text) return doc;
    size_t pos = 0;
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB &&
        (unsigned char)text[2] == 0xBF) {
        pos = 3;
    }
    char *cur_section = NULL;
    while (pos <= len) {
        size_t start = pos;
        while (pos < len && text[pos] != '\n') pos++;
        size_t end = pos;
        bool had_nl = pos < len && text[pos] == '\n';
        if (had_nl) pos++;
        if (end > start && text[end - 1] == '\r') end--;
        if (!had_nl && end == start) break; /* trailing empty fragment */
        size_t n = end - start;
        const char *line = text + start;
        if (n > 0 && line[0] == '[') {
            size_t close = n - 1;
            while (close > 0 && (unsigned char)line[close] <= ' ') close--;
            if (line[close] == ']') {
                free(cur_section);
                cur_section = trim_dup(line + 1, close - 1);
                IniLine *l = doc_add(doc);
                l->raw = xstrdup_n(line, n);
                continue;
            }
        }
        if (n > 0 && line[0] != ';' && line[0] != '#') {
            const char *eq = memchr(line, '=', n);
            if (eq) {
                IniLine *l = doc_add(doc);
                l->is_key = true;
                l->section = cur_section ? xstrdup(cur_section) : NULL;
                l->key = trim_dup(line, (size_t)(eq - line));
                size_t vlen = n - (size_t)(eq - line) - 1;
                if (escape_values) {
                    char *rawval = trim_dup(eq + 1, vlen);
                    l->value = unescape_value(rawval);
                    free(rawval);
                } else {
                    l->value = xstrdup_n(eq + 1, vlen);
                }
                continue;
            }
        }
        IniLine *l = doc_add(doc);
        l->raw = xstrdup_n(line, n);
    }
    free(cur_section);
    return doc;
}

void ini_free(IniDoc *doc) {
    if (!doc) return;
    for (int i = 0; i < doc->count; i++) line_free(&doc->lines[i]);
    free(doc->lines);
    free(doc);
}

const char *ini_get(const IniDoc *doc, const char *section, const char *key) {
    if (!doc || !key) return NULL;
    if (!section) section = "";
    for (int i = doc->count - 1; i >= 0; i--) {
        const IniLine *l = &doc->lines[i];
        if (!l->is_key) continue;
        if (ci_eq(l->section, section) && ci_eq(l->key, key)) return l->value ? l->value : "";
    }
    return NULL;
}

bool ini_has_section(const IniDoc *doc, const char *section) {
    if (!doc || !section) return false;
    for (int i = 0; i < doc->count; i++) {
        const IniLine *l = &doc->lines[i];
        if (l->is_key || !l->raw) continue;
        size_t n = strlen(l->raw);
        if (n >= 2 && l->raw[0] == '[' && l->raw[n - 1] == ']') {
            char *name = trim_dup(l->raw + 1, n - 2);
            bool eq = ci_eq(name, section);
            free(name);
            if (eq) return true;
        }
    }
    return false;
}

bool ini_set(IniDoc *doc, const char *section, const char *key, const char *value) {
    if (!doc || !key) return false;
    if (!section) section = "";
    if (!value) value = "";
    /* Update the last existing occurrence of this key. */
    for (int i = doc->count - 1; i >= 0; i--) {
        IniLine *l = &doc->lines[i];
        if (!l->is_key) continue;
        if (ci_eq(l->section, section) && ci_eq(l->key, key)) {
            if (strcmp(l->value ? l->value : "", value) != 0) {
                free(l->value);
                l->value = xstrdup(value);
            }
            return true;
        }
    }
    /* Find the section block and insert after its last key / header. */
    int header = -1;
    for (int i = 0; i < doc->count; i++) {
        IniLine *l = &doc->lines[i];
        if (l->is_key || !l->raw) continue;
        size_t n = strlen(l->raw);
        if (n >= 2 && l->raw[0] == '[' && l->raw[n - 1] == ']') {
            char *name = trim_dup(l->raw + 1, n - 2);
            bool eq = ci_eq(name, section);
            free(name);
            if (eq) header = i;
        }
    }
    IniLine nl;
    memset(&nl, 0, sizeof nl);
    nl.is_key = true;
    nl.section = xstrdup(section);
    nl.key = xstrdup(key);
    nl.value = xstrdup(value);
    if (header >= 0) {
        int at = header + 1;
        for (int i = header + 1; i < doc->count; i++) {
            IniLine *l = &doc->lines[i];
            if (!l->is_key) {
                /* stop at next section header */
                if (l->raw) {
                    size_t n = strlen(l->raw);
                    if (n >= 2 && l->raw[0] == '[' && l->raw[n - 1] == ']') break;
                }
                continue;
            }
            if (ci_eq(l->section, section)) at = i + 1;
        }
        doc_insert(doc, at, &nl);
    } else {
        if (section[0]) {
            IniLine sh;
            memset(&sh, 0, sizeof sh);
            StrBuf sb;
            sb_init(&sb);
            sb_append_c(&sb, '[');
            sb_append_str(&sb, section);
            sb_append_c(&sb, ']');
            sh.raw = sb_take(&sb);
            doc_insert(doc, doc->count, &sh);
        }
        doc_insert(doc, doc->count, &nl);
    }
    return true;
}

bool ini_remove(IniDoc *doc, const char *section, const char *key) {
    if (!doc || !key) return false;
    if (!section) section = "";
    bool removed = false;
    for (int i = doc->count - 1; i >= 0; i--) {
        IniLine *l = &doc->lines[i];
        if (!l->is_key) continue;
        if (ci_eq(l->section, section) && ci_eq(l->key, key)) {
            line_free(l);
            if (i < doc->count - 1) {
                memmove(&doc->lines[i], &doc->lines[i + 1], (size_t)(doc->count - i - 1) * sizeof(IniLine));
            }
            doc->count--;
            removed = true;
        }
    }
    return removed;
}

char *ini_serialize(const IniDoc *doc, size_t *len_out) {
    StrBuf sb;
    sb_init(&sb);
    for (int i = 0; i < doc->count; i++) {
        const IniLine *l = &doc->lines[i];
        if (l->is_key) {
            sb_append_str(&sb, l->key ? l->key : "");
            sb_append_c(&sb, '=');
            if (doc->escape_values) {
                char *ev = escape_value(l->value);
                sb_append_str(&sb, ev);
                free(ev);
            } else {
                sb_append_str(&sb, l->value ? l->value : "");
            }
        } else {
            sb_append_str(&sb, l->raw ? l->raw : "");
        }
        sb_append_str(&sb, "\r\n");
    }
    if (len_out) *len_out = sb.len;
    return sb_take(&sb);
}
