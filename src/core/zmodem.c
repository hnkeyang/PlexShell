#include "core/zmodem.h"
#include "core/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* ---------------- protocol constants ---------------- */

#define ZPAD 0x2a
#define ZDLE 0x18
#define ZBIN 0x41
#define ZHEX 0x42
#define ZBIN32 0x43

#define ZRQINIT 0
#define ZRINIT 1
#define ZSINIT 2
#define ZACK 3
#define ZFILE 4
#define ZSKIP 5
#define ZNAK 6
#define ZABORT 7
#define ZFIN 8
#define ZRPOS 9
#define ZDATA 10
#define ZEOF 11
#define ZFERR 12
#define ZCRC 13
#define ZCHALLENGE 14
#define ZCOMPL 15
#define ZCAN 16
#define ZFREECNT 17
#define ZCOMMAND 18
#define ZSTDERR 19

#define ZCRCE 'h'
#define ZCRCG 'i'
#define ZCRCQ 'j'
#define ZCRCW 'k'
#define ZRUB0 'l'
#define ZRUB1 'm'

#define XON 0x11
#define XOFF 0x13

#define CANFDX 0x01
#define CANOVIO 0x02
#define CANFC32 0x20

#define ZCBIN 1

#define ZM_MAX_SUB 65536
#define ZM_SEND_BUDGET 16384
#define ZM_SEND_BLOCK 8192

/* parser states */
enum {
    P_HUNT = 0,
    P_STAR1,
    P_STAR2,
    P_ZDLE_BIN,
    P_ZDLE_HEX,
    P_HEX,
    P_HEX_TERM,
    P_BIN,
    P_SUB,
    P_SUB_CRC,
    P_WAIT_OO,
    P_DONE
};

/* receiver states */
enum { R_WAIT_INIT = 0, R_WAIT_FILE, R_WAIT_FILEINFO, R_RECV_DATA, R_WAIT_FIN_OO, R_DONE };

/* sender states */
enum { S_WAIT_RINIT = 10, S_WAIT_RPOS, S_SENDING, S_WAIT_EOF_ACK, S_WAIT_FIN, S_DONE };

enum { SUB_NONE = 0, SUB_FILEINFO, SUB_DATA, SUB_ZSINIT };

struct Zmodem {
    ZmodemCallbacks cb;
    int role; /* 0 = receiver, 1 = sender */
    int state;
    int pstate;
    int hex_after;
    bool finished;
    bool success;
    bool draining; /* failed receiver: discard remaining peer ZMODEM stream */
    bool skip_hex_term;
    bool frame_crc32;
    char message[512];

    StrBuf tx;
    unsigned char tx_last;

    int esc;
    int can_run;
    unsigned char bin_buf[16];
    size_t bin_len;
    size_t bin_need;
    bool bin_crc32;
    unsigned char hex_buf[8];
    size_t hex_len;
    int hex_hi;

    unsigned char *sub;
    size_t sub_len;
    int sub_tok;
    bool sub_crc32;
    unsigned char sub_crc[4];
    size_t sub_crc_len;
    size_t sub_crc_need;
    int expected_sub;

    /* receiver */
    char *target_dir;
    HANDLE recv_fh;
    bool recv_open;
    wchar_t *recv_path_w;
    char recv_name[512];
    uint64_t recv_total;
    uint64_t recv_done;
    int recv_files;
    int oo_count;

    /* sender */
    char **paths;
    uint64_t *sizes;
    uint64_t *mtimes;
    int path_count;
    int path_index;
    int send_skipped;
    HANDLE send_fh;
    uint64_t send_size;
    uint64_t send_offset;
    bool send_hdr_sent;
    bool use_crc32;
    char send_name[512];
    int send_retries;
};

/* ---------------- CRC ---------------- */

static uint16_t crc16_update(uint16_t crc, const unsigned char *p, size_t n) {
    while (n--) {
        crc ^= (uint16_t)((uint16_t)(*p++) << 8);
        for (int i = 0; i < 8; i++) {
            if (crc & 0x8000) crc = (uint16_t)((crc << 1) ^ 0x1021);
            else crc = (uint16_t)(crc << 1);
        }
    }
    return crc;
}

uint16_t zmodem_crc16(const unsigned char *data, size_t len) {
    return crc16_update(0, data, len);
}

static uint32_t g_crc32_table[256];
static bool g_crc32_ready;

static void crc32_init(void) {
    if (g_crc32_ready) return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        g_crc32_table[i] = c;
    }
    g_crc32_ready = true;
}

static uint32_t crc32_raw_update(uint32_t raw, const unsigned char *p, size_t n) {
    crc32_init();
    while (n--) raw = g_crc32_table[(raw ^ *p++) & 0xFF] ^ (raw >> 8);
    return raw;
}

uint32_t zmodem_crc32(const unsigned char *data, size_t len) {
    return ~crc32_raw_update(0xFFFFFFFFu, data, len);
}

/* ---------------- small helpers ---------------- */

static const char HEX_DIGITS[] = "0123456789abcdef";

static int hex_val(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static uint32_t hdr_le32(const unsigned char d[4]) {
    return (uint32_t)d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16) | ((uint32_t)d[3] << 24);
}

static void put_le32(unsigned char d[4], uint32_t v) {
    d[0] = (unsigned char)(v & 0xFF);
    d[1] = (unsigned char)((v >> 8) & 0xFF);
    d[2] = (unsigned char)((v >> 16) & 0xFF);
    d[3] = (unsigned char)((v >> 24) & 0xFF);
}

static bool is_skip_byte(unsigned char b) {
    return b == XON || b == XOFF || b == (unsigned char)(XON | 0x80) || b == (unsigned char)(XOFF | 0x80);
}

static bool is_hex_term(unsigned char b) {
    return b == 0x0d || b == 0x0a || b == 0x8a || b == 0x8d || b == XON;
}

void zmodem_cancel_bytes(unsigned char out[ZMODEM_CANCEL_LEN]) {
    for (int i = 0; i < 8; i++) out[i] = ZDLE;
    for (int i = 0; i < 8; i++) out[8 + i] = 0x08;
    out[16] = 0x03;
}

