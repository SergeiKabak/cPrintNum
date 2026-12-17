#ifndef PN_QR_H
#define PN_QR_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Departures support: ECC Medium, versions 1..10 (21x21 .. 57x57). */
#define PN_QR_MAX_VERSION 10
/* ((4 * 10 + 17)^2 + 7) / 8 + 1 = 408 bytes (byte 0 = size, then packed bits). */
#define PN_QR_MAX_BYTES 408

typedef struct {
    int size;      /* module count per side: 21..57 */
    int version;   /* 1..10 */
    int mask;      /* 0..7 */
    int mode;      /* 0=Numeric, 1=Alphanumeric, 2=Byte */
    uint8_t modules[PN_QR_MAX_BYTES];
} QrMatrix;

/* Encodes ASCII text into QR (ECC Medium, minimal version for its mode).
 * Returns 0 on success, -1 if text is empty/too long/non-encodable. */
int qr_encode_text(const char *text, QrMatrix *out);

/* Returns 1 if module (x,y) is dark, 0 if light/out of bounds. */
int qr_get_module(const QrMatrix *qr, int x, int y);

size_t qr_buffer_len_for_version(int version);

#ifdef __cplusplus
}
#endif

#endif /* PN_QR_H */
