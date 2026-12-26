/*
 * Costs of pthread operations as programs use them.
 *
 * The same source is built against this library and against the pthread that
 * VitaSDK ships, and both run in one title, so the numbers compare directly.
 * The first build also measures the kernel calls that everything rests on.
 *
 * A row that makes no progress for a while is recorded as 0, and the program
 * starts again and carries on behind it.
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include <psp2/appmgr.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>

#include "../stay_alive.h"

#ifndef PTE_BENCHMARK_NAME
#error PTE_BENCHMARK_NAME identifies the library under test
#endif

#define PTE_DIRECTORY "ux0:data/pte-benchmark"
#define PTE_OUTPUT PTE_DIRECTORY "/" PTE_BENCHMARK_NAME ".txt"

enum { PTE_RUNS = 5, PTE_ROW_LIMIT_S = 40 };

static char pte_finished[8192];
static const char *volatile pte_row;
static volatile uint64_t pte_row_started;

static void pte_emit(const char *format, ...)
{
    char line[256];
    va_list arguments;
    int length;
    SceUID file;

    va_start(arguments, format);
    length = sceClibVsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    file = sceIoOpen(PTE_OUTPUT, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND,
                     0666);
    if (file < 0 || length <= 0)
        return;
    (void)sceIoWrite(file, line, (SceSize)length);
    (void)sceIoClose(file);
}

static uint64_t pte_now(void)
{
    return sceKernelGetProcessTimeWide();
}

/* Starts a row, unless an earlier start of the program already has it. */
static int pte_begin(const char *label)
{
    size_t length = strlen(label);
    const char *found = pte_finished;

    while ((found = strstr(found, label)) != NULL) {
        if ((found == pte_finished || found[-1] == '\n') &&
            found[length] == '|')
            return 0;
        found += length;
    }
    pte_row_started = pte_now();
    pte_row = label;
    return 1;
}

static void pte_end(const char *label, unsigned int value)
{
    pte_row = NULL;
    pte_emit("%s|%u\n", label, value);
}

static int pte_watchdog(SceSize size, void *argument)
{
    (void)size;
    (void)argument;
    for (;;) {
        const char *row = pte_row;

        pte_stay_awake();
        (void)sceKernelDelayThread(1000000U);
        if (row != NULL && row == pte_row &&
            pte_now() - pte_row_started >
                (uint64_t)PTE_ROW_LIMIT_S * 1000000U) {
            pte_emit("%s|0\n", row);
            (void)sceAppMgrLoadExec(PTE_BENCHMARK_SELF, NULL, NULL);
        }
    }
    return 0;
}

static void pte_prepare(void)
{
    SceUID file = sceIoOpen(PTE_OUTPUT, SCE_O_RDONLY, 0);
    SceUID watchdog;

    if (file >= 0) {
        (void)sceIoRead(file, pte_finished, sizeof(pte_finished) - 1U);
        (void)sceIoClose(file);
    }
    watchdog = sceKernelCreateThread("watchdog", pte_watchdog, 64, 0x4000U,
                                     0U, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    (void)sceKernelStartThread(watchdog, 0U, NULL);
}

static void pte_pin(int core)
{
    (void)sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(),
                                               0x10000 << core);
}

/* The best of several runs: interruptions only ever add time. */
#define PTE_MEASURE(label, steps, body)                                       \
    do {                                                                      \
        uint64_t best = UINT64_MAX;                                           \
        int run;                                                              \
        if (!pte_begin(label))                                                \
            break;                                                            \
        for (run = 0; run < PTE_RUNS; ++run) {                                \
            uint64_t started = pte_now();                                     \
            int step;                                                         \
            for (step = 0; step < (steps); ++step) {                          \
                body;                                                         \
            }                                                                 \
            started = pte_now() - started;                                    \
            if (started < best)                                               \
                best = started;                                               \
        }                                                                     \
        pte_end(label,                                                        \
                (unsigned int)(best * 1000U / (unsigned int)(steps)));        \
    } while (0)

