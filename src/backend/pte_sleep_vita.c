/*
 * The C library's sleep functions, as cancellation points.  nanosleep is not
 * among them: newlib has it in one object with clock_gettime, so nearly every
 * program gets newlib's version, and a second one here would be ignored.
 *
 * These take the place of newlib's in programs that link this library.  They
 * refer to the rest of it only weakly, so that a program which sleeps but uses
 * no threads does not get all of it.
 */
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>

#include <psp2/kernel/threadmgr.h>

__attribute__((weak)) int pte_cancel_sleep(uint64_t duration_us);

static void pte_sleep(uint64_t duration_us)
{
    if (pte_cancel_sleep != NULL && pte_cancel_sleep(duration_us) != 0)
        return;
    while (duration_us > UINT32_MAX) {
        (void)sceKernelDelayThread(UINT32_MAX);
        duration_us -= UINT32_MAX;
    }
    (void)sceKernelDelayThread((SceUInt)duration_us);
}

unsigned int sleep(unsigned int seconds)
{
    pte_sleep((uint64_t)seconds * UINT64_C(1000000));
    return 0U;
}

int usleep(useconds_t microseconds)
{
    pte_sleep((uint64_t)microseconds);
    return 0;
}
