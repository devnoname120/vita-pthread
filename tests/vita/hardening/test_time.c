/* Absolute-timespec to 32-bit relative microsecond conversion. */
#include "hardening.h"

#include <errno.h>
#include <limits.h>
#include <semaphore.h>
#include <stdatomic.h>

#include <psp2/kernel/error.h>
#include <psp2/kernel/threadmgr.h>

static pthread_mutex_t pte_held = PTHREAD_MUTEX_INITIALIZER;
static pthread_rwlock_t pte_write_held = PTHREAD_RWLOCK_INITIALIZER;
static sem_t pte_release_holder;
static sem_t pte_holder_ready;

static void *pte_holder(void *argument)
{
    (void)argument;
    PTE_WORKER_CHECK(pthread_mutex_lock(&pte_held) == 0);
    PTE_WORKER_CHECK(pthread_rwlock_wrlock(&pte_write_held) == 0);
    PTE_WORKER_CHECK(sem_post(&pte_holder_ready) == 0);
    PTE_WORKER_CHECK(sem_wait(&pte_release_holder) == 0);
    PTE_WORKER_CHECK(pthread_rwlock_unlock(&pte_write_held) == 0);
    PTE_WORKER_CHECK(pthread_mutex_unlock(&pte_held) == 0);
    return NULL;
}

enum pte_timed {
    PTE_TIMED_MUTEX,
    PTE_TIMED_RDLOCK,
    PTE_TIMED_WRLOCK,
    PTE_TIMED_SEM,
    PTE_TIMED_COND,
    PTE_TIMED_COUNT
};

static const char *const pte_timed_names[] = {"mutex", "rdlock", "wrlock",
                                              "sem", "cond"};

/* Runs one timed call against an object that can never become available. */
static int pte_timed_call(enum pte_timed kind, const struct timespec *deadline)
{
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
    sem_t sem;
    int result = -1;

    switch (kind) {
    case PTE_TIMED_MUTEX:
        return pthread_mutex_timedlock(&pte_held, deadline);
    case PTE_TIMED_RDLOCK:
        return pthread_rwlock_timedrdlock(&pte_write_held, deadline);
    case PTE_TIMED_WRLOCK:
        return pthread_rwlock_timedwrlock(&pte_write_held, deadline);
    case PTE_TIMED_SEM:
        if (sem_init(&sem, 0, 0U) != 0)
            return -1;
        errno = 0;
        result = sem_timedwait(&sem, deadline) == -1 ? errno : 0;
        (void)sem_destroy(&sem);
        return result;
    default:
        if (pthread_mutex_lock(&mutex) != 0)
            return -1;
        result = pthread_cond_timedwait(&cond, &mutex, deadline);
        if (pthread_mutex_unlock(&mutex) != 0)
            result = -2;
        (void)pthread_cond_destroy(&cond);
        (void)pthread_mutex_destroy(&mutex);
        return result;
    }
}

static int pte_check_past(void)
{
    const struct timespec now = pte_deadline_us(CLOCK_REALTIME, 0);
    const struct timespec deadlines[] = {
        {0, 0},
        {0, 999999999L},
        {-1, 0},
        {(time_t)LONG_MIN, 0},
        {now.tv_sec - 1, now.tv_nsec},
        {now.tv_sec - 4295, now.tv_nsec},
    };
    size_t index;
    int kind;

    for (kind = 0; kind < PTE_TIMED_COUNT; ++kind) {
        for (index = 0; index < sizeof(deadlines) / sizeof(deadlines[0]);
             ++index) {
            uint64_t started = pte_now_us();
            int result = pte_timed_call((enum pte_timed)kind,
                                        &deadlines[index]);
            uint64_t elapsed = pte_now_us() - started;

            if (result != ETIMEDOUT || elapsed > 50000U)
                pte_log("  %s deadline %u: result %d after %u us\n",
                        pte_timed_names[kind], (unsigned int)index, result,
                        (unsigned int)elapsed);
            PTE_CHECK_EQ(result, ETIMEDOUT);
            PTE_CHECK_RANGE(elapsed, 0, 50000);
        }
    }
    return 0;
}

/* A deadline 1..1999 ns ahead must neither round down to "already expired"
 * nor turn into an unbounded wait. */
