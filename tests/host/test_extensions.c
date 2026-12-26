#include "pte_api.h"
#include "pte_backend.h"
#include "pte_backend_host_test.h"
#include "pte_internal.h"
#include "test.h"

#include <errno.h>
#include <fcntl.h>
#include <fenv.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    STACK_SIZE = 256 * 1024,
    STACK_ALIGNMENT = 64 * 1024
};

struct mask_probe {
    sigset_t inherited;
    int result;
};

static void *mask_reader(void *value)
{
    struct mask_probe *probe = value;
    sigset_t everything;

    probe->result = PTE_API(pthread_sigmask)(SIG_SETMASK, NULL,
                                             &probe->inherited);
    (void)sigfillset(&everything);
    (void)PTE_API(pthread_sigmask)(SIG_SETMASK, &everything, NULL);
    return NULL;
}

static int signal_mask_is_kept_per_thread(void)
{
    struct mask_probe probe;
    pte_pthread_t thread;
    sigset_t set;
    sigset_t old;

    (void)sigemptyset(&set);
    PTE_EXPECT_EQ(PTE_API(pthread_sigmask)(SIG_SETMASK, &set, NULL), 0);
    (void)sigaddset(&set, SIGINT);
    (void)sigaddset(&set, SIGKILL);
    (void)sigfillset(&old);
    PTE_EXPECT_EQ(PTE_API(pthread_sigmask)(SIG_BLOCK, &set, &old), 0);
    PTE_EXPECT_EQ(sigismember(&old, SIGINT), 0);

    /* The kind of change does not matter when there is none. */
    PTE_EXPECT_EQ(PTE_API(pthread_sigmask)(12345, NULL, &old), 0);
    PTE_EXPECT_EQ(sigismember(&old, SIGINT), 1);
    PTE_EXPECT_EQ(sigismember(&old, SIGKILL), 0);
    PTE_EXPECT_EQ(sigismember(&old, SIGTERM), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_sigmask)(12345, &set, &old), EINVAL);

    /* Reads and writes the same set. */
    (void)sigemptyset(&set);
    (void)sigaddset(&set, SIGTERM);
    PTE_EXPECT_EQ(PTE_API(pthread_sigmask)(SIG_BLOCK, &set, &set), 0);
    PTE_EXPECT_EQ(sigismember(&set, SIGINT), 1);
    PTE_EXPECT_EQ(sigismember(&set, SIGTERM), 0);

    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, NULL, mask_reader, &probe),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_EQ(sigismember(&probe.inherited, SIGINT), 1);
    PTE_EXPECT_EQ(sigismember(&probe.inherited, SIGTERM), 1);
    PTE_EXPECT_EQ(sigismember(&probe.inherited, SIGABRT), 0);

    /* What the other thread did to its mask changed nothing here. */
    PTE_EXPECT_EQ(PTE_API(pthread_sigmask)(SIG_UNBLOCK, &set, &old), 0);
    PTE_EXPECT_EQ(sigismember(&old, SIGABRT), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_sigmask)(SIG_BLOCK, NULL, &old), 0);
    PTE_EXPECT_EQ(sigismember(&old, SIGINT), 0);
    PTE_EXPECT_EQ(sigismember(&old, SIGTERM), 1);
    (void)sigemptyset(&set);
    PTE_EXPECT_EQ(PTE_API(pthread_sigmask)(SIG_SETMASK, &set, NULL), 0);
    return 0;
}

static void *rounding_reader(void *value)
{
    *(int *)value = fegetround();
    return NULL;
}

static int floating_point_modes_are_inherited(void)
{
    int before = fegetround();
    int inherited = -1;
    pte_pthread_t thread;

    PTE_EXPECT_EQ(fesetround(FE_UPWARD), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, NULL, rounding_reader,
                                          &inherited),
                  0);
    PTE_EXPECT_EQ(fesetround(before), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(inherited, FE_UPWARD);
    return 0;
}

struct sleep_probe {
    int kind;
    atomic_int ready;
    atomic_int woke;
};

static void *cancelable_sleeper(void *value)
{
    struct sleep_probe *probe = value;

    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    if (probe->kind == 0)
        (void)vsleep(20U);
    else
        (void)vusleep(20000000U);
    atomic_store_explicit(&probe->woke, 1, memory_order_release);
    return NULL;
}

