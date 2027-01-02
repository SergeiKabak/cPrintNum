/*
 * label.c — переносимая раскладка этикетки (без ОС, без файлового I/O).
 *
 * Строит монохромный холст (canvas.c), кодирует QR (qr.c) и собирает
 * TSPL-джоб (tspl.c). Результат (TSPL и, по запросу, PBM) возвращается
 * в памяти: одинаково работает в нативном сервере и в wasm32-сборке.
 */
#include "label.h"

#include <stdlib.h>
#include <string.h>

#include "canvas.h"
#include "qr.h"
#include "tspl.h"

/* ============================================================
 * Small string helpers (локальные копии: main.c их не экспортирует)
 * ============================================================ */

static void label_str_copy(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    if (cap == 0) return;
    if (src) {
        for (; i + 1 < cap && src[i]; i++) dst[i] = src[i];
    }
    dst[i] = 0;
}

static void label_str_append(char *dst, size_t cap, const char *src) {
    size_t n, i = 0;
    if (cap == 0 || !src) return;
    n = strlen(dst);
    if (n >= cap) return;
    for (; n + i + 1 < cap && src[i]; i++) dst[n + i] = src[i];
    dst[n + i] = 0;
}

/* ============================================================
 * Paper / label layout
 * ============================================================ */

static int parse_paper(const char *s, int *w_mm, int *h_mm) {
    int wv = 0, hv = 0;
    const char *p = s;
    if (!s) return 0;
    if (*p < '0' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') {
        wv = wv * 10 + (int)(*p - '0');
        if (wv > 500) return 0;
        p++;
    }
    if (*p != '*') return 0;
    p++;
    if (*p < '0' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') {
        hv = hv * 10 + (int)(*p - '0');
        if (hv > 500) return 0;
        p++;
    }
    if (*p != 0) return 0;
    if (wv < 1 || hv < 1 || wv > 500 || hv > 500) return 0;
    *w_mm = wv;
    *h_mm = hv;
    return 1;
}

static int paper_to_px(const PnLabelParams *p, int *w_px, int *h_px,
                       int *w_mm, int *h_mm) {
    int wm = 0, hm = 0, wp, hp;
    if (!parse_paper(p->paper, &wm, &hm)) return -1;
    wp = (int)((double)wm * 203.0 / 25.4 + 0.5);
    hp = (int)((double)hm * 203.0 / 25.4 + 0.5);
    if (wp < 1 || hp < 1 || wp > 4096 || hp > 4096) return -1;
    if (w_px) *w_px = wp;
    if (h_px) *h_px = hp;
    if (w_mm) *w_mm = wm;
    if (h_mm) *h_mm = hm;
    return 0;
}

static int count_digits(const char *s) {
    int n = 0;
    for (; *s; s++) {
        if (*s >= '0' && *s <= '9') n++;
    }
    return n;
}

static int number_is_bold(const PnLabelParams *p, const char *text) {
    long long val = 0;
    int seen = 0;
    const char *q = text;
    if (!p->hybrid) return 0;
    if (*q == '-') q++;
    while (*q >= '0' && *q <= '9') {
        if (val < 1000000000LL) val = val * 10 + (long long)(*q - '0');
        seen = 1;
        q++;
    }
    if (!seen) return 0;
    return val >= (long long)p->expand;
}

static int fit_text_size(const char *text, int max_w, int max_h, int bold,
                         int start) {
    int sz = start;
    if (sz > 200) sz = 200;
    if (sz < 8) sz = 8;
    while (sz > 8) {
        int tw = canvas_text_width(text, sz, bold);
        int th = canvas_text_height(sz);
        if (tw <= max_w && th <= max_h) break;
        sz--;
    }
    return sz;
}

