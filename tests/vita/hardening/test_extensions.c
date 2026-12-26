/* What only the real kernel and the real CPU can show about the extensions. */
#include "hardening.h"

#include <errno.h>
#include <fcntl.h>
#include <fenv.h>
#include <malloc.h>
#include <math.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <psp2/kernel/cpu.h>
#include <psp2/kernel/threadmgr.h>

enum { PTE_STACK_BYTES = 128 * 1024 };

struct pte_stack_probe {
    int leave;
    int cleaned;
    int result;
    uintptr_t local;
    void *address;
    size_t size;
    uintptr_t limits[2];
    char text[32];
};

static void pte_stack_cleanup(void *value)
{
    ((struct pte_stack_probe *)value)->cleaned = 1;
}

static __attribute__((noinline)) int pte_use_stack(int depth)
{
    volatile char block[1024];

    memset((void *)block, depth, sizeof(block));
    return depth == 0 ? 0 : pte_use_stack(depth - 1) + block[10];
}

static void *pte_stack_worker(void *value)
{
    struct pte_stack_probe *probe = value;
    pthread_attr_t attr;
    volatile double number = 2.0;
    char local = 0;

    probe->local = (uintptr_t)&local;
    probe->result = pthread_getattr_np(pthread_self(), &attr);
    if (probe->result == 0) {
        (void)pthread_attr_getstack(&attr, &probe->address, &probe->size);
        (void)pthread_attr_destroy(&attr);
    }
    memcpy(probe->limits, sceKernelGetTLSAddr(2), sizeof(probe->limits));
    /* Calls into the kernel and into newlib, floating-point registers, and
     * most of the stack. */
    pte_sleep_us(2000U);
    (void)pte_use_stack(80);
    (void)snprintf(probe->text, sizeof(probe->text), "%.3f", sqrt(number));
    pthread_cleanup_push(pte_stack_cleanup, probe);
    if (probe->leave == 1)
        pthread_exit(probe);
    if (probe->leave == 2) {
        (void)pthread_cancel(pthread_self());
        pthread_testcancel();
    }
    pthread_cleanup_pop(0);
    return probe;
}

static int pte_check_stack_probe(const struct pte_stack_probe *probe)
{
    PTE_CHECK_EQ(probe->result, 0);
    PTE_CHECK_TRUE(probe->local >= (uintptr_t)probe->address);
    PTE_CHECK_TRUE(probe->local < (uintptr_t)probe->address + probe->size);
    PTE_CHECK_EQ(strcmp(probe->text, "1.414"), 0);
    return 0;
}

static int pte_test_provided_stack(void)
{
    char *memory = memalign(4096U, PTE_STACK_BYTES + 4096U);
    pthread_attr_t attr;
    int objects;
    int leave;

    /* What the first call sets up stays. */
    (void)pthread_self();
    objects = pte_kernel_objects();
    PTE_CHECK_TRUE(memory != NULL);
    memset(memory, 0x5a, PTE_STACK_BYTES + 4096U);
    PTE_CHECK_EQ(pthread_attr_init(&attr), 0);
    /* The first page shows whether anything ran past the end. */
    PTE_CHECK_EQ(pthread_attr_setstack(&attr, memory + 4096, PTE_STACK_BYTES),
                 0);
    for (leave = 0; leave < 3; ++leave) {
        struct pte_stack_probe probe;
        pthread_t thread;
        void *result;
        int index;

        memset(&probe, 0, sizeof(probe));
        probe.leave = leave;
        PTE_CHECK_EQ(pthread_create(&thread, &attr, pte_stack_worker, &probe),
                     0);
        PTE_CHECK_EQ(pthread_join(thread, &result), 0);
        PTE_CHECK_TRUE(result ==
                       (leave == 2 ? PTHREAD_CANCELED : (void *)&probe));
        PTE_CHECK_EQ(probe.cleaned, leave != 0);
        if (pte_check_stack_probe(&probe) != 0)
            return 1;
        PTE_CHECK_TRUE(probe.address == memory + 4096);
        PTE_CHECK_EQ(probe.size, PTE_STACK_BYTES);
        PTE_CHECK_EQ(probe.limits[0],
                     (uintptr_t)memory + 4096U + PTE_STACK_BYTES);
        PTE_CHECK_EQ(probe.limits[1], (uintptr_t)memory + 4096U);
        for (index = 0; index < 4096; ++index)
            PTE_CHECK_EQ(memory[index], 0x5a);
    }
    PTE_CHECK_EQ(pthread_attr_destroy(&attr), 0);
    free(memory);
    PTE_CHECK_EQ(pte_kernel_objects(), objects);
    return 0;
}

