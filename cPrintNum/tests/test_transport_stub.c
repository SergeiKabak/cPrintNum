/*
 * test_transport_stub.c — заглушка transport.h для тестов и smoke без принтера.
 *
 * list -> один принтер "Stub Printer";
 * send_raw -> дописывает байты в файл из env PRINTNUM_STUB_SENT
 *             (по умолчанию /tmp/printnum_stub_sent.bin).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "transport.h"

static char g_last_error[256] = "";

static void set_error(const char *msg)
{
    if (!msg) {
        msg = "stub error";
    }
    snprintf(g_last_error, sizeof(g_last_error), "%s", msg);
}

void transport_init(void)
{
    g_last_error[0] = '\0';
}

void transport_shutdown(void)
{
    g_last_error[0] = '\0';
}

int transport_list_printers(PrinterDevice *out_list, int max_count)
{
    if (!out_list || max_count <= 0) {
        return 0;
    }
    memset(&out_list[0], 0, sizeof(out_list[0]));
    snprintf(out_list[0].id, sizeof(out_list[0].id), "%s", "stub:printer0");
    snprintf(out_list[0].name, sizeof(out_list[0].name), "%s", "Stub Printer");
    return 1;
}

int transport_send_raw(const char *device_id, const uint8_t *data, size_t len)
{
    const char *path = getenv("PRINTNUM_STUB_SENT");
    FILE *f;

    (void)device_id;
    if (!path || !*path) {
        path = "/tmp/printnum_stub_sent.bin";
    }
    f = fopen(path, "ab");
    if (!f) {
        set_error("stub: cannot open output file");
        return -1;
    }
    if (len > 0 && fwrite(data, 1, len, f) != len) {
        set_error("stub: write failed");
        fclose(f);
        return -1;
    }
    if (fclose(f) != 0) {
        set_error("stub: close failed");
        return -1;
    }
    g_last_error[0] = '\0';
    return 0;
}

const char *transport_last_error(void)
{
    return g_last_error;
}
