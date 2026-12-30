#include "core/encoding.h"

#include <stdlib.h>
#include <string.h>

static const PlexEncoding g_encodings[] = {
    {"UTF-8", L"UTF-8", 65001},
    {"GB18030", L"GB18030", 54936},
    {"GBK", L"GBK", 936},
    {"Big5", L"Big5", 950},
    {"Shift_JIS", L"Shift_JIS", 932},
    {"EUC-KR", L"EUC-KR", 949},
    {"ISO-8859-1", L"ISO-8859-1", 28591},
    {"Windows-1252", L"Windows-1252", 1252},
    {"Windows-1251", L"Windows-1251", 1251},
    {"KOI8-R", L"KOI8-R", 20866},
};

#define ENC_COUNT ((int)(sizeof g_encodings / sizeof g_encodings[0]))

const PlexEncoding *plex_encoding_list(int *count) {
    if (count) *count = ENC_COUNT;
    return g_encodings;
}

const PlexEncoding *plex_encoding_by_index(int index) {
    if (index < 0 || index >= ENC_COUNT) index = 0;
    return &g_encodings[index];
}

int plex_encoding_find(const char *id) {
    if (!id || !id[0]) return 0;
    for (int i = 0; i < ENC_COUNT; i++) {
        if (str_ieq(g_encodings[i].id, id)) return i;
    }
    if (str_ieq(id, "UTF8")) return 0;
    if (str_ieq(id, "GB2312")) return plex_encoding_find("GBK");
    if (str_ieq(id, "SJIS") || str_ieq(id, "Shift-JIS")) return plex_encoding_find("Shift_JIS");
    if (str_ieq(id, "CP936")) return plex_encoding_find("GBK");
    if (str_ieq(id, "CP950")) return plex_encoding_find("Big5");
    if (str_ieq(id, "CP932")) return plex_encoding_find("Shift_JIS");
    return -1;
}

int plex_encoding_find_codepage(unsigned int codepage) {
    for (int i = 0; i < ENC_COUNT; i++) {
        if (g_encodings[i].codepage == codepage) return i;
    }
    if (codepage == 0) return 0;
    return -1;
}

const char *plex_encoding_id(int index) {
    return plex_encoding_by_index(index)->id;
}

static void encoding_lead_range(unsigned int cp, unsigned char *lo, unsigned char *hi) {
    *lo = 0;
    *hi = 0;
    switch (cp) {
        case 54936:
        case 936:
        case 950:
        case 949:
            *lo = 0x81;
            *hi = 0xFE;
            break;
        case 932:
            *lo = 0x81;
            *hi = 0xFC;
            break;
        default:
            break;
    }
}

static int decode_seq(UINT cp, const unsigned char *p, int n, WCHAR *wbuf, int wcap) {
    int wn = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, (LPCCH)p, n, wbuf, wcap);
    if (wn <= 0 && GetLastError() == ERROR_INVALID_FLAGS) {
        wn = MultiByteToWideChar(cp, 0, (LPCCH)p, n, wbuf, wcap);
    }
    return wn;
}

void plex_decoder_init(PlexDecoder *d, int encoding_index) {
    memset(d, 0, sizeof *d);
    plex_decoder_reset(d, encoding_index);
}

void plex_decoder_reset(PlexDecoder *d, int encoding_index) {
    if (!d) return;
    if (encoding_index < 0 || encoding_index >= ENC_COUNT) encoding_index = 0;
    d->index = encoding_index;
    d->pending_len = 0;
}

static void append_replacement(StrBuf *out) {
    static const char rep[3] = {(char)0xEF, (char)0xBF, (char)0xBD};
    sb_append(out, rep, 3);
}

static void append_wide_utf8(StrBuf *out, const WCHAR *w, int wn) {
    for (int i = 0; i < wn; i++) {
        uint32_t cp = (uint32_t)(unsigned short)w[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < wn) {
            uint32_t lo = (uint32_t)(unsigned short)w[i + 1];
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i++;
            }
        }
        char tmp[4];
        int n = utf8_encode(cp, tmp);
        if (n > 0) sb_append(out, tmp, (size_t)n);
    }
}

void plex_decode(PlexDecoder *d, const char *in, size_t len, StrBuf *out) {
    if (!d || !out) return;
    const PlexEncoding *enc = plex_encoding_by_index(d->index);
    if (enc->codepage == 65001) {
        if (in && len) sb_append(out, in, len);
        d->pending_len = 0;
        return;
    }
    if (!in || !len) return;

    unsigned char stackbuf[512];
    unsigned char *heap = NULL;
    const unsigned char *data = (const unsigned char *)in;
    size_t n = len;
    if (d->pending_len) {
        size_t total = d->pending_len + len;
        if (total <= sizeof stackbuf) {
            memcpy(stackbuf, d->pending, d->pending_len);
            memcpy(stackbuf + d->pending_len, in, len);
            data = stackbuf;
        } else {
            heap = xmalloc(total);
            memcpy(heap, d->pending, d->pending_len);
            memcpy(heap + d->pending_len, in, len);
            data = heap;
        }
        n = total;
        d->pending_len = 0;
    }

    UINT cp = enc->codepage;
    unsigned char lead_lo = 0, lead_hi = 0;
    encoding_lead_range(cp, &lead_lo, &lead_hi);
    size_t pos = 0;
    while (pos < n) {
        unsigned char b = data[pos];
        if (b < 0x80) {
            size_t start = pos;
            while (pos < n && data[pos] < 0x80) pos++;
            sb_append(out, (const char *)data + start, pos - start);
            continue;
        }
        int need = 0;
        if (lead_hi && b >= lead_lo && b <= lead_hi) {
            if (cp == 54936) {
                if (n - pos >= 2 && data[pos + 1] >= 0x30 && data[pos + 1] <= 0x39) need = 4;
                else need = 2;
            } else {
                need = 2;
            }
        }
        if (need == 0) {
            append_replacement(out);
            pos++;
            continue;
        }
        if (n - pos < (size_t)need) {
            d->pending_len = n - pos;
            if (d->pending_len > sizeof d->pending) d->pending_len = sizeof d->pending;
            memcpy(d->pending, data + pos, d->pending_len);
            break;
        }
        WCHAR wbuf[4];
        int wn = decode_seq(cp, data + pos, need, wbuf, 4);
        if (wn > 0) {
            append_wide_utf8(out, wbuf, wn);
            pos += (size_t)need;
        } else {
            append_replacement(out);
            pos++;
        }
    }
    free(heap);
}

void plex_encode_utf8(int encoding_index, const char *utf8, size_t len, StrBuf *out) {
    if (!out || !utf8 || !len) return;
    const PlexEncoding *enc = plex_encoding_by_index(encoding_index);
    if (enc->codepage == 65001) {
        sb_append(out, utf8, len);
        return;
    }
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8, (int)len, NULL, 0);
    if (wlen <= 0) return;
    wchar_t *w = xmalloc(((size_t)wlen + 1) * sizeof(wchar_t));
    if (!w) return;
    MultiByteToWideChar(CP_UTF8, 0, utf8, (int)len, w, wlen);
    int blen = WideCharToMultiByte(enc->codepage, 0, w, wlen, NULL, 0, NULL, NULL);
    if (blen <= 0) {
        for (int i = 0; i < wlen; i++) sb_append_c(out, '?');
    } else {
        char *b = xmalloc((size_t)blen + 1);
        if (b) {
            WideCharToMultiByte(enc->codepage, 0, w, wlen, b, blen, NULL, NULL);
            sb_append(out, b, (size_t)blen);
            free(b);
        }
    }
    free(w);
}
