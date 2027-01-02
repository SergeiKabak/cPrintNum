#ifndef PN_LABEL_H
#define PN_LABEL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Параметры раскладки этикетки: подмножество Config (main.c заполняет
 * cfg_to_label_params), без ОС-зависимостей и без файлового I/O. */
typedef struct {
    const char *paper;        /* "43*25" */
    const char *text;         /* "163-1" */
    const char *qr;           /* "ii..." | NULL */
    const char *tspl_font;    /* "raster" | "1".."8" ("7" = OCR-B) */
    int id_num, end_line, hybrid;
    int checker; long checker_mm_x10;
    int outline; long outline_mm_x100;
    long expand;
    int qr_with_number; long qr_module_px;
    long label_gap_mm_x10;
} PnLabelParams;

/* Результат сборки этикетки. Память освобождается pn_label_result_free(). */
typedef struct {
    uint8_t *tspl; size_t tspl_len;
    uint8_t *pbm;  size_t pbm_len;   /* NULL/0, если want_pbm == 0 */
    int width_px, height_px;
} PnLabelResult;

/* Геометрия QR и позиция нативного TSPL TEXT в собранной этикетке. */
typedef struct {
    int has_qr;
    int qr_size;       /* модулей по стороне (без quiet zone) */
    int qr_module_px;
    int qr_side_px;    /* (qr_size + 8) * qr_module_px */
    int has_native_text;
    char native_text[256];
    char native_font[16];
    int native_x, native_y;
    int native_xmul, native_ymul;
} LabelInfo;

/* Строит этикетку «номер + QR»: TSPL-джоб (+ PBM, если запрошен).
 * 0 = ok, -1 = ошибка. */
int pn_label_build(const PnLabelParams *p, int want_pbm, PnLabelResult *out);

/* То же, что pn_label_build, но дополнительно отдаёт геометрию в *info. */
int pn_label_build_info(const PnLabelParams *p, int want_pbm,
                        PnLabelResult *out, LabelInfo *info);

/* Строит комбинированную этикетку /print-barcode (QR + QR, текст между).
 * 0 = ok, -1 = ошибка. */
int pn_barcode_build(const PnLabelParams *p, int want_pbm, PnLabelResult *out);

/* То же, что pn_barcode_build, но дополнительно отдаёт геометрию в *info. */
int pn_barcode_build_info(const PnLabelParams *p, int want_pbm,
                          PnLabelResult *out, LabelInfo *info);

void pn_label_result_free(PnLabelResult *r);

#ifdef __cplusplus
}
#endif

#endif /* PN_LABEL_H */
