#ifndef PN_TRANSPORT_H
#define PN_TRANSPORT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char id[256];    /* platform-specific identifier for transport_send_raw */
    char name[256];  /* human-readable name (for /listPrinters and UI) */
} PrinterDevice;

/* Platform init/cleanup (WSAStartup on Windows etc.). Optional; safe to call. */
void transport_init(void);
void transport_shutdown(void);

/* Enumerates printers. Returns count (>=0), or -1 on fatal error. */
int transport_list_printers(PrinterDevice *out_list, int max_count);

/* Sends raw bytes to the printer identified by device_id (may be empty to use
 * the default/first available backend). Returns 0 on success, -1 on error. */
int transport_send_raw(const char *device_id, const uint8_t *data, size_t len);

/* Last transport error message (never NULL, may be empty). */
const char *transport_last_error(void);

#ifdef __cplusplus
}
#endif

#endif /* PN_TRANSPORT_H */