size_t zmodem_build_hex_header(int type, const unsigned char data[4], char *out, size_t cap) {
    if (!out || cap < 32) return 0;
    unsigned char raw[5];
    raw[0] = (unsigned char)(type & 0x7F);
    for (int i = 0; i < 4; i++) raw[1 + i] = data[i];
    uint16_t crc = zmodem_crc16(raw, 5);
    size_t n = 0;
    out[n++] = ZPAD;
    out[n++] = ZPAD;
    out[n++] = ZDLE;
    out[n++] = ZHEX;
    for (int i = 0; i < 5; i++) {
        out[n++] = HEX_DIGITS[(raw[i] >> 4) & 15];
        out[n++] = HEX_DIGITS[raw[i] & 15];
    }
    out[n++] = HEX_DIGITS[(crc >> 12) & 15];
    out[n++] = HEX_DIGITS[(crc >> 8) & 15];
    out[n++] = HEX_DIGITS[(crc >> 4) & 15];
    out[n++] = HEX_DIGITS[crc & 15];
    out[n++] = 0x0d;
    out[n++] = (char)0x8a;
    if ((type & 0x7F) != ZFIN && (type & 0x7F) != ZACK) out[n++] = XON;
    return n;
}

/* ---------------- output encoding ---------------- */

static void zm_flush(Zmodem *z) {
    if (z->tx.len) {
        if (z->cb.emit) z->cb.emit(z->cb.ctx, z->tx.data, z->tx.len);
        sb_clear(&z->tx);
    }
}

static void tx_raw(Zmodem *z, const char *s, size_t n) {
    if (!n) return;
    sb_append(&z->tx, s, n);
    z->tx_last = (unsigned char)s[n - 1];
}

static void esc_put(Zmodem *z, unsigned char c, char *dst, size_t *pos) {
    bool esc = (c == ZDLE || c == 0x10 || c == 0x90 || c == XON || c == XOFF || c == (XON | 0x80) ||
                c == (XOFF | 0x80));
    if (!esc && (c == 0x0d || c == 0x8d) && (z->tx_last & 0x7F) == '@') esc = true;
    if (esc) {
        dst[(*pos)++] = (char)ZDLE;
        unsigned char e = (unsigned char)(c ^ 0x40);
        dst[(*pos)++] = (char)e;
        z->tx_last = e;
    } else {
        dst[(*pos)++] = (char)c;
        z->tx_last = c;
    }
}

static void zm_send_hex_header(Zmodem *z, int type, const unsigned char data[4]) {
    char buf[40];
    size_t n = zmodem_build_hex_header(type, data, buf, sizeof buf);
    if (n) tx_raw(z, buf, n);
}

static void zm_send_bin_header(Zmodem *z, int type, const unsigned char data[4], bool crc32) {
    char buf[64];
    size_t pos = 0;
    buf[pos++] = ZPAD;
    buf[pos++] = ZDLE;
    buf[pos++] = crc32 ? ZBIN32 : ZBIN;
    z->tx_last = (unsigned char)buf[pos - 1];
    unsigned char t = (unsigned char)type;
    esc_put(z, t, buf, &pos);
    for (int i = 0; i < 4; i++) esc_put(z, data[i], buf, &pos);
    if (crc32) {
        uint32_t raw = 0xFFFFFFFFu;
        raw = crc32_raw_update(raw, &t, 1);
        raw = crc32_raw_update(raw, data, 4);
        uint32_t fin = ~raw;
        for (int i = 0; i < 4; i++) {
            esc_put(z, (unsigned char)(fin & 0xFF), buf, &pos);
            fin >>= 8;
        }
    } else {
        unsigned char hdr5[5];
        hdr5[0] = t;
        memcpy(hdr5 + 1, data, 4);
        uint16_t crc = zmodem_crc16(hdr5, 5);
        esc_put(z, (unsigned char)(crc >> 8), buf, &pos);
        esc_put(z, (unsigned char)(crc & 0xFF), buf, &pos);
    }
    tx_raw(z, buf, pos);
}

static void zm_send_subpacket(Zmodem *z, const unsigned char *data, size_t len, int endchar, bool crc32) {
    sb_reserve(&z->tx, len * 2 + 64);
    size_t pos = z->tx.len;
    char *dst = z->tx.data;
    if (crc32) {
        uint32_t raw = 0xFFFFFFFFu;
        raw = crc32_raw_update(raw, data, len);
        for (size_t i = 0; i < len; i++) esc_put(z, data[i], dst, &pos);
        dst[pos++] = (char)ZDLE;
        unsigned char tok = (unsigned char)endchar;
        dst[pos++] = (char)tok;
        z->tx_last = tok;
        raw = crc32_raw_update(raw, &tok, 1);
        uint32_t fin = ~raw;
        for (int i = 0; i < 4; i++) {
            esc_put(z, (unsigned char)(fin & 0xFF), dst, &pos);
            fin >>= 8;
        }
    } else {
        uint16_t crc = crc16_update(0, data, len);
        for (size_t i = 0; i < len; i++) esc_put(z, data[i], dst, &pos);
        dst[pos++] = (char)ZDLE;
        unsigned char tok = (unsigned char)endchar;
        dst[pos++] = (char)tok;
        z->tx_last = tok;
        crc = crc16_update(crc, &tok, 1);
        esc_put(z, (unsigned char)(crc >> 8), dst, &pos);
        esc_put(z, (unsigned char)(crc & 0xFF), dst, &pos);
    }
    if (endchar == ZCRCW) {
        dst[pos++] = XON;
        z->tx_last = XON;
    }
    z->tx.len = pos;
    z->tx.data[pos] = 0;
}

/* ---------------- lifecycle ---------------- */

static void zm_close_recv_file(Zmodem *z, bool delete_partial) {
    if (z->recv_fh != INVALID_HANDLE_VALUE && z->recv_fh != NULL) {
        CloseHandle(z->recv_fh);
    }
    z->recv_fh = INVALID_HANDLE_VALUE;
    if (delete_partial && z->recv_open && z->recv_path_w) DeleteFileW(z->recv_path_w);
    if (z->recv_path_w) {
        free(z->recv_path_w);
        z->recv_path_w = NULL;
    }
    z->recv_open = false;
}

static void zm_close_send_file(Zmodem *z) {
    if (z->send_fh != INVALID_HANDLE_VALUE && z->send_fh != NULL) CloseHandle(z->send_fh);
    z->send_fh = INVALID_HANDLE_VALUE;
}

