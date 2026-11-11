#ifndef PTE_TEST_PSP2_KERNEL_CLIB_H
#define PTE_TEST_PSP2_KERNEL_CLIB_H

int sceClibPrintf(const char *format, ...)
    __attribute__((format(printf, 1, 2)));

#endif