static int sleeping_threads_can_be_canceled(void)
{
    struct sleep_probe probe;
    pte_pthread_t thread;
    void *result;

    for (probe.kind = 0; probe.kind < 2; ++probe.kind) {
        atomic_init(&probe.ready, 0);
        atomic_init(&probe.woke, 0);
        PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, NULL,
                                              cancelable_sleeper, &probe),
                      0);
        PTE_EXPECT_EQ(pte_host_wait_for_sleepers(1), 0);
        PTE_EXPECT_EQ(PTE_API(pthread_cancel)(thread), 0);
        PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
        PTE_EXPECT_TRUE(result == PTE_PTHREAD_CANCELED);
        PTE_EXPECT_EQ(atomic_load(&probe.woke), 0);
    }
    return 0;
}

static int linux_affinity_calls_mean_this_thread(void)
{
    pte_cpu_set_t set = 0;

    PTE_EXPECT_EQ(PTE_API(sched_getaffinity)(0, sizeof(set), &set), 0);
    PTE_EXPECT_EQ(set, 7);
    set = 2;
    PTE_EXPECT_EQ(PTE_API(sched_setaffinity)(0, sizeof(set), &set), 0);
    set = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_getaffinity_np)(PTE_API(pthread_self)(),
                                                  sizeof(set), &set),
                  0);
    PTE_EXPECT_EQ(set, 2);
    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sched_setaffinity)(-5, sizeof(set), &set), -1);
    PTE_EXPECT_EQ(errno, ESRCH);
    set = 7;
    PTE_EXPECT_EQ(PTE_API(sched_setaffinity)(0, sizeof(set), &set), 0);
    return 0;
}

static int named_semaphores_live_until_nobody_uses_them(void)
{
    char too_long[300];
    size_t objects = pte_host_object_count();
    pte_sem_t *first;
    pte_sem_t *second;
    int value = -1;

    errno = 0;
    PTE_EXPECT_TRUE(PTE_API(sem_open)("/a", 0) == PTE_SEM_FAILED);
    PTE_EXPECT_EQ(errno, ENOENT);
    PTE_EXPECT_TRUE(PTE_API(sem_open)("", O_CREAT, 0600, 1U) ==
                    PTE_SEM_FAILED);
    PTE_EXPECT_EQ(errno, EINVAL);
    memset(too_long, 'x', sizeof(too_long));
    too_long[sizeof(too_long) - 1U] = '\0';
    PTE_EXPECT_TRUE(PTE_API(sem_open)(too_long, O_CREAT, 0600, 1U) ==
                    PTE_SEM_FAILED);
    PTE_EXPECT_EQ(errno, ENAMETOOLONG);
    PTE_EXPECT_EQ(PTE_API(sem_unlink)(too_long), -1);
    PTE_EXPECT_EQ(errno, ENAMETOOLONG);
    PTE_EXPECT_TRUE(PTE_API(sem_open)("/a", O_CREAT, 0600, 40000U) ==
                    PTE_SEM_FAILED);
    PTE_EXPECT_EQ(errno, EINVAL);

    first = PTE_API(sem_open)("/a", O_CREAT | O_EXCL, 0600, 3U);
    PTE_EXPECT_TRUE(first != PTE_SEM_FAILED);
    PTE_EXPECT_TRUE(PTE_API(sem_open)("/a", O_CREAT | O_EXCL, 0600, 3U) ==
                    PTE_SEM_FAILED);
    PTE_EXPECT_EQ(errno, EEXIST);
    /* The same semaphore, and the new value does not even have to be valid. */
    PTE_EXPECT_TRUE(PTE_API(sem_open)("/a", O_CREAT, 0600, 40000U) == first);
    PTE_EXPECT_EQ(PTE_API(sem_wait)(first), 0);
    PTE_EXPECT_EQ(PTE_API(sem_getvalue)(first, &value), 0);
    PTE_EXPECT_EQ(value, 2);
    PTE_EXPECT_EQ(PTE_API(sem_close)(first), 0);
    PTE_EXPECT_EQ(PTE_API(sem_close)(first), 0);
    PTE_EXPECT_EQ(PTE_API(sem_close)(first), -1);
    PTE_EXPECT_EQ(errno, EINVAL);

    /* It keeps its value while nobody has it open. */
    first = PTE_API(sem_open)("/a", 0);
    PTE_EXPECT_TRUE(first != PTE_SEM_FAILED);
    PTE_EXPECT_EQ(PTE_API(sem_getvalue)(first, &value), 0);
    PTE_EXPECT_EQ(value, 2);

    /* Without its name it goes on for whoever has it. */
    PTE_EXPECT_EQ(PTE_API(sem_unlink)("/a"), 0);
    PTE_EXPECT_EQ(PTE_API(sem_unlink)("/a"), -1);
    PTE_EXPECT_EQ(errno, ENOENT);
    second = PTE_API(sem_open)("/a", O_CREAT, 0600, 0U);
    PTE_EXPECT_TRUE(second != PTE_SEM_FAILED && second != first);
    PTE_EXPECT_EQ(PTE_API(sem_trywait)(first), 0);
    PTE_EXPECT_EQ(PTE_API(sem_trywait)(second), -1);
    PTE_EXPECT_EQ(errno, EAGAIN);
    PTE_EXPECT_EQ(PTE_API(sem_close)(first), 0);
    PTE_EXPECT_EQ(PTE_API(sem_unlink)("/a"), 0);
    PTE_EXPECT_EQ(PTE_API(sem_close)(second), 0);
    PTE_EXPECT_EQ(PTE_API(sem_close)(NULL), -1);
    PTE_EXPECT_EQ(pte_host_object_count(), objects);
    return 0;
}

