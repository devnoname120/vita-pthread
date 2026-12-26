/* TSD teardown order and condition-variable rebinding. */
#include "hardening.h"

#include <errno.h>
#include <string.h>

static pthread_key_t pte_first;
static pthread_key_t pte_second;
static pthread_key_t pte_plain_key;
static int pte_seen_second;
static int pte_seen_first;
static int pte_seen_plain;
static int pte_seen_self;

static void pte_first_destructor(void *value)
{
    pte_seen_self += pthread_getspecific(pte_first) != NULL;
    pte_seen_second = (int)(intptr_t)pthread_getspecific(pte_second);
    pte_seen_plain += (int)(intptr_t)pthread_getspecific(pte_plain_key);
    (void)value;
}

static void pte_second_destructor(void *value)
{
    pte_seen_self += pthread_getspecific(pte_second) != NULL;
    pte_seen_first = (int)(intptr_t)pthread_getspecific(pte_first);
    pte_seen_plain += (int)(intptr_t)pthread_getspecific(pte_plain_key);
    (void)value;
}

static void *pte_tsd_worker(void *argument)
{
    (void)argument;
    PTE_WORKER_CHECK(pthread_setspecific(pte_first, (void *)11) == 0);
    PTE_WORKER_CHECK(pthread_setspecific(pte_plain_key, (void *)33) == 0);
    PTE_WORKER_CHECK(pthread_setspecific(pte_second, (void *)22) == 0);
    return NULL;
}

/* POSIX clears a key only right before its own destructor.  Whichever runs
 * first must still see the other key, and keys without a destructor persist. */
static int pte_test_visibility(void)
{
    pthread_t thread;
    void *result;

    PTE_CHECK_EQ(pthread_key_create(&pte_first, pte_first_destructor), 0);
    PTE_CHECK_EQ(pthread_key_create(&pte_second, pte_second_destructor), 0);
    PTE_CHECK_EQ(pthread_key_create(&pte_plain_key, NULL), 0);
    PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_tsd_worker, NULL), 0);
    PTE_CHECK_EQ(pthread_join(thread, &result), 0);
    PTE_CHECK_TRUE(result == NULL);
    PTE_CHECK_EQ(pte_seen_self, 0);
    PTE_CHECK_EQ(pte_seen_first + pte_seen_second,
                 pte_seen_first != 0 ? 11 : 22);
    PTE_CHECK_EQ(pte_seen_plain, 66);
    PTE_CHECK_EQ(pthread_key_delete(pte_plain_key), 0);
    PTE_CHECK_EQ(pthread_key_delete(pte_second), 0);
    PTE_CHECK_EQ(pthread_key_delete(pte_first), 0);
    return 0;
}

enum { PTE_SMASH_PHASES = 10, PTE_SMASH_THREADS = 10 };

static pthread_mutex_t pte_locks[PTE_SMASH_PHASES];
static pthread_cond_t pte_clients;
static pthread_cond_t pte_main_cond;
static int pte_inside[PTE_SMASH_PHASES];
static volatile int pte_phase;

static void *pte_smasher(void *argument)
{
    int phase;

    (void)argument;
    for (phase = 0; phase < PTE_SMASH_PHASES; ++phase) {
        PTE_WORKER_CHECK(pthread_mutex_lock(&pte_locks[phase]) == 0);
        if (++pte_inside[phase] == PTE_SMASH_THREADS)
            PTE_WORKER_CHECK(pthread_cond_signal(&pte_main_cond) == 0);
        while (phase == pte_phase)
            PTE_WORKER_CHECK(pthread_cond_wait(&pte_clients,
                                               &pte_locks[phase]) == 0);
        PTE_WORKER_CHECK(pthread_mutex_unlock(&pte_locks[phase]) == 0);
    }
    return NULL;
}

/* Woken waiters are no longer blocked on the condition, so new waiters may
 * bind another mutex before the old ones have finished returning. */
static int pte_test_rebinding(void)
{
    int round;

    for (round = 0; round < 20; ++round) {
        pthread_t threads[PTE_SMASH_THREADS];
        int index;

        memset(pte_inside, 0, sizeof(pte_inside));
        pte_phase = 0;
        PTE_CHECK_EQ(pthread_cond_init(&pte_clients, NULL), 0);
        PTE_CHECK_EQ(pthread_cond_init(&pte_main_cond, NULL), 0);
        for (index = 0; index < PTE_SMASH_PHASES; ++index)
            PTE_CHECK_EQ(pthread_mutex_init(&pte_locks[index], NULL), 0);
        PTE_CHECK_EQ(pthread_mutex_lock(&pte_locks[0]), 0);
        for (index = 0; index < PTE_SMASH_THREADS; ++index)
            PTE_CHECK_EQ(pthread_create(&threads[index], NULL, pte_smasher,
                                        NULL),
                         0);
        while (pte_phase < PTE_SMASH_PHASES) {
            int phase = pte_phase;

            while (pte_inside[phase] < PTE_SMASH_THREADS)
                PTE_CHECK_EQ(pthread_cond_wait(&pte_main_cond,
                                               &pte_locks[phase]),
                             0);
            if (phase + 1 < PTE_SMASH_PHASES)
                PTE_CHECK_EQ(pthread_mutex_lock(&pte_locks[phase + 1]), 0);
            ++pte_phase;
            PTE_CHECK_EQ(pthread_cond_broadcast(&pte_clients), 0);
            PTE_CHECK_EQ(pthread_mutex_unlock(&pte_locks[phase]), 0);
        }
        for (index = 0; index < PTE_SMASH_THREADS; ++index) {
            void *result;

            PTE_CHECK_EQ(pthread_join(threads[index], &result), 0);
            PTE_CHECK_TRUE(result == NULL);
        }
        for (index = 0; index < PTE_SMASH_PHASES; ++index)
            PTE_CHECK_EQ(pthread_mutex_destroy(&pte_locks[index]), 0);
        PTE_CHECK_EQ(pthread_cond_destroy(&pte_main_cond), 0);
        PTE_CHECK_EQ(pthread_cond_destroy(&pte_clients), 0);
    }
    return 0;
}

const struct pte_case pte_tsd_cases[] = {
    {"tsd_visibility", pte_test_visibility, 10U},
    {"cond_rebinding", pte_test_rebinding, 30U},
    {NULL, NULL, 0U},
};
