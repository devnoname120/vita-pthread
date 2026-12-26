/* pthread calls from the process entry thread and raw SCE threads. */
#include "hardening.h"

#include <errno.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

enum { PTE_FOREIGN_CHURN = 5000 };

static SceUID pte_raw_start(SceKernelThreadEntry entry, void *argument)
{
    SceUID thread = sceKernelCreateThread("pte-foreign", entry, 0x10000100,
                                          0x10000U, 0U, 0, NULL);

    if (thread < 0)
        return thread;
    if (sceKernelStartThread(thread, sizeof(argument), &argument) < 0) {
        (void)sceKernelDeleteThread(thread);
        return -1;
    }
    return thread;
}

static int pte_raw_join(SceUID thread, int *status)
{
    int result = sceKernelWaitThreadEnd(thread, status, NULL);

    return result < 0 ? result : sceKernelDeleteThread(thread);
}

static atomic_int pte_destroyed;

static void pte_count_destroyed(void *value)
{
    atomic_fetch_add_explicit(&pte_destroyed, (int)(intptr_t)value,
                              memory_order_relaxed);
}

/* The full owner-tracking surface, from whichever thread calls it. */
static int pte_exercise_identity(pthread_key_t key)
{
    pthread_mutex_t recursive = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
    pthread_mutex_t checked = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER;
    pthread_mutex_t normal = PTHREAD_MUTEX_INITIALIZER;
    pthread_t self = pthread_self();

    PTE_CHECK_TRUE(self != 0);
    PTE_CHECK_TRUE(pthread_equal(self, pthread_self()));
    PTE_CHECK_EQ(pthread_kill(self, 0), 0);
    PTE_CHECK_TRUE(pthread_getspecific(key) == NULL);
    PTE_CHECK_EQ(pthread_setspecific(key, (void *)1), 0);
    PTE_CHECK_TRUE(pthread_getspecific(key) == (void *)1);

    PTE_CHECK_EQ(pthread_mutex_lock(&recursive), 0);
    PTE_CHECK_EQ(pthread_mutex_lock(&recursive), 0);
    PTE_CHECK_EQ(pthread_mutex_trylock(&recursive), 0);
    PTE_CHECK_EQ(pthread_mutex_unlock(&recursive), 0);
    PTE_CHECK_EQ(pthread_mutex_unlock(&recursive), 0);
    PTE_CHECK_EQ(pthread_mutex_unlock(&recursive), 0);
    PTE_CHECK_EQ(pthread_mutex_unlock(&recursive), EPERM);
    PTE_CHECK_EQ(pthread_mutex_destroy(&recursive), 0);

    PTE_CHECK_EQ(pthread_mutex_unlock(&checked), EPERM);
    PTE_CHECK_EQ(pthread_mutex_lock(&checked), 0);
    PTE_CHECK_EQ(pthread_mutex_lock(&checked), EDEADLK);
    PTE_CHECK_EQ(pthread_mutex_unlock(&checked), 0);
    PTE_CHECK_EQ(pthread_mutex_destroy(&checked), 0);

    PTE_CHECK_EQ(pthread_mutex_lock(&normal), 0);
    PTE_CHECK_EQ(pthread_mutex_trylock(&normal), EBUSY);
    PTE_CHECK_EQ(pthread_mutex_unlock(&normal), 0);
    PTE_CHECK_EQ(pthread_mutex_destroy(&normal), 0);

    PTE_CHECK_EQ(pthread_join(self, NULL), EDEADLK);
    PTE_CHECK_EQ(pthread_setspecific(key, NULL), 0);
    return 0;
}

static int pte_test_main(void)
{
    pthread_key_t key;

    PTE_CHECK_EQ(pthread_key_create(&key, pte_count_destroyed), 0);
    PTE_CHECK_EQ(pte_exercise_identity(key), 0);
    PTE_CHECK_EQ(pthread_key_delete(key), 0);
    return 0;
}