static int no_deadline_means_waiting_forever(void)
{
    pte_pthread_rwlock_t rwlock = PTE_PTHREAD_RWLOCK_INITIALIZER;
    pte_pthread_mutex_t mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    pte_sem_t sem;

    PTE_EXPECT_EQ(PTE_API(sem_init)(&sem, 0, 1U), 0);
    PTE_EXPECT_EQ(PTE_API(sem_timedwait)(&sem, NULL), 0);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_timedlock)(&mutex, NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_timedwrlock)(&rwlock, NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&rwlock), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_timedrdlock)(&rwlock, NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&rwlock), 0);
    return 0;
}

struct gate {
    atomic_int open;
    int marker_on_stack;
    void *stack;
};

static void *gate_wait(void *value)
{
    struct gate *gate = value;

    while (atomic_load_explicit(&gate->open, memory_order_acquire) == 0)
        (void)pte_os_delay_us(200U);
    return NULL;
}

static int names_are_kept_and_checked(void)
{
    struct gate gate = {0, 0, NULL};
    pte_pthread_t thread;
    char expected[32];
    char name[32];

    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, NULL, gate_wait, &gate), 0);
    pte_host_last_thread_name(name, sizeof(name));
    (void)snprintf(expected, sizeof(expected), "pthread_0x%08x",
                   (unsigned int)((uint32_t)(uintptr_t)gate_wait & ~1U));
    PTE_EXPECT_EQ(strcmp(name, expected), 0);

    /* What fits on Linux has to fit here. */
    PTE_EXPECT_EQ(PTE_API(pthread_getname_np)(thread, name, 16U), 0);
    PTE_EXPECT_EQ(strcmp(name, "pthread"), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_setname_np)(thread, "123456789012345"), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_setname_np)(thread, "1234567890123456"),
                  ERANGE);
    PTE_EXPECT_EQ(PTE_API(pthread_setname_np)(thread, NULL), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_getname_np)(thread, name, 15U), ERANGE);
    PTE_EXPECT_EQ(PTE_API(pthread_getname_np)(thread, NULL, 16U), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_getname_np)(thread, name, 16U), 0);
    PTE_EXPECT_EQ(strcmp(name, "123456789012345"), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_setname_np)(thread, ""), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_getname_np)(thread, name, 1U), 0);
    PTE_EXPECT_EQ(name[0], '\0');

    atomic_store_explicit(&gate.open, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_setname_np)(thread, "gone"), ESRCH);
    PTE_EXPECT_EQ(PTE_API(pthread_getname_np)(thread, name, 16U), ESRCH);
    PTE_EXPECT_EQ(PTE_API(pthread_setname_np)(PTE_API(pthread_self)(), "main"),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_getname_np)(PTE_API(pthread_self)(), name,
                                              sizeof(name)),
                  0);
    PTE_EXPECT_EQ(strcmp(name, "main"), 0);
    return 0;
}