static void zm_finish(Zmodem *z, bool ok, const char *msg, bool send_cancel) {
    if (!z || z->finished) return;
    if (send_cancel) {
        unsigned char seq[ZMODEM_CANCEL_LEN];
        zmodem_cancel_bytes(seq);
        sb_append(&z->tx, (const char *)seq, ZMODEM_CANCEL_LEN);
    }
    if (z->role == 0) zm_close_recv_file(z, !ok);
    else zm_close_send_file(z);
    z->success = ok;
    z->finished = true;
    if (!ok && z->role == 0) {
        /* The peer (for example `sz` with CANFDX/Txwindow=0) may keep
           streaming ZDATA subpackets after cancel. Keep consuming and
           discarding them so binary data never reaches the terminal. */
        z->draining = true;
        z->pstate = P_HUNT;
        z->esc = 0;
        z->bin_len = 0;
        z->hex_len = 0;
        z->hex_hi = -1;
        z->sub_len = 0;
        z->sub_crc_len = 0;
        z->expected_sub = SUB_NONE;
        z->hex_after = P_HUNT;
        z->oo_count = 0;
        z->can_run = 0;
        z->skip_hex_term = false;
    } else {
        z->pstate = P_DONE;
        z->state = z->role == 0 ? R_DONE : S_DONE;
    }
    str_copy(z->message, sizeof z->message, msg && msg[0] ? msg : (ok ? "ZMODEM 传输完成" : "ZMODEM 传输失败"));
    zm_flush(z);
}

static void zm_finish_recv_ok(Zmodem *z) {
    if (!z || z->finished) return;
    char msg[128];
    _snprintf(msg, sizeof msg, "ZMODEM 接收完成：%d 个文件", z->recv_files);
    msg[sizeof msg - 1] = 0;
    zm_finish(z, true, msg, false);
}

void zmodem_abort(Zmodem *z, const char *message) {
    if (!z || z->finished) return;
    zm_finish(z, false, message ? message : "已取消 ZMODEM 传输", true);
}

void zmodem_cancel(Zmodem *z) {
    zmodem_abort(z, "已取消 ZMODEM 传输");
}

static Zmodem *zm_alloc(const ZmodemCallbacks *cb, int role) {
    Zmodem *z = xcalloc(1, sizeof *z);
    if (cb) z->cb = *cb;
    z->role = role;
    z->pstate = P_HUNT;
    z->hex_hi = -1;
    z->recv_fh = INVALID_HANDLE_VALUE;
    z->send_fh = INVALID_HANDLE_VALUE;
    sb_init(&z->tx);
    z->sub = xmalloc(ZM_MAX_SUB + 1);
    return z;
}

Zmodem *zmodem_receiver_create(const ZmodemCallbacks *cb, const char *target_dir_utf8) {
    Zmodem *z = zm_alloc(cb, 0);
    z->state = R_WAIT_INIT;
    z->target_dir = xstrdup(target_dir_utf8 ? target_dir_utf8 : "");
    return z;
}

Zmodem *zmodem_sender_create(const ZmodemCallbacks *cb, const char *const *paths_utf8, int path_count) {
    Zmodem *z = zm_alloc(cb, 1);
    z->state = S_WAIT_RINIT;
    z->path_count = path_count > 0 ? path_count : 0;
    if (z->path_count > 0) {
        z->paths = xcalloc((size_t)z->path_count, sizeof(char *));
        z->sizes = xcalloc((size_t)z->path_count, sizeof(uint64_t));
        z->mtimes = xcalloc((size_t)z->path_count, sizeof(uint64_t));
        for (int i = 0; i < z->path_count; i++) {
            z->paths[i] = xstrdup(paths_utf8 && paths_utf8[i] ? paths_utf8[i] : "");
            wchar_t *w = utf8_to_wide(z->paths[i]);
            if (w) {
                WIN32_FILE_ATTRIBUTE_DATA fad;
                if (GetFileAttributesExW(w, GetFileExInfoStandard, &fad)) {
                    z->sizes[i] = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
                    uint64_t ft = ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) |
                                  fad.ftLastWriteTime.dwLowDateTime;
                    if (ft > 116444736000000000ULL) z->mtimes[i] = (ft - 116444736000000000ULL) / 10000000ULL;
                }
                free(w);
            }
        }
    }
    return z;
}

void zmodem_destroy(Zmodem *z) {
    if (!z) return;
    if (z->role == 0) zm_close_recv_file(z, !z->success);
    else zm_close_send_file(z);
    if (z->paths) {
        for (int i = 0; i < z->path_count; i++) free(z->paths[i]);
        free(z->paths);
    }
    free(z->sizes);
    free(z->mtimes);
    free(z->target_dir);
    free(z->sub);
    sb_free(&z->tx);
    free(z);
}

bool zmodem_finished(const Zmodem *z) { return z && z->finished; }
bool zmodem_succeeded(const Zmodem *z) { return z && z->success; }
bool zmodem_draining(const Zmodem *z) { return z && z->draining; }
bool zmodem_waiting_fin_oo(const Zmodem *z) {
    return z && z->role == 0 && !z->finished && z->state == R_WAIT_FIN_OO;
}
void zmodem_finish_fin_oo(Zmodem *z) {
    if (!zmodem_waiting_fin_oo(z)) return;
    zm_finish_recv_ok(z);
}
void zmodem_stop_drain(Zmodem *z) {
    if (!z) return;
    z->draining = false;
    if (z->finished) z->pstate = P_DONE;
}
const char *zmodem_message(const Zmodem *z) { return z ? z->message : ""; }
int zmodem_role(const Zmodem *z) { return z ? z->role : 0; }
bool zmodem_busy_sending(const Zmodem *z) {
    return z && !z->finished && z->role == 1 && z->state == S_SENDING;
}

/* ---------------- receiver file handling ---------------- */

static const char *zm_basename(const char *s) {
    const char *base = s;
    for (const char *p = s; *p; p++) {
        if (*p == '/' || *p == '\\') base = p + 1;
    }
    return base;
}

static void zm_progress(Zmodem *z, uint64_t done, uint64_t total) {
    if (z->cb.progress)
        z->cb.progress(z->cb.ctx, z->role == 0 ? z->recv_name : z->send_name, done, total, z->role == 0 ? 0 : 1);
}