/* Reports a duration that the workers of a test measured together. */
static void pte_report(const char *label, uint64_t (*sample)(void),
                       unsigned int operations)
{
    uint64_t best = UINT64_MAX;
    int run;

    if (!pte_begin(label))
        return;
    for (run = 0; run < PTE_RUNS; ++run) {
        uint64_t duration = sample();

        if (duration < best)
            best = duration;
    }
    pte_end(label, (unsigned int)(best * 1000U / operations));
}

static void *pte_nothing(void *argument)
{
    return argument;
}

static void pte_once_routine(void)
{
}

#ifdef PTE_BENCHMARK_KERNEL
static int pte_raw_nothing(SceSize size, void *argument)
{
    (void)size;
    (void)argument;
    return 0;
}

static SceUID pte_raw_events[2];
enum { PTE_RAW_ROUNDS = 2000 };

static int pte_raw_ponger(SceSize size, void *argument)
{
    int step;

    (void)size;
    (void)argument;
    pte_pin(1);
    for (step = 0; step < PTE_RAW_ROUNDS * PTE_RUNS; ++step) {
        (void)sceKernelWaitEventFlag(pte_raw_events[0], 1U,
                                     SCE_EVENT_WAITOR |
                                         SCE_EVENT_WAITCLEAR_PAT,
                                     NULL, NULL);
        (void)sceKernelSetEventFlag(pte_raw_events[1], 1U);
    }
    return 0;
}

/*
 * Which calls let another ready thread on this core run?  The helper takes
 * turns with this thread; the result is its turns per thousand of ours.
 */
enum pte_give_way { PTE_GIVE_DELAY_0, PTE_GIVE_PRIORITY, PTE_GIVE_DELAY_1 };
enum { PTE_GIVE_TURNS = 200 };
static volatile int pte_give_stop;
static volatile unsigned int pte_give_turns;

static int pte_give(int way, int priority)
{
    if (way == PTE_GIVE_PRIORITY)
        return sceKernelChangeThreadPriority(sceKernelGetThreadId(),
                                             priority);
    return sceKernelDelayThread(way == PTE_GIVE_DELAY_0 ? 0U : 1U);
}

static int pte_give_helper(SceSize size, void *argument)
{
    int way = *(int *)argument;
    int priority = sceKernelGetThreadCurrentPriority();

    (void)size;
    pte_pin(0);
    while (pte_give_stop == 0) {
        ++pte_give_turns;
        (void)pte_give(way, priority);
    }
    return 0;
}

static void pte_measure_give(const char *label, int way, int lower)
{
    int priority = sceKernelGetThreadCurrentPriority();
    SceUID helper;
    int result = 0;
    int turn;

    if (!pte_begin(label))
        return;
    pte_give_stop = 0;
    pte_give_turns = 0U;
    helper = sceKernelCreateThread("helper", pte_give_helper,
                                   priority + lower, 0x4000U, 0U, 0, NULL);
    (void)sceKernelStartThread(helper, sizeof(way), &way);
    (void)sceKernelDelayThread(2000U);
    pte_give_turns = 0U;
    for (turn = 0; turn < PTE_GIVE_TURNS; ++turn)
        result = pte_give(way, priority);
    pte_end(label, pte_give_turns * 1000U / PTE_GIVE_TURNS);
    if (result < 0)
        pte_emit("%s: error %08x|0\n", label, (unsigned int)result);
    pte_give_stop = 1;
    (void)sceKernelWaitThreadEnd(helper, NULL, NULL);
    (void)sceKernelDeleteThread(helper);
}