enum { PTE_STACK_THREADS = 6, PTE_STACK_ROUNDS = 150 };

static pthread_mutex_t pte_stack_mutex = PTHREAD_MUTEX_INITIALIZER;

static void *pte_stack_churn_worker(void *value)
{
    int leave = (int)(intptr_t)value % 3;
    int turn;

    /* Waiting, being preempted, and calls into the kernel and newlib. */
    for (turn = 0; turn < 20; ++turn) {
        PTE_WORKER_CHECK(pthread_mutex_lock(&pte_stack_mutex) == 0);
        (void)pte_use_stack(4);
        PTE_WORKER_CHECK(pthread_mutex_unlock(&pte_stack_mutex) == 0);
        free(malloc(64U));
    }
    if (leave == 1)
        pthread_exit(value);
    if (leave == 2) {
        (void)pthread_cancel(pthread_self());
        pthread_testcancel();
    }
    return value;
}

/* Threads that move to their stack and back while others compete. */
static int pte_test_provided_stack_churn(void)
{
    enum { SIZE = 32 * 1024 };
    char *memory = memalign(4096U, (size_t)PTE_STACK_THREADS * SIZE);
    pthread_t threads[PTE_STACK_THREADS];
    pthread_attr_t attr;
    int objects;
    int round;

    (void)pthread_self();
    objects = pte_kernel_objects();
    PTE_CHECK_TRUE(memory != NULL);
    PTE_CHECK_EQ(pthread_attr_init(&attr), 0);
    for (round = 0; round < PTE_STACK_ROUNDS; ++round) {
        int index;

        for (index = 0; index < PTE_STACK_THREADS; ++index) {
            PTE_CHECK_EQ(pthread_attr_setstack(
                             &attr, memory + (size_t)index * SIZE, SIZE), 0);
            PTE_CHECK_EQ(pthread_create(&threads[index], &attr,
                                        pte_stack_churn_worker,
                                        (void *)(intptr_t)(round + index)), 0);
        }
        for (index = 0; index < PTE_STACK_THREADS; ++index) {
            void *expected = (round + index) % 3 == 2
                                 ? PTHREAD_CANCELED
                                 : (void *)(intptr_t)(round + index);
            void *result;

            PTE_CHECK_EQ(pthread_join(threads[index], &result), 0);
            PTE_CHECK_TRUE(result == expected);
        }
    }
    PTE_CHECK_EQ(pthread_attr_destroy(&attr), 0);
    free(memory);
    PTE_CHECK_EQ(pte_kernel_objects(), objects);
    return 0;
}

static int pte_test_kernel_stack(void)
{
    struct pte_stack_probe probe;
    pthread_attr_t attr;
    pthread_t thread;
    size_t guard = 0U;

    memset(&probe, 0, sizeof(probe));
    PTE_CHECK_EQ(pthread_attr_init(&attr), 0);
    PTE_CHECK_EQ(pthread_attr_setstacksize(&attr, PTE_STACK_BYTES), 0);
    PTE_CHECK_EQ(pthread_attr_setguardsize(&attr, 4096U), 0);
    PTE_CHECK_EQ(pthread_create(&thread, &attr, pte_stack_worker, &probe), 0);
    PTE_CHECK_EQ(pthread_join(thread, NULL), 0);
    PTE_CHECK_EQ(pthread_attr_destroy(&attr), 0);
    if (pte_check_stack_probe(&probe) != 0)
        return 1;
    PTE_CHECK_EQ(probe.size, PTE_STACK_BYTES);
    /* The kernel and the TLS words agree with what the attributes say. */
    PTE_CHECK_EQ(probe.limits[0], (uintptr_t)probe.address + probe.size);
    PTE_CHECK_EQ(probe.limits[1], (uintptr_t)probe.address);

    /* The thread that runs the tests, which the library did not create. */
    PTE_CHECK_EQ(pthread_getattr_np(pthread_self(), &attr), 0);
    PTE_CHECK_EQ(pthread_attr_getstack(&attr, &probe.address, &probe.size), 0);
    PTE_CHECK_EQ(pthread_attr_getguardsize(&attr, &guard), 0);
    PTE_CHECK_EQ(pthread_attr_destroy(&attr), 0);
    PTE_CHECK_EQ(guard, 4096);
    PTE_CHECK_TRUE((uintptr_t)&probe >= (uintptr_t)probe.address);
    PTE_CHECK_TRUE((uintptr_t)&probe <
                   (uintptr_t)probe.address + probe.size);
    return 0;
}