static int attributes_carry_the_affinity(void)
{
    struct gate gate = {0, 0, NULL};
    pte_pthread_attr_t attr;
    pte_pthread_attr_t actual;
    pte_pthread_t thread;
    pte_cpu_set_t set = 0;

    PTE_EXPECT_EQ(PTE_API(pthread_attr_init)(&attr), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_getaffinity_np)(&attr, sizeof(set),
                                                       &set),
                  0);
    PTE_EXPECT_EQ(set, 7);
    set = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setaffinity_np)(&attr, sizeof(set),
                                                       &set),
                  EINVAL);
    set = 16;
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setaffinity_np)(&attr, sizeof(set),
                                                       &set),
                  EINVAL);
    set = 4;
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setaffinity_np)(&attr, 1U, &set),
                  EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setaffinity_np)(&attr, sizeof(set),
                                                       &set),
                  0);
    set = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_attr_getaffinity_np)(&attr, sizeof(set),
                                                       &set),
                  0);
    PTE_EXPECT_EQ(set, 4);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, &attr, gate_wait, &gate),
                  0);
    set = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_getaffinity_np)(thread, sizeof(set), &set),
                  0);
    PTE_EXPECT_EQ(set, 4);
    PTE_EXPECT_EQ(PTE_API(pthread_getattr_np)(thread, &actual), 0);
    set = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_attr_getaffinity_np)(&actual, sizeof(set),
                                                       &set),
                  0);
    PTE_EXPECT_EQ(set, 4);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_destroy)(&actual), 0);
    atomic_store_explicit(&gate.open, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);

    /* The kernel refuses core 3, which must not leave anything behind. */
    set = 8;
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setaffinity_np)(&attr, sizeof(set),
                                                       &set),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, &attr, gate_wait, &gate),
                  EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setaffinity_np)(&attr, 0U, NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, &attr, gate_wait, &gate),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_destroy)(&attr), 0);
    return 0;
}

struct stack_probe {
    uintptr_t local;
    void *address;
    size_t size;
    size_t guard;
    int detach_state;
    int result;
    int leave;
    int cleaned;
};

static void stack_cleanup(void *value)
{
    ((struct stack_probe *)value)->cleaned = 1;
}

static void *stack_reporter(void *value)
{
    struct stack_probe *probe = value;
    struct pte_cleanup node;
    pte_pthread_attr_t attr;
    volatile char local = 0;

    probe->local = (uintptr_t)&local;
    probe->result = PTE_API(pthread_getattr_np)(PTE_API(pthread_self)(),
                                                &attr);
    if (probe->result != 0)
        return NULL;
    probe->result = PTE_API(pthread_attr_getstack)(&attr, &probe->address,
                                                   &probe->size);
    (void)PTE_API(pthread_attr_getguardsize)(&attr, &probe->guard);
    (void)PTE_API(pthread_attr_getdetachstate)(&attr, &probe->detach_state);
    (void)PTE_API(pthread_attr_destroy)(&attr);
    pte_push_cleanup(&node, stack_cleanup, probe);
    if (probe->leave == 1)
        PTE_API(pthread_exit)(probe);
    if (probe->leave == 2) {
        (void)PTE_API(pthread_cancel)(PTE_API(pthread_self)());
        PTE_API(pthread_testcancel)();
    }
    (void)pte_pop_cleanup(0);
    return probe;
}

static int probe_is_inside_its_stack(const struct stack_probe *probe)
{
    return probe->local >= (uintptr_t)probe->address &&
           probe->local < (uintptr_t)probe->address + probe->size;
}

static int getattr_describes_the_real_stack(void)
{
    struct stack_probe probe;
    pte_pthread_attr_t attr;
    pte_pthread_t thread;
    void *result;

    memset(&probe, 0, sizeof(probe));
    PTE_EXPECT_EQ(PTE_API(pthread_attr_init)(&attr), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setstacksize)(&attr, STACK_SIZE), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, &attr, stack_reporter,
                                          &probe),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_TRUE(result == &probe);
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_TRUE(probe.size >= (size_t)STACK_SIZE);
    PTE_EXPECT_TRUE(probe_is_inside_its_stack(&probe));
    PTE_EXPECT_EQ(probe.guard, 4096);
    PTE_EXPECT_EQ(probe.detach_state, PTE_PTHREAD_CREATE_JOINABLE);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_destroy)(&attr), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_getattr_np)(thread, &attr), ESRCH);
    PTE_EXPECT_EQ(PTE_API(pthread_getattr_np)(PTE_API(pthread_self)(), NULL),
                  EINVAL);

    /* Also for a thread that this library did not create. */
    (void)stack_reporter(&probe);
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_TRUE(probe_is_inside_its_stack(&probe));
    return 0;
}

