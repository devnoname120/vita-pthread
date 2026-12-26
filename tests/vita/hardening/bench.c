/* Costs, reported rather than asserted. */
#include "hardening.h"

#include <semaphore.h>

#include <psp2/kernel/threadmgr.h>

enum { PTE_BENCH_STEPS = 20000 };

#define PTE_BENCH(label, steps, body)                                         \
    do {                                                                      \
        uint64_t bench_started = pte_now_us();                                \
        int bench_step;                                                       \
        for (bench_step = 0; bench_step < (steps); ++bench_step) {            \
            body;                                                             \
        }                                                                     \
        pte_log("  %-24s %6u ns\n", label,                                    \
                (unsigned int)((pte_now_us() - bench_started) * 1000U /       \
                               (unsigned int)(steps)));                       \
    } while (0)

static void *pte_bench_nothing(void *argument)
{
    return argument;
}

struct pte_ping {
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    int turn;
    int steps;
};

static void *pte_ponger(void *argument)
{
    struct pte_ping *ping = argument;
    int step;

    (void)pte_pin_self(1);
    for (step = 0; step < ping->steps; ++step) {
        (void)pthread_mutex_lock(&ping->mutex);
        while (ping->turn == 0)
            (void)pthread_cond_wait(&ping->cond, &ping->mutex);
        ping->turn = 0;
        (void)pthread_cond_signal(&ping->cond);
        (void)pthread_mutex_unlock(&ping->mutex);
    }
    return NULL;
}