/* Checkerboard cell size for text with given digit count (old GDI parity). */
static int checker_cell_px_cfg(const PnLabelParams *p, int digits) {
    double mm;
    int cell, cfg;
    if (digits <= 1) mm = 0.5;
    else if (digits == 2) mm = 0.25;
    else if (digits == 3) mm = 0.125;
    else mm = 0.05;
    cell = (int)(mm / 25.4 * 203.0 + 0.5);
    if (cell < 2) cell = 2;
    cfg = (int)(((double)p->checker_mm_x10 / 10.0) / 25.4 * 203.0 + 0.5);
    if (cfg >= 1 && cell > cfg) cell = cfg;
    return cell;
}

/* Contour thickness in pixels (outlineMm stored in 0.01 mm). */
static int outline_pen_px_cfg(const PnLabelParams *p) {
    int pen = (int)(((double)p->outline_mm_x100 / 100.0) / 25.4 * 203.0 + 0.5);
    if (p->outline_mm_x100 > 0 && pen < 1) pen = 1;
    if (pen < 0) pen = 0;
    if (pen > 32) pen = 32;
    return pen;
}

static void draw_text_cfg(Canvas *c, const PnLabelParams *p, int x, int y,
                          const char *text, int size, int bold) {
    if (!text || !text[0]) return;
    if (p && p->checker) {
        int cell = checker_cell_px_cfg(p, count_digits(text));
        int pen = p->outline ? outline_pen_px_cfg(p) : 0;
        canvas_draw_text_checker(c, x, y, text, size, bold, cell, pen);
    } else {
        canvas_draw_text(c, x, y, text, size, bold);
    }
}

static void draw_centered_text(Canvas *c, const PnLabelParams *p, const char *text,
                               int x, int y, int w, int h,
                               int bold, int underline, int start_size) {
    int sz, tw, th, tx, ty;
    if (w < 1 || h < 1 || !text[0]) return;
    sz = fit_text_size(text, w, h, bold, start_size);
    tw = canvas_text_width(text, sz, bold);
    th = canvas_text_height(sz);
    tx = x + (w - tw) / 2;
    ty = y + (h - th) / 2;
    if (tx < 0) tx = 0;
    if (ty < 0) ty = 0;
    if (tx >= c->width_px) tx = c->width_px - 1;
    if (ty >= c->height_px) ty = c->height_px - 1;
    draw_text_cfg(c, p, tx, ty, text, sz, bold);
    if (underline) {
        int lw = tw;
        int lh = th / 12;
        int ly = ty + th + th / 10;
        int lx = tx;
        if (lh < 1) lh = 1;
        if (lw < 1) lw = 1;
        if (ly + lh > c->height_px) ly = c->height_px - lh;
        if (ly < 0) ly = 0;
        if (lx + lw > c->width_px) lw = c->width_px - lx;
        if (lw > 0) canvas_fill_rect(c, lx, ly, lw, lh, 1);
    }
}

typedef struct {
    char main_text[256];
    char header_text[256];
    int show_header;
    int force_left_header;
    int underline;
    int bold;
} TsplLabelText;

static int all_digits_str(const char *s) {
    if (!s || !s[0]) return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return 0;
    }
    return 1;
}

