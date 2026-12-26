#ifndef PTE_VITA_STUB_STRING_H
#define PTE_VITA_STUB_STRING_H

#include <stddef.h>

void *memcpy(void *destination, const void *source, size_t size);
void *memset(void *destination, int value, size_t size);
int memcmp(const void *first, const void *second, size_t size);
size_t strlen(const char *value);
int strcmp(const char *first, const char *second);

#endif