static int pte_check_sub_microsecond(void)
{
    static const long offsets[] = {1L, 499L, 500L, 999L, 1000L, 1001L, 1999L};
    size_t index;
    int kind;
    int round;

    for (kind = 0; kind < PTE_TIMED_COUNT; ++kind) {
        for (index = 0; index < sizeof(offsets) / sizeof(offsets[0]);
             ++index) {
            for (round = 0; round < 50; ++round) {
                struct timespec deadline;
                struct timespec after;
                uint64_t started;
                int early;
                int result;

                (void)clock_gettime(CLOCK_REALTIME, &deadline);
                deadline.tv_nsec += offsets[index];
                if (deadline.tv_nsec >= 1000000000L) {
                    deadline.tv_nsec -= 1000000000L;
                    ++deadline.tv_sec;
                }
                started = pte_now_us();
                result = pte_timed_call((enum pte_timed)kind, &deadline);
                (void)clock_gettime(CLOCK_REALTIME, &after);
                PTE_CHECK_EQ(result, ETIMEDOUT);
                PTE_CHECK_RANGE(pte_now_us() - started, 0, 50000);
                early = after.tv_sec < deadline.tv_sec ||
                        (after.tv_sec == deadline.tv_sec &&
                         after.tv_nsec < deadline.tv_nsec);
                PTE_CHECK_EQ(early, 0);
            }
        }
    }
    return 0;
}

static int pte_check_invalid(void)
{
    struct timespec deadline = pte_deadline_us(CLOCK_REALTIME, 1000000);
    int kind;

    for (kind = 0; kind < PTE_TIMED_COUNT; ++kind) {
        deadline.tv_nsec = 1000000000L;
        PTE_CHECK_EQ(pte_timed_call((enum pte_timed)kind, &deadline), EINVAL);
        deadline.tv_nsec = -1L;
        PTE_CHECK_EQ(pte_timed_call((enum pte_timed)kind, &deadline), EINVAL);
    }
    return 0;
}

static int pte_with_holder(int (*check)(void))
{
    pthread_t thread;
    void *worker;
    int result;

    PTE_CHECK_EQ(sem_init(&pte_release_holder, 0, 0U), 0);
    PTE_CHECK_EQ(sem_init(&pte_holder_ready, 0, 0U), 0);
    PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_holder, NULL), 0);
    PTE_CHECK_EQ(sem_wait(&pte_holder_ready), 0);
    result = check();
    PTE_CHECK_EQ(sem_post(&pte_release_holder), 0);
    PTE_CHECK_EQ(pthread_join(thread, &worker), 0);
    PTE_CHECK_TRUE(worker == NULL);
    PTE_CHECK_EQ(sem_destroy(&pte_holder_ready), 0);
    PTE_CHECK_EQ(sem_destroy(&pte_release_holder), 0);
    return result;
}

static int pte_test_past(void)
{
    return pte_with_holder(pte_check_past);
}

static int pte_test_sub_microsecond(void)
{
    return pte_with_holder(pte_check_sub_microsecond);
}

static int pte_test_invalid(void)
{
    return pte_with_holder(pte_check_invalid);
}

/* POSIX: no timeout failure when the object is immediately available. */
static int pte_test_past_available(void)
{
    const struct timespec expired = {1, 0};
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_rwlock_t rwlock = PTHREAD_RWLOCK_INITIALIZER;
    sem_t sem;

    PTE_CHECK_EQ(sem_init(&sem, 0, 1U), 0);
    PTE_CHECK_EQ(sem_timedwait(&sem, &expired), 0);
    PTE_CHECK_EQ(sem_destroy(&sem), 0);
    PTE_CHECK_EQ(pthread_rwlock_timedrdlock(&rwlock, &expired), 0);
    PTE_CHECK_EQ(pthread_rwlock_unlock(&rwlock), 0);
    PTE_CHECK_EQ(pthread_rwlock_timedwrlock(&rwlock, &expired), 0);
    PTE_CHECK_EQ(pthread_rwlock_unlock(&rwlock), 0);
    PTE_CHECK_EQ(pthread_rwlock_destroy(&rwlock), 0);
    PTE_CHECK_EQ(pthread_mutex_timedlock(&mutex, &expired), 0);
    PTE_CHECK_EQ(pthread_mutex_unlock(&mutex), 0);
    PTE_CHECK_EQ(pthread_mutex_destroy(&mutex), 0);
    return 0;
}

struct pte_far {
    enum pte_timed kind;
    struct timespec deadline;
    pthread_mutex_t mutex;
    pthread_rwlock_t rwlock;
    pthread_cond_t cond;
    sem_t sem;
    int released;
    int result;
    uint64_t returned_at;
    uint64_t cpu_us;
};