/* Повторяет prepare_label_data() из GDI-сборки: idNum/endLine/hybrid. */
static void prepare_tspl_label_text(const PnLabelParams *p, const char *text,
                                    TsplLabelText *out) {
    const char *dash;
    char raw_main[256];
    char raw_header[256];
    memset(out, 0, sizeof(*out));
    if (!text) text = "";

    if (text[0] == '-' && all_digits_str(text + 1)) {
        label_str_copy(out->main_text, sizeof(out->main_text), text);
        out->bold = number_is_bold(p, text);
        out->underline = p->end_line;
        if (!p->end_line)
            label_str_append(out->main_text, sizeof(out->main_text), ".");
        return;
    }

    raw_main[0] = 0;
    raw_header[0] = 0;
    dash = text;
    while (*dash && *dash != '-') dash++;
    if (*dash == '-') {
        size_t n = (size_t)(dash - text);
        if (n > 255) n = 255;
        memcpy(raw_main, text, n);
        raw_main[n] = 0;
        label_str_copy(raw_header, sizeof(raw_header), dash + 1);
    } else {
        label_str_copy(raw_main, sizeof(raw_main), text);
    }

    {
        int bold = number_is_bold(p, text);
        if (bold && raw_header[0]) {
            /* hybrid: мелкая первая часть с дефисом, крупная — вторая */
            label_str_copy(out->header_text, sizeof(out->header_text), raw_main);
            label_str_copy(out->main_text, sizeof(out->main_text), raw_header);
            out->force_left_header = 1;
            out->show_header = 1;
        } else {
            label_str_copy(out->main_text, sizeof(out->main_text), raw_main);
            out->show_header = raw_header[0] && p->id_num;
            if (out->show_header) {
                label_str_copy(out->header_text, sizeof(out->header_text), raw_header);
            }
        }
        out->bold = bold;
    }

    if (out->show_header && out->header_text[0]) {
        char tmp[260];
        tmp[0] = 0;
        if (out->force_left_header) {
            label_str_append(tmp, sizeof(tmp), out->header_text);
            label_str_append(tmp, sizeof(tmp), "-");
        } else {
            label_str_append(tmp, sizeof(tmp), "-");
            label_str_append(tmp, sizeof(tmp), out->header_text);
        }
        label_str_copy(out->header_text, sizeof(out->header_text), tmp);
    }

    out->underline = p->end_line;
    if (!p->end_line)
        label_str_append(out->main_text, sizeof(out->main_text), ".");
}

/* Мелкий колонтитул (idNum/hybrid) в правом верхнем углу области номера. */
static void draw_tspl_header(Canvas *out, const PnLabelParams *p, const char *header,
                             int area_x, int area_w, int area_y, int h) {
    int start, sz, tw, tx, ty;
    if (!header || !header[0] || area_w < 8) return;
    start = h * 20 / 100;
    if (start < 8) start = 8;
    sz = fit_text_size(header, area_w, h / 3, 0, start);
    tw = canvas_text_width(header, sz, 0);
    tx = area_x + area_w - tw;
    if (tx < area_x) tx = area_x;
    ty = area_y < 0 ? 0 : area_y;
    draw_text_cfg(out, p, tx, ty, header, sz, 0);
}

/* TSPL built-in font cell sizes at multiplier 1 (from TSPL/TSPL2 manual). */
static int tspl_font_cell(const char *font, int *cw, int *ch) {
    if (!font || !font[0]) return 0;
    if (strcmp(font, "1") == 0) { *cw = 8;  *ch = 12; return 1; }
    if (strcmp(font, "2") == 0) { *cw = 12; *ch = 20; return 1; }
    if (strcmp(font, "3") == 0) { *cw = 16; *ch = 24; return 1; }
    if (strcmp(font, "4") == 0) { *cw = 24; *ch = 32; return 1; }
    if (strcmp(font, "5") == 0) { *cw = 32; *ch = 48; return 1; }
    if (strcmp(font, "6") == 0) { *cw = 14; *ch = 19; return 1; }
    if (strcmp(font, "7") == 0) { *cw = 21; *ch = 27; return 1; } /* OCR-B */
    if (strcmp(font, "8") == 0) { *cw = 21; *ch = 27; return 1; }
    return 0;
}

static int tspl_font_is_native(const PnLabelParams *p) {
    if (!p || !p->tspl_font || !p->tspl_font[0]) return 0;
    if (strcmp(p->tspl_font, "raster") == 0) return 0;
    if (strcmp(p->tspl_font, "0") == 0) return 0;
    {
        int cw, ch;
        return tspl_font_cell(p->tspl_font, &cw, &ch);
    }
}

/* Fits native TSPL TEXT into an area with integer multipliers and centers it.
 * Returns 1 if layout stored in info, 0 if it does not fit (raster fallback). */
