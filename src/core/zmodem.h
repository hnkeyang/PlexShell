#ifndef PLEX_ZMODEM_H
#define PLEX_ZMODEM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Zmodem Zmodem;

typedef struct {
    void *ctx;
    void (*emit)(void *ctx, const char *data, size_t len);
    void (*progress)(void *ctx, const char *filename, uint64_t done, uint64_t total, int receiving);
} ZmodemCallbacks;

/* role: 0 = peer sends files to us (`sz`), 1 = we send files to peer (`rz`). */
Zmodem *zmodem_receiver_create(const ZmodemCallbacks *cb, const char *target_dir_utf8);
Zmodem *zmodem_sender_create(const ZmodemCallbacks *cb, const char *const *paths_utf8, int path_count);
void zmodem_destroy(Zmodem *z);

/* Consume incoming peer bytes. Returns the number of bytes consumed; when the
   session ends, any remaining bytes belong to the terminal stream. */
size_t zmodem_feed(Zmodem *z, const unsigned char *data, size_t len);
/* Generate outgoing frames for a sender (reads local files in bounded chunks).
   Returns true when bytes were emitted. */
bool zmodem_pump(Zmodem *z);
void zmodem_cancel(Zmodem *z);
void zmodem_abort(Zmodem *z, const char *message);
bool zmodem_finished(const Zmodem *z);
bool zmodem_succeeded(const Zmodem *z);
/* True after a receiver failure/abort while the peer may still stream ZMODEM
   bytes; feed() keeps discarding them until the stream ends. */
bool zmodem_draining(const Zmodem *z);
void zmodem_stop_drain(Zmodem *z);
/* Receiver replied ZFIN to the sender and is waiting for the optional
   trailing "OO" acknowledgement (lrzsz `sz` sometimes loses it to tcflush). */
bool zmodem_waiting_fin_oo(const Zmodem *z);
/* Complete a receiver still waiting for "OO" (timeout / no more bytes). */
void zmodem_finish_fin_oo(Zmodem *z);
const char *zmodem_message(const Zmodem *z);
bool zmodem_busy_sending(const Zmodem *z);
int zmodem_role(const Zmodem *z);

/* Standalone helpers (used by the session layer and unit tests). */
#define ZMODEM_CANCEL_LEN 17
void zmodem_cancel_bytes(unsigned char out[ZMODEM_CANCEL_LEN]);
uint16_t zmodem_crc16(const unsigned char *data, size_t len);
uint32_t zmodem_crc32(const unsigned char *data, size_t len);
size_t zmodem_build_hex_header(int type, const unsigned char data[4], char *out, size_t cap);

#endif