struct pte_foreign {
    pthread_key_t key;
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    sem_t sem;
    pthread_t token;
    int turn;
    int failures;
    atomic_int cleaned;
};

static void pte_foreign_cleanup(void *argument)
{
    struct pte_foreign *context = argument;

    atomic_store(&context->cleaned, 1);
}

static int pte_foreign_entry(SceSize size, void *argument)
{
    struct pte_foreign *context = *(struct pte_foreign **)argument;

    (void)size;
    context->token = pthread_self();
    context->failures += pte_exercise_identity(context->key);
    /* Blocking primitives park the foreign thread like any other. */
    if (pthread_mutex_lock(&context->mutex) != 0)
        ++context->failures;
    context->turn = 1;
    if (pthread_cond_signal(&context->cond) != 0)
        ++context->failures;
    while (context->turn != 2)
        if (pthread_cond_wait(&context->cond, &context->mutex) != 0) {
            ++context->failures;
            break;
        }
    if (pthread_mutex_unlock(&context->mutex) != 0)
        ++context->failures;
    if (sem_wait(&context->sem) != 0)
        ++context->failures;
    if (pthread_setspecific(context->key, (void *)1) != 0)
        ++context->failures;
    pthread_cleanup_push(pte_foreign_cleanup, context);
    pthread_exit(NULL);
    pthread_cleanup_pop(0);
    return -1;
}

static int pte_test_raw(void)
{
    struct pte_foreign context;
    SceUID thread;
    int baseline;

    (void)pthread_self();
    baseline = pte_kernel_objects();
    memset(&context, 0, sizeof(context));
    atomic_store(&pte_destroyed, 0);
    PTE_CHECK_EQ(pthread_key_create(&context.key, pte_count_destroyed), 0);
    PTE_CHECK_EQ(pthread_mutex_init(&context.mutex, NULL), 0);
    PTE_CHECK_EQ(pthread_cond_init(&context.cond, NULL), 0);
    PTE_CHECK_EQ(sem_init(&context.sem, 0, 0U), 0);
    thread = pte_raw_start(pte_foreign_entry, &context);
    PTE_CHECK_TRUE(thread >= 0);
    PTE_CHECK_EQ(pthread_mutex_lock(&context.mutex), 0);
    while (context.turn != 1)
        PTE_CHECK_EQ(pthread_cond_wait(&context.cond, &context.mutex), 0);
    PTE_CHECK_TRUE(!pthread_equal(context.token, pthread_self()));
    PTE_CHECK_EQ(pthread_join(context.token, NULL), EINVAL);
    PTE_CHECK_EQ(pthread_detach(context.token), EINVAL);
    context.turn = 2;
    PTE_CHECK_EQ(pthread_cond_signal(&context.cond), 0);
    PTE_CHECK_EQ(pthread_mutex_unlock(&context.mutex), 0);
    PTE_CHECK_EQ(sem_post(&context.sem), 0);
    PTE_CHECK_TRUE(pte_raw_join(thread, NULL) >= 0);
    PTE_CHECK_EQ(context.failures, 0);
    PTE_CHECK_EQ(atomic_load(&context.cleaned), 1);
    PTE_CHECK_EQ(atomic_load(&pte_destroyed), 1);
    PTE_CHECK_EQ(pthread_kill(context.token, 0), ESRCH);
    PTE_CHECK_EQ(sem_destroy(&context.sem), 0);
    PTE_CHECK_EQ(pthread_cond_destroy(&context.cond), 0);
    PTE_CHECK_EQ(pthread_mutex_destroy(&context.mutex), 0);
    PTE_CHECK_EQ(pthread_key_delete(context.key), 0);
    PTE_CHECK_EQ(pte_kernel_objects(), baseline);
    return 0;
}

