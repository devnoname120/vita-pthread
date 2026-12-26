#include "pte_internal.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>

/*
 * Like a mutex, the rwlock lives entirely in its handle:
 *
 *   ffffffff  unlocked, which is also PTHREAD_RWLOCK_INITIALIZER
 *   31..30    01 while locked
 *   29        threads are parked in the lot of this address
 *   28        held by one writer; bits 14..0 identify it
 *   27..0     otherwise, the number of threads that hold it for reading;
 *             zero if the lock is free but still has waiters
 *
 * Each thread remembers its own read holds.  That is what makes a recursive
 * read lock succeed past a queued writer, and what detects an upgrade or a read
 * unlock by a thread that holds nothing.
 *
 * New readers queue behind a waiting writer, so readers cannot starve it.  A
 * release turns to the oldest waiter.  Readers up to the next writer are given
 * the lock.  A writer has to compete for it, like a thread that waits for a
 * mutex, and for the same reason; see pte_mutex.c.
 */
enum {
    PTE_RWLOCK_WAITERS = 0x20000000,
    PTE_RWLOCK_WRITER = 0x10000000,
    PTE_RWLOCK_COUNT_MASK = 0x0fffffff,
    PTE_RWLOCK_SPINS = 200,
    PTE_RWLOCK_PATIENCE_US = 1000
};

#define PTE_RWLOCK_UNLOCKED (~(uintptr_t)0)

static int pte_rwlockattr_validate(const pte_pthread_rwlockattr_t *attr,
                                   struct pte_rwlock_attr **result)
{
    struct pte_rwlock_attr *object;

    if (attr == NULL || *attr == NULL)
        return EINVAL;
    object = *attr;
    if (object->magic != PTE_RWLOCK_ATTR_MAGIC)
        return EINVAL;
    if (result != NULL)
        *result = object;
    return 0;
}

static int pte_rwlock_is_locked(uintptr_t state)
{
    return (state & ~(uintptr_t)PTE_HANDLE_LOCKED_MASK) ==
           (uintptr_t)PTE_HANDLE_LOCKED;
}

static int pte_rwlock_is_written(uintptr_t state)
{
    return pte_rwlock_is_locked(state) &&
           (state & (uintptr_t)PTE_RWLOCK_WRITER) != 0U;
}

static int pte_rwlock_is_read(uintptr_t state)
{
    return pte_rwlock_is_locked(state) && !pte_rwlock_is_written(state) &&
           (state & (uintptr_t)PTE_RWLOCK_COUNT_MASK) != 0U;
}

static int pte_rwlock_is_free(uintptr_t state)
{
    return state == PTE_RWLOCK_UNLOCKED ||
           state == ((uintptr_t)PTE_HANDLE_LOCKED |
                     (uintptr_t)PTE_RWLOCK_WAITERS);
}

static uintptr_t pte_rwlock_load(const pte_pthread_rwlock_t *rwlock)
{
    return (uintptr_t)__atomic_load_n(rwlock, __ATOMIC_RELAXED);
}

/* Both update *state on failure. */
static inline int pte_rwlock_enter(pte_pthread_rwlock_t *rwlock,
                                   uintptr_t *state, uintptr_t desired)
{
    pte_pthread_rwlock_t expected = (pte_pthread_rwlock_t)*state;
    int exchanged = __atomic_compare_exchange_n(
        rwlock, &expected, (pte_pthread_rwlock_t)desired, 0, __ATOMIC_ACQUIRE,
        __ATOMIC_RELAXED);

    *state = (uintptr_t)expected;
    return exchanged;
}

static inline int pte_rwlock_change(pte_pthread_rwlock_t *rwlock,
                                    uintptr_t *state, uintptr_t desired)
{
    pte_pthread_rwlock_t expected = (pte_pthread_rwlock_t)*state;
    int exchanged = __atomic_compare_exchange_n(
        rwlock, &expected, (pte_pthread_rwlock_t)desired, 0, __ATOMIC_RELEASE,
        __ATOMIC_RELAXED);

    *state = (uintptr_t)expected;
    return exchanged;
}