static void *pte_name_worker(void *value)
{
    SceKernelThreadInfo info;

    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) < 0)
        return NULL;
    memcpy(value, info.name, sizeof(info.name));
    return value;
}

static int pte_test_kernel_name(void)
{
    char expected[32];
    char name[32] = "";
    pthread_t thread;
    void *result;

    PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_name_worker, name), 0);
    PTE_CHECK_EQ(pthread_join(thread, &result), 0);
    PTE_CHECK_TRUE(result == name);
    (void)snprintf(expected, sizeof(expected), "pthread_0x%08x",
                   (unsigned int)((uintptr_t)pte_name_worker & ~(uintptr_t)1));
    PTE_CHECK_EQ(strcmp(name, expected), 0);
    return 0;
}

static void *pte_rounding_worker(void *value)
{
    *(int *)value = fegetround();
    return NULL;
}

static int pte_test_fpu_inheritance(void)
{
    int before = fegetround();
    int inherited = -1;
    pthread_t thread;

    PTE_CHECK_EQ(fesetround(FE_TOWARDZERO), 0);
    PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_rounding_worker,
                                &inherited),
                 0);
    PTE_CHECK_EQ(fesetround(before), 0);
    PTE_CHECK_EQ(pthread_join(thread, NULL), 0);
    PTE_CHECK_EQ(inherited, FE_TOWARDZERO);
    return 0;
}

static void *pte_sleep_worker(void *value)
{
    if (*(const int *)value == 0)
        (void)sleep(30U);
    else
        (void)usleep(30000000U);
    return NULL;
}

static int pte_test_sleep_cancellation(void)
{
    uint64_t begin = pte_now_us();
    int kind;

    (void)usleep(20000U);
    PTE_CHECK_RANGE(pte_now_us() - begin, 20000, 40000);
    for (kind = 0; kind < 2; ++kind) {
        pthread_t thread;
        void *result;

        PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_sleep_worker, &kind),
                     0);
        pte_sleep_us(20000U);
        begin = pte_now_us();
        PTE_CHECK_EQ(pthread_cancel(thread), 0);
        PTE_CHECK_EQ(pthread_join(thread, &result), 0);
        PTE_CHECK_TRUE(result == PTHREAD_CANCELED);
        PTE_CHECK_RANGE(pte_now_us() - begin, 0, 100000);
    }
    return 0;
}

struct pte_core_probe {
    int result;
    int used[4];
};

static void *pte_core_worker(void *value)
{
    struct pte_core_probe *probe = value;
    cpu_set_t set;
    int core;

    /* The kernel decides about core 3; both answers are fine. */
    CPU_ZERO(&set);
    CPU_SET(3, &set);
    probe->result = pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    if (probe->result != 0)
        return NULL;
    pte_sleep_us(2000U);
    core = sceKernelGetCpuId();
    if (core >= 0 && core < 4)
        probe->used[core] = 1;
    CPU_ZERO(&set);
    probe->result = pthread_getaffinity_np(pthread_self(), sizeof(set), &set);
    if (probe->result == 0 && set != 8)
        probe->result = -1;
    return NULL;
}

