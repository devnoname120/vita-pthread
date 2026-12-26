/* Static-initializer races and memory publication across the user cores. */
#include "hardening.h"

#include <errno.h>
#include <semaphore.h>

enum {
    PTE_CORES = 3,
    PTE_RACE_ROUNDS = 10000,
    PTE_EXCLUSION_STEPS = 50000
};

struct pte_race {
    struct pte_rendezvous point;
    int (*round)(int core);
    int rounds;
};

struct pte_racer {
    struct pte_race *race;
    int core;
};

static void *pte_race_worker(void *argument)
{
    struct pte_racer *racer = argument;
    int error = pte_pin_self(racer->core);
    int round;

    /* Keep meeting the others after a failure so that nobody hangs. */
    for (round = 0; round < racer->race->rounds; ++round) {
        pte_rendezvous_wait(&racer->race->point);
        if (error == 0)
            error = racer->race->round(racer->core);
        else
            (void)racer->race->round(-1);
    }
    return (void *)(intptr_t)error;
}

static struct pte_rendezvous pte_inner;

static int pte_run_race(int (*round)(int core), int rounds)
{
    struct pte_race race;
    struct pte_racer racers[PTE_CORES];
    pthread_t threads[PTE_CORES];
    int failure = 0;
    int core;

    race.round = round;
    race.rounds = rounds;
    pte_rendezvous_init(&race.point, PTE_CORES);
    pte_rendezvous_init(&pte_inner, PTE_CORES);
    for (core = 0; core < PTE_CORES; ++core) {
        racers[core].race = &race;
        racers[core].core = core;
        PTE_CHECK_EQ(pthread_create(&threads[core], NULL, pte_race_worker,
                                    &racers[core]),
                     0);
    }
    for (core = 0; core < PTE_CORES; ++core) {
        void *result;

        PTE_CHECK_EQ(pthread_join(threads[core], &result), 0);
        if (result != NULL && failure == 0)
            failure = (int)(intptr_t)result;
    }
    PTE_CHECK_EQ(failure, 0);
    return 0;
}

/* Reported as the worker's result: the source line that saw the failure. */
#define PTE_RACE_CHECK(expression)                                            \
    do {                                                                      \
        if (error == 0 && !(expression))                                      \
            error = __LINE__;                                                 \
    } while (0)

static int pte_plain;
static pthread_mutex_t pte_mutex;
static pthread_cond_t pte_cond;
static pthread_rwlock_t pte_rwlock;
static pthread_spinlock_t pte_spin;
static pthread_once_t pte_once_control;
static sem_t pte_sem;
static int pte_arrived;

static int pte_round_mutex(int core)
{
    static const pthread_mutex_t kinds[] = {
        PTHREAD_MUTEX_INITIALIZER, PTHREAD_RECURSIVE_MUTEX_INITIALIZER,
        PTHREAD_ERRORCHECK_MUTEX_INITIALIZER};
    static unsigned int next;
    int error = 0;

    if (core == 0) {
        pte_mutex = kinds[next++ % 3U];
        pte_plain = 0;
    }
    pte_rendezvous_wait(&pte_inner);
    PTE_RACE_CHECK(pthread_mutex_lock(&pte_mutex) == 0);
    ++pte_plain;
    PTE_RACE_CHECK(pthread_mutex_unlock(&pte_mutex) == 0);
    pte_rendezvous_wait(&pte_inner);
    if (core == 0) {
        PTE_RACE_CHECK(pte_plain == PTE_CORES);
        PTE_RACE_CHECK(pthread_mutex_destroy(&pte_mutex) == 0);
    }
    return error;
}

static int pte_round_cond(int core)
{
    int error = 0;

    if (core == 0) {
        pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
        pthread_cond_t cond = PTHREAD_COND_INITIALIZER;

        pte_mutex = mutex;
        pte_cond = cond;
        pte_arrived = 0;
    }
    pte_rendezvous_wait(&pte_inner);
    PTE_RACE_CHECK(pthread_mutex_lock(&pte_mutex) == 0);
    if (++pte_arrived == PTE_CORES)
        PTE_RACE_CHECK(pthread_cond_broadcast(&pte_cond) == 0);
    while (error == 0 && pte_arrived < PTE_CORES)
        PTE_RACE_CHECK(pthread_cond_wait(&pte_cond, &pte_mutex) == 0);
    PTE_RACE_CHECK(pthread_mutex_unlock(&pte_mutex) == 0);
    pte_rendezvous_wait(&pte_inner);
    if (core == 0) {
        PTE_RACE_CHECK(pthread_cond_destroy(&pte_cond) == 0);
        PTE_RACE_CHECK(pthread_mutex_destroy(&pte_mutex) == 0);
    }
    return error;
}

