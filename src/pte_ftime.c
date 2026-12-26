#include "pte_internal.h"

#include <errno.h>
#include <sys/timeb.h>

/* Newlib declares it and leaves it to the pthread library, as the SDK does.  In
 * a file of its own, so that a program can bring another one. */
int PTE_API(ftime)(struct timeb *result)
{
    pte_os_time_us_t now;

    if (pte_os_clock_get(PTE_OS_CLOCK_REALTIME, &now) != PTE_OS_OK) {
        errno = EIO;
        return -1;
    }
    result->time = (time_t)(now / 1000000U);
    result->millitm = (unsigned short)(now % 1000000U / 1000U);
    result->timezone = 0;
    result->dstflag = 0;
    return 0;
}
