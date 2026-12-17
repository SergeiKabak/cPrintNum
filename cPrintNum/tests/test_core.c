/*
 * test_core.c — юнит-тест ядра PrintNum без транспорта.
 *
 * Сборка (Linux/macOS):
 *   cc -O2 -Wall -Wextra -Isrc src/qr.c src/canvas.c src/tspl.c \
 *      tests/test_core.c -o /tmp/test_core && /tmp/test_core
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "qr.h"
#include "canvas.h"
#include "tspl.h"

static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            g_failures++;                                                    \
        }                                                                    \
    } while (0)

static void test_qr(void)
{
    QrMatrix qr;

    /* 13 символов в Byte-режиме (строчные буквы) — версия 1, 21x21. */
    memset(&qr, 0, sizeof(qr));
    CHECK(qr_encode_text("ii19382868529", &qr) == 0);
    CHECK(qr.version == 1);
    CHECK(qr.size == 21);
    CHECK(qr.mode == 2);
    CHECK(qr_get_module(&qr, 0, 0) == 1);  /* угол finder-паттерна */
    CHECK(qr_get_module(&qr, -1, 0) == 0);
    CHECK(qr_get_module(&qr, 21, 0) == 0);

    /* 164-10 — alphanumeric-режим, тоже помещается в версию 1. */
    memset(&qr, 0, sizeof(qr));
    CHECK(qr_encode_text("164-10", &qr) == 0);
    CHECK(qr.version == 1);
    CHECK(qr.size == 21);
    CHECK(qr.mode == 1);

    /* 213 цифр — Numeric-режим, версия 6 (41x41). */
    {
        char digits[300];
        int i;
        for (i = 0; i < 213; i++) {
            digits[i] = (char)('0' + (i % 10));
        }
        digits[213] = '\0';
        memset(&qr, 0, sizeof(qr));
        CHECK(qr_encode_text(digits, &qr) == 0);
        CHECK(qr.mode == 0);
        CHECK(qr.version == 6);
        CHECK(qr.size == 41);
    }

    /*
     * Предел Byte-режима для ECC Medium и версии 10 — ровно 213 байт.
     * (В Numeric-режиме тот же версия 10 вмещает 513 цифр, поэтому граница
     * 213/214 проверяется на байтовых символах.)
     */
    {
        char bytes[300];
        memset(bytes, 'a', 213);
        bytes[213] = '\0';
        memset(&qr, 0, sizeof(qr));
        CHECK(qr_encode_text(bytes, &qr) == 0);
        CHECK(qr.version == 10);
        CHECK(qr.size == 57);

        memset(bytes, 'a', 214);
        bytes[214] = '\0';
        memset(&qr, 0, sizeof(qr));
        CHECK(qr_encode_text(bytes, &qr) == -1);
    }

    /* Пустая строка и NULL — ошибка. */
    CHECK(qr_encode_text("", &qr) == -1);
    CHECK(qr_encode_text(NULL, &qr) == -1);
}

static void test_canvas(void)
{
    Canvas cv;
    int x, y;

    memset(&cv, 0, sizeof(cv));
    CHECK(canvas_init(&cv, 20, 5) == 0);
    CHECK(cv.width_px == 20);
    CHECK(cv.height_px == 5);
    CHECK(cv.stride == 3);
    CHECK(cv.pixels != NULL);
    if (!cv.pixels) {
        return;
    }

    /* После init холст белый (все нули). */
    for (x = 0; x < cv.stride * cv.height_px; x++) {
        CHECK(cv.pixels[x] == 0);
    }

    /* set_pixel: bit7 = левый пиксель; выход за границы игнорируется. */
    canvas_set_pixel(&cv, 0, 0, 1);
    CHECK(cv.pixels[0] == 0x80);
    canvas_set_pixel(&cv, 7, 0, 1);
    CHECK(cv.pixels[0] == 0x81);
    canvas_set_pixel(&cv, 8, 0, 1);
    CHECK(cv.pixels[1] == 0x80);
    canvas_set_pixel(&cv, 0, 0, 0);
    CHECK(cv.pixels[0] == 0x01);
    canvas_set_pixel(&cv, -1, 0, 1);
    canvas_set_pixel(&cv, 20, 0, 1);
    canvas_set_pixel(&cv, 0, 5, 1);
    CHECK(cv.pixels[0] == 0x01);
    CHECK(cv.pixels[1] == 0x80);
    CHECK(cv.pixels[2] == 0x00);

    /* fill_rect: чёрный прямоугольник (2,1)-(6,3). */
    canvas_clear(&cv);
    canvas_fill_rect(&cv, 2, 1, 4, 2, 1);
    for (y = 0; y < cv.height_px; y++) {
        for (x = 0; x < cv.width_px; x++) {
            int inside = (x >= 2 && x < 6 && y >= 1 && y < 3);
            size_t idx = (size_t)y * (size_t)cv.stride + (size_t)(x >> 3);
            int bit = (cv.pixels[idx] >> (7 - (x & 7))) & 1;
            CHECK(bit == inside);
        }
    }

    /* fill_rect с отрицательными координатами обрезается по холсту. */
    canvas_clear(&cv);
    canvas_fill_rect(&cv, -2, -2, 4, 4, 1);
    for (y = 0; y < cv.height_px; y++) {
        for (x = 0; x < cv.width_px; x++) {
            int inside = (x < 2 && y < 2);
            size_t idx = (size_t)y * (size_t)cv.stride + (size_t)(x >> 3);
            int bit = (cv.pixels[idx] >> (7 - (x & 7))) & 1;
            CHECK(bit == inside);
        }
    }

    /* canvas_clear возвращает всё в белый. */
    canvas_clear(&cv);
    for (x = 0; x < cv.stride * cv.height_px; x++) {
        CHECK(cv.pixels[x] == 0);
    }

    canvas_free(&cv);
    CHECK(cv.pixels == NULL);

    /* Некорректные размеры. */
    CHECK(canvas_init(&cv, 0, 5) == -1);
    CHECK(canvas_init(&cv, 5, 0) == -1);
}