static bool zm_open_recv_file(Zmodem *z, const char *raw_name) {
    const char *base = zm_basename(raw_name);
    wchar_t *wbase = utf8_to_wide(base);
    if (!wbase) wbase = utf8_to_wide("download.bin");
    if (!wbase) return false;
    if (!wbase[0] || wcscmp(wbase, L".") == 0 || wcscmp(wbase, L"..") == 0) {
        free(wbase);
        wbase = utf8_to_wide("download.bin");
        if (!wbase) return false;
    }
    for (wchar_t *q = wbase; *q; q++) {
        if (*q < 32 || wcschr(L"<>:\"/\\|?*", *q)) *q = L'_';
    }
    size_t wl = wcslen(wbase);
    while (wl > 0 && (wbase[wl - 1] == L'.' || wbase[wl - 1] == L' ')) wbase[--wl] = 0;
    if (wl == 0) {
        free(wbase);
        wbase = utf8_to_wide("download.bin");
        if (!wbase) return false;
        wl = wcslen(wbase);
    }
    if (wl > 300) wbase[300] = 0;

    wchar_t *wdir = utf8_to_wide(z->target_dir ? z->target_dir : "");
    if (!wdir || !wdir[0]) {
        free(wdir);
        free(wbase);
        return false;
    }

    wchar_t candidate[512];
    wchar_t full[2048];
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int n = 0; n < 1000; n++) {
        if (n == 0) {
            _snwprintf(candidate, 512, L"%ls", wbase);
        } else {
            const wchar_t *dot = wcsrchr(wbase, L'.');
            if (dot && dot != wbase) {
                size_t stem = (size_t)(dot - wbase);
                _snwprintf(candidate, 512, L"%.*ls (%d)%ls", (int)stem, wbase, n, dot);
            } else {
                _snwprintf(candidate, 512, L"%ls (%d)", wbase, n);
            }
        }
        candidate[511] = 0;
        _snwprintf(full, 2048, L"%ls\\%ls", wdir, candidate);
        full[2047] = 0;
        h = CreateFileW(full, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) break;
        DWORD e = GetLastError();
        if (e != ERROR_FILE_EXISTS && e != ERROR_ALREADY_EXISTS) break;
    }
    free(wdir);
    free(wbase);
    if (h == INVALID_HANDLE_VALUE) return false;

    z->recv_fh = h;
    z->recv_open = true;
    z->recv_path_w = xmalloc((wcslen(full) + 1) * sizeof(wchar_t));
    wcscpy(z->recv_path_w, full);
    char *u = wide_to_utf8(full);
    str_copy(z->recv_name, sizeof z->recv_name, u ? u : base);
    free(u);
    z->recv_done = 0;
    return true;
}

static void zm_recv_file_done(Zmodem *z) {
    zm_close_recv_file(z, false);
    z->recv_files++;
    zm_progress(z, z->recv_total, z->recv_total);
}

/* ---------------- sender file handling ---------------- */

static uint64_t zm_total_after(Zmodem *z, int index) {
    uint64_t total = 0;
    for (int i = index + 1; i < z->path_count; i++) total += z->sizes ? z->sizes[i] : 0;
    return total;
}

static void zm_send_zfile(Zmodem *z) {
    unsigned char d[4] = {0, 0, 4 /* ZF1_ZMCLOB */, ZCBIN};
    zm_send_bin_header(z, ZFILE, d, z->use_crc32);
    char meta[2048];
    size_t m = 0;
    size_t nl = strlen(z->send_name);
    if (nl > 1000) nl = 1000;
    memcpy(meta + m, z->send_name, nl);
    m += nl;
    meta[m++] = 0;
    int files_left = z->path_count - z->path_index - 1;
    if (files_left < 0) files_left = 0;
    char tail[256];
    unsigned long long mtime = z->mtimes ? z->mtimes[z->path_index] : 0;
    unsigned long long total_left = zm_total_after(z, z->path_index);
    _snprintf(tail, sizeof tail, "%llu %llo %o 0 %d %llu", (unsigned long long)z->send_size, mtime, 0100644,
              files_left, total_left);
    tail[sizeof tail - 1] = 0;
    size_t tl = strlen(tail);
    if (m + tl + 2 > sizeof meta) tl = sizeof meta - m - 2;
    memcpy(meta + m, tail, tl);
    m += tl;
    meta[m++] = 0;
    zm_send_subpacket(z, (const unsigned char *)meta, m, ZCRCW, z->use_crc32);
}

static void zm_sender_begin_next_file(Zmodem *z) {
    zm_close_send_file(z);
    z->send_hdr_sent = false;
    z->send_retries = 0;
    if (!z->paths || z->path_index >= z->path_count) {
        unsigned char zfin[4] = {0, 0, 0, 0};
        zm_send_hex_header(z, ZFIN, zfin);
        z->state = S_WAIT_FIN;
        return;
    }
    const char *full = z->paths[z->path_index];
    wchar_t *w = utf8_to_wide(full);
    HANDLE h = INVALID_HANDLE_VALUE;
    if (w) {
        h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, NULL);
        free(w);
    }
    if (h == INVALID_HANDLE_VALUE) {
        char msg[512];
        _snprintf(msg, sizeof msg, "ZMODEM 传输失败：无法打开文件 %s", zm_basename(full));
        msg[sizeof msg - 1] = 0;
        zm_finish(z, false, msg, true);
        return;
    }
    z->send_fh = h;
    z->send_size = z->sizes ? z->sizes[z->path_index] : 0;
    if (z->send_size == 0) {
        LARGE_INTEGER sz;
        if (GetFileSizeEx(h, &sz)) z->send_size = (uint64_t)sz.QuadPart;
    }
    z->send_offset = 0;
    str_copy(z->send_name, sizeof z->send_name, zm_basename(full));
    if (!z->send_name[0]) str_copy(z->send_name, sizeof z->send_name, "file");
    zm_send_zfile(z);
    z->state = S_WAIT_RPOS;
    zm_progress(z, 0, z->send_size);
}

/* ---------------- header handlers ---------------- */

static void zm_send_zrinit(Zmodem *z) {
    unsigned char d[4] = {0, 0, 0, (unsigned char)(CANFC32 | CANFDX | CANOVIO)};
    zm_send_hex_header(z, ZRINIT, d);
}

static void zm_send_pos_hdr(Zmodem *z, int type, uint64_t pos) {
    unsigned char d[4];
    put_le32(d, (uint32_t)pos);
    zm_send_hex_header(z, type, d);
}

