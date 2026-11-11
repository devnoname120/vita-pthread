#include "pte_internal.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>

enum {
    PTE_USER_CPU_MASK = 0x07
};

static atomic_int pte_concurrency;

static int pte_sched_lock(struct pte_thread *record)
{
    int result = pte_os_mutex_lock(record->state_mutex, 1, NULL);

    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_sched_unlock(struct pte_thread *record)
{
    (void)pte_os_mutex_unlock(record->state_mutex, 1);
}

static int pte_sched_policy_error(int policy)
{
    if (policy == PTE_SCHED_OTHER)
        return 0;
    if (policy == PTE_SCHED_FIFO || policy == PTE_SCHED_RR)
        return ENOTSUP;
    return EINVAL;
}

static int pte_sched_priority_validate(int priority)
{
    return priority >= PTE_PTHREAD_PRIORITY_MIN &&
                   priority <= PTE_PTHREAD_PRIORITY_MAX
               ? 0
               : EINVAL;
}

static int pte_sched_priority_to_os(int priority)
{
    return 319 - priority;
}

int PTE_API(pthread_setschedparam)(
    pte_pthread_t thread, int policy,
    const struct pte_sched_param *param)
{
    struct pte_thread *record;
    int result;

    if (param == NULL)
        return EINVAL;
    result = pte_sched_policy_error(policy);
    if (result != 0)
        return result;
    result = pte_sched_priority_validate(param->sched_priority);
    if (result != 0)
        return result;
    result = pte_registry_lookup(thread, &record);
    if (result != 0)
        return result;
    result = pte_sched_lock(record);
    if (result == 0) {
        int os_result = pte_os_thread_change_priority(
            record->os_thread,
            pte_sched_priority_to_os(param->sched_priority));

        if (os_result == PTE_OS_OK) {
            record->sched_policy = policy;
            record->sched_priority = param->sched_priority;
        } else {
            result = pte_map_thread_error(os_result);
        }
        pte_sched_unlock(record);
    }
    pte_thread_record_release(record);
    return result;
}

int PTE_API(pthread_getschedparam)(pte_pthread_t thread, int *policy,
                                   struct pte_sched_param *param)
{
    struct pte_thread *record;
    int result;

    if (policy == NULL || param == NULL)
        return EINVAL;
    result = pte_registry_lookup(thread, &record);
    if (result != 0)
        return result;
    result = pte_sched_lock(record);
    if (result == 0) {
        *policy = record->sched_policy;
        param->sched_priority = record->sched_priority;
        pte_sched_unlock(record);
    }
    pte_thread_record_release(record);
    return result;
}

static int pte_affinity_validate(size_t cpusetsize,
                                 const pte_cpu_set_t *cpuset)
{
    if (cpuset == NULL || cpusetsize < sizeof(*cpuset))
        return EINVAL;
    if (*cpuset <= 0 || (*cpuset & ~PTE_USER_CPU_MASK) != 0)
        return EINVAL;
    return 0;
}

int PTE_API(pthread_setaffinity_np)(pte_pthread_t thread,
                                    size_t cpusetsize,
                                    const pte_cpu_set_t *cpuset)
{
    struct pte_thread *record;
    int result = pte_affinity_validate(cpusetsize, cpuset);

    if (result != 0)
        return result;
    result = pte_registry_lookup(thread, &record);
    if (result != 0)
        return result;
    result = pte_sched_lock(record);
    if (result == 0) {
        int os_result = pte_os_thread_change_affinity(record->os_thread,
                                                      *cpuset);

        if (os_result == PTE_OS_OK)
            record->affinity = *cpuset;
        else
            result = pte_map_thread_error(os_result);
        pte_sched_unlock(record);
    }
    pte_thread_record_release(record);
    return result;
}

int PTE_API(pthread_getaffinity_np)(pte_pthread_t thread,
                                    size_t cpusetsize,
                                    pte_cpu_set_t *cpuset)
{
    struct pte_thread *record;
    int result;

    if (cpuset == NULL || cpusetsize < sizeof(*cpuset))
        return EINVAL;
    result = pte_registry_lookup(thread, &record);
    if (result != 0)
        return result;
    result = pte_sched_lock(record);
    if (result == 0) {
        int affinity = pte_os_thread_get_affinity(record->os_thread);

        if (affinity < 0) {
            result = pte_map_thread_error(affinity);
        } else if ((affinity & ~PTE_USER_CPU_MASK) != 0) {
            result = EIO;
        } else {
            if (affinity == 0)
                affinity = PTE_USER_CPU_MASK;
            record->affinity = affinity;
            *cpuset = affinity;
        }
        pte_sched_unlock(record);
    }
    pte_thread_record_release(record);
    return result;
}

int PTE_API(pthread_setconcurrency)(int level)
{
    if (level < 0)
        return EINVAL;
    atomic_store_explicit(&pte_concurrency, level, memory_order_release);
    return 0;
}

int PTE_API(pthread_getconcurrency)(void)
{
    return atomic_load_explicit(&pte_concurrency, memory_order_acquire);
}

int PTE_API(pthread_delay_np)(const struct timespec *interval)
{
    struct pte_thread *record;
    pte_os_time_us_t now;
    uint64_t duration;
    uint64_t deadline;
    int result;

    result = pte_timespec_to_us_ceil(interval, &duration);
    if (result != 0)
        return result;
    record = pte_thread_current_record();
    if (record == NULL)
        return EAGAIN;
    PTE_API(pthread_testcancel)();
    if (duration == 0U)
        return 0;
    result = pte_os_event_clear(record->park_event,
                                ~(uint32_t)PTE_PARK_WAKE);
    if (result != PTE_OS_OK)
        return pte_map_wait_error(result);
    result = pte_os_clock_get(PTE_OS_CLOCK_MONOTONIC, &now);
    if (result != PTE_OS_OK)
        return pte_map_wait_error(result);
    if (duration > UINT64_MAX - now)
        return EOVERFLOW;
    deadline = now + duration;

    for (;;) {
        uint32_t event_result = 0;
        uint32_t timeout;
        uint64_t remaining;

        PTE_API(pthread_testcancel)();
        result = pte_os_clock_get(PTE_OS_CLOCK_MONOTONIC, &now);
        if (result != PTE_OS_OK)
            return pte_map_wait_error(result);
        if (now >= deadline)
            return 0;
        remaining = deadline - now;
        timeout = pte_wait_chunk(remaining);
        result = pte_os_event_wait(
            record->park_event, PTE_PARK_CANCEL,
            PTE_OS_WAIT_OR | PTE_OS_WAIT_CLEAR_PATTERN,
            &event_result, &timeout);
        if (result == PTE_OS_ERROR_TIMEOUT)
            continue;
        if (result != PTE_OS_OK)
            return pte_map_wait_error(result);
        if ((event_result & PTE_PARK_CANCEL) != 0U)
            PTE_API(pthread_testcancel)();
    }
}

int PTE_API(pthread_num_processors_np)(void)
{
    return 3;
}

int PTE_API(pthread_kill)(pte_pthread_t thread, int signal_number)
{
    struct pte_thread *record;
    int result = pte_registry_lookup(thread, &record);

    if (result != 0)
        return result;
    pte_thread_record_release(record);
    return signal_number == 0 ? 0 : ENOTSUP;
}

int PTE_API(pthread_sigmask)(int how, const sigset_t *set,
                             sigset_t *old_set)
{
    (void)how;
    (void)set;
    (void)old_set;
    return ENOTSUP;
}

int PTE_API(pthread_atfork)(void (*prepare)(void), void (*parent)(void),
                            void (*child)(void))
{
    (void)prepare;
    (void)parent;
    (void)child;
    return ENOSYS;
}

int PTE_API(sched_yield)(void)
{
    int result = pte_os_yield();

    if (result == PTE_OS_OK)
        return 0;
    errno = pte_map_wait_error(result);
    return -1;
}

static int pte_sched_priority_bound(int policy, int bound)
{
    if (policy == PTE_SCHED_OTHER)
        return bound;
    errno = EINVAL;
    return -1;
}

int PTE_API(sched_get_priority_min)(int policy)
{
    return pte_sched_priority_bound(policy, PTE_PTHREAD_PRIORITY_MIN);
}

int PTE_API(sched_get_priority_max)(int policy)
{
    return pte_sched_priority_bound(policy, PTE_PTHREAD_PRIORITY_MAX);
}

int PTE_API(sched_setscheduler)(pid_t pid, int policy)
{
    if (pid != 0) {
        errno = ESRCH;
        return -1;
    }
    if (policy != PTE_SCHED_OTHER) {
        errno = ENOSYS;
        return -1;
    }
    return PTE_SCHED_OTHER;
}

int PTE_API(sched_getscheduler)(pid_t pid)
{
    if (pid != 0) {
        errno = ESRCH;
        return -1;
    }
    return PTE_SCHED_OTHER;
}
