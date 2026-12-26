#ifndef PTE_VITA_STUB_VITASDK_UTILS_H
#define PTE_VITA_STUB_VITASDK_UTILS_H

#include <psp2/types.h>

void *vitasdk_get_pthread_data(SceUID thread);
int vitasdk_delete_thread_reent(SceUID thread);

#endif
