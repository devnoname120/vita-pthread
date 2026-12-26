#include "pte_internal.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>

int pte_timespec_validate(const struct timespec *value)
{
    if (value == NULL)
        return EINVAL;
    if (value->tv_nsec < 0 || value->tv_nsec >= 1000000000L)
        return EINVAL;
    return 0;
}

int pte_timespec_to_us_ceil(const struct timespec *value, uint64_t *result)
{
    uint64_t seconds;
    uint64_t microseconds;
    uint64_t fraction;
    int error;

    if (result == NULL)
        return EINVAL;
    error = pte_timespec_validate(value);
    if (error != 0)
        return error;
    if (value->tv_sec < 0)
        return EINVAL;

    seconds = (uint64_t)value->tv_sec;
    if (seconds > UINT64_MAX / UINT64_C(1000000))
        return EOVERFLOW;
    microseconds = seconds * UINT64_C(1000000);
    fraction = ((uint64_t)value->tv_nsec + UINT64_C(999)) /
               UINT64_C(1000);
    if (microseconds > UINT64_MAX - fraction)
        return EOVERFLOW;
    *result = microseconds + fraction;
    return 0;
}

int pte_deadline_remaining(enum pte_os_clock clock_id,
                           const struct timespec *absolute,
                           uint64_t *remaining_us)
{
    pte_os_time_us_t now;
    uint64_t deadline;
    int error;

    if (remaining_us == NULL)
        return EINVAL;
    error = pte_timespec_validate(absolute);
    if (error != 0)
        return error;
    if (absolute->tv_sec < 0) {
        /* Before the epoch is a valid time that has passed. */
        *remaining_us = 0;
        return ETIMEDOUT;
    }
    if (pte_timespec_to_us_ceil(absolute, &deadline) != 0)
        deadline = UINT64_MAX;
    error = pte_os_clock_get(clock_id, &now);
    if (error != PTE_OS_OK)
        return error == PTE_OS_ERROR_INVALID ? EINVAL : EIO;
    if (deadline <= now) {
        *remaining_us = 0;
        return ETIMEDOUT;
    }
    *remaining_us = deadline - now;
    return 0;
}

uint32_t pte_wait_chunk(uint64_t remaining_us)
{
    if (remaining_us > UINT32_MAX)
        return UINT32_MAX;
    return (uint32_t)remaining_us;
}
