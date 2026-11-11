#ifndef PTE_VITA_STUB_PSP2_KERNEL_PROCESSMGR_H
#define PTE_VITA_STUB_PSP2_KERNEL_PROCESSMGR_H

#include <psp2/types.h>

int sceKernelExitProcess(int status);
SceUInt64 sceKernelGetProcessTimeWide(void);

#endif