static void pte_measure_kernel(void)
{
    SceKernelMutexOptParam option = {sizeof(option), 64};
    SceKernelLwMutexWork light;
    SceUID mutex = sceKernelCreateMutex("plain", 0U, 0, NULL);
    SceUID ceiling = sceKernelCreateMutex(
        "ceiling", SCE_KERNEL_MUTEX_ATTR_CEILING, 0, &option);
    SceUID event = sceKernelCreateEventFlag("event", 0, 0, NULL);
    SceUID sema = sceKernelCreateSema("sema", 0U, 1, 1, NULL);
    SceUID self = sceKernelGetThreadId();
    SceUID raw;
    int priority = sceKernelGetThreadCurrentPriority();
    volatile uintptr_t sink = 0U;

    (void)sceKernelCreateLwMutex(&light, "light", 0U, 0, NULL);
    PTE_MEASURE("kernel: thread ID", 20000,
                sink += (uintptr_t)sceKernelGetThreadId());
    PTE_MEASURE("kernel: TLS address", 20000,
                sink += (uintptr_t)sceKernelGetTLSAddr(0x89));
    PTE_MEASURE("kernel: TLS register", 20000, {
        uintptr_t value;

        __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(value));
        sink += value;
    });
    PTE_MEASURE("kernel: process time", 20000, sink += (uintptr_t)pte_now());
    PTE_MEASURE("kernel: mutex", 3000, {
        (void)sceKernelLockMutex(mutex, 1, NULL);
        (void)sceKernelUnlockMutex(mutex, 1);
    });
    PTE_MEASURE("kernel: mutex with ceiling", 3000, {
        (void)sceKernelLockMutex(ceiling, 1, NULL);
        (void)sceKernelUnlockMutex(ceiling, 1);
    });
    PTE_MEASURE("kernel: light mutex", 20000, {
        (void)sceKernelLockLwMutex(&light, 1, NULL);
        (void)sceKernelUnlockLwMutex(&light, 1);
    });
    PTE_MEASURE("kernel: semaphore", 3000, {
        (void)sceKernelWaitSema(sema, 1, NULL);
        (void)sceKernelSignalSema(sema, 1);
    });
    PTE_MEASURE("kernel: event set", 3000,
                (void)sceKernelSetEventFlag(event, 1U));
    PTE_MEASURE("kernel: event clear", 3000,
                (void)sceKernelClearEventFlag(event, 0U));
    PTE_MEASURE("kernel: event create+delete", 1000, {
        SceUID created = sceKernelCreateEventFlag("temporary", 0, 0, NULL);
        (void)sceKernelDeleteEventFlag(created);
    });
    PTE_MEASURE("kernel: set own priority", 3000,
                (void)sceKernelChangeThreadPriority(self, priority));
    PTE_MEASURE("kernel: delay 0", 3000, (void)sceKernelDelayThread(0U));
    PTE_MEASURE("kernel: delay 1 us", 100, (void)sceKernelDelayThread(1U));
    PTE_MEASURE("kernel: delay 50 us", 100, (void)sceKernelDelayThread(50U));
    PTE_MEASURE("kernel: delay 100 us", 100,
                (void)sceKernelDelayThread(100U));
    PTE_MEASURE("kernel: thread create+join", 200, {
        raw = sceKernelCreateThread("raw", pte_raw_nothing, 0x10000100,
                                    0x8000U, 0U, 0, NULL);
        (void)sceKernelStartThread(raw, 0U, NULL);
        (void)sceKernelWaitThreadEnd(raw, NULL, NULL);
        (void)sceKernelDeleteThread(raw);
    });
    pte_measure_give("turns: delay 0", PTE_GIVE_DELAY_0, 0);
    pte_measure_give("turns: own priority", PTE_GIVE_PRIORITY, 0);
    pte_measure_give("turns: delay 1 us", PTE_GIVE_DELAY_1, 0);
    pte_measure_give("turns, lower: own priority", PTE_GIVE_PRIORITY, 1);
    pte_measure_give("turns, lower: delay 1 us", PTE_GIVE_DELAY_1, 1);
    pte_raw_events[0] = sceKernelCreateEventFlag("ping", 0, 0, NULL);
    pte_raw_events[1] = sceKernelCreateEventFlag("pong", 0, 0, NULL);
    raw = sceKernelCreateThread("raw", pte_raw_ponger, 0x10000100, 0x8000U,
                                0U, 0, NULL);
    (void)sceKernelStartThread(raw, 0U, NULL);
    PTE_MEASURE("kernel: event round trip", PTE_RAW_ROUNDS, {
        (void)sceKernelSetEventFlag(pte_raw_events[0], 1U);
        (void)sceKernelWaitEventFlag(pte_raw_events[1], 1U,
                                     SCE_EVENT_WAITOR |
                                         SCE_EVENT_WAITCLEAR_PAT,
                                     NULL, NULL);
    });
    (void)sceKernelWaitThreadEnd(raw, NULL, NULL);
    (void)sceKernelDeleteThread(raw);
    (void)sceKernelDeleteEventFlag(pte_raw_events[1]);
    (void)sceKernelDeleteEventFlag(pte_raw_events[0]);
    (void)sceKernelDeleteLwMutex(&light);
    (void)sceKernelDeleteSema(sema);
    (void)sceKernelDeleteEventFlag(event);
    (void)sceKernelDeleteMutex(ceiling);
    (void)sceKernelDeleteMutex(mutex);
}
#endif