/* Only the owning thread touches its holds, so they need no lock. */
static struct pte_read_hold *pte_rwlock_find_hold(
    struct pte_thread *thread, const pte_pthread_rwlock_t *rwlock)
{
    struct pte_read_hold *hold;
    size_t index;

    for (index = 0; index < (size_t)PTE_READ_HOLDS_INLINE; ++index) {
        if (thread->read_holds[index].rwlock == rwlock)
            return &thread->read_holds[index];
    }
    for (hold = thread->more_read_holds; hold != NULL; hold = hold->next) {
        if (hold->rwlock == rwlock)
            return hold;
    }
    return NULL;
}

/* Finds room before the lock is taken, so that success cannot be undone by an
 * allocation failure. */
static struct pte_read_hold *pte_rwlock_reserve_hold(
    struct pte_thread *thread)
{
    struct pte_read_hold *hold = pte_rwlock_find_hold(thread, NULL);

    if (hold != NULL)
        return hold;
    hold = calloc(1, sizeof(*hold));
    if (hold == NULL)
        return NULL;
    hold->next = thread->more_read_holds;
    thread->more_read_holds = hold;
    return hold;
}

void pte_rwlock_discard_holds(struct pte_thread *thread)
{
    struct pte_read_hold *hold = thread->more_read_holds;

    thread->more_read_holds = NULL;
    while (hold != NULL) {
        struct pte_read_hold *next = hold->next;

        free(hold);
        hold = next;
    }
}

/*
 * Wakes every waiter that may now have the lock.  Called with the lot locked,
 * either by the thread giving up a lock that has waiters (released) or after a
 * queued writer gave up and may have unblocked readers behind it.
 */
static void pte_rwlock_settle(pte_pthread_rwlock_t *rwlock,
                              struct pte_lot *lot, int released,
                              struct pte_wakes *wakes)
{
    uintptr_t state = pte_rwlock_load(rwlock);
    struct pte_waiter *granted = NULL;
    struct pte_waiter **end = &granted;
    struct pte_waiter *waiter = pte_lot_first(lot, rwlock);
    uintptr_t readers = 0U;
    uintptr_t writer = 0U;
    uintptr_t desired;
    int result = 0;

    if (released != 0 && waiter != NULL && waiter->kind != PTE_WAITER_READ) {
        pte_wait_queue_remove(&lot->waiters, waiter);
        *end = waiter;
        if (waiter->kind == PTE_WAITER_URGENT)
            writer = (uintptr_t)PTE_RWLOCK_WRITER |
                     (uintptr_t)pte_thread_owner(waiter->thread);
        else
            result = PTE_GRANT_COMPETE;
    } else if (released != 0 || pte_rwlock_is_read(state)) {
        while (waiter != NULL && waiter->kind == PTE_WAITER_READ) {
            pte_wait_queue_remove(&lot->waiters, waiter);
            *end = waiter;
            end = &waiter->next;
            ++readers;
            waiter = pte_lot_first(lot, rwlock);
        }
    }
    waiter = pte_lot_first(lot, rwlock);
    do {
        uintptr_t base = released != 0
                             ? (uintptr_t)PTE_HANDLE_LOCKED
                             : state & ~(uintptr_t)PTE_RWLOCK_WAITERS;

        desired = base + writer + readers;
        if (waiter != NULL)
            desired |= (uintptr_t)PTE_RWLOCK_WAITERS;
        else if (desired == (uintptr_t)PTE_HANDLE_LOCKED)
            desired = PTE_RWLOCK_UNLOCKED;
    } while (!pte_rwlock_change(rwlock, &state, desired));

    while (granted != NULL) {
        struct pte_waiter *next = granted->next;

        granted->next = NULL;
        pte_park_grant(granted, result, wakes);
        granted = next;
    }
}

/* Like pte_mutex_park: returns zero if the thread was given the lock,
 * PTE_GRANT_COMPETE if it should look at the lock again, or an error. */