static int pte_test_core_3(void)
{
    struct pte_core_probe probe;
    pthread_attr_t attr;
    pthread_t thread;
    cpu_set_t set;

    memset(&probe, 0, sizeof(probe));
    PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_core_worker, &probe), 0);
    PTE_CHECK_EQ(pthread_join(thread, NULL), 0);
    pte_log("  core 3: %s\n", probe.result == 0 ? "available" : "refused");
    PTE_CHECK_TRUE(probe.result == 0 || probe.result == EINVAL);
    PTE_CHECK_EQ(probe.used[3], probe.result == 0);

    /* Creating a thread there has the same answer, without leaks. */
    CPU_ZERO(&set);
    CPU_SET(3, &set);
    PTE_CHECK_EQ(pthread_attr_init(&attr), 0);
    PTE_CHECK_EQ(pthread_attr_setaffinity_np(&attr, sizeof(set), &set), 0);
    PTE_CHECK_EQ(pthread_create(&thread, &attr, pte_core_worker, &probe),
                 probe.result);
    if (probe.result == 0)
        PTE_CHECK_EQ(pthread_join(thread, NULL), 0);
    PTE_CHECK_EQ(pthread_attr_destroy(&attr), 0);
    PTE_CHECK_EQ(pthread_num_processors_np(), 3);
    return 0;
}

struct pte_ping_pong {
    pthread_mutex_t ping;
    pthread_mutex_t pong;
    int count;
};

enum { PTE_PING_PONGS = 2000 };

static void *pte_pong_worker(void *value)
{
    struct pte_ping_pong *game = value;
    int turn;

    for (turn = 0; turn < PTE_PING_PONGS; ++turn) {
        PTE_WORKER_CHECK(pthread_mutex_lock(&game->ping) == 0);
        ++game->count;
        PTE_WORKER_CHECK(pthread_mutex_unlock(&game->pong) == 0);
    }
    return NULL;
}

/* Normal mutexes as signals: each is unlocked by the thread that did not lock
 * it, and locked again while still held.  VitaSDK's library allows that. */
static int pte_test_mutex_as_signal(void)
{
    struct pte_ping_pong game = {PTHREAD_MUTEX_INITIALIZER,
                                 PTHREAD_MUTEX_INITIALIZER, 0};
    pthread_t thread;
    void *result;
    int turn;

    PTE_CHECK_EQ(pthread_mutex_lock(&game.ping), 0);
    PTE_CHECK_EQ(pthread_mutex_lock(&game.pong), 0);
    PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_pong_worker, &game), 0);
    for (turn = 0; turn < PTE_PING_PONGS; ++turn) {
        PTE_CHECK_EQ(pthread_mutex_unlock(&game.ping), 0);
        PTE_CHECK_EQ(pthread_mutex_lock(&game.pong), 0);
        PTE_CHECK_EQ(game.count, turn + 1);
    }
    PTE_CHECK_EQ(pthread_join(thread, &result), 0);
    PTE_CHECK_TRUE(result == NULL);
    return 0;
}

static int pte_test_named_semaphore(void)
{
    int objects;
    sem_t *sem;

    (void)pthread_self();
    objects = pte_kernel_objects();
    sem = sem_open("/pte-hardening", O_CREAT | O_EXCL, 0600, 1);
    PTE_CHECK_TRUE(sem != SEM_FAILED);
    PTE_CHECK_TRUE(sem_open("/pte-hardening", 0) == sem);
    PTE_CHECK_EQ(sem_wait(sem), 0);
    PTE_CHECK_EQ(sem_trywait(sem), -1);
    PTE_CHECK_EQ(errno, EAGAIN);
    PTE_CHECK_EQ(sem_unlink("/pte-hardening"), 0);
    PTE_CHECK_EQ(sem_close(sem), 0);
    PTE_CHECK_EQ(sem_close(sem), 0);
    PTE_CHECK_TRUE(sem_open("/pte-hardening", 0) == SEM_FAILED);
    PTE_CHECK_EQ(errno, ENOENT);
    PTE_CHECK_EQ(pte_kernel_objects(), objects);
    return 0;
}

const struct pte_case pte_extension_cases[] = {
    {"ext_provided_stack", pte_test_provided_stack, 20U},
    {"ext_provided_stack_churn", pte_test_provided_stack_churn, 60U},
    {"ext_kernel_stack", pte_test_kernel_stack, 20U},
    {"ext_kernel_name", pte_test_kernel_name, 20U},
    {"ext_fpu_inheritance", pte_test_fpu_inheritance, 20U},
    {"ext_sleep_cancellation", pte_test_sleep_cancellation, 20U},
    {"ext_core_3", pte_test_core_3, 20U},
    {"ext_mutex_as_signal", pte_test_mutex_as_signal, 30U},
    {"ext_named_semaphore", pte_test_named_semaphore, 20U},
    {NULL, NULL, 0U},
};