static void pte_measure_uncontended(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_t recursive;
    pthread_mutexattr_t attributes;
    pthread_rwlock_t rwlock;
    pthread_cond_t cond;
    pthread_spinlock_t spin;
    pthread_key_t key;
    pthread_t thread;
    sem_t sem;
    volatile uintptr_t sink = 0U;

    (void)pthread_mutexattr_init(&attributes);
    (void)pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE);
    (void)pthread_mutex_init(&recursive, &attributes);
    (void)pthread_mutexattr_destroy(&attributes);
    (void)pthread_rwlock_init(&rwlock, NULL);
    (void)pthread_cond_init(&cond, NULL);
    (void)pthread_spin_init(&spin, PTHREAD_PROCESS_PRIVATE);
    (void)pthread_key_create(&key, NULL);
    (void)pthread_setspecific(key, &mutex);
    (void)sem_init(&sem, 0, 1U);

    PTE_MEASURE("pthread_self", 20000, sink += (uintptr_t)pthread_self());
    PTE_MEASURE("pthread_getspecific", 20000,
                sink += (uintptr_t)pthread_getspecific(key));
    PTE_MEASURE("pthread_setspecific", 10000,
                (void)pthread_setspecific(key, &mutex));
    PTE_MEASURE("pthread_once, done", 20000,
                (void)pthread_once(&once, pte_once_routine));
    PTE_MEASURE("mutex lock+unlock", 10000, {
        (void)pthread_mutex_lock(&mutex);
        (void)pthread_mutex_unlock(&mutex);
    });
    PTE_MEASURE("mutex trylock+unlock", 10000, {
        (void)pthread_mutex_trylock(&mutex);
        (void)pthread_mutex_unlock(&mutex);
    });
    PTE_MEASURE("recursive mutex, nested", 10000, {
        (void)pthread_mutex_lock(&recursive);
        (void)pthread_mutex_lock(&recursive);
        (void)pthread_mutex_unlock(&recursive);
        (void)pthread_mutex_unlock(&recursive);
    });
    PTE_MEASURE("mutex init+use+destroy", 2000, {
        pthread_mutex_t fresh;

        (void)pthread_mutex_init(&fresh, NULL);
        (void)pthread_mutex_lock(&fresh);
        (void)pthread_mutex_unlock(&fresh);
        (void)pthread_mutex_destroy(&fresh);
    });
    PTE_MEASURE("rwlock read", 3000, {
        (void)pthread_rwlock_rdlock(&rwlock);
        (void)pthread_rwlock_unlock(&rwlock);
    });
    PTE_MEASURE("rwlock write", 3000, {
        (void)pthread_rwlock_wrlock(&rwlock);
        (void)pthread_rwlock_unlock(&rwlock);
    });
    PTE_MEASURE("spin lock+unlock", 10000, {
        (void)pthread_spin_lock(&spin);
        (void)pthread_spin_unlock(&spin);
    });
    PTE_MEASURE("sem wait+post", 2000, {
        (void)sem_wait(&sem);
        (void)sem_post(&sem);
    });
    PTE_MEASURE("sem trywait+post", 2000, {
        (void)sem_trywait(&sem);
        (void)sem_post(&sem);
    });
    PTE_MEASURE("cond signal, no waiter", 3000,
                (void)pthread_cond_signal(&cond));
    PTE_MEASURE("cond init+destroy", 1000, {
        pthread_cond_t fresh;

        (void)pthread_cond_init(&fresh, NULL);
        (void)pthread_cond_destroy(&fresh);
    });
    PTE_MEASURE("sem init+destroy", 1000, {
        sem_t fresh;

        (void)sem_init(&fresh, 0, 0U);
        (void)sem_destroy(&fresh);
    });
    PTE_MEASURE("sched_yield", 100, (void)sched_yield());
    PTE_MEASURE("thread create+join", 200, {
        (void)pthread_create(&thread, NULL, pte_nothing, NULL);
        (void)pthread_join(thread, NULL);
    });

    (void)sem_destroy(&sem);
    (void)pthread_key_delete(key);
    (void)pthread_spin_destroy(&spin);
    (void)pthread_cond_destroy(&cond);
    (void)pthread_rwlock_destroy(&rwlock);
    (void)pthread_mutex_destroy(&recursive);
    (void)pthread_mutex_destroy(&mutex);
}

