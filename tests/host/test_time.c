#include "pte_internal.h"
#include "test.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <time.h>

static int timespec_validation_rejects_invalid_values(void)
{
    const struct timespec valid = {0, 0};
    const struct timespec negative_seconds = {-1, 0};
    const struct timespec negative_nanoseconds = {0, -1};
    const struct timespec excessive_nanoseconds = {0, 1000000000L};

    PTE_EXPECT_EQ(pte_timespec_validate(&valid), 0);
    PTE_EXPECT_EQ(pte_timespec_validate(NULL), EINVAL);
    PTE_EXPECT_EQ(pte_timespec_validate(&negative_seconds), EINVAL);
    PTE_EXPECT_EQ(pte_timespec_validate(&negative_nanoseconds), EINVAL);
    PTE_EXPECT_EQ(pte_timespec_validate(&excessive_nanoseconds), EINVAL);
    return 0;
}

static int timespec_conversion_rounds_up_and_checks_overflow(void)
{
    const struct timespec one_nanosecond = {0, 1};
    const struct timespec one_microsecond = {0, 1000};
    const struct timespec one_microsecond_and_one_nanosecond = {0, 1001};
    const struct timespec one_second = {1, 0};
    const struct timespec overflow = {
        (time_t)(UINT64_MAX / UINT64_C(1000000) + UINT64_C(1)), 0
    };
    uint64_t result = 0;

    PTE_EXPECT_EQ(pte_timespec_to_us_ceil(&one_nanosecond, &result), 0);
    PTE_EXPECT_EQ(result, 1);
    PTE_EXPECT_EQ(pte_timespec_to_us_ceil(&one_microsecond, &result), 0);
    PTE_EXPECT_EQ(result, 1);
    PTE_EXPECT_EQ(pte_timespec_to_us_ceil(
                      &one_microsecond_and_one_nanosecond, &result), 0);
    PTE_EXPECT_EQ(result, 2);
    PTE_EXPECT_EQ(pte_timespec_to_us_ceil(&one_second, &result), 0);
    PTE_EXPECT_EQ(result, 1000000);
    PTE_EXPECT_EQ(pte_timespec_to_us_ceil(&overflow, &result), EOVERFLOW);
    PTE_EXPECT_EQ(pte_timespec_to_us_ceil(&one_second, NULL), EINVAL);
    return 0;
}

static struct timespec microseconds_to_timespec(uint64_t value)
{
    struct timespec result;

    result.tv_sec = (time_t)(value / UINT64_C(1000000));
    result.tv_nsec = (long)(value % UINT64_C(1000000)) * 1000L;
    return result;
}

static int deadline_remaining_uses_absolute_clock(void)
{
    pte_os_time_us_t now;
    struct timespec future;
    struct timespec past;
    uint64_t remaining = 0;

    PTE_EXPECT_EQ(pte_os_clock_get(PTE_OS_CLOCK_MONOTONIC, &now), PTE_OS_OK);
    future = microseconds_to_timespec(now + UINT64_C(2000000));
    past = microseconds_to_timespec(now > 0 ? now - UINT64_C(1) : 0);

    PTE_EXPECT_EQ(pte_deadline_remaining(PTE_OS_CLOCK_MONOTONIC,
                                         &future, &remaining), 0);
    PTE_EXPECT_TRUE(remaining > UINT64_C(1500000));
    PTE_EXPECT_TRUE(remaining <= UINT64_C(2000000));
    PTE_EXPECT_EQ(pte_deadline_remaining(PTE_OS_CLOCK_MONOTONIC,
                                         &past, &remaining), ETIMEDOUT);
    PTE_EXPECT_EQ(pte_deadline_remaining(PTE_OS_CLOCK_MONOTONIC,
                                         &future, NULL), EINVAL);
    return 0;
}

static int wait_chunk_preserves_large_deadlines(void)
{
    PTE_EXPECT_EQ(pte_wait_chunk(0), 0);
    PTE_EXPECT_EQ(pte_wait_chunk(1), 1);
    PTE_EXPECT_EQ(pte_wait_chunk(UINT32_MAX), UINT32_MAX);
    PTE_EXPECT_EQ(pte_wait_chunk((uint64_t)UINT32_MAX + UINT64_C(1)),
                  UINT32_MAX);
    return 0;
}

static int error_mapping_is_operation_specific(void)
{
    PTE_EXPECT_EQ(pte_map_thread_error(PTE_OS_OK), 0);
    PTE_EXPECT_EQ(pte_map_thread_error(PTE_OS_ERROR_NOT_FOUND), ESRCH);
    PTE_EXPECT_EQ(pte_map_thread_error(PTE_OS_ERROR_NO_MEMORY), EAGAIN);
    PTE_EXPECT_EQ(pte_map_thread_error(PTE_OS_ERROR_INVALID_PRIORITY), EINVAL);

    PTE_EXPECT_EQ(pte_map_mutex_error(PTE_OS_ERROR_BUSY, 1), EBUSY);
    PTE_EXPECT_EQ(pte_map_mutex_error(PTE_OS_ERROR_TIMEOUT, 0), ETIMEDOUT);
    PTE_EXPECT_EQ(pte_map_mutex_error(PTE_OS_ERROR_RECURSIVE, 0), EDEADLK);
    PTE_EXPECT_EQ(pte_map_mutex_error(PTE_OS_ERROR_NOT_OWNER, 0), EPERM);
    PTE_EXPECT_EQ(pte_map_mutex_error(PTE_OS_ERROR_NOT_FOUND, 0), EINVAL);

    PTE_EXPECT_EQ(pte_map_wait_error(PTE_OS_ERROR_TIMEOUT), ETIMEDOUT);
    PTE_EXPECT_EQ(pte_map_wait_error(PTE_OS_ERROR_DELETED), EINVAL);
    PTE_EXPECT_EQ(pte_map_wait_error(PTE_OS_ERROR_CANNOT_WAIT), EAGAIN);

    PTE_EXPECT_EQ(pte_map_rwlock_error(PTE_OS_ERROR_BUSY, 1), EBUSY);
    PTE_EXPECT_EQ(pte_map_rwlock_error(PTE_OS_ERROR_RECURSIVE, 0), EDEADLK);
    PTE_EXPECT_EQ(pte_map_rwlock_error(PTE_OS_ERROR_NOT_OWNER, 0), EPERM);
    return 0;
}

int test_time_suite(void)
{
    int result;

    result = timespec_validation_rejects_invalid_values();
    if (result != 0)
        return result;
    result = timespec_conversion_rounds_up_and_checks_overflow();
    if (result != 0)
        return result;
    result = deadline_remaining_uses_absolute_clock();
    if (result != 0)
        return result;
    result = wait_chunk_preserves_large_deadlines();
    if (result != 0)
        return result;
    return error_mapping_is_operation_specific();
}