static int pte_rwlock_park(pte_pthread_rwlock_t *rwlock,
                           struct pte_thread *current, int kind,
                           const struct timespec *absolute,
                           pte_os_time_us_t *started)
{
    struct pte_waiter waiter;
    struct pte_lot *lot;
    pte_os_time_us_t now = 0U;
    uintptr_t state;
    int first = *started == 0U;
    int error;

    (void)pte_park_prepare(&waiter, current, rwlock);
    (void)pte_os_clock_get(PTE_OS_CLOCK_MONOTONIC, &now);
    waiter.kind = kind;
    if (kind == PTE_WAITER_WRITE && first == 0 &&
        now - *started >= (pte_os_time_us_t)PTE_RWLOCK_PATIENCE_US)
        waiter.kind = PTE_WAITER_URGENT;

    lot = pte_lot_lock(rwlock);
    state = pte_rwlock_load(rwlock);
    if (pte_rwlock_is_free(state) || !pte_rwlock_is_locked(state) ||
        ((state & (uintptr_t)PTE_RWLOCK_WAITERS) == 0U &&
         ((kind == PTE_WAITER_READ && pte_rwlock_is_read(state)) ||
          !pte_rwlock_change(rwlock, &state,
                             state | (uintptr_t)PTE_RWLOCK_WAITERS)))) {
        pte_lot_unlock(lot);
        return PTE_GRANT_COMPETE;
    }
    /* A writer that lost the race keeps its place in front. */
    if (first != 0) {
        *started = now;
        pte_wait_queue_append(&lot->waiters, &waiter);
    } else {
        pte_wait_queue_prepend(&lot->waiters, &waiter);
    }
    pte_lot_unlock(lot);

    error = pte_park_wait(&waiter, PTE_OS_CLOCK_REALTIME, absolute,
                          PTE_PARK_CANCEL_IGNORE);
    if (error != 0 && error != PTE_GRANT_COMPETE) {
        struct pte_wakes wakes;

        lot = pte_lot_lock(rwlock);
        if (pte_park_granted(&waiter) == 0) {
            wakes.count = 0U;
            pte_wait_queue_remove(&lot->waiters, &waiter);
            pte_rwlock_settle(rwlock, lot, 0, &wakes);
            pte_lot_unlock(lot);
            pte_park_send(&wakes);
            return error;
        }
        /* Chosen just before the time was up, which wins. */
        pte_lot_unlock(lot);
        pte_park_settle(&waiter);
        error = waiter.result;
    }
    if (error == 0)
        (void)__atomic_load_n(rwlock, __ATOMIC_ACQUIRE);
    return error;
}

/* The state after this thread joins, or zero if it has to wait. */
static uintptr_t pte_rwlock_admit(uintptr_t state, int write, uint32_t owner)
{
    if (pte_rwlock_is_free(state)) {
        uintptr_t base = state == PTE_RWLOCK_UNLOCKED
                             ? (uintptr_t)PTE_HANDLE_LOCKED
                             : state;

        return write != 0 ? base | (uintptr_t)PTE_RWLOCK_WRITER |
                                (uintptr_t)owner
                          : base + 1U;
    }
    if (write == 0 && pte_rwlock_is_read(state) &&
        (state & (uintptr_t)PTE_RWLOCK_WAITERS) == 0U)
        return state + 1U;
    return 0U;
}

