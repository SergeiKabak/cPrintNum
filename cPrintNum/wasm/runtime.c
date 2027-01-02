/*
 * runtime.c — мини-рантайм для wasm32 без libc/WASI (ноль импортов).
 *
 * Содержит:
 *  - freestanding memcpy/memmove/memset/memcmp/memchr/strlen/strcmp/strcpy...
 *  - bump-аллокатор с free-list поверх линейной памяти wasm (malloc/free/
 *    realloc/calloc), растёт через memory.grow;
 *  - экспортируемый C-API движка: pn_alloc/pn_free/pn_label_build/
 *    pn_barcode_build/pn_label_result_free/pn_version.
 *
 * Собирается с -nostdlib -ffreestanding -fno-builtin; заголовки — wasm/include.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "label.h"

/* ============================================================
 * Строковые и побайтовые примитивы
 * ============================================================ */

void *memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d < s) {
        while (n--) *d++ = *s++;
    } else if (d > s) {
        d += n;
        s += n;
        while (n--) *--d = *--s;
    }
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    while (n--) *d++ = (unsigned char)c;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    while (n--) {
        if (*pa != *pb) return (int)*pa - (int)*pb;
        pa++;
        pb++;
    }
    return 0;
}

void *memchr(const void *s, int c, size_t n) {
    const unsigned char *p = (const unsigned char *)s;
    unsigned char ch = (unsigned char)c;
    while (n--) {
        if (*p == ch) return (void *)p;
        p++;
    }
    return NULL;
}

size_t strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
    while (n && *a && *a == *b) { a++; b++; n--; }
    if (!n) return 0;
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

char *strcpy(char *dst, const char *src) {
    char *d = dst;
    while ((*d++ = *src++) != 0) {}
    return dst;
}

char *strncpy(char *dst, const char *src, size_t n) {
    char *d = dst;
    while (n && *src) { *d++ = *src++; n--; }
    while (n--) *d++ = 0;
    return dst;
}

char *strcat(char *dst, const char *src) {
    char *d = dst;
    while (*d) d++;
    while ((*d++ = *src++) != 0) {}
    return dst;
}

char *strchr(const char *s, int c) {
    char ch = (char)c;
    while (*s) {
        if (*s == ch) return (char *)s;
        s++;
    }
    return ch == 0 ? (char *)s : NULL;
}

char *strrchr(const char *s, int c) {
    char ch = (char)c;
    const char *last = NULL;
    while (*s) {
        if (*s == ch) last = s;
        s++;
    }
    if (ch == 0) return (char *)s;
    return (char *)last;
}

int abs(int v) { return v < 0 ? -v : v; }
long labs(long v) { return v < 0 ? -v : v; }

/* ============================================================
 * snprintf (только то, что использует tspl.c: %d/%u/%ld/%lu/%x/%s/%c/%%)
 * ============================================================ */

static void fmt_putc(char *buf, size_t cap, size_t *pos, char ch) {
    if (*pos + 1 < cap) buf[*pos] = ch;
    (*pos)++;
}

static void fmt_put_uint(char *buf, size_t cap, size_t *pos, unsigned long long v,
                         int base, int upper) {
    char tmp[32];
    int n = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (v == 0) tmp[n++] = '0';
    while (v > 0) {
        tmp[n++] = digits[v % (unsigned long long)base];
        v /= (unsigned long long)base;
    }
    while (n > 0) fmt_putc(buf, cap, pos, tmp[--n]);
}