static void *pte_far_waiter(void *argument)
{
    struct pte_far *far = argument;
    SceKernelThreadInfo info;

    switch (far->kind) {
    case PTE_TIMED_MUTEX:
        far->result = pthread_mutex_timedlock(&far->mutex, &far->deadline);
        break;
    case PTE_TIMED_RDLOCK:
        far->result = pthread_rwlock_timedrdlock(&far->rwlock,
                                                 &far->deadline);
        break;
    case PTE_TIMED_WRLOCK:
        far->result = pthread_rwlock_timedwrlock(&far->rwlock,
                                                 &far->deadline);
        break;
    case PTE_TIMED_SEM:
        far->result = sem_timedwait(&far->sem, &far->deadline) == 0 ? 0
                                                                    : errno;
        break;
    default:
        far->result = pthread_mutex_lock(&far->mutex);
        while (far->result == 0 && far->released == 0)
            far->result = pthread_cond_timedwait(&far->cond, &far->mutex,
                                                 &far->deadline);
        break;
    }
    far->returned_at = pte_now_us();
    if (far->result == 0) {
        if (far->kind == PTE_TIMED_MUTEX || far->kind == PTE_TIMED_COND)
            (void)pthread_mutex_unlock(&far->mutex);
        else if (far->kind != PTE_TIMED_SEM)
            (void)pthread_rwlock_unlock(&far->rwlock);
    }
    info.size = sizeof(info);
    if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) >= 0)
        far->cpu_us = info.runClocks;
    return NULL;
}

/* Waits past the 32-bit microsecond range must sleep, not wrap, spin, or
 * fail with a conversion error. */
static int pte_test_far(void)
{
    const struct timespec now = pte_deadline_us(CLOCK_REALTIME, 0);
    const struct timespec deadlines[] = {
        {now.tv_sec + 4294, now.tv_nsec},
        {now.tv_sec + 4295, now.tv_nsec},
        {now.tv_sec + 7200, now.tv_nsec},
        {(time_t)INT_MAX, 999999999L},
    };
    size_t index;
    int kind;

    for (kind = 0; kind < PTE_TIMED_COUNT; ++kind) {
        for (index = 0; index < sizeof(deadlines) / sizeof(deadlines[0]);
             ++index) {
            struct pte_far far;
            pthread_t thread;
            uint64_t released_at;

            far.kind = (enum pte_timed)kind;
            far.deadline = deadlines[index];
            far.released = 0;
            far.cpu_us = 0U;
            PTE_CHECK_EQ(pthread_mutex_init(&far.mutex, NULL), 0);
            PTE_CHECK_EQ(pthread_rwlock_init(&far.rwlock, NULL), 0);
            PTE_CHECK_EQ(pthread_cond_init(&far.cond, NULL), 0);
            PTE_CHECK_EQ(sem_init(&far.sem, 0, 0U), 0);
            if (far.kind == PTE_TIMED_MUTEX)
                PTE_CHECK_EQ(pthread_mutex_lock(&far.mutex), 0);
            PTE_CHECK_EQ(pthread_rwlock_wrlock(&far.rwlock), 0);
            PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_far_waiter, &far),
                         0);
            pte_sleep_us(100000U);
            released_at = pte_now_us();
            PTE_CHECK_EQ(pthread_rwlock_unlock(&far.rwlock), 0);
            PTE_CHECK_EQ(sem_post(&far.sem), 0);
            if (far.kind != PTE_TIMED_MUTEX)
                PTE_CHECK_EQ(pthread_mutex_lock(&far.mutex), 0);
            far.released = 1;
            PTE_CHECK_EQ(pthread_cond_signal(&far.cond), 0);
            PTE_CHECK_EQ(pthread_mutex_unlock(&far.mutex), 0);
            PTE_CHECK_EQ(pthread_join(thread, NULL), 0);
            if (far.result != 0 || far.returned_at < released_at ||
                far.cpu_us > 20000U)
                pte_log("  %s deadline %u: result %d cpu %u us\n",
                        pte_timed_names[kind], (unsigned int)index,
                        far.result, (unsigned int)far.cpu_us);
            PTE_CHECK_EQ(far.result, 0);
            PTE_CHECK_TRUE(far.returned_at >= released_at);
            PTE_CHECK_RANGE(far.returned_at - released_at, 0, 50000);
            PTE_CHECK_RANGE(far.cpu_us, 0, 20000);
            PTE_CHECK_EQ(sem_destroy(&far.sem), 0);
            PTE_CHECK_EQ(pthread_cond_destroy(&far.cond), 0);
            PTE_CHECK_EQ(pthread_rwlock_destroy(&far.rwlock), 0);
            PTE_CHECK_EQ(pthread_mutex_destroy(&far.mutex), 0);
        }
    }
    return 0;
}