static int pte_churn_entry(SceSize size, void *argument)
{
    struct pte_foreign *context = *(struct pte_foreign **)argument;

    (void)size;
    if (pthread_self() == 0)
        return 1;
    if (pthread_setspecific(context->key, context) != 0)
        return 2;
    if (pthread_mutex_lock(&context->mutex) != 0)
        return 3;
    ++context->turn;
    if (pthread_mutex_unlock(&context->mutex) != 0)
        return 4;
    return 0;
}

/* Audio, network, and engine callbacks run on raw threads that end through
 * SCE, never through pthread_exit.  Their adopted records must be reclaimed. */
static int pte_test_churn(void)
{
    struct pte_foreign context;
    size_t heap;
    int baseline;
    int cycle;

    (void)pthread_self();
    memset(&context, 0, sizeof(context));
    PTE_CHECK_EQ(pthread_key_create(&context.key, NULL), 0);
    PTE_CHECK_EQ(pthread_mutex_init(&context.mutex, NULL), 0);
    baseline = pte_kernel_objects();
    heap = pte_heap_used();
    for (cycle = 0; cycle < PTE_FOREIGN_CHURN; ++cycle) {
        int status = -1;
        SceUID thread = pte_raw_start(pte_churn_entry, &context);

        PTE_CHECK_TRUE(thread >= 0);
        PTE_CHECK_TRUE(pte_raw_join(thread, &status) >= 0);
        if (status != 0)
            pte_log("  foreign thread failed at cycle %d\n", cycle);
        PTE_CHECK_EQ(status, 0);
    }
    PTE_CHECK_EQ(context.turn, PTE_FOREIGN_CHURN);
    pte_log("  %d extra kernel objects, %d extra heap bytes\n",
            pte_kernel_objects() - baseline,
            (int)(pte_heap_used() - heap));
    PTE_CHECK_RANGE(pte_kernel_objects() - baseline, 0, 600);
    PTE_CHECK_EQ(pthread_mutex_destroy(&context.mutex), 0);
    PTE_CHECK_EQ(pthread_key_delete(context.key), 0);
    return 0;
}

const struct pte_case pte_foreign_cases[] = {
    {"foreign_main", pte_test_main, 10U},
    {"foreign_raw", pte_test_raw, 10U},
    {"foreign_churn", pte_test_churn, 120U},
    {NULL, NULL, 0U},
};

/* Last case of the run: the entry thread leaves through pthread_exit while a
 * pthread keeps the process alive and reports. */
static pthread_t pte_main_token;
static atomic_int pte_main_cleaned;

static void pte_main_cleanup(void *argument)
{
    (void)argument;
    atomic_store(&pte_main_cleaned, 1);
}

static void *pte_after_main(void *argument)
{
    int passed;

    (void)argument;
    pte_sleep_us(500000U);
    passed = pthread_kill(pte_main_token, 0) == ESRCH &&
             atomic_load(&pte_main_cleaned) == 1 &&
             atomic_load(&pte_destroyed) == 1 && pthread_self() != 0;
    pte_log("RESULT final_main_exit %s ms=500\n", passed ? "pass" : "fail");
    pte_log("DONE 0\n");
    (void)sceKernelExitProcess(0);
    return NULL;
}

static int pte_test_main_exit(void)
{
    pthread_key_t key;
    pthread_t thread;

    atomic_store(&pte_destroyed, 0);
    pte_main_token = pthread_self();
    PTE_CHECK_EQ(pthread_key_create(&key, pte_count_destroyed), 0);
    PTE_CHECK_EQ(pthread_setspecific(key, (void *)1), 0);
    PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_after_main, NULL), 0);
    pthread_cleanup_push(pte_main_cleanup, NULL);
    pthread_exit(NULL);
    pthread_cleanup_pop(0);
    return 1;
}

const struct pte_case pte_final_cases[] = {
    {"final_main_exit", pte_test_main_exit, 10U},
    {NULL, NULL, 0U},
};