int vsnprintf(char *buf, size_t cap, const char *fmt, va_list ap) {
    size_t pos = 0;
    const char *p = fmt;
    if (!buf || cap == 0) {
        buf = NULL;
    }
    while (*p) {
        if (*p != '%') {
            fmt_putc(buf, cap, &pos, *p++);
            continue;
        }
        p++;
        if (*p == '%') {
            fmt_putc(buf, cap, &pos, '%');
            p++;
            continue;
        }
        {
            int is_long = 0;
            int upper = 0;
            int base = 10;
            if (*p == 'l') {
                is_long = 1;
                p++;
                if (*p == 'l') p++;
            }
            switch (*p) {
            case 'd':
            case 'i': {
                long long v = is_long ? (long long)va_arg(ap, long)
                                      : (long long)va_arg(ap, int);
                if (v < 0) {
                    fmt_putc(buf, cap, &pos, '-');
                    fmt_put_uint(buf, cap, &pos,
                                 (unsigned long long)(-(v + 1)) + 1ULL, 10, 0);
                } else {
                    fmt_put_uint(buf, cap, &pos, (unsigned long long)v, 10, 0);
                }
                break;
            }
            case 'u':
            case 'x':
            case 'X': {
                unsigned long long v = is_long
                    ? (unsigned long long)va_arg(ap, unsigned long)
                    : (unsigned long long)va_arg(ap, unsigned int);
                if (*p == 'x' || *p == 'X') { base = 16; upper = (*p == 'X'); }
                fmt_put_uint(buf, cap, &pos, v, base, upper);
                break;
            }
            case 's': {
                const char *s = va_arg(ap, const char *);
                if (!s) s = "(null)";
                while (*s) fmt_putc(buf, cap, &pos, *s++);
                break;
            }
            case 'c':
                fmt_putc(buf, cap, &pos, (char)va_arg(ap, int));
                break;
            case 0:
                p--;
                break;
            default:
                fmt_putc(buf, cap, &pos, '%');
                fmt_putc(buf, cap, &pos, *p);
                break;
            }
            p++;
        }
    }
    if (cap > 0) {
        if (pos < cap) buf[pos] = 0;
        else buf[cap - 1] = 0;
    }
    return (int)pos;
}

int snprintf(char *buf, size_t cap, const char *fmt, ...) {
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return n;
}

/* ============================================================
 * Аллокатор: связный список блоков в порядке адресов + bump-хвост
 * ============================================================ */

typedef struct Block {
    size_t size;          /* размер полезной области (кратен 16) */
    struct Block *next;   /* следующий блок в порядке адресов */
    uint32_t free;        /* 1 = свободен */
    uint32_t pad;
} Block;

_Static_assert(sizeof(Block) == 16, "Block header must be 16 bytes on wasm32");

extern unsigned char __heap_base;

static Block *g_head;
static Block *g_tail;
static uintptr_t g_brk;
static uintptr_t g_mem_end;
static int g_heap_ready;

static size_t align16(size_t n) {
    return (n + 15u) & ~(size_t)15u;
}

static void heap_init(void) {
    uintptr_t base;
    size_t pages;
    if (g_heap_ready) return;
    base = (uintptr_t)&__heap_base;
    base = (base + 15u) & ~(uintptr_t)15u;
    pages = __builtin_wasm_memory_size(0);
    g_mem_end = (uintptr_t)pages * 65536u;
    g_brk = base;
    g_head = NULL;
    g_tail = NULL;
    g_heap_ready = 1;
}

static int ensure_mem(uintptr_t need_end) {
    size_t delta, pages, prev;
    if (need_end <= g_mem_end) return 0;
    delta = (size_t)(need_end - g_mem_end);
    pages = (delta + 65535u) / 65536u;
    prev = __builtin_wasm_memory_grow(0, pages);
    if (prev == (size_t)-1) return -1;
    g_mem_end = (uintptr_t)(prev + pages) * 65536u;
    return g_mem_end >= need_end ? 0 : -1;
}

void *malloc(size_t n) {
    size_t need, total;
    Block *b, *prev;
    heap_init();
    if (n > (size_t)256 * 1024 * 1024) return NULL;
    need = align16(n);
    if (need < 16) need = 16;

    prev = NULL;
    for (b = g_head; b; prev = b, b = b->next) {
        if (!b->free) continue;
        /* Склеиваем подряд идущие свободные блоки. */
        while (b->next && b->next->free) {
            Block *nb = b->next;
            b->size += sizeof(Block) + nb->size;
            b->next = nb->next;
            if (g_tail == nb) g_tail = b;
        }
        if (b->size < need) continue;
        if (b->size >= need + sizeof(Block) + 16) {
            Block *rest = (Block *)((unsigned char *)b + sizeof(Block) + need);
            rest->size = b->size - need - sizeof(Block);
            rest->next = b->next;
            rest->free = 1;
            rest->pad = 0;
            b->size = need;
            b->next = rest;
            if (g_tail == b) g_tail = rest;
        }
        b->free = 0;
        return (void *)((unsigned char *)b + sizeof(Block));
    }

    total = sizeof(Block) + need;
    if (g_brk + total < g_brk) return NULL;
    if (ensure_mem(g_brk + total) != 0) return NULL;
    b = (Block *)g_brk;
    b->size = need;
    b->next = NULL;
    b->free = 0;
    b->pad = 0;
    g_brk += total;
    if (g_tail) g_tail->next = b;
    else g_head = b;
    g_tail = b;
    return (void *)((unsigned char *)b + sizeof(Block));
}

