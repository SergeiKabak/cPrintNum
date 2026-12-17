#ifndef PN_CANVAS_H
#define PN_CANVAS_H

#include <stdint.h>
#include "qr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Monochrome 1-bit canvas. Pixel bit semantics: 1 = black (ink), 0 = white. */
typedef struct {
    int width_px;
    int height_px;
    int stride;        /* bytes per row = (width_px + 7) / 8 */
    uint8_t *pixels;   /* rows top-down, bit 7 = leftmost pixel in byte */
} Canvas;

int canvas_init(Canvas *c, int width_px, int height_px);
void canvas_free(Canvas *c);
void canvas_clear(Canvas *c);
void canvas_set_pixel(Canvas *c, int x, int y, int black);
void canvas_fill_rect(Canvas *c, int x, int y, int w, int h, int black);

/* Renders QR matrix at (x,y); each module is module_px x module_px pixels. */
void canvas_draw_qr(Canvas *c, const QrMatrix *qr, int x, int y, int module_px);

/* Draws UTF-8 text with built-in bitmap font (digits, Latin, basic Cyrillic).
 * pixel_size is the glyph cell height in pixels (scaled bitmap, 8..200).
 * bold=nonzero applies a 1-pixel right embolden. */
void canvas_draw_text(Canvas *c, int x, int y, const char *text, int pixel_size, int bold);
/* Draws text with checkerboard fill and optional black contour to save
 * thermal printhead energy (cell_px <= 0 means plain text). */
void canvas_draw_text_checker(Canvas *c, int x, int y, const char *text,
                              int pixel_size, int bold, int cell_px, int outline_px);
int canvas_text_width(const char *text, int pixel_size, int bold);
int canvas_text_height(int pixel_size);

/* Saves canvas as binary PBM (P4), useful for debugging without a printer. */
int canvas_save_pbm(const Canvas *c, const char *path);

#ifdef __cplusplus
}
#endif

#endif /* PN_CANVAS_H */