static void handle_receiver_header(Zmodem *z, int type, const unsigned char d[4]) {
    if (z->draining) {
        switch (type) {
            case ZFIN: {
                unsigned char zfin[4] = {0, 0, 0, 0};
                zm_send_hex_header(z, ZFIN, zfin);
                z->oo_count = 0;
                z->hex_after = P_WAIT_OO;
                break;
            }
            case ZEOF: {
                /* Acknowledge EOF so the sender proceeds to ZFIN instead of
                   stalling; the data itself is still discarded. */
                unsigned char zr[4] = {0, 0, 0, 0};
                zm_send_hex_header(z, ZRINIT, zr);
                z->hex_after = P_HUNT;
                break;
            }
            case ZFILE: {
                /* Skip any following file in a multi-file transfer. */
                unsigned char zskip[4] = {0, 0, 0, 0};
                zm_send_hex_header(z, ZSKIP, zskip);
                z->hex_after = P_HUNT;
                break;
            }
            case ZCAN:
            case ZABORT:
                z->draining = false;
                z->pstate = P_HEX_TERM;
                z->hex_after = P_DONE;
                z->skip_hex_term = false;
                break;
            default:
                z->hex_after = P_HUNT;
                break;
        }
        return;
    }
    switch (type) {
        case ZRQINIT:
            if (z->state == R_WAIT_INIT || z->state == R_WAIT_FILE) {
                zm_send_zrinit(z);
                z->state = R_WAIT_FILE;
            }
            z->hex_after = P_HUNT;
            z->expected_sub = SUB_NONE;
            break;
        case ZSINIT:
            z->expected_sub = SUB_ZSINIT;
            z->sub_len = 0;
            z->sub_crc_len = 0;
            z->esc = 0;
            z->sub_crc32 = z->frame_crc32;
            z->hex_after = P_SUB;
            break;
        case ZFILE:
            if (z->recv_open) zm_close_recv_file(z, true);
            z->state = R_WAIT_FILEINFO;
            z->expected_sub = SUB_FILEINFO;
            z->sub_len = 0;
            z->sub_crc_len = 0;
            z->esc = 0;
            z->sub_crc32 = z->frame_crc32;
            z->hex_after = P_SUB;
            break;
        case ZDATA: {
            uint32_t off = hdr_le32(d);
            if (z->state == R_RECV_DATA || z->state == R_WAIT_FILEINFO) {
                if (off != (uint32_t)z->recv_done) {
                    zm_send_pos_hdr(z, ZRPOS, z->recv_done);
                    z->expected_sub = SUB_NONE;
                    z->hex_after = P_HUNT;
                } else {
                    z->state = R_RECV_DATA;
                    z->expected_sub = SUB_DATA;
                    z->sub_len = 0;
                    z->sub_crc_len = 0;
                    z->esc = 0;
                    z->sub_crc32 = z->frame_crc32;
                    z->hex_after = P_SUB;
                }
            } else {
                z->hex_after = P_HUNT;
            }
            break;
        }
        case ZEOF: {
            uint32_t off = hdr_le32(d);
            if (z->state == R_RECV_DATA && z->recv_open) {
                if ((uint64_t)off == z->recv_done) {
                    zm_recv_file_done(z);
                    zm_send_zrinit(z);
                    z->state = R_WAIT_FILE;
                    z->expected_sub = SUB_NONE;
                } else {
                    zm_send_pos_hdr(z, ZRPOS, z->recv_done);
                    z->state = R_RECV_DATA;
                }
            }
            z->hex_after = P_HUNT;
            break;
        }
        case ZFIN: {
            unsigned char zfin[4] = {0, 0, 0, 0};
            zm_send_hex_header(z, ZFIN, zfin);
            z->state = R_WAIT_FIN_OO;
            z->expected_sub = SUB_NONE;
            z->oo_count = 0;
            z->hex_after = P_WAIT_OO;
            break;
        }
        case ZCAN:
            zm_finish(z, false, "远端取消了 ZMODEM 传输", false);
            if (z->draining) {
                z->draining = false;
                z->pstate = P_DONE;
            }
            break;
        case ZNAK:
        case ZRINIT:
        case ZSKIP:
        default:
            z->hex_after = P_HUNT;
            break;
    }
}

static void handle_sender_header(Zmodem *z, int type, const unsigned char d[4]) {
    switch (type) {
        case ZRINIT: {
            if (z->state == S_WAIT_RINIT) {
                unsigned char flags = d[3];
                z->use_crc32 = (flags & CANFC32) != 0;
                zm_sender_begin_next_file(z);
            } else if (z->state == S_WAIT_EOF_ACK) {
                zm_close_send_file(z);
                z->path_index++;
                zm_sender_begin_next_file(z);
            } else if (z->state == S_SENDING && z->send_offset >= z->send_size) {
                zm_close_send_file(z);
                z->path_index++;
                zm_sender_begin_next_file(z);
            }
            z->hex_after = P_HUNT;
            z->expected_sub = SUB_NONE;
            break;
        }
        case ZRPOS: {
            uint32_t off = hdr_le32(d);
            if ((z->state == S_WAIT_RPOS || z->state == S_SENDING || z->state == S_WAIT_EOF_ACK) &&
                z->send_fh != INVALID_HANDLE_VALUE) {
                if ((uint64_t)off > z->send_size) off = (uint32_t)z->send_size;
                LARGE_INTEGER li;
                li.QuadPart = (LONGLONG)off;
                SetFilePointerEx(z->send_fh, li, NULL, FILE_BEGIN);
                z->send_offset = off;
                z->send_hdr_sent = false;
                z->state = S_SENDING;
                z->send_retries = 0;
                zm_progress(z, z->send_offset, z->send_size);
            }
            z->hex_after = P_HUNT;
            break;
        }
        case ZSKIP:
            if (z->state == S_WAIT_RPOS || z->state == S_SENDING || z->state == S_WAIT_EOF_ACK) {
                z->send_skipped++;
                z->path_index++;
                zm_sender_begin_next_file(z);
            }
            z->hex_after = P_HUNT;
            break;
        case ZNAK:
            if (z->state == S_WAIT_RPOS && z->send_fh != INVALID_HANDLE_VALUE && z->send_retries < 5) {
                z->send_retries++;
                zm_send_zfile(z);
            }
            z->hex_after = P_HUNT;
            break;
        case ZFIN:
            if (z->state == S_WAIT_FIN) {
                tx_raw(z, "OO", 2);
                char msg[128];
                _snprintf(msg, sizeof msg, "ZMODEM 上传完成：%d 个文件", z->path_index - z->send_skipped);
                msg[sizeof msg - 1] = 0;
                zm_finish(z, true, msg, false);
                z->skip_hex_term = true;
            } else {
                zm_finish(z, false, "远端结束了 ZMODEM 会话", false);
                z->skip_hex_term = true;
            }
            break;
        case ZCAN:
            zm_finish(z, false, "远端取消了 ZMODEM 传输", false);
            break;
        case ZABORT:
            zm_finish(z, false, "远端中止了 ZMODEM 传输", false);
            break;
        case ZACK:
        case ZRQINIT:
        default:
            break;
    }
}