/* Contended work: every thread repeats "lock, work, unlock, other work". */
struct pte_load {
    int threads;
    int steps;
    unsigned int inside;
    unsigned int outside;
    int same_core;
    void (*enter)(int step);
    void (*leave)(void);
};

static struct pte_load pte_load;
static pthread_mutex_t pte_mutex;
static pthread_rwlock_t pte_rwlock;
static pthread_spinlock_t pte_spin;
static sem_t pte_sem;
static volatile int pte_start;
static volatile unsigned int pte_counter;

static void pte_work(unsigned int rounds)
{
    while (rounds-- != 0U)
        __asm__ volatile("nop");
}

static void *pte_loaded(void *argument)
{
    int step;

    pte_pin(pte_load.same_core ? 1 : (int)(intptr_t)argument % 3);
    while (__atomic_load_n(&pte_start, __ATOMIC_ACQUIRE) == 0)
        (void)sceKernelDelayThread(100U);
    for (step = 0; step < pte_load.steps; ++step) {
        pte_load.enter(step);
        ++pte_counter;
        pte_work(pte_load.inside);
        pte_load.leave();
        pte_work(pte_load.outside);
    }
    return NULL;
}

static uint64_t pte_sample_load(void)
{
    pthread_t threads[3];
    uint64_t started;
    int index;

    pte_start = 0;
    for (index = 0; index < pte_load.threads; ++index)
        (void)pthread_create(&threads[index], NULL, pte_loaded,
                             (void *)(intptr_t)index);
    (void)sceKernelDelayThread(2000U);
    started = pte_now();
    __atomic_store_n(&pte_start, 1, __ATOMIC_RELEASE);
    for (index = 0; index < pte_load.threads; ++index)
        (void)pthread_join(threads[index], NULL);
    return pte_now() - started;
}

static void pte_enter_mutex(int step)
{
    (void)step;
    (void)pthread_mutex_lock(&pte_mutex);
}
static void pte_leave_mutex(void)
{
    (void)pthread_mutex_unlock(&pte_mutex);
}
static void pte_enter_spin(int step)
{
    (void)step;
    (void)pthread_spin_lock(&pte_spin);
}
static void pte_leave_spin(void)
{
    (void)pthread_spin_unlock(&pte_spin);
}
static void pte_enter_sem(int step)
{
    (void)step;
    (void)sem_wait(&pte_sem);
}
static void pte_leave_sem(void)
{
    (void)sem_post(&pte_sem);
}
static void pte_enter_rwlock(int step)
{
    if (step % 10 == 0)
        (void)pthread_rwlock_wrlock(&pte_rwlock);
    else
        (void)pthread_rwlock_rdlock(&pte_rwlock);
}
static void pte_enter_writer(int step)
{
    (void)step;
    (void)pthread_rwlock_wrlock(&pte_rwlock);
}
static void pte_leave_rwlock(void)
{
    (void)pthread_rwlock_unlock(&pte_rwlock);
}

static void pte_measure_load(const char *label, void (*enter)(int),
                             void (*leave)(void), int threads, int steps,
                             unsigned int inside, unsigned int outside,
                             int same_core)
{
    pte_load.threads = threads;
    pte_load.steps = steps;
    pte_load.inside = inside;
    pte_load.outside = outside;
    pte_load.same_core = same_core;
    pte_load.enter = enter;
    pte_load.leave = leave;
    pte_report(label, pte_sample_load, (unsigned int)(threads * steps));
}

