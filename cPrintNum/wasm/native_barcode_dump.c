/*
 * native_barcode_dump.c — нативный дамп pn_barcode_build для tests/wasm_parity.mjs.
 *
 * В CLI main.c есть только --tspl-dump/--pbm (раскладка «номер + QR»), а для
 * /print-barcode отдельного дампа нет. Хелпер линкует тот же переносимый
 * движок (label.c/canvas.c/qr.c/tspl.c) и пишет TSPL+PBM комбинированной
 * этикетки — эталон для buildBarcode() из WASM.
 *
 * usage: native_barcode_dump <paper> <text> <qr_module_px> <label_gap_mm_x10>
 *                            <out.tspl> <out.pbm>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "label.h"

static int write_file(const char *path, const uint8_t *data, size_t len) {
    FILE *f = fopen(path, "wb");
    int rc = 0;
    if (!f) return -1;
    if (len > 0 && fwrite(data, 1, len, f) != len) rc = -1;
    if (fclose(f) != 0) rc = -1;
    return rc;
}

int main(int argc, char **argv) {
    PnLabelParams p;
    PnLabelResult res;
    int rc = 0;

    if (argc < 7) {
        fprintf(stderr,
                "usage: %s <paper> <text> <qr_module_px> <label_gap_mm_x10> "
                "<out.tspl> <out.pbm>\n",
                argv[0]);
        return 2;
    }
    memset(&p, 0, sizeof(p));
    p.paper = argv[1];
    p.text = argv[2];
    p.qr = NULL;
    p.tspl_font = "raster";
    p.qr_with_number = 1;
    p.checker = 1;
    p.checker_mm_x10 = 10;
    p.outline = 1;
    p.outline_mm_x100 = 5;
    p.expand = 500;
    p.qr_module_px = strtol(argv[3], NULL, 10);
    p.label_gap_mm_x10 = strtol(argv[4], NULL, 10);

    if (pn_barcode_build(&p, 1, &res) != 0) {
        fprintf(stderr, "barcode build failed\n");
        return 1;
    }
    if (write_file(argv[5], res.tspl, res.tspl_len) != 0) rc = 1;
    if (rc == 0 && write_file(argv[6], res.pbm, res.pbm_len) != 0) rc = 1;
    pn_label_result_free(&res);
    return rc;
}
