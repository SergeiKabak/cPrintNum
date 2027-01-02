#ifndef PN_WASM_STDLIB_H
#define PN_WASM_STDLIB_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void *malloc(size_t n);
void *calloc(size_t count, size_t size);
void *realloc(void *ptr, size_t n);
void free(void *ptr);
void abort(void);
int abs(int v);
long labs(long v);

#ifdef __cplusplus
}
#endif

#endif /* PN_WASM_STDLIB_H */