static int pte_rwlock_acquire(pte_pthread_rwlock_t *rwlock, int write,
                              int try_only, const struct timespec *absolute)
{
    struct pte_thread *current;
    struct pte_read_hold *hold;
    pte_os_time_us_t started = 0U;
    uintptr_t state;
    uint32_t owner;
    int spins = 0;

    if (rwlock == NULL)
        return EINVAL;
    current = pte_thread_current_record();
    if (current == NULL)
        return EAGAIN;
    owner = pte_thread_owner(current);
    state = pte_rwlock_load(rwlock);
    if (state != PTE_RWLOCK_UNLOCKED && !pte_rwlock_is_locked(state))
        return EINVAL;
    if (pte_rwlock_is_written(state) &&
        ((uint32_t)state & PTE_OWNER_MASK) == owner)
        return try_only != 0 ? EBUSY : EDEADLK;
    hold = pte_rwlock_find_hold(current, rwlock);
    if (hold != NULL && pte_rwlock_is_read(state)) {
        if (write != 0)
            return try_only != 0 ? EBUSY : EDEADLK;
        if (hold->depth == UINT_MAX)
            return EAGAIN;
        ++hold->depth;
        return 0;
    }
    if (hold != NULL) {
        /* The lock was reinitialized while this thread still held it. */
        hold->rwlock = NULL;
    }
    if (write == 0) {
        hold = pte_rwlock_reserve_hold(current);
        if (hold == NULL)
            return ENOMEM;
    }
    for (;;) {
        uintptr_t desired = pte_rwlock_admit(state, write, owner);

        if (desired != 0U) {
            if (pte_rwlock_enter(rwlock, &state, desired))
                break;
            continue;
        }
        if (!pte_rwlock_is_locked(state))
            return EINVAL;
        if (try_only != 0)
            return EBUSY;
        if (spins < PTE_RWLOCK_SPINS &&
            (started != 0U ||
             (state & (uintptr_t)PTE_RWLOCK_WAITERS) == 0U)) {
            ++spins;
            pte_cpu_relax();
        } else {
            int error = pte_rwlock_park(
                rwlock, current,
                write != 0 ? PTE_WAITER_WRITE : PTE_WAITER_READ, absolute,
                &started);

            if (error == 0)
                break;
            if (error != PTE_GRANT_COMPETE)
                return error;
            spins = 0;
        }
        state = pte_rwlock_load(rwlock);
    }
    if (write == 0) {
        hold->rwlock = rwlock;
        hold->depth = 1U;
    }
    return 0;
}

/* Gives up one thread's share.  Never touches the handle afterwards. */
static void pte_rwlock_leave(pte_pthread_rwlock_t *rwlock)
{
    uintptr_t state = pte_rwlock_load(rwlock);

    for (;;) {
        int last = pte_rwlock_is_written(state) ||
                   (state & (uintptr_t)PTE_RWLOCK_COUNT_MASK) == 1U;
        struct pte_wakes wakes;
        struct pte_lot *lot;

        if (last == 0 || (state & (uintptr_t)PTE_RWLOCK_WAITERS) == 0U) {
            if (pte_rwlock_change(rwlock, &state,
                                  last != 0 ? PTE_RWLOCK_UNLOCKED
                                            : state - 1U))
                return;
            continue;
        }
        wakes.count = 0U;
        lot = pte_lot_lock(rwlock);
        /* A waiter that gave up may have admitted new readers meanwhile. */
        state = pte_rwlock_load(rwlock);
        if ((state & (uintptr_t)PTE_RWLOCK_WAITERS) != 0U &&
            (pte_rwlock_is_written(state) ||
             (state & (uintptr_t)PTE_RWLOCK_COUNT_MASK) == 1U)) {
            pte_rwlock_settle(rwlock, lot, 1, &wakes);
            pte_lot_unlock(lot);
            pte_park_send(&wakes);
            return;
        }
        pte_lot_unlock(lot);
    }
}

int PTE_API(pthread_rwlockattr_init)(pte_pthread_rwlockattr_t *attr)
{
    struct pte_rwlock_attr *object;

    if (attr == NULL)
        return EINVAL;
    object = malloc(sizeof(*object));
    if (object == NULL)
        return ENOMEM;
    object->magic = PTE_RWLOCK_ATTR_MAGIC;
    object->pshared = PTE_PTHREAD_PROCESS_PRIVATE;
    *attr = object;
    return 0;
}

int PTE_API(pthread_rwlockattr_destroy)(pte_pthread_rwlockattr_t *attr)
{
    struct pte_rwlock_attr *object;
    int error = pte_rwlockattr_validate(attr, &object);

    if (error != 0)
        return error;
    object->magic = 0;
    free(object);
    *attr = NULL;
    return 0;
}

int PTE_API(pthread_rwlockattr_getpshared)(
    const pte_pthread_rwlockattr_t *attr, int *pshared)
{
    struct pte_rwlock_attr *object;
    int error;

    if (pshared == NULL)
        return EINVAL;
    error = pte_rwlockattr_validate(attr, &object);
    if (error != 0)
        return error;
    *pshared = object->pshared;
    return 0;
}