static int layout_native_text(LabelInfo *info, const PnLabelParams *p,
                              const char *text, int area_x, int area_y,
                              int area_w, int area_h) {
    int cw = 0, ch = 0, n, mx, my, m, tw, th, x, y;
    long long base_w;
    if (!info || !text || !text[0] || area_w <= 0 || area_h <= 0) return 0;
    if (!p->tspl_font || !tspl_font_cell(p->tspl_font, &cw, &ch)) return 0;
    n = (int)strlen(text);
    if (n <= 0 || n > 200) return 0;
    base_w = (long long)n * (long long)cw;
    mx = (int)((long long)area_w / base_w);
    my = area_h / ch;
    m = mx < my ? mx : my;
    if (m < 1) return 0;
    if (m > 8) m = 8;
    tw = (int)base_w * m;
    th = ch * m;
    x = area_x + (area_w - tw) / 2;
    y = area_y + (area_h - th) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    info->has_native_text = 1;
    label_str_copy(info->native_text, sizeof(info->native_text), text);
    label_str_copy(info->native_font, sizeof(info->native_font), p->tspl_font);
    info->native_x = x;
    info->native_y = y;
    info->native_xmul = m;
    info->native_ymul = m;
    return 1;
}

// Builds the "cell number + optional QR" label.
static int build_number_label(const PnLabelParams *p, const char *text,
                              const char *qr_text, Canvas *out,
                              LabelInfo *info) {
    int w = 0, h = 0;
    const char *use_qr;
    if (info) memset(info, 0, sizeof(*info));
    if (paper_to_px(p, &w, &h, NULL, NULL) != 0) return -1;
    if (canvas_init(out, w, h) != 0) return -1;
    canvas_clear(out);

    TsplLabelText lt;
    prepare_tspl_label_text(p, text, &lt);

    use_qr = (p->qr_with_number && qr_text && qr_text[0]) ? qr_text : NULL;
    if (use_qr) {
        QrMatrix qr;
        int modules, margin_x, margin_y, avail_h, gap, digits, module_px;
        int side, qr_x, qr_y, text_w;
        if (qr_encode_text(use_qr, &qr) != 0) {
            canvas_free(out);
            return -1;
        }
        modules = qr.size + 8; // quiet zone 4 modules on every side
        margin_x = w * 5 / 100;
        margin_y = h * 5 / 100;
        if (margin_x < 1) margin_x = 1;
        if (margin_y < 1) margin_y = 1;
        avail_h = h - 2 * margin_y;
        if (avail_h < 1) avail_h = 1;
        gap = (int)(1.0 / 25.4 * 203.0 + 0.5); // ~1 mm = 8 px
        if (gap < 4) gap = 4;
        digits = count_digits(text);

        if (p->qr_module_px > 0) {
            int avail_w, max_by_h, max_by_w;
            module_px = (int)p->qr_module_px;
            if (module_px > 8) module_px = 8;
            max_by_h = avail_h / modules;
            avail_w = w - 2 * margin_x - gap - 24; // leave room for text
            max_by_w = avail_w > 0 ? avail_w / modules : 0;
            if (module_px > max_by_h) module_px = max_by_h;
            if (module_px > max_by_w) module_px = max_by_w;
            if (module_px < 1) module_px = 1;
        } else {
            int qr_percent = digits <= 3 ? 40 : 48;
            int target = (w - 2 * margin_x) * qr_percent / 100;
            if (target > avail_h) target = avail_h;
            module_px = target / modules;
            if (module_px < 1) module_px = 1;
        }

        side = modules * module_px;
        qr_x = w - margin_x - side;
        qr_y = (h - side) / 2;
        if (qr_x < 0) qr_x = 0;
        if (qr_y < 0) qr_y = 0;

        canvas_draw_qr(out, &qr,
                       qr_x + 4 * module_px, qr_y + 4 * module_px, module_px);
        if (info) {
            info->has_qr = 1;
            info->qr_size = qr.size;
            info->qr_module_px = module_px;
            info->qr_side_px = side;
        }

        text_w = qr_x - gap;
        if (text_w > 8) {
            int area_x = 4;
            int area_w = text_w - 8;
            int area_y = margin_y;
            int area_h = h - 2 * margin_y;
            if (area_h < 1) {
                area_y = 0;
                area_h = h;
            }
            if (area_w < 1) {
                area_x = 0;
                area_w = text_w;
            }
            if (!(tspl_font_is_native(p) &&
                  layout_native_text(info, p, lt.main_text, area_x, area_y,
                                     area_w, area_h))) {
                draw_centered_text(out, p, lt.main_text, area_x, area_y, area_w, area_h,
                                   lt.bold, lt.underline, area_h);
            }
            if (lt.show_header) {
                draw_tspl_header(out, p, lt.header_text, area_x, area_w, area_y, h);
            }
        }
    } else {
        int margin_x = w * 5 / 100;
        int margin_y = h * 5 / 100;
        int area_w, area_h;
        if (margin_x < 4) margin_x = 4;
        if (margin_y < 4) margin_y = 4;
        area_w = w - 2 * margin_x;
        area_h = h - 2 * margin_y;
        if (area_w < 1) {
            margin_x = 0;
            area_w = w;
        }
        if (area_h < 1) {
            margin_y = 0;
            area_h = h;
        }
        if (!(tspl_font_is_native(p) &&
              layout_native_text(info, p, lt.main_text, margin_x, margin_y,
                                 area_w, area_h))) {
            draw_centered_text(out, p, lt.main_text, margin_x, margin_y, area_w, area_h,
                               lt.bold, lt.underline, area_h);
        }
        if (lt.show_header) {
            draw_tspl_header(out, p, lt.header_text, margin_x, area_w, margin_y, h);
        }
    }
    return 0;
}

