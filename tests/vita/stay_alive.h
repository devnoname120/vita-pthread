/*
 * What a title without a user interface needs to keep running unattended.
 *
 * The console ends a title that has not shown a picture about 14 seconds after
 * its launch, without a crash dump, and it goes to standby when nobody touches
 * it for a while.
 */
#ifndef VITA_PTHREAD_STAY_ALIVE_H
#define VITA_PTHREAD_STAY_ALIVE_H

#include <string.h>

#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>

/* Shows an empty screen.  Call it once, first thing in main. */
static inline void pte_show_screen(void)
{
    SceDisplayFrameBuf frame;
    void *pixels = NULL;
    SceUID block = sceKernelAllocMemBlock(
        "screen", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 0x200000U, NULL);

    if (block < 0 || sceKernelGetMemBlockBase(block, &pixels) < 0)
        return;
    memset(pixels, 0, 0x200000U);
    memset(&frame, 0, sizeof(frame));
    frame.size = sizeof(frame);
    frame.base = pixels;
    frame.pitch = 960U;
    frame.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    frame.width = 960U;
    frame.height = 544U;
    (void)sceDisplaySetFrameBuf(&frame, SCE_DISPLAY_SETBUF_NEXTFRAME);
}

/* Postpones standby.  Call it every few seconds. */
static inline void pte_stay_awake(void)
{
    (void)sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
}

#endif
