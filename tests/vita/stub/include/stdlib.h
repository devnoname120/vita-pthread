#ifndef PTE_VITA_STUB_STDLIB_H
#define PTE_VITA_STUB_STDLIB_H

#include <stddef.h>

void *malloc(size_t size);
void *calloc(size_t count, size_t size);
void *realloc(void *value, size_t size);
void free(void *value);
_Noreturn void abort(void);

#endif