// Builds the combined QR label for /print-barcode, matching the old GDI
// draw_qr_label_core layout: two QR codes (left and right), text centered
// between them in two lines — the last 4 chars are bold.
static int build_barcode_label(const PnLabelParams *p, const char *text,
                               Canvas *out, LabelInfo *info) {
    int w = 0, h = 0;
    QrMatrix qr;
    int qr_modules, margin_x, gap_between, prefix_size, suffix_size;
    int module_px, qr_side, left_x, right_x, qr_y;
    int n, split, quiet_px, text_gap, center_left, center_right, center_w, cx;
    char prefix[256], suffix[256];
    if (info) memset(info, 0, sizeof(*info));
    if (paper_to_px(p, &w, &h, NULL, NULL) != 0) return -1;
    if (qr_encode_text(text, &qr) != 0) return -1;
    if (canvas_init(out, w, h) != 0) return -1;
    canvas_clear(out);

    qr_modules = qr.size + 8; /* quiet zone 4 modules on each side */
    margin_x = (int)(0.5 / 25.4 * 203.0 + 0.5);          /* 0.5 mm = 4 px */
    if (margin_x < 1) margin_x = 1;
    gap_between = (int)(0.125 / 25.4 * 203.0 + 0.5);     /* 0.125 mm = 1 px */
    if (gap_between < 0) gap_between = 0;
    prefix_size = (int)(4.0 / 25.4 * 203.0 + 0.5);       /* 4 mm = 32 px */
    suffix_size = (int)(6.0 / 25.4 * 203.0 + 0.5);       /* 6 mm = 48 px */
    if (prefix_size < 8) prefix_size = 8;
    if (suffix_size < 10) suffix_size = 10;

    /* Module size: configured qrModulePx (clamped to fit), or 0 = auto. */
    if (p->qr_module_px > 0) {
        module_px = (int)p->qr_module_px;
        if (module_px > 8) module_px = 8;
    } else {
        const int min_text_w = 88;
        int avail_w = w - 2 * margin_x - min_text_w;
        int avail_h = h - 4;
        int by_w = avail_w > 0 ? avail_w / (2 * qr_modules) : 0;
        int by_h = avail_h > 0 ? avail_h / qr_modules : 0;
        module_px = by_w < by_h ? by_w : by_h;
        if (module_px < 1) module_px = 1;
    }
    {
        const int min_text_w = 88;
        int avail_w = w - 2 * margin_x - min_text_w;
        int avail_h = h - 4;
        int max_w = avail_w > 0 ? avail_w / (2 * qr_modules) : 0;
        int max_h = avail_h > 0 ? avail_h / qr_modules : 0;
        if (module_px > max_w) module_px = max_w;
        if (module_px > max_h) module_px = max_h;
        if (module_px < 1) module_px = 1;
    }

    qr_side = qr_modules * module_px;
    left_x = margin_x;
    right_x = w - margin_x - qr_side;
    qr_y = (h - qr_side) / 2;
    if (left_x < 0) left_x = 0;
    if (right_x < left_x) right_x = left_x;
    if (qr_y < 0) qr_y = 0;

    canvas_draw_qr(out, &qr, left_x + 4 * module_px, qr_y + 4 * module_px,
                   module_px);
    canvas_draw_qr(out, &qr, right_x + 4 * module_px, qr_y + 4 * module_px,
                   module_px);
    if (info) {
        info->has_qr = 1;
        info->qr_size = qr.size;
        info->qr_module_px = module_px;
        info->qr_side_px = qr_side;
    }

    /* Center area between the two QRs: prefix (all but last 4 chars) on the
     * first line, suffix (last 4 chars) bold on the second line. */
    quiet_px = 4 * module_px;
    text_gap = 2 * module_px + gap_between;
    center_left = left_x + quiet_px + qr.size * module_px + text_gap;
    center_right = right_x + quiet_px - text_gap;
    center_w = center_right - center_left;
    cx = (center_left + center_right) / 2;

    n = (int)strlen(text);
    split = n > 4 ? n - 4 : 0;
    if (split > 255) split = 255;
    memcpy(prefix, text, (size_t)split);
    prefix[split] = 0;
    {
        int slen = n - split;
        if (slen > 255) slen = 255;
        memcpy(suffix, text + split, (size_t)slen);
        suffix[slen] = 0;
    }

    if (center_w > 0 && (prefix[0] || suffix[0])) {
        int ph, sh, line_gap, total_h, y0;
        while (prefix[0] && prefix_size > 8 &&
               canvas_text_width(prefix, prefix_size, 0) > center_w) {
            prefix_size--;
        }
        while (suffix[0] && suffix_size > 10 &&
               canvas_text_width(suffix, suffix_size, 1) > center_w) {
            suffix_size--;
        }
        ph = canvas_text_height(prefix_size);
        sh = canvas_text_height(suffix_size);
        line_gap = 2;
        total_h = ph + line_gap + sh;
        y0 = (h - total_h) / 2;
        if (prefix[0]) {
            int tw = canvas_text_width(prefix, prefix_size, 0);
            int tx = cx - tw / 2;
            if (tx < 0) tx = 0;
            canvas_draw_text(out, tx, y0, prefix, prefix_size, 0);
        }
        if (suffix[0]) {
            int tw = canvas_text_width(suffix, suffix_size, 1);
            int tx = cx - tw / 2;
            if (tx < 0) tx = 0;
            canvas_draw_text(out, tx, y0 + ph + line_gap, suffix, suffix_size, 1);
        }
    }
    return 0;
}

