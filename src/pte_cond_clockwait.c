#include "pte_internal.h"

#include <errno.h>

/* Like pthread_cond_timedwait, with the clock given by the caller. */
int PTE_API(pthread_cond_clockwait)(pte_pthread_cond_t *cond,
                                    pte_pthread_mutex_t *mutex,
                                    clockid_t clock_id,
                                    const struct timespec *absolute)
{
    enum pte_os_clock os_clock = PTE_OS_CLOCK_REALTIME;

    if (clock_id == CLOCK_MONOTONIC)
        os_clock = PTE_OS_CLOCK_MONOTONIC;
    else if (clock_id != CLOCK_REALTIME)
        return EINVAL;
    if (pte_timespec_validate(absolute) != 0)
        return EINVAL;
    return pte_cond_wait_until(cond, mutex, &os_clock, absolute);
}