static void handle_header(Zmodem *z, int type, const unsigned char d[4], bool from_hex) {
    if (z->role == 0) handle_receiver_header(z, type, d);
    else handle_sender_header(z, type, d);
    if (z->finished && from_hex && !z->draining && z->pstate != P_HEX_TERM) z->skip_hex_term = true;
}

/* ---------------- subpacket completion ---------------- */

static void zm_prepare_sub(Zmodem *z) {
    z->sub_len = 0;
    z->sub_crc_len = 0;
    z->esc = 0;
}

static bool zm_verify_sub_crc(Zmodem *z) {
    unsigned char tok = (unsigned char)z->sub_tok;
    if (z->sub_crc32) {
        uint32_t raw = 0xFFFFFFFFu;
        raw = crc32_raw_update(raw, z->sub, z->sub_len);
        raw = crc32_raw_update(raw, &tok, 1);
        uint32_t fin = ~raw;
        uint32_t got = (uint32_t)z->sub_crc[0] | ((uint32_t)z->sub_crc[1] << 8) |
                       ((uint32_t)z->sub_crc[2] << 16) | ((uint32_t)z->sub_crc[3] << 24);
        return fin == got;
    }
    uint16_t crc = crc16_update(0, z->sub, z->sub_len);
    crc = crc16_update(crc, &tok, 1);
    uint16_t got = (uint16_t)(((uint16_t)z->sub_crc[0] << 8) | z->sub_crc[1]);
    return crc == got;
}

static void zm_handle_fileinfo(Zmodem *z) {
    z->sub[z->sub_len] = 0;
    const unsigned char *p = z->sub;
    size_t len = z->sub_len;
    const unsigned char *nul = memchr(p, 0, len);
    if (!nul) {
        zm_send_pos_hdr(z, ZSKIP, 0);
        zm_send_zrinit(z);
        z->state = R_WAIT_FILE;
        return;
    }
    char raw_name[512];
    size_t nlen = (size_t)(nul - p);
    if (nlen > sizeof raw_name - 1) nlen = sizeof raw_name - 1;
    memcpy(raw_name, p, nlen);
    raw_name[nlen] = 0;
    long long size = -1;
    size_t after = (size_t)(nul - p) + 1;
    if (after < len) {
        const char *meta = (const char *)(p + after);
        if (meta[0]) {
            long long sz = 0;
            unsigned long long mt = 0, md = 0;
            if (sscanf(meta, "%lld %llo %llo", &sz, &mt, &md) >= 1 && sz >= 0) size = sz;
        }
    }
    if (!zm_open_recv_file(z, raw_name)) {
        char msg[512];
        _snprintf(msg, sizeof msg, "ZMODEM 传输失败：无法创建本地文件 %s", zm_basename(raw_name));
        msg[sizeof msg - 1] = 0;
        zm_finish(z, false, msg, true);
        return;
    }
    z->recv_total = size > 0 ? (uint64_t)size : 0;
    z->recv_done = 0;
    zm_progress(z, 0, z->recv_total);
    zm_send_pos_hdr(z, ZRPOS, 0);
    z->state = R_RECV_DATA;
    z->expected_sub = SUB_NONE;
}

static void zm_handle_subpacket_complete(Zmodem *z) {
    bool okcrc = zm_verify_sub_crc(z);
    int tok = z->sub_tok;
    int exp = z->expected_sub;
    if (!okcrc) {
        if (z->role == 0 && exp == SUB_DATA) {
            zm_send_pos_hdr(z, ZRPOS, z->recv_done);
            z->expected_sub = SUB_NONE;
            z->pstate = P_HUNT;
        } else if (z->role == 0 && exp == SUB_FILEINFO) {
            unsigned char zr[4] = {0, 0, 0, 0};
            zm_send_hex_header(z, ZNAK, zr);
            z->expected_sub = SUB_NONE;
            z->pstate = P_HUNT;
        } else {
            z->expected_sub = SUB_NONE;
            z->pstate = P_HUNT;
        }
        zm_prepare_sub(z);
        return;
    }
    if (z->role == 1) {
        z->expected_sub = SUB_NONE;
        z->pstate = P_HUNT;
        zm_prepare_sub(z);
        return;
    }
    if (exp == SUB_FILEINFO) {
        z->expected_sub = SUB_NONE;
        zm_handle_fileinfo(z);
        z->pstate = P_HUNT;
        zm_prepare_sub(z);
        return;
    }
    if (exp == SUB_ZSINIT) {
        unsigned char zack[4] = {0, 0, 0, 0};
        zm_send_hex_header(z, ZACK, zack);
        z->expected_sub = SUB_NONE;
        z->pstate = P_HUNT;
        zm_prepare_sub(z);
        return;
    }
    if (exp == SUB_DATA && z->recv_open) {
        if (z->sub_len) {
            DWORD wr = 0;
            if (!WriteFile(z->recv_fh, z->sub, (DWORD)z->sub_len, &wr, NULL) || wr != z->sub_len) {
                zm_finish(z, false, "ZMODEM 传输失败：写入本地文件失败", true);
                return;
            }
            z->recv_done += wr;
            zm_progress(z, z->recv_done, z->recv_total);
        }
        if (tok == ZCRCW) {
            zm_send_pos_hdr(z, ZACK, z->recv_done);
            z->pstate = P_HUNT;
        } else if (tok == ZCRCQ) {
            zm_send_pos_hdr(z, ZACK, z->recv_done);
            z->pstate = P_SUB;
        } else if (tok == ZCRCG) {
            z->pstate = P_SUB;
        } else {
            z->pstate = P_HUNT;
        }
        zm_prepare_sub(z);
        if (z->finished) return;
        return;
    }
    z->expected_sub = SUB_NONE;
    z->pstate = P_HUNT;
    zm_prepare_sub(z);
}