/* Two threads that hand a turn back and forth. */
static pthread_cond_t pte_cond;
static sem_t pte_turns[2];
static int pte_turn;
static int pte_partner_core;
enum { PTE_TURNS = 1000 };

static void pte_cond_side(int side)
{
    int step;

    for (step = 0; step < PTE_TURNS; ++step) {
        (void)pthread_mutex_lock(&pte_mutex);
        while (pte_turn != side)
            (void)pthread_cond_wait(&pte_cond, &pte_mutex);
        pte_turn = 1 - side;
        (void)pthread_cond_signal(&pte_cond);
        (void)pthread_mutex_unlock(&pte_mutex);
    }
}

static void pte_sem_side(int side)
{
    int step;

    for (step = 0; step < PTE_TURNS; ++step) {
        (void)sem_wait(&pte_turns[side]);
        (void)sem_post(&pte_turns[1 - side]);
    }
}

static void *pte_cond_partner(void *argument)
{
    pte_pin(pte_partner_core);
    pte_cond_side(1);
    return argument;
}

static void *pte_sem_partner(void *argument)
{
    pte_pin(pte_partner_core);
    pte_sem_side(1);
    return argument;
}

static uint64_t pte_sample_cond(void)
{
    pthread_t thread;
    uint64_t started;

    pte_turn = 0;
    (void)pthread_create(&thread, NULL, pte_cond_partner, NULL);
    started = pte_now();
    pte_cond_side(0);
    (void)pthread_join(thread, NULL);
    return pte_now() - started;
}

static uint64_t pte_sample_sem(void)
{
    pthread_t thread;
    uint64_t started;

    (void)sem_init(&pte_turns[0], 0, 1U);
    (void)sem_init(&pte_turns[1], 0, 0U);
    (void)pthread_create(&thread, NULL, pte_sem_partner, NULL);
    started = pte_now();
    pte_sem_side(0);
    (void)pthread_join(thread, NULL);
    started = pte_now() - started;
    (void)sem_destroy(&pte_turns[1]);
    (void)sem_destroy(&pte_turns[0]);
    return started;
}

/* A bounded queue, the most common use of a mutex with two conditions. */
enum { PTE_ITEMS = 3000, PTE_QUEUE = 8 };
static pthread_cond_t pte_not_full;
static int pte_queued;

static void *pte_consumer(void *argument)
{
    int item;

    pte_pin(1);
    for (item = 0; item < PTE_ITEMS; ++item) {
        (void)pthread_mutex_lock(&pte_mutex);
        while (pte_queued == 0)
            (void)pthread_cond_wait(&pte_cond, &pte_mutex);
        --pte_queued;
        (void)pthread_cond_signal(&pte_not_full);
        (void)pthread_mutex_unlock(&pte_mutex);
        pte_work(500U);
    }
    return argument;
}

static uint64_t pte_sample_queue(void)
{
    pthread_t thread;
    uint64_t started;
    int item;

    pte_queued = 0;
    (void)pthread_create(&thread, NULL, pte_consumer, NULL);
    started = pte_now();
    for (item = 0; item < PTE_ITEMS; ++item) {
        pte_work(500U);
        (void)pthread_mutex_lock(&pte_mutex);
        while (pte_queued == PTE_QUEUE)
            (void)pthread_cond_wait(&pte_not_full, &pte_mutex);
        ++pte_queued;
        (void)pthread_cond_signal(&pte_cond);
        (void)pthread_mutex_unlock(&pte_mutex);
    }
    (void)pthread_join(thread, NULL);
    return pte_now() - started;
}

/* A frame that three threads finish together. */
static pthread_barrier_t pte_barrier;
enum { PTE_FRAMES = 1000 };

static void *pte_frame_worker(void *argument)
{
    int frame;

    pte_pin((int)(intptr_t)argument);
    for (frame = 0; frame < PTE_FRAMES; ++frame)
        (void)pthread_barrier_wait(&pte_barrier);
    return NULL;
}