static int pte_round_rwlock(int core)
{
    int error = 0;

    if (core == 0) {
        pthread_rwlock_t rwlock = PTHREAD_RWLOCK_INITIALIZER;

        pte_rwlock = rwlock;
        pte_plain = 0;
    }
    pte_rendezvous_wait(&pte_inner);
    PTE_RACE_CHECK(pthread_rwlock_rdlock(&pte_rwlock) == 0);
    /* All three readers hold the lock at once, so it must be shared. */
    pte_rendezvous_wait(&pte_inner);
    PTE_RACE_CHECK(pthread_rwlock_unlock(&pte_rwlock) == 0);
    PTE_RACE_CHECK(pthread_rwlock_wrlock(&pte_rwlock) == 0);
    ++pte_plain;
    PTE_RACE_CHECK(pthread_rwlock_unlock(&pte_rwlock) == 0);
    pte_rendezvous_wait(&pte_inner);
    if (core == 0) {
        PTE_RACE_CHECK(pte_plain == PTE_CORES);
        PTE_RACE_CHECK(pthread_rwlock_destroy(&pte_rwlock) == 0);
    }
    return error;
}

static int pte_round_spin(int core)
{
    int error = 0;

    if (core == 0) {
        pthread_spinlock_t spin = PTHREAD_SPINLOCK_INITIALIZER;

        pte_spin = spin;
        pte_plain = 0;
    }
    pte_rendezvous_wait(&pte_inner);
    PTE_RACE_CHECK(pthread_spin_lock(&pte_spin) == 0);
    ++pte_plain;
    PTE_RACE_CHECK(pthread_spin_unlock(&pte_spin) == 0);
    pte_rendezvous_wait(&pte_inner);
    if (core == 0) {
        PTE_RACE_CHECK(pte_plain == PTE_CORES);
        PTE_RACE_CHECK(pthread_spin_destroy(&pte_spin) == 0);
    }
    return error;
}

static void pte_once_routine(void)
{
    ++pte_plain;
}

static int pte_round_once(int core)
{
    int error = 0;

    if (core == 0) {
        pthread_once_t once = PTHREAD_ONCE_INIT;

        pte_once_control = once;
        pte_plain = 0;
    }
    pte_rendezvous_wait(&pte_inner);
    PTE_RACE_CHECK(pthread_once(&pte_once_control, pte_once_routine) == 0);
    /* No lock: once itself must publish the initializer's plain write. */
    PTE_RACE_CHECK(pte_plain == 1);
    pte_rendezvous_wait(&pte_inner);
    return error;
}

static int pte_test_race_mutex(void)
{
    return pte_run_race(pte_round_mutex, PTE_RACE_ROUNDS);
}

static int pte_test_race_cond(void)
{
    return pte_run_race(pte_round_cond, PTE_RACE_ROUNDS);
}

static int pte_test_race_rwlock(void)
{
    return pte_run_race(pte_round_rwlock, PTE_RACE_ROUNDS);
}

static int pte_test_race_spin(void)
{
    return pte_run_race(pte_round_spin, PTE_RACE_ROUNDS);
}

static int pte_test_race_once(void)
{
    return pte_run_race(pte_round_once, PTE_RACE_ROUNDS);
}

/* Mutual exclusion over plain data: a missing barrier loses increments. */
static int pte_exclusion_mutex(int core)
{
    int error = 0;
    int step;

    (void)core;
    for (step = 0; step < PTE_EXCLUSION_STEPS; ++step) {
        PTE_RACE_CHECK(pthread_mutex_lock(&pte_mutex) == 0);
        ++pte_plain;
        PTE_RACE_CHECK(pthread_mutex_unlock(&pte_mutex) == 0);
    }
    return error;
}