void free(void *ptr) {
    Block *b;
    if (!ptr) return;
    b = (Block *)((unsigned char *)ptr - sizeof(Block));
    b->free = 1;
    while (b->next && b->next->free) {
        Block *nb = b->next;
        b->size += sizeof(Block) + nb->size;
        b->next = nb->next;
        if (g_tail == nb) g_tail = b;
    }
}

void *calloc(size_t count, size_t size) {
    size_t total;
    void *p;
    if (count != 0 && size > (size_t)-1 / count) return NULL;
    total = count * size;
    p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void *realloc(void *ptr, size_t n) {
    Block *b;
    void *np;
    size_t old_size;
    if (!ptr) return malloc(n);
    if (n == 0) {
        free(ptr);
        return NULL;
    }
    b = (Block *)((unsigned char *)ptr - sizeof(Block));
    old_size = b->size;
    if (old_size >= n) return ptr;
    np = malloc(n);
    if (!np) return NULL;
    memcpy(np, ptr, old_size < n ? old_size : n);
    free(ptr);
    return np;
}

void abort(void) {
    __builtin_trap();
}

/* ============================================================
 * Экспортируемое API движка
 * ============================================================ */

void *pn_alloc(size_t n) {
    return malloc(n);
}

void pn_free(void *ptr) {
    free(ptr);
}

const char *pn_version(void) {
    return "printnum-wasm 1";
}

/*
 * Раскладка PnLabelParams/PnLabelResult повторяется в engine.ts (структуры
 * кладутся в линейную память JS-глюком). Проверяем смещения на этапе сборки,
 * чтобы расхождение с label.h ломалось сборкой, а не тихой порчей данных.
 */
_Static_assert(offsetof(PnLabelParams, paper) == 0, "params.paper");
_Static_assert(offsetof(PnLabelParams, text) == 4, "params.text");
_Static_assert(offsetof(PnLabelParams, qr) == 8, "params.qr");
_Static_assert(offsetof(PnLabelParams, tspl_font) == 12, "params.tspl_font");
_Static_assert(offsetof(PnLabelParams, id_num) == 16, "params.id_num");
_Static_assert(offsetof(PnLabelParams, end_line) == 20, "params.end_line");
_Static_assert(offsetof(PnLabelParams, hybrid) == 24, "params.hybrid");
_Static_assert(offsetof(PnLabelParams, checker) == 28, "params.checker");
_Static_assert(offsetof(PnLabelParams, checker_mm_x10) == 32, "params.checker_mm_x10");
_Static_assert(offsetof(PnLabelParams, outline) == 36, "params.outline");
_Static_assert(offsetof(PnLabelParams, outline_mm_x100) == 40, "params.outline_mm_x100");
_Static_assert(offsetof(PnLabelParams, expand) == 44, "params.expand");
_Static_assert(offsetof(PnLabelParams, qr_with_number) == 48, "params.qr_with_number");
_Static_assert(offsetof(PnLabelParams, qr_module_px) == 52, "params.qr_module_px");
_Static_assert(offsetof(PnLabelParams, label_gap_mm_x10) == 56, "params.label_gap_mm_x10");
_Static_assert(sizeof(PnLabelParams) == 60, "params.size");
_Static_assert(offsetof(PnLabelResult, tspl) == 0, "result.tspl");
_Static_assert(offsetof(PnLabelResult, tspl_len) == 4, "result.tspl_len");
_Static_assert(offsetof(PnLabelResult, pbm) == 8, "result.pbm");
_Static_assert(offsetof(PnLabelResult, pbm_len) == 12, "result.pbm_len");
_Static_assert(offsetof(PnLabelResult, width_px) == 16, "result.width_px");
_Static_assert(offsetof(PnLabelResult, height_px) == 20, "result.height_px");
_Static_assert(sizeof(PnLabelResult) == 24, "result.size");