static void test_canvas_draw_qr_and_pbm(void)
{
    Canvas cv;
    QrMatrix qr;
    char path[1024];
    const char *tmpdir;
    int rc, my, mx;
    const int qx = 5;
    const int qy = 7;
    const int mod = 2;

    CHECK(qr_encode_text("164-10", &qr) == 0);
    CHECK(canvas_init(&cv, 80, 80) == 0);
    if (!cv.pixels) {
        return;
    }
    canvas_clear(&cv);
    canvas_draw_qr(&cv, &qr, qx, qy, mod);

    /* Каждый модуль QR отрисован квадратом mod x mod, светлые — белые. */
    for (my = 0; my < qr.size; my++) {
        for (mx = 0; mx < qr.size; mx++) {
            int dark = qr_get_module(&qr, mx, my);
            int px = qx + mx * mod;
            int py = qy + my * mod;
            int dx, dy;
            for (dy = 0; dy < mod; dy++) {
                for (dx = 0; dx < mod; dx++) {
                    size_t idx = (size_t)(py + dy) * (size_t)cv.stride +
                                 (size_t)((px + dx) >> 3);
                    int bit = (cv.pixels[idx] >> (7 - ((px + dx) & 7))) & 1;
                    CHECK(bit == dark);
                }
            }
        }
    }
    /* Вне QR — белый. */
    CHECK((cv.pixels[0] & 0x80) == 0);

    /* PBM (P4): заголовок и точное совпадение пикселей. */
    tmpdir = getenv("TMPDIR");
    if (!tmpdir || !*tmpdir) {
        tmpdir = "/tmp";
    }
    rc = snprintf(path, sizeof(path), "%s/printnum_test_core_%lu.pbm",
                  tmpdir, (unsigned long)time(NULL));
    CHECK(rc > 0 && (size_t)rc < sizeof(path));

    if (rc > 0 && (size_t)rc < sizeof(path)) {
        FILE *f;
        unsigned char header[64];
        unsigned char data[4096];
        int hlen;
        size_t want_data, got;

        canvas_clear(&cv);
        canvas_set_pixel(&cv, 0, 0, 1);
        canvas_fill_rect(&cv, 2, 1, 4, 2, 1);

        CHECK(canvas_save_pbm(&cv, path) == 0);
        f = fopen(path, "rb");
        CHECK(f != NULL);
        if (f) {
            hlen = snprintf((char *)header, sizeof(header), "P4\n%d %d\n",
                            cv.width_px, cv.height_px);
            CHECK(hlen > 0 && (size_t)hlen < sizeof(header));
            got = fread(data, 1, sizeof(data), f);
            fclose(f);
            want_data = (size_t)cv.stride * (size_t)cv.height_px;
            CHECK((size_t)hlen + want_data == got);
            if (hlen > 0 && (size_t)hlen + want_data == got) {
                CHECK(memcmp(data, header, (size_t)hlen) == 0);
                CHECK(memcmp(data + hlen, cv.pixels, want_data) == 0);
            }
        }
        remove(path);
    }

    canvas_free(&cv);
}