int PTE_API(pthread_rwlockattr_setpshared)(
    pte_pthread_rwlockattr_t *attr, int pshared)
{
    struct pte_rwlock_attr *object;
    int error = pte_rwlockattr_validate(attr, &object);

    if (error != 0)
        return error;
    if (pte_pshared_is_valid(pshared) == 0)
        return EINVAL;
    object->pshared = pshared;
    return 0;
}

int PTE_API(pthread_rwlock_init)(pte_pthread_rwlock_t *rwlock,
                                 const pte_pthread_rwlockattr_t *attr)
{
    if (rwlock == NULL)
        return EINVAL;
    if (attr != NULL) {
        struct pte_rwlock_attr *attributes;
        int error = pte_rwlockattr_validate(attr, &attributes);

        if (error != 0)
            return error;
    }
    __atomic_store_n(rwlock, PTE_PTHREAD_RWLOCK_INITIALIZER,
                     __ATOMIC_RELEASE);
    return 0;
}

int PTE_API(pthread_rwlock_destroy)(pte_pthread_rwlock_t *rwlock)
{
    uintptr_t state;

    if (rwlock == NULL)
        return EINVAL;
    state = pte_rwlock_load(rwlock);
    do {
        if (pte_rwlock_is_locked(state))
            return EBUSY;
        if (state != PTE_RWLOCK_UNLOCKED)
            return EINVAL;
    } while (!pte_rwlock_change(rwlock, &state, 0U));
    return 0;
}

int PTE_API(pthread_rwlock_rdlock)(pte_pthread_rwlock_t *rwlock)
{
    return pte_rwlock_acquire(rwlock, 0, 0, NULL);
}

int PTE_API(pthread_rwlock_tryrdlock)(pte_pthread_rwlock_t *rwlock)
{
    return pte_rwlock_acquire(rwlock, 0, 1, NULL);
}

int PTE_API(pthread_rwlock_timedrdlock)(
    pte_pthread_rwlock_t *rwlock, const struct timespec *absolute)
{
    if (absolute != NULL && pte_timespec_validate(absolute) != 0)
        return EINVAL;
    return pte_rwlock_acquire(rwlock, 0, 0, absolute);
}

int PTE_API(pthread_rwlock_wrlock)(pte_pthread_rwlock_t *rwlock)
{
    return pte_rwlock_acquire(rwlock, 1, 0, NULL);
}

int PTE_API(pthread_rwlock_trywrlock)(pte_pthread_rwlock_t *rwlock)
{
    return pte_rwlock_acquire(rwlock, 1, 1, NULL);
}

int PTE_API(pthread_rwlock_timedwrlock)(
    pte_pthread_rwlock_t *rwlock, const struct timespec *absolute)
{
    if (absolute != NULL && pte_timespec_validate(absolute) != 0)
        return EINVAL;
    return pte_rwlock_acquire(rwlock, 1, 0, absolute);
}

int PTE_API(pthread_rwlock_unlock)(pte_pthread_rwlock_t *rwlock)
{
    struct pte_thread *current;
    struct pte_read_hold *hold;
    uintptr_t state;

    if (rwlock == NULL)
        return EINVAL;
    state = pte_rwlock_load(rwlock);
    if (state == PTE_RWLOCK_UNLOCKED)
        return EPERM;
    if (!pte_rwlock_is_locked(state))
        return EINVAL;
    /* As in VitaSDK's library, another thread may end a write lock.  It cannot
     * end a read lock: the reader would go on believing that it holds one. */
    if (pte_rwlock_is_written(state)) {
        pte_rwlock_leave(rwlock);
        return 0;
    }
    current = pte_thread_current_record();
    if (current == NULL)
        return EAGAIN;
    hold = pte_rwlock_find_hold(current, rwlock);
    if (hold == NULL)
        return EPERM;
    if (hold->depth > 1U) {
        --hold->depth;
        return 0;
    }
    hold->rwlock = NULL;
    pte_rwlock_leave(rwlock);
    return 0;
}