static int make_tspl_options(const PnLabelParams *p, const LabelInfo *info,
                             TsplOptions *opt) {
    int wm = 0, hm = 0;
    if (!parse_paper(p->paper, &wm, &hm)) return -1;
    tspl_options_default(opt);
    opt->width_mm = wm;
    opt->height_mm = hm;
    if (p->label_gap_mm_x10 > 0) {
        opt->gap_mm = (int)((p->label_gap_mm_x10 + 5) / 10);
    } else {
        opt->gap_mm = 3;
    }
    opt->direction = 1;
    opt->copies = 1;
    if (info && info->has_native_text) {
        opt->text = info->native_text;
        opt->text_x = info->native_x;
        opt->text_y = info->native_y;
        opt->text_x_mul = info->native_xmul;
        opt->text_y_mul = info->native_ymul;
        label_str_copy(opt->font, sizeof(opt->font), info->native_font);
    }
    return 0;
}

/* ============================================================
 * In-memory PBM (P4) encoder: тот же формат, что canvas_save_pbm().
 * ============================================================ */

static size_t put_uint_dec(char *dst, int v) {
    char rev[12];
    size_t n = 0, i;
    unsigned u;
    if (v <= 0) {
        dst[0] = '0';
        return 1;
    }
    u = (unsigned)v;
    while (u > 0 && n < sizeof(rev)) {
        rev[n++] = (char)('0' + (int)(u % 10u));
        u /= 10u;
    }
    for (i = 0; i < n; i++) dst[i] = rev[n - 1 - i];
    return n;
}

