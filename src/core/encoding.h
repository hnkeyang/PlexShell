#ifndef PLEX_ENCODING_H
#define PLEX_ENCODING_H

#include "core/util.h"

/* Terminal character encodings (remote bytes <-> UTF-8 used by libvterm).
   The codepage is what Xshell stores in [TERMINAL] CodePage=. */
typedef struct {
    const char *id;
    const wchar_t *name;
    unsigned int codepage;
} PlexEncoding;

const PlexEncoding *plex_encoding_list(int *count);
const PlexEncoding *plex_encoding_by_index(int index);
int plex_encoding_find(const char *id);
int plex_encoding_find_codepage(unsigned int codepage);
const char *plex_encoding_id(int index);

/* Incremental decoder: raw remote bytes -> UTF-8 (libvterm input / logs).
   Multi-byte sequences split across chunks are held in pending[]. */
typedef struct {
    int index;
    unsigned char pending[8];
    size_t pending_len;
} PlexDecoder;

void plex_decoder_init(PlexDecoder *d, int encoding_index);
void plex_decoder_reset(PlexDecoder *d, int encoding_index);
void plex_decode(PlexDecoder *d, const char *in, size_t len, StrBuf *out);

/* Encode UTF-8 text (keyboard / paste / login scripts) to the remote
   encoding. Unrepresentable characters become '?'. */
void plex_encode_utf8(int encoding_index, const char *utf8, size_t len, StrBuf *out);

#endif
