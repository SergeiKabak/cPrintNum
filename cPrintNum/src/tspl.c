/* tspl.c — сборка TSPL-пакета (TSPL/TSPL2, 203 dpi термопринтеры). */
#include "tspl.h"

#include <limits.h>
#include <stdio.h> /* snprintf (в WASM — wasm/include/stdio.h, без libc) */
#include <stdlib.h>
#include <string.h>

/* Разумные пределы, чтобы отсечь заведомо некорректные размеры и
 * переполнения при расчёте длины пакета. */
#define TSPL_MAX_DIM_PX     16384
#define TSPL_MAX_PACKET     (64u * 1024u * 1024u)

void tspl_options_default(TsplOptions *opt)
{
    if (!opt) {
        return;
    }
    opt->width_mm = 58;
    opt->height_mm = 40;
    opt->gap_mm = 3;
    opt->gap_offset_mm = 0;
    opt->direction = 1;
    opt->copies = 1;
    opt->density = 0;
    opt->speed = 0;
    opt->text = NULL;
    opt->text_x = 0;
    opt->text_y = 0;
    opt->text_x_mul = 1;
    opt->text_y_mul = 1;
    opt->font[0] = 0;
}

int tspl_build(const Canvas *canvas, const TsplOptions *opt,
               uint8_t **out_buf, size_t *out_len)
{
    TsplOptions def;
    int width_mm, height_mm, gap_mm, gap_offset_mm, direction, copies;
    int density, speed;
    int stride;
    size_t rows;
    size_t data_len;
    size_t header_len;
    size_t tail_len;
    size_t total;
    char header[256];
    char tail[64];
    int hn;
    int tn;
    uint8_t *buf;
    size_t y;

    if (out_buf) {
        *out_buf = NULL;
    }
    if (out_len) {
        *out_len = 0;
    }
    if (!out_buf || !out_len || !canvas || !canvas->pixels) {
        return -1;
    }

    if (!opt) {
        tspl_options_default(&def);
        opt = &def;
    }

    if (canvas->width_px <= 0 || canvas->height_px <= 0) {
        return -1;
    }
    if (canvas->width_px > TSPL_MAX_DIM_PX || canvas->height_px > TSPL_MAX_DIM_PX) {
        return -1;
    }

    width_mm = opt->width_mm;
    height_mm = opt->height_mm;
    gap_mm = opt->gap_mm;
    gap_offset_mm = opt->gap_offset_mm;
    direction = opt->direction;
    copies = opt->copies;
    density = opt->density;
    speed = opt->speed;

    if (width_mm <= 0 || height_mm <= 0) {
        return -1;
    }
    if (gap_mm < 0) {
        gap_mm = 0;
    }
    if (gap_offset_mm < 0) {
        gap_offset_mm = 0;
    }
    if (direction != 0 && direction != 1) {
        direction = 1;
    }
    if (copies < 1) {
        copies = 1;
    }
    if (density < 0) {
        density = 0;
    }
    if (speed < 0) {
        speed = 0;
    }

    stride = (canvas->width_px + 7) / 8;
    rows = (size_t)canvas->height_px;
    if (stride <= 0) {
        return -1;
    }
    if ((size_t)stride > SIZE_MAX / rows) {
        return -1;
    }
    data_len = (size_t)stride * rows;
    if (data_len > TSPL_MAX_PACKET) {
        return -1;
    }

    if (density > 0 && speed > 0) {
        hn = snprintf(header, sizeof(header),
                      "SIZE %d mm, %d mm\r\n"
                      "GAP %d mm, %d mm\r\n"
                      "DIRECTION %d\r\n"
                      "DENSITY %d\r\n"
                      "SPEED %d\r\n"
                      "CLS\r\n"
                      "BITMAP 0,0,%d,%d,1,",
                      width_mm, height_mm, gap_mm, gap_offset_mm,
                      direction, density, speed,
                      stride, canvas->height_px);
    } else if (density > 0) {
        hn = snprintf(header, sizeof(header),
                      "SIZE %d mm, %d mm\r\n"
                      "GAP %d mm, %d mm\r\n"
                      "DIRECTION %d\r\n"
                      "DENSITY %d\r\n"
                      "CLS\r\n"
                      "BITMAP 0,0,%d,%d,1,",
                      width_mm, height_mm, gap_mm, gap_offset_mm,
                      direction, density,
                      stride, canvas->height_px);
    } else if (speed > 0) {
        hn = snprintf(header, sizeof(header),
                      "SIZE %d mm, %d mm\r\n"
                      "GAP %d mm, %d mm\r\n"
                      "DIRECTION %d\r\n"
                      "SPEED %d\r\n"
                      "CLS\r\n"
                      "BITMAP 0,0,%d,%d,1,",
                      width_mm, height_mm, gap_mm, gap_offset_mm,
                      direction, speed,
                      stride, canvas->height_px);
    } else {
        hn = snprintf(header, sizeof(header),
                      "SIZE %d mm, %d mm\r\n"
                      "GAP %d mm, %d mm\r\n"
                      "DIRECTION %d\r\n"
                      "CLS\r\n"
                      "BITMAP 0,0,%d,%d,1,",
                      width_mm, height_mm, gap_mm, gap_offset_mm,
                      direction, stride, canvas->height_px);
    }
    if (hn <= 0 || (size_t)hn >= sizeof(header)) {
        return -1;
    }

    tn = snprintf(tail, sizeof(tail), "\r\nPRINT %d,1\r\n", copies);
    if (tn <= 0 || (size_t)tn >= sizeof(tail)) {
        return -1;
    }

    header_len = (size_t)hn;
    tail_len = (size_t)tn;
    /* Optional native TEXT command (font "7" OCR-B etc.) after bitmap. */
    {
        int has_text = (opt->text && opt->text[0] && opt->font[0]);
        char text_line[512];
        int xmul = opt->text_x_mul > 0 ? opt->text_x_mul : 1;
        int ymul = opt->text_y_mul > 0 ? opt->text_y_mul : 1;
        if (has_text) {
            size_t esc = 0;
            for (const char *q = opt->text; *q; q++) {
                if (*q == '"' || *q == '\\') esc++;
                esc++;
            }
            if (esc > 400) return -1;
            int pfx = snprintf(text_line, sizeof(text_line),
                               "\r\nTEXT %d,%d,\"%s\",0,%d,%d,\"",
                               opt->text_x, opt->text_y, opt->font, xmul, ymul);
            if (pfx <= 0 || (size_t)pfx >= sizeof(text_line)) return -1;
            /* Build full TEXT line into heap in second phase? Simpler: store
             * escaped into local buffer (max 400*2+128 < 1024). */
            char line[1024];
            size_t lp = 0;
            memcpy(line, text_line, (size_t)pfx);
            lp = (size_t)pfx;
            for (const char *q = opt->text; *q && lp + 3 < sizeof(line); q++) {
                if (*q == '"' || *q == '\\') line[lp++] = '\\';
                line[lp++] = *q;
            }
            if (lp + 1 >= sizeof(line)) return -1;
            line[lp++] = '"';
            if (header_len > SIZE_MAX - data_len ||
                header_len + data_len > SIZE_MAX - lp ||
                header_len + data_len + lp > SIZE_MAX - tail_len) {
                return -1;
            }
            total = header_len + data_len + lp + tail_len;
            if (total > TSPL_MAX_PACKET || total > (64u * 1024u * 1024u)) return -1;
            buf = (uint8_t *)malloc(total);
            if (!buf) return -1;
            memcpy(buf, header, header_len);
            /* copy bitmap with inversion below via helper? do inline */
            {
                int src_stride = canvas->stride;
                uint8_t *dst = buf + header_len;
                if (src_stride <= 0) src_stride = stride;
                if (src_stride < stride) { free(buf); return -1; }
                for (y = 0; y < rows; y++) {
                    const uint8_t *src = canvas->pixels + y * (size_t)src_stride;
                    for (size_t x = 0; x < (size_t)stride; x++)
                        dst[y * (size_t)stride + x] = (uint8_t)(~src[x]);
                }
            }
            memcpy(buf + header_len + data_len, line, lp);
            memcpy(buf + header_len + data_len + lp, tail, tail_len);
            *out_buf = buf;
            *out_len = total;
            return 0;
        }
    }
    if (header_len > SIZE_MAX - data_len ||
        header_len + data_len > SIZE_MAX - tail_len) {
        return -1;
    }
    total = header_len + data_len + tail_len;
    if (total > TSPL_MAX_PACKET) {
        return -1;
    }

    buf = (uint8_t *)malloc(total);
    if (!buf) {
        return -1;
    }

    memcpy(buf, header, header_len);

    /* Строки холста: canvas 1 = чёрный -> TSPL 0 = прожиг,
     * поэтому инвертируем каждый байт каждой строки. Если stride холста
     * больше минимального (выравнивание), берём только нужные байты. */
    {
        int src_stride = canvas->stride;
        uint8_t *dst = buf + header_len;
        if (src_stride <= 0) {
            src_stride = stride;
        }
        if (src_stride < stride) {
            free(buf);
            return -1;
        }
        for (y = 0; y < rows; y++) {
            const uint8_t *src = canvas->pixels + y * (size_t)src_stride;
            size_t x;
            for (x = 0; x < (size_t)stride; x++) {
                dst[y * (size_t)stride + x] = (uint8_t)(~src[x]);
            }
        }
    }

    memcpy(buf + header_len + data_len, tail, tail_len);

    *out_buf = buf;
    *out_len = total;
    return 0;
}

#ifndef PN_WASM
int tspl_save_file(const Canvas *canvas, const TsplOptions *opt, const char *path)
{
    uint8_t *buf = NULL;
    size_t len = 0;
    FILE *f;
    int rc = 0;

    if (!path || !*path) {
        return -1;
    }
    if (tspl_build(canvas, opt, &buf, &len) != 0) {
        return -1;
    }
    f = fopen(path, "wb");
    if (!f) {
        free(buf);
        return -1;
    }
    if (len > 0 && fwrite(buf, 1, len, f) != len) {
        rc = -1;
    }
    if (fclose(f) != 0) {
        rc = -1;
    }
    free(buf);
    return rc;
}
#endif /* !PN_WASM */