static int pbm_encode(const Canvas *c, uint8_t **out_buf, size_t *out_len) {
    char header[64];
    size_t hlen = 0;
    size_t pixels_len;
    size_t total;
    uint8_t *buf;
    if (!c || !c->pixels || c->width_px <= 0 || c->height_px <= 0 ||
        c->stride <= 0)
        return -1;
    header[hlen++] = 'P';
    header[hlen++] = '4';
    header[hlen++] = '\n';
    hlen += put_uint_dec(header + hlen, c->width_px);
    header[hlen++] = ' ';
    hlen += put_uint_dec(header + hlen, c->height_px);
    header[hlen++] = '\n';
    pixels_len = (size_t)c->stride * (size_t)c->height_px;
    total = hlen + pixels_len;
    buf = (uint8_t *)malloc(total);
    if (!buf) return -1;
    memcpy(buf, header, hlen);
    memcpy(buf + hlen, c->pixels, pixels_len);
    *out_buf = buf;
    *out_len = total;
    return 0;
}

/* ============================================================
 * Public API
 * ============================================================ */

void pn_label_result_free(PnLabelResult *r) {
    if (!r) return;
    free(r->tspl);
    free(r->pbm);
    memset(r, 0, sizeof(*r));
}

int pn_label_build_info(const PnLabelParams *p, int want_pbm,
                        PnLabelResult *out, LabelInfo *info) {
    Canvas cv;
    LabelInfo local;
    TsplOptions opt;
    int rc;

    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (!p) return -1;
    if (!info) info = &local;

    if (build_number_label(p, p->text, p->qr, &cv, info) != 0) return -1;
    if (make_tspl_options(p, info, &opt) != 0) {
        canvas_free(&cv);
        return -1;
    }
    rc = tspl_build(&cv, &opt, &out->tspl, &out->tspl_len);
    if (rc != 0) {
        canvas_free(&cv);
        pn_label_result_free(out);
        return -1;
    }
    out->width_px = cv.width_px;
    out->height_px = cv.height_px;
    if (want_pbm && pbm_encode(&cv, &out->pbm, &out->pbm_len) != 0) {
        canvas_free(&cv);
        pn_label_result_free(out);
        return -1;
    }
    canvas_free(&cv);
    return 0;
}

int pn_label_build(const PnLabelParams *p, int want_pbm, PnLabelResult *out) {
    return pn_label_build_info(p, want_pbm, out, NULL);
}

int pn_barcode_build_info(const PnLabelParams *p, int want_pbm,
                          PnLabelResult *out, LabelInfo *info) {
    Canvas cv;
    LabelInfo local;
    TsplOptions opt;
    int rc;

    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (!p) return -1;
    if (!info) info = &local;

    if (build_barcode_label(p, p->text, &cv, info) != 0) return -1;
    if (make_tspl_options(p, info, &opt) != 0) {
        canvas_free(&cv);
        return -1;
    }
    rc = tspl_build(&cv, &opt, &out->tspl, &out->tspl_len);
    if (rc != 0) {
        canvas_free(&cv);
        pn_label_result_free(out);
        return -1;
    }
    out->width_px = cv.width_px;
    out->height_px = cv.height_px;
    if (want_pbm && pbm_encode(&cv, &out->pbm, &out->pbm_len) != 0) {
        canvas_free(&cv);
        pn_label_result_free(out);
        return -1;
    }
    canvas_free(&cv);
    return 0;
}

int pn_barcode_build(const PnLabelParams *p, int want_pbm, PnLabelResult *out) {
    return pn_barcode_build_info(p, want_pbm, out, NULL);
}