/* ---------------- parser ---------------- */

static void zm_start_bin_header(Zmodem *z, bool crc32) {
    z->bin_crc32 = crc32;
    z->bin_need = 5 + (crc32 ? 4 : 2);
    z->bin_len = 0;
    z->esc = 0;
    z->pstate = P_BIN;
}

static void zm_start_hex_header(Zmodem *z) {
    z->hex_len = 0;
    z->hex_hi = -1;
    z->pstate = P_HEX;
}

static void zm_bin_header_complete(Zmodem *z) {
    bool okcrc;
    if (z->bin_crc32) {
        uint32_t raw = 0xFFFFFFFFu;
        raw = crc32_raw_update(raw, z->bin_buf, 5);
        uint32_t got = (uint32_t)z->bin_buf[5] | ((uint32_t)z->bin_buf[6] << 8) |
                       ((uint32_t)z->bin_buf[7] << 16) | ((uint32_t)z->bin_buf[8] << 24);
        okcrc = (~raw) == got;
    } else {
        uint16_t crc = crc16_update(0, z->bin_buf, 5);
        uint16_t got = (uint16_t)(((uint16_t)z->bin_buf[5] << 8) | z->bin_buf[6]);
        okcrc = crc == got;
    }
    if (!okcrc) {
        z->pstate = P_HUNT;
        z->esc = 0;
        return;
    }
    z->frame_crc32 = z->bin_crc32;
    int type = z->bin_buf[0] & 0x7F;
    handle_header(z, type, z->bin_buf + 1, false);
    if (!z->finished || z->draining) z->pstate = z->hex_after;
}

static void zm_append_sub(Zmodem *z, unsigned char c) {
    if (z->sub_len >= ZM_MAX_SUB) {
        zm_finish(z, false, "ZMODEM 传输失败：数据子包过大", true);
        return;
    }
    z->sub[z->sub_len++] = c;
}

static bool zm_decode_escaped(Zmodem *z, unsigned char c, unsigned char *out) {
    if (c == ZRUB0) {
        *out = 0x7f;
        return true;
    }
    if (c == ZRUB1) {
        *out = 0xff;
        return true;
    }
    if ((c & 0x60) == 0x40) {
        *out = (unsigned char)(c ^ 0x40);
        return true;
    }
    return false;
}