static uint64_t pte_sample_barrier(void)
{
    pthread_t threads[2];
    uint64_t started;

    (void)pthread_barrier_init(&pte_barrier, NULL, 3U);
    (void)pthread_create(&threads[0], NULL, pte_frame_worker, (void *)1);
    (void)pthread_create(&threads[1], NULL, pte_frame_worker, (void *)2);
    started = pte_now();
    (void)pte_frame_worker((void *)0);
    (void)pthread_join(threads[0], NULL);
    (void)pthread_join(threads[1], NULL);
    started = pte_now() - started;
    (void)pthread_barrier_destroy(&pte_barrier);
    return started;
}

static void pte_measure_threads(void)
{
    (void)pthread_mutex_init(&pte_mutex, NULL);
    (void)pthread_rwlock_init(&pte_rwlock, NULL);
    (void)pthread_spin_init(&pte_spin, PTHREAD_PROCESS_PRIVATE);
    (void)pthread_cond_init(&pte_cond, NULL);
    (void)pthread_cond_init(&pte_not_full, NULL);
    (void)sem_init(&pte_sem, 0, 1U);

    pte_measure_load("mutex, 2 cores, short", pte_enter_mutex,
                     pte_leave_mutex, 2, 5000, 20U, 200U, 0);
    pte_measure_load("mutex, 3 cores, short", pte_enter_mutex,
                     pte_leave_mutex, 3, 5000, 20U, 200U, 0);
    pte_measure_load("mutex, 3 cores, 10 us held", pte_enter_mutex,
                     pte_leave_mutex, 3, 1000, 1500U, 1500U, 0);
    pte_measure_load("mutex, 3 cores, 100 us held", pte_enter_mutex,
                     pte_leave_mutex, 3, 150, 15000U, 1500U, 0);
    pte_measure_load("mutex, 3 threads on 1 core", pte_enter_mutex,
                     pte_leave_mutex, 3, 3000, 200U, 200U, 1);
    pte_measure_load("spinlock, 3 cores, short", pte_enter_spin,
                     pte_leave_spin, 3, 5000, 20U, 200U, 0);
    pte_measure_load("rwlock, 3 cores, 90% reads", pte_enter_rwlock,
                     pte_leave_rwlock, 3, 1000, 200U, 200U, 0);
    pte_measure_load("rwlock, 3 cores, writes", pte_enter_writer,
                     pte_leave_rwlock, 3, 3000, 20U, 200U, 0);
    pte_measure_load("semaphore, 3 cores, short", pte_enter_sem,
                     pte_leave_sem, 3, 1000, 20U, 200U, 0);

    pte_partner_core = 1;
    pte_report("cond round trip, 2 cores", pte_sample_cond, PTE_TURNS);
    pte_report("sem round trip, 2 cores", pte_sample_sem, PTE_TURNS);
    pte_partner_core = 0;
    pte_report("cond round trip, 1 core", pte_sample_cond, PTE_TURNS);
    pte_report("sem round trip, 1 core", pte_sample_sem, PTE_TURNS);
    pte_report("queue item, 2 cores", pte_sample_queue, PTE_ITEMS);
    pte_report("barrier, 3 cores", pte_sample_barrier, PTE_FRAMES);

    (void)sem_destroy(&pte_sem);
    (void)pthread_cond_destroy(&pte_not_full);
    (void)pthread_cond_destroy(&pte_cond);
    (void)pthread_spin_destroy(&pte_spin);
    (void)pthread_rwlock_destroy(&pte_rwlock);
    (void)pthread_mutex_destroy(&pte_mutex);
}

int main(void)
{
    (void)sceIoMkdir(PTE_DIRECTORY, 0777);
    pte_show_screen();
    pte_prepare();
    if (pte_begin("clock"))
        pte_end("clock", (unsigned int)scePowerGetArmClockFrequency());
    pte_pin(0);
#ifdef PTE_BENCHMARK_KERNEL
    pte_measure_kernel();
#endif
    pte_measure_uncontended();
    pte_measure_threads();
    pte_emit("done|0\n");
#ifdef PTE_BENCHMARK_NEXT
    (void)sceAppMgrLoadExec(PTE_BENCHMARK_NEXT, NULL, NULL);
#endif
    (void)sceKernelExitProcess(0);
    return 0;
}
