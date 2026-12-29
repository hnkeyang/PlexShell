#ifndef PLEX_PROMPT_MATCH_H
#define PLEX_PROMPT_MATCH_H

#include "core/config.h"
#include "term/term.h"

/* Build a compiled prompt matcher from the built-in common prompt patterns
   plus the user's custom patterns (one per line in Config.prompt_regexes).
   Returns NULL when no valid pattern could be compiled. */
PlexPromptMatcher *prompt_matcher_for_config(const Config *cfg);

#endif
