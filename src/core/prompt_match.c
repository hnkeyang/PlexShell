#include "core/prompt_match.h"

#include <stdlib.h>
#include <string.h>

/* Patterns are matched against the full trimmed cursor line.  The regex
   engine in term.c supports ^ $ . * + ? [...] [^...] \s \d \w and top-level
   | alternation (no grouping), so the patterns below avoid groups/braces. */
static const char *const g_builtin_patterns[] = {
    "^\\[[^\\]]+\\][#$%>]\\s*$",                    /* [user@host dir]# */
    "^\\[[^\\]]+\\][^#$%>]*[#$%>]\\s*$",            /* [user@host dir] $ */
    "^[A-Za-z0-9._-]+@[A-Za-z0-9._-]+[^#$%>]*[#$%>]\\s*$", /* user@host:~$ / ~# / ~% / ~> */
    "^[A-Za-z0-9._-]+:[^#$%>]*[#$%>]\\s*$",       /* host:~$ */
    "^[A-Za-z]:\\\\[^>]*>\\s*$",                    /* C:\Users\name> */
    "^PS[^>]*>\\s*$",                               /* PS C:\Users\name> */
    "^\\([^)]*\\)\\s*PS[^>]*>\\s*$",                /* (venv) PS C:\> */
    "^\\([^)]*\\)\\s*[^#$%>]*[#$%>]\\s*$",          /* (venv) user@host:~$ */
    "^[#$%>]\\s*$",                                 /* bare $ / # / % / > prompt */
};

#define PROMPT_BUILTIN_COUNT ((int)(sizeof g_builtin_patterns / sizeof g_builtin_patterns[0]))
#define PROMPT_MAX_CUSTOM 48
#define PROMPT_MAX_PATTERN_LEN 512

static char *dup_trimmed(const char *s, size_t len) {
    while (len > 0 && (*s == ' ' || *s == '\t' || *s == '\r')) {
        s++;
        len--;
    }
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r')) len--;
    if (len == 0 || len > PROMPT_MAX_PATTERN_LEN) return NULL;
    char *out = xmalloc(len + 1);
    memcpy(out, s, len);
    out[len] = 0;
    return out;
}

PlexPromptMatcher *prompt_matcher_for_config(const Config *cfg) {
    const char *patterns[PROMPT_BUILTIN_COUNT + PROMPT_MAX_CUSTOM];
    char *owned[PROMPT_MAX_CUSTOM];
    int count = 0;
    for (int i = 0; i < PROMPT_BUILTIN_COUNT; i++) patterns[count++] = g_builtin_patterns[i];

    int nowned = 0;
    if (cfg && cfg->prompt_regexes[0]) {
        const char *p = cfg->prompt_regexes;
        while (*p && nowned < PROMPT_MAX_CUSTOM) {
            const char *line = p;
            while (*p && *p != '\n') p++;
            size_t len = (size_t)(p - line);
            char *pat = dup_trimmed(line, len);
            if (pat) {
                owned[nowned++] = pat;
                patterns[count++] = pat;
            }
            if (*p == '\n') p++;
        }
    }
    PlexPromptMatcher *m = term_prompt_matcher_create(patterns, count);
    for (int i = 0; i < nowned; i++) free(owned[i]);
    return m;
}
