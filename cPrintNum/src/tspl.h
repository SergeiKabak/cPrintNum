#ifndef PN_TSPL_H
#define PN_TSPL_H

#include <stddef.h>
#include <stdint.h>
#include "canvas.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int width_mm;
    int height_mm;
    int gap_mm;       /* default 2 */
    int gap_offset_mm;/* default 0 */
    int direction;    /* default 1 */
    int copies;       /* default 1 */
    int density;      /* 0 = printer default */
    int speed;        /* 0 = printer default */
    /* Optional native TSPL TEXT command (e.g. font "7" = OCR-B 21x27).
     * Emitted after BITMAP data, before PRINT, when font[0] && text[0]. */
    const char *text;
    int text_x;
    int text_y;
    int text_x_mul;
    int text_y_mul;
    char font[16];
} TsplOptions;

void tspl_options_default(TsplOptions *opt);

/* Allocates and builds full TSPL job (malloc'ed *out_buf, caller frees).
 * TSPL BITMAP polarity: canvas 1=black is inverted to 0 bit for printer.
 * Returns 0 on success, -1 on error. */
int tspl_build(const Canvas *canvas, const TsplOptions *opt,
               uint8_t **out_buf, size_t *out_len);

/* Writes TSPL job to file (debug dump). Returns 0 on success. */
int tspl_save_file(const Canvas *canvas, const TsplOptions *opt, const char *path);

#ifdef __cplusplus
}
#endif

#endif /* PN_TSPL_H */