size_t zmodem_feed(Zmodem *z, const unsigned char *data, size_t len) {
    if (!z || !data || (z->finished && !z->draining)) return 0;
    size_t i = 0;
    while (i < len) {
        if (z->finished && !z->draining && z->pstate != P_HEX_TERM) break;
        unsigned char b = data[i];
        if (z->pstate == P_HEX_TERM) {
            if (is_hex_term(b)) {
                i++;
                continue;
            }
            z->pstate = z->hex_after;
            continue;
        }

        if (b == ZDLE) {
            z->can_run++;
            if (z->can_run >= 5) {
                i++;
                if (z->draining) {
                    z->draining = false;
                    z->pstate = P_DONE;
                } else {
                    zm_finish(z, false, "远端取消了 ZMODEM 传输", false);
                }
                break;
            }
        } else {
            z->can_run = 0;
        }

        switch (z->pstate) {
            case P_HUNT:
                if (b == ZPAD) z->pstate = P_STAR1;
                i++;
                break;
            case P_STAR1:
                if (b == ZPAD) z->pstate = P_STAR2;
                else if (b == ZDLE) z->pstate = P_ZDLE_BIN;
                else z->pstate = P_HUNT;
                i++;
                break;
            case P_STAR2:
                if (b == ZDLE) z->pstate = P_ZDLE_HEX;
                else if (b != ZPAD) z->pstate = P_HUNT;
                i++;
                break;
            case P_ZDLE_BIN:
                if (b == ZBIN) zm_start_bin_header(z, false);
                else if (b == ZBIN32) zm_start_bin_header(z, true);
                else if (b == ZHEX) zm_start_hex_header(z);
                else z->pstate = P_HUNT;
                i++;
                break;
            case P_ZDLE_HEX:
                if (b == ZHEX) zm_start_hex_header(z);
                else if (b == ZBIN) zm_start_bin_header(z, false);
                else if (b == ZBIN32) zm_start_bin_header(z, true);
                else z->pstate = P_HUNT;
                i++;
                break;
            case P_HEX: {
                if (is_skip_byte(b)) {
                    i++;
                    break;
                }
                int v = hex_val(b);
                if (v < 0) {
                    z->hex_hi = -1;
                    z->hex_len = 0;
                    z->pstate = P_HUNT;
                    i++;
                    break;
                }
                if (z->hex_hi < 0) {
                    z->hex_hi = v;
                } else {
                    unsigned char byte = (unsigned char)((z->hex_hi << 4) | v);
                    z->hex_hi = -1;
                    if (z->hex_len < sizeof z->hex_buf) z->hex_buf[z->hex_len++] = byte;
                    if (z->hex_len == 7) {
                        uint16_t crc = zmodem_crc16(z->hex_buf, 5);
                        uint16_t got = (uint16_t)(((uint16_t)z->hex_buf[5] << 8) | z->hex_buf[6]);
                        z->hex_len = 0;
                        if (crc == got) {
                            z->frame_crc32 = false;
                            int type = z->hex_buf[0] & 0x7F;
                            handle_header(z, type, z->hex_buf + 1, true);
                            if (!z->finished || z->draining) z->pstate = P_HEX_TERM;
                        } else {
                            z->pstate = P_HUNT;
                        }
                    }
                }
                i++;
                break;
            }
            case P_BIN:
                if (z->esc == 0) {
                    if (b == ZDLE) {
                        z->esc = 1;
                        i++;
                        break;
                    }
                    if (is_skip_byte(b)) {
                        i++;
                        break;
                    }
                    if (z->bin_len < z->bin_need) z->bin_buf[z->bin_len++] = b;
                    if (z->bin_len == z->bin_need) {
                        z->esc = 0;
                        zm_bin_header_complete(z);
                    }
                    i++;
                } else {
                    if (is_skip_byte(b)) {
                        i++;
                        break;
                    }
                    if (b == ZCRCE || b == ZCRCG || b == ZCRCQ || b == ZCRCW) {
                        z->esc = 0;
                        z->pstate = P_HUNT;
                        z->bin_len = 0;
                        i++;
                        break;
                    }
                    unsigned char outc = 0;
                    if (!zm_decode_escaped(z, b, &outc)) {
                        z->esc = 0;
                        z->pstate = P_HUNT;
                        z->bin_len = 0;
                        i++;
                        break;
                    }
                    z->esc = 0;
                    if (z->bin_len < z->bin_need) z->bin_buf[z->bin_len++] = outc;
                    if (z->bin_len == z->bin_need) zm_bin_header_complete(z);
                    i++;
                }
                break;
            case P_SUB:
                if (z->esc == 0) {
                    if (b == ZDLE) {
                        z->esc = 1;
                        i++;
                        break;
                    }
                    if (is_skip_byte(b)) {
                        i++;
                        break;
                    }
                    zm_append_sub(z, b);
                    i++;
                } else {
                    if (is_skip_byte(b)) {
                        i++;
                        break;
                    }
                    if (b == ZCRCE || b == ZCRCG || b == ZCRCQ || b == ZCRCW) {
                        z->esc = 0;
                        z->sub_tok = b;
                        z->sub_crc_need = z->sub_crc32 ? 4 : 2;
                        z->sub_crc_len = 0;
                        z->pstate = P_SUB_CRC;
                        i++;
                        break;
                    }
                    unsigned char outc = 0;
                    if (!zm_decode_escaped(z, b, &outc)) {
                        z->esc = 0;
                        i++;
                        break;
                    }
                    z->esc = 0;
                    zm_append_sub(z, outc);
                    i++;
                }
                break;
            case P_SUB_CRC:
                if (z->esc == 0) {
                    if (b == ZDLE) {
                        z->esc = 1;
                        i++;
                        break;
                    }
                    if (is_skip_byte(b)) {
                        i++;
                        break;
                    }
                    z->sub_crc[z->sub_crc_len++] = b;
                    i++;
                } else {
                    if (is_skip_byte(b)) {
                        i++;
                        break;
                    }
                    unsigned char outc = 0;
                    if (b == ZCRCE || b == ZCRCG || b == ZCRCQ || b == ZCRCW) {
                        z->esc = 0;
                        i++;
                        break;
                    }
                    if (!zm_decode_escaped(z, b, &outc)) {
                        z->esc = 0;
                        i++;
                        break;
                    }
                    z->esc = 0;
                    z->sub_crc[z->sub_crc_len++] = outc;
                    i++;
                }
                if (z->sub_crc_len >= z->sub_crc_need) {
                    zm_handle_subpacket_complete(z);
                }
                break;
            case P_WAIT_OO:
                if (b == 'O') {
                    z->oo_count++;
                    if (z->oo_count >= 2) {
                        if (z->draining) {
                            z->draining = false;
                            z->pstate = P_DONE;
                        } else {
                            zm_finish_recv_ok(z);
                        }
                    }
                    i++;
                } else {
                    /* lrzsz `sz` flushes its trailing "OO" and then calls
                       tcflush(TCIOFLUSH) right before exiting; on a pty the
                       bytes are occasionally discarded before being read.
                       Any non-'O' byte (usually the shell prompt) means the
                       ZMODEM stream is over: complete successfully and leave
                       the byte for the terminal. */
                    if (z->draining) {
                        z->draining = false;
                        z->pstate = P_DONE;
                    } else {
                        zm_finish_recv_ok(z);
                    }
                    /* b stays unconsumed; the loop exits because finished. */
                }
                break;
            default:
                i++;
                break;
        }
    }
    if (z->finished && z->skip_hex_term && !z->draining) {
        int cnt = 0;
        while (i < len && cnt < 3 && is_hex_term(data[i])) {
            i++;
            cnt++;
        }
        z->skip_hex_term = false;
    }
    zm_flush(z);
    return i;
}

/* ---------------- sender pump ---------------- */

bool zmodem_pump(Zmodem *z) {
    if (!z || z->finished || z->role != 1) return false;
    size_t before = z->tx.len;
    size_t budget = ZM_SEND_BUDGET;
    if (!z->sub) z->sub = xmalloc(ZM_MAX_SUB + 1);

    if (z->state == S_SENDING && z->send_fh != INVALID_HANDLE_VALUE) {
        if (!z->send_hdr_sent) {
            unsigned char d[4];
            put_le32(d, (uint32_t)z->send_offset);
            zm_send_bin_header(z, ZDATA, d, z->use_crc32);
            z->send_hdr_sent = true;
        }
        while (budget > 0) {
            if (z->send_offset >= z->send_size) {
                zm_send_subpacket(z, z->sub, 0, ZCRCE, z->use_crc32);
                unsigned char d[4];
                put_le32(d, (uint32_t)z->send_offset);
                zm_send_bin_header(z, ZEOF, d, z->use_crc32);
                z->state = S_WAIT_EOF_ACK;
                break;
            }
            uint64_t remain = z->send_size - z->send_offset;
            size_t want = remain > ZM_SEND_BLOCK ? ZM_SEND_BLOCK : (size_t)remain;
            DWORD rd = 0;
            if (!ReadFile(z->send_fh, z->sub, (DWORD)want, &rd, NULL) || rd == 0) {
                zm_finish(z, false, "ZMODEM 传输失败：读取本地文件失败", true);
                break;
            }
            bool last = z->send_offset + rd >= z->send_size;
            int endc = last ? ZCRCE : ZCRCG;
            zm_send_subpacket(z, z->sub, rd, endc, z->use_crc32);
            z->send_offset += rd;
            zm_progress(z, z->send_offset, z->send_size);
            if (last) {
                unsigned char d[4];
                put_le32(d, (uint32_t)z->send_offset);
                zm_send_bin_header(z, ZEOF, d, z->use_crc32);
                z->state = S_WAIT_EOF_ACK;
                break;
            }
            if (rd >= budget) break;
            budget -= rd;
            if (z->tx.len > 32768) break;
        }
    }
    bool emitted = z->tx.len > before;
    zm_flush(z);
    return emitted;
}
