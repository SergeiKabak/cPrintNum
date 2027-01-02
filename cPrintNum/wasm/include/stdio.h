#ifndef PN_WASM_STDIO_H
#define PN_WASM_STDIO_H

#include <stddef.h>
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Минимальный форматтер: нужен tspl.c для сборки заголовка TSPL-пакета.
 * Файловый ввод/вывод в WASM-сборку не входит. */
int snprintf(char *buf, size_t cap, const char *fmt, ...);
int vsnprintf(char *buf, size_t cap, const char *fmt, va_list ap);

#ifdef __cplusplus
}
#endif

#endif /* PN_WASM_STDIO_H */