static void test_tspl_build(void)
{
    Canvas cv;
    TsplOptions opt;
    uint8_t *buf = NULL;
    size_t len = 0;
    const char *expected_header =
        "SIZE 43 mm, 25 mm\r\n"
        "GAP 2 mm, 0 mm\r\n"
        "DIRECTION 1\r\n"
        "CLS\r\n"
        "BITMAP 0,0,2,3,1,";
    const char *expected_tail = "\r\nPRINT 1,1\r\n";
    size_t header_len = strlen(expected_header);
    size_t tail_len = strlen(expected_tail);
    size_t data_len;
    int y, x;

    CHECK(canvas_init(&cv, 10, 3) == 0);
    if (!cv.pixels) {
        return;
    }
    /* Узор: разные байты в строках, чтобы проверить инверсию всех битов. */
    canvas_set_pixel(&cv, 0, 0, 1);
    canvas_set_pixel(&cv, 9, 0, 1);
    canvas_fill_rect(&cv, 2, 1, 4, 2, 1);
    canvas_set_pixel(&cv, 1, 2, 1);

    tspl_options_default(&opt);
    opt.width_mm = 43;
    opt.height_mm = 25;
    opt.gap_mm = 2;
    opt.gap_offset_mm = 0;
    opt.direction = 1;
    opt.copies = 1;
    opt.density = 0;
    opt.speed = 0;

    CHECK(tspl_build(&cv, &opt, &buf, &len) == 0);
    CHECK(buf != NULL);
    if (buf) {
        data_len = (size_t)cv.stride * (size_t)cv.height_px;

        CHECK(len == header_len + data_len + tail_len);
        CHECK(len >= header_len + tail_len);
        if (len >= header_len + tail_len) {
            CHECK(memcmp(buf, expected_header, header_len) == 0);
            CHECK(memcmp(buf + header_len + data_len, expected_tail,
                         tail_len) == 0);

            /* Побитовая инверсия: canvas 1=black -> TSPL 0=black (прожиг). */
            for (y = 0; y < cv.height_px; y++) {
                for (x = 0; x < cv.stride; x++) {
                    size_t i = (size_t)y * (size_t)cv.stride + (size_t)x;
                    CHECK(((unsigned)buf[header_len + i] ^
                           (unsigned)cv.pixels[i]) == 0xFFu);
                }
            }

            /* Заголовок BITMAP содержит корректные stride/height. */
            {
                char bitmap[64];
                int bn = snprintf(bitmap, sizeof(bitmap),
                                  "BITMAP 0,0,%d,%d,1,",
                                  cv.stride, cv.height_px);
                CHECK(bn > 0 && (size_t)bn < sizeof(bitmap));
                CHECK(strstr((const char *)buf, bitmap) != NULL);
            }
        }
        free(buf);
    }

    /* Ошибочные аргументы. */
    CHECK(tspl_build(NULL, &opt, &buf, &len) == -1);
    CHECK(tspl_build(&cv, &opt, NULL, &len) == -1);

    canvas_free(&cv);
}

static void test_canvas_checker(void)
{
    Canvas plain, chk;
    int plain_black = 0, chk_black = 0;
    CHECK(canvas_init(&plain, 120, 80) == 0);
    CHECK(canvas_init(&chk, 120, 80) == 0);
    if (plain.pixels && chk.pixels) {
        canvas_clear(&plain);
        canvas_clear(&chk);
        canvas_draw_text(&plain, 4, 10, "164-10", 40, 0);
        canvas_draw_text_checker(&chk, 4, 10, "164-10", 40, 0, 2, 1);
        for (int y = 0; y < 80; y++) {
            for (int x = 0; x < 120; x++) {
                plain_black += (plain.pixels[(size_t)y * plain.stride + (x >> 3)] >> (7 - (x & 7))) & 1;
                chk_black += (chk.pixels[(size_t)y * chk.stride + (x >> 3)] >> (7 - (x & 7))) & 1;
            }
        }
        CHECK(plain_black > 0);
        CHECK(chk_black > 0);
        CHECK(chk_black < plain_black); /* шахматка экономит чёрные точки */
    }
    canvas_free(&plain);
    canvas_free(&chk);
}

int main(void)
{
    test_qr();
    test_canvas();
    test_canvas_draw_qr_and_pbm();
    test_tspl_build();
    test_canvas_checker();

    if (g_failures != 0) {
        fprintf(stderr, "test_core: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("test_core: OK\n");
    return 0;
}