static int pte_test_clocks(void)
{
    static const clockid_t clocks[] = {CLOCK_REALTIME, CLOCK_MONOTONIC};
    static const int delays_ms[] = {1, 10, 100, 1200};
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    size_t clock_index;
    size_t delay_index;

    PTE_CHECK_EQ(pthread_mutex_lock(&mutex), 0);
    for (clock_index = 0; clock_index < 2U; ++clock_index) {
        pthread_condattr_t attr;
        pthread_cond_t cond;

        PTE_CHECK_EQ(pthread_condattr_init(&attr), 0);
        PTE_CHECK_EQ(pthread_condattr_setclock(&attr, clocks[clock_index]),
                     0);
        PTE_CHECK_EQ(pthread_cond_init(&cond, &attr), 0);
        PTE_CHECK_EQ(pthread_condattr_destroy(&attr), 0);
        for (delay_index = 0; delay_index < 4U; ++delay_index) {
            int64_t delay = (int64_t)delays_ms[delay_index] * 1000;
            struct timespec deadline =
                pte_deadline_us(clocks[clock_index], delay);
            uint64_t started = pte_now_us();

            PTE_CHECK_EQ(pthread_cond_timedwait(&cond, &mutex, &deadline),
                         ETIMEDOUT);
            PTE_CHECK_RANGE(pte_now_us() - started, delay - 2000,
                            delay + 30000);
        }
        PTE_CHECK_EQ(pthread_cond_destroy(&cond), 0);
    }
    PTE_CHECK_EQ(pthread_mutex_unlock(&mutex), 0);
    PTE_CHECK_EQ(pthread_mutex_destroy(&mutex), 0);
    return 0;
}

/* Pins down the kernel behavior the chunked waits depend on. */
static int pte_kernel_event_setter(SceSize size, void *argument)
{
    SceUID event = *(SceUID *)argument;

    (void)size;
    pte_sleep_us(50000U);
    return sceKernelSetEventFlag(event, 1U);
}

static int pte_test_kernel_timeouts(void)
{
    static const SceUInt timeouts[] = {0x7fffffffU, 0x80000000U, 0xfffffffeU,
                                       0xffffffffU};
    size_t index;

    for (index = 0; index < 4U; ++index) {
        SceUID event = sceKernelCreateEventFlag("pte-probe", 0, 0, NULL);
        SceUID thread = sceKernelCreateThread(
            "pte-probe", pte_kernel_event_setter, 0x10000100, 0x4000U, 0U, 0,
            NULL);
        SceUInt timeout = timeouts[index];
        uint64_t started = pte_now_us();
        int result;

        PTE_CHECK_TRUE(event >= 0);
        PTE_CHECK_TRUE(thread >= 0);
        PTE_CHECK_TRUE(sceKernelStartThread(thread, sizeof(event), &event) >=
                       0);
        result = sceKernelWaitEventFlag(event, 1U, SCE_EVENT_WAITAND, NULL,
                                        &timeout);
        pte_log("  timeout 0x%08x: result 0x%08x after %u us, left %u\n",
                timeouts[index], (unsigned int)result,
                (unsigned int)(pte_now_us() - started), timeout);
        PTE_CHECK_EQ(result, 0);
        PTE_CHECK_TRUE(sceKernelWaitThreadEnd(thread, NULL, NULL) >= 0);
        PTE_CHECK_TRUE(sceKernelDeleteThread(thread) >= 0);
        PTE_CHECK_TRUE(sceKernelDeleteEventFlag(event) >= 0);
    }
    return 0;
}

const struct pte_case pte_time_cases[] = {
    {"time_kernel_timeouts", pte_test_kernel_timeouts, 20U},
    {"time_past", pte_test_past, 20U},
    {"time_past_available", pte_test_past_available, 20U},
    {"time_sub_microsecond", pte_test_sub_microsecond, 60U},
    {"time_invalid", pte_test_invalid, 20U},
    {"time_far", pte_test_far, 60U},
    {"time_clocks", pte_test_clocks, 30U},
    {NULL, NULL, 0U},
};