static int threads_run_on_a_provided_stack(void)
{
    pte_pthread_attr_t attr;
    void *memory = NULL;
    size_t objects = pte_host_object_count();
    int leave;

    PTE_EXPECT_EQ(posix_memalign(&memory, STACK_ALIGNMENT, STACK_SIZE), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_init)(&attr), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setstack)(&attr, NULL, STACK_SIZE),
                  EACCES);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setstack)(&attr, memory,
                                                 PTE_PTHREAD_STACK_MIN - 1),
                  EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setstack)(&attr, memory, STACK_SIZE),
                  0);
    /* Leaves by returning, by pthread_exit, and by cancellation. */
    for (leave = 0; leave < 3; ++leave) {
        struct stack_probe probe;
        pte_pthread_t thread;
        void *result;

        memset(&probe, 0, sizeof(probe));
        probe.leave = leave;
        PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, &attr, stack_reporter,
                                              &probe),
                      0);
        PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
        PTE_EXPECT_TRUE(result ==
                        (leave == 2 ? PTE_PTHREAD_CANCELED : (void *)&probe));
        PTE_EXPECT_EQ(probe.cleaned, leave != 0);
        PTE_EXPECT_EQ(probe.result, 0);
        PTE_EXPECT_TRUE(probe.address == memory);
        PTE_EXPECT_EQ(probe.size, STACK_SIZE);
        PTE_EXPECT_TRUE(probe_is_inside_its_stack(&probe));
        /* The memory belongs to the program again. */
        memset(memory, 0xa5, STACK_SIZE);
    }
    PTE_EXPECT_EQ(PTE_API(pthread_attr_destroy)(&attr), 0);
    free(memory);
    PTE_EXPECT_EQ(pte_host_object_count(), objects);
    return 0;
}

static struct timespec time_in(clockid_t clock_id, long milliseconds)
{
    struct timespec value;

    (void)clock_gettime(clock_id, &value);
    value.tv_sec += milliseconds / 1000;
    value.tv_nsec += milliseconds % 1000 * 1000000L;
    if (value.tv_nsec >= 1000000000L) {
        value.tv_nsec -= 1000000000L;
        ++value.tv_sec;
    }
    return value;
}

static int clockwait_uses_the_given_clock(void)
{
    static const clockid_t clocks[] = {CLOCK_REALTIME, CLOCK_MONOTONIC};
    pte_pthread_cond_t cond = PTE_PTHREAD_COND_INITIALIZER;
    pte_pthread_mutex_t mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    struct timespec deadline = {0, 0};
    size_t index;

    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&mutex), 0);
    for (index = 0; index < sizeof(clocks) / sizeof(clocks[0]); ++index) {
        pte_os_time_us_t before;
        pte_os_time_us_t after;

        /* The host's monotonic clock and the backend's have the same source. */
        deadline = time_in(clocks[index], 30);
        PTE_EXPECT_EQ(pte_os_clock_get(PTE_OS_CLOCK_MONOTONIC, &before), 0);
        PTE_EXPECT_EQ(PTE_API(pthread_cond_clockwait)(
                          &cond, &mutex, clocks[index], &deadline),
                      ETIMEDOUT);
        PTE_EXPECT_EQ(pte_os_clock_get(PTE_OS_CLOCK_MONOTONIC, &after), 0);
        PTE_EXPECT_TRUE(after - before >= 20000U);
    }
    PTE_EXPECT_EQ(PTE_API(pthread_cond_clockwait)(
                      &cond, &mutex, (clockid_t)99, &deadline),
                  EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_clockwait)(
                      &cond, &mutex, CLOCK_MONOTONIC, NULL),
                  EINVAL);
    deadline.tv_nsec = 1000000000L;
    PTE_EXPECT_EQ(PTE_API(pthread_cond_clockwait)(
                      &cond, &mutex, CLOCK_MONOTONIC, &deadline),
                  EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), 0);
    return 0;
}

int test_extensions_suite(void)
{
    static int (*const tests[])(void) = {
        signal_mask_is_kept_per_thread,
        names_are_kept_and_checked,
        attributes_carry_the_affinity,
        getattr_describes_the_real_stack,
        threads_run_on_a_provided_stack,
        clockwait_uses_the_given_clock,
        floating_point_modes_are_inherited,
        linux_affinity_calls_mean_this_thread,
        sleeping_threads_can_be_canceled,
        named_semaphores_live_until_nobody_uses_them,
        no_deadline_means_waiting_forever,
    };
    size_t index;

    for (index = 0; index < sizeof(tests) / sizeof(tests[0]); ++index) {
        int result = tests[index]();

        if (result != 0)
            return result;
    }
    return 0;
}