static int pte_bench(void)
{
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_t recursive = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
    pthread_rwlock_t rwlock = PTHREAD_RWLOCK_INITIALIZER;
    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
    pthread_spinlock_t spin;
    pthread_key_t key;
    pthread_t thread;
    struct pte_ping ping;
    sem_t sem;
    volatile uintptr_t sink = 0U;

    PTE_CHECK_EQ(pte_pin_self(0), 0);
    PTE_CHECK_EQ(pthread_spin_init(&spin, PTHREAD_PROCESS_PRIVATE), 0);
    PTE_CHECK_EQ(pthread_key_create(&key, NULL), 0);
    PTE_CHECK_EQ(pthread_setspecific(key, &mutex), 0);
    PTE_CHECK_EQ(sem_init(&sem, 0, 1U), 0);
    PTE_BENCH("sceKernelGetThreadId", PTE_BENCH_STEPS,
              sink += (uintptr_t)sceKernelGetThreadId());
    {
        SceKernelMutexOptParam option = {sizeof(option), 64};
        SceKernelLwMutexWork light;
        SceUID plain = sceKernelCreateMutex("plain", 0U, 0, NULL);
        SceUID ceiling = sceKernelCreateMutex(
            "ceiling", SCE_KERNEL_MUTEX_ATTR_CEILING, 0, &option);
        SceUID event = sceKernelCreateEventFlag("event", 0, 0, NULL);

        PTE_CHECK_TRUE(plain >= 0);
        PTE_CHECK_TRUE(ceiling >= 0);
        PTE_CHECK_TRUE(event >= 0);
        PTE_CHECK_TRUE(sceKernelCreateLwMutex(&light, "light", 0U, 0, NULL) >=
                       0);
        PTE_BENCH("SCE mutex", PTE_BENCH_STEPS, {
            (void)sceKernelLockMutex(plain, 1, NULL);
            (void)sceKernelUnlockMutex(plain, 1);
        });
        PTE_BENCH("SCE mutex, ceiling", PTE_BENCH_STEPS, {
            (void)sceKernelLockMutex(ceiling, 1, NULL);
            (void)sceKernelUnlockMutex(ceiling, 1);
        });
        PTE_BENCH("SCE light mutex", PTE_BENCH_STEPS, {
            (void)sceKernelLockLwMutex(&light, 1, NULL);
            (void)sceKernelUnlockLwMutex(&light, 1);
        });
        PTE_BENCH("SCE event set+clear", PTE_BENCH_STEPS, {
            (void)sceKernelSetEventFlag(event, 1U);
            (void)sceKernelClearEventFlag(event, 0U);
        });
        PTE_BENCH("SCE delay of 1 us", 1000, (void)sceKernelDelayThread(1U));
        (void)sceKernelDeleteLwMutex(&light);
        (void)sceKernelDeleteEventFlag(event);
        (void)sceKernelDeleteMutex(ceiling);
        (void)sceKernelDeleteMutex(plain);
    }
    PTE_BENCH("pthread_self", PTE_BENCH_STEPS, sink += pthread_self());
    PTE_BENCH("pthread_getspecific", PTE_BENCH_STEPS,
              sink += (uintptr_t)pthread_getspecific(key));
    PTE_BENCH("mutex lock+unlock", PTE_BENCH_STEPS, {
        (void)pthread_mutex_lock(&mutex);
        (void)pthread_mutex_unlock(&mutex);
    });
    PTE_BENCH("recursive relock+unlock", PTE_BENCH_STEPS, {
        (void)pthread_mutex_lock(&recursive);
        (void)pthread_mutex_lock(&recursive);
        (void)pthread_mutex_unlock(&recursive);
        (void)pthread_mutex_unlock(&recursive);
    });
    PTE_BENCH("rwlock rdlock+unlock", PTE_BENCH_STEPS, {
        (void)pthread_rwlock_rdlock(&rwlock);
        (void)pthread_rwlock_unlock(&rwlock);
    });
    PTE_BENCH("rwlock wrlock+unlock", PTE_BENCH_STEPS, {
        (void)pthread_rwlock_wrlock(&rwlock);
        (void)pthread_rwlock_unlock(&rwlock);
    });
    PTE_BENCH("spin lock+unlock", PTE_BENCH_STEPS, {
        (void)pthread_spin_lock(&spin);
        (void)pthread_spin_unlock(&spin);
    });
    PTE_BENCH("sem wait+post", PTE_BENCH_STEPS, {
        (void)sem_wait(&sem);
        (void)sem_post(&sem);
    });
    PTE_BENCH("cond signal, no waiter", PTE_BENCH_STEPS,
              (void)pthread_cond_signal(&cond));
    PTE_BENCH("create+join", 1000, {
        PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_bench_nothing, NULL),
                     0);
        PTE_CHECK_EQ(pthread_join(thread, NULL), 0);
    });
    ping.turn = 0;
    ping.steps = 5000;
    PTE_CHECK_EQ(pthread_mutex_init(&ping.mutex, NULL), 0);
    PTE_CHECK_EQ(pthread_cond_init(&ping.cond, NULL), 0);
    PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_ponger, &ping), 0);
    PTE_BENCH("cond ping-pong", ping.steps, {
        (void)pthread_mutex_lock(&ping.mutex);
        while (ping.turn == 1)
            (void)pthread_cond_wait(&ping.cond, &ping.mutex);
        ping.turn = 1;
        (void)pthread_cond_signal(&ping.cond);
        (void)pthread_mutex_unlock(&ping.mutex);
    });
    PTE_CHECK_EQ(pthread_join(thread, NULL), 0);
    PTE_CHECK_EQ(pthread_cond_destroy(&ping.cond), 0);
    PTE_CHECK_EQ(pthread_mutex_destroy(&ping.mutex), 0);
    PTE_CHECK_EQ(sem_destroy(&sem), 0);
    PTE_CHECK_EQ(pthread_key_delete(key), 0);
    PTE_CHECK_EQ(pthread_spin_destroy(&spin), 0);
    PTE_CHECK_EQ(pthread_cond_destroy(&cond), 0);
    PTE_CHECK_EQ(pthread_rwlock_destroy(&rwlock), 0);
    PTE_CHECK_EQ(pthread_mutex_destroy(&recursive), 0);
    PTE_CHECK_EQ(pthread_mutex_destroy(&mutex), 0);
    return 0;
}

const struct pte_case pte_bench_cases[] = {
    {"bench", pte_bench, 60U},
    {NULL, NULL, 0U},
};