static int pte_exclusion_spin(int core)
{
    int error = 0;
    int step;

    (void)core;
    for (step = 0; step < PTE_EXCLUSION_STEPS; ++step) {
        PTE_RACE_CHECK(pthread_spin_lock(&pte_spin) == 0);
        ++pte_plain;
        PTE_RACE_CHECK(pthread_spin_unlock(&pte_spin) == 0);
    }
    return error;
}

static int pte_exclusion_rwlock(int core)
{
    int error = 0;
    int step;

    for (step = 0; step < PTE_EXCLUSION_STEPS; ++step) {
        if ((step + core) % 4 != 0) {
            int first;

            PTE_RACE_CHECK(pthread_rwlock_rdlock(&pte_rwlock) == 0);
            first = *(volatile int *)&pte_plain;
            PTE_RACE_CHECK(first == *(volatile int *)&pte_arrived);
        } else {
            PTE_RACE_CHECK(pthread_rwlock_wrlock(&pte_rwlock) == 0);
            ++pte_plain;
            ++pte_arrived;
        }
        PTE_RACE_CHECK(pthread_rwlock_unlock(&pte_rwlock) == 0);
    }
    return error;
}

static int pte_exclusion_sem(int core)
{
    int error = 0;
    int step;

    (void)core;
    for (step = 0; step < PTE_EXCLUSION_STEPS / 4; ++step) {
        PTE_RACE_CHECK(sem_wait(&pte_sem) == 0);
        ++pte_plain;
        PTE_RACE_CHECK(sem_post(&pte_sem) == 0);
    }
    return error;
}

static int pte_test_exclusion(void)
{
    uint64_t started;

    PTE_CHECK_EQ(pthread_mutex_init(&pte_mutex, NULL), 0);
    PTE_CHECK_EQ(pthread_spin_init(&pte_spin, PTHREAD_PROCESS_PRIVATE), 0);
    PTE_CHECK_EQ(pthread_rwlock_init(&pte_rwlock, NULL), 0);
    PTE_CHECK_EQ(sem_init(&pte_sem, 0, 1U), 0);

    pte_plain = 0;
    started = pte_now_us();
    PTE_CHECK_EQ(pte_run_race(pte_exclusion_mutex, 1), 0);
    pte_log("  mutex: %u ms\n", (unsigned int)((pte_now_us() - started) / 1000));
    PTE_CHECK_EQ(pte_plain, PTE_CORES * PTE_EXCLUSION_STEPS);

    pte_plain = 0;
    started = pte_now_us();
    PTE_CHECK_EQ(pte_run_race(pte_exclusion_spin, 1), 0);
    pte_log("  spin: %u ms\n", (unsigned int)((pte_now_us() - started) / 1000));
    PTE_CHECK_EQ(pte_plain, PTE_CORES * PTE_EXCLUSION_STEPS);

    pte_plain = 0;
    pte_arrived = 0;
    started = pte_now_us();
    PTE_CHECK_EQ(pte_run_race(pte_exclusion_rwlock, 1), 0);
    pte_log("  rwlock: %u ms\n",
            (unsigned int)((pte_now_us() - started) / 1000));
    PTE_CHECK_EQ(pte_plain, pte_arrived);

    pte_plain = 0;
    started = pte_now_us();
    PTE_CHECK_EQ(pte_run_race(pte_exclusion_sem, 1), 0);
    pte_log("  sem: %u ms\n", (unsigned int)((pte_now_us() - started) / 1000));
    PTE_CHECK_EQ(pte_plain, PTE_CORES * (PTE_EXCLUSION_STEPS / 4));

    PTE_CHECK_EQ(sem_destroy(&pte_sem), 0);
    PTE_CHECK_EQ(pthread_rwlock_destroy(&pte_rwlock), 0);
    PTE_CHECK_EQ(pthread_spin_destroy(&pte_spin), 0);
    PTE_CHECK_EQ(pthread_mutex_destroy(&pte_mutex), 0);
    return 0;
}

const struct pte_case pte_static_cases[] = {
    {"static_mutex", pte_test_race_mutex, 120U},
    {"static_cond", pte_test_race_cond, 180U},
    {"static_rwlock", pte_test_race_rwlock, 180U},
    {"static_spin", pte_test_race_spin, 120U},
    {"static_once", pte_test_race_once, 60U},
    {"static_exclusion", pte_test_exclusion, 180U},
    {NULL, NULL, 0U},
};
