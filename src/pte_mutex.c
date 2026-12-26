#include "pte_internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

/*
 * The handle is the mutex.  While unlocked it holds the static initializer of
 * its type, so a statically initialized mutex, a pthread_mutex_init one, and
 * one that was locked and released are the same thing.  Otherwise it holds
 *
 *   31..30  01, which no initializer, NULL, or heap pointer matches
 *   29      waiters are parked in the lot of this address
 *   28..27  type
 *   26..12  owner: the low bits of its generation-checked thread token, or
 *           zero if the mutex is free but still has waiters
 *   11..0   recursive acquisitions beyond the first
 *
 * An uncontended lock or unlock is one compare-and-swap.  Once the waiters bit
 * is set, the mutex is released under the lot lock, which wakes one waiter.
 * That waiter has to compete: waking takes some 20 microseconds, and keeping
 * the mutex reserved for so long would make every contended section that slow.
 * A waiter that has lost for a millisecond is handed the mutex instead.
 *
 * Releasing never touches the handle after giving it up, so the next owner may
 * destroy the mutex immediately.
 *
 * Only recursive and error-checking mutexes insist on their owner.  Any thread
 * may unlock a normal one, and locking it twice waits until some thread does:
 * programs written for VitaSDK's library can use one to signal another thread.
 * Unlocking a normal mutex that is free does nothing, as on Linux and Android.
 */
enum {
    PTE_MUTEX_WAITERS = 0x20000000,
    PTE_MUTEX_TYPE_SHIFT = 27,
    PTE_MUTEX_TYPE_MASK = 0x3,
    PTE_MUTEX_OWNER_SHIFT = 12,
    PTE_MUTEX_DEPTH_MASK = 0xfff,
    PTE_MUTEX_SPINS = 200,
    PTE_MUTEX_PATIENCE_US = 1000
};

static int pte_mutexattr_validate(const pte_pthread_mutexattr_t *attr,
                                  struct pte_mutex_attr **result)
{
    struct pte_mutex_attr *object;

    if (attr == NULL || *attr == NULL)
        return EINVAL;
    object = *attr;
    if (object->magic != PTE_MUTEX_ATTR_MAGIC)
        return EINVAL;
    if (result != NULL)
        *result = object;
    return 0;
}

static uintptr_t pte_mutex_unlocked(int type)
{
    return ~(uintptr_t)(unsigned int)type;
}

static uintptr_t pte_mutex_locked(int type, uint32_t owner)
{
    return (uintptr_t)PTE_HANDLE_LOCKED |
           ((uintptr_t)(unsigned int)type << PTE_MUTEX_TYPE_SHIFT) |
           ((uintptr_t)owner << PTE_MUTEX_OWNER_SHIFT);
}

static int pte_mutex_is_unlocked(uintptr_t state)
{
    return state >= pte_mutex_unlocked(PTE_PTHREAD_MUTEX_ERRORCHECK);
}

static int pte_mutex_is_locked(uintptr_t state)
{
    return (state & ~(uintptr_t)PTE_HANDLE_LOCKED_MASK) ==
           (uintptr_t)PTE_HANDLE_LOCKED;
}

static int pte_mutex_type(uintptr_t state)
{
    if (pte_mutex_is_unlocked(state))
        return (int)~state;
    return (int)(state >> PTE_MUTEX_TYPE_SHIFT) & PTE_MUTEX_TYPE_MASK;
}

/* What an unlocked mutex becomes while threads are still queued for it. */
static uintptr_t pte_mutex_free(int type, int waiters)
{
    return waiters == 0 ? pte_mutex_unlocked(type)
                        : pte_mutex_locked(type, 0U) |
                              (uintptr_t)PTE_MUTEX_WAITERS;
}

static uint32_t pte_mutex_owner(uintptr_t state)
{
    return (uint32_t)(state >> PTE_MUTEX_OWNER_SHIFT) & PTE_OWNER_MASK;
}

static int pte_mutex_is_free(uintptr_t state)
{
    return pte_mutex_is_unlocked(state) ||
           (pte_mutex_is_locked(state) && pte_mutex_owner(state) == 0U);
}

static uintptr_t pte_mutex_load(const pte_pthread_mutex_t *mutex)
{
    return (uintptr_t)__atomic_load_n(mutex, __ATOMIC_RELAXED);
}

static void pte_mutex_store(pte_pthread_mutex_t *mutex, uintptr_t state)
{
    __atomic_store_n(mutex, (pte_pthread_mutex_t)state, __ATOMIC_RELEASE);
}

/* Both update *state on failure.  The order matters for speed as well: each
 * barrier takes as long as the whole rest of an uncontended lock. */
static inline int pte_mutex_enter(pte_pthread_mutex_t *mutex,
                                  uintptr_t *state, uintptr_t desired)
{
    pte_pthread_mutex_t expected = (pte_pthread_mutex_t)*state;
    int exchanged = __atomic_compare_exchange_n(
        mutex, &expected, (pte_pthread_mutex_t)desired, 0, __ATOMIC_ACQUIRE,
        __ATOMIC_RELAXED);

    *state = (uintptr_t)expected;
    return exchanged;
}

static inline int pte_mutex_change(pte_pthread_mutex_t *mutex,
                                   uintptr_t *state, uintptr_t desired)
{
    pte_pthread_mutex_t expected = (pte_pthread_mutex_t)*state;
    int exchanged = __atomic_compare_exchange_n(
        mutex, &expected, (pte_pthread_mutex_t)desired, 0, __ATOMIC_RELEASE,
        __ATOMIC_RELAXED);

    *state = (uintptr_t)expected;
    return exchanged;
}

/* Called with the lot locked, after a waiter left the queue. */
static void pte_mutex_forget_waiter(pte_pthread_mutex_t *mutex,
                                    struct pte_lot *lot)
{
    uintptr_t state = pte_mutex_load(mutex);

    if (pte_lot_first(lot, mutex) != NULL)
        return;
    while (!pte_mutex_change(
        mutex, &state,
        pte_mutex_is_free(state) ? pte_mutex_unlocked(pte_mutex_type(state))
                                 : state & ~(uintptr_t)PTE_MUTEX_WAITERS))
        continue;
}

/*
 * Sleeps until the mutex is released.  Returns zero if the thread was given
 * the mutex, PTE_GRANT_COMPETE if it should try to take it, or an error.
 */
static int pte_mutex_park(pte_pthread_mutex_t *mutex,
                          struct pte_thread *current,
                          const struct timespec *absolute,
                          pte_os_time_us_t *started)
{
    struct pte_waiter waiter;
    struct pte_lot *lot;
    pte_os_time_us_t now = 0U;
    uintptr_t state;
    int first = *started == 0U;
    int error;

    (void)pte_park_prepare(&waiter, current, mutex);
    (void)pte_os_clock_get(PTE_OS_CLOCK_MONOTONIC, &now);
    if (first == 0 && now - *started >= (pte_os_time_us_t)PTE_MUTEX_PATIENCE_US)
        waiter.kind = PTE_WAITER_URGENT;

    lot = pte_lot_lock(mutex);
    state = pte_mutex_load(mutex);
    if (pte_mutex_is_free(state) || !pte_mutex_is_locked(state) ||
        ((state & (uintptr_t)PTE_MUTEX_WAITERS) == 0U &&
         !pte_mutex_change(mutex, &state,
                           state | (uintptr_t)PTE_MUTEX_WAITERS))) {
        pte_lot_unlock(lot);
        return PTE_GRANT_COMPETE;
    }
    /* A thread that lost the race keeps its place in front. */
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
        lot = pte_lot_lock(mutex);
        if (pte_park_granted(&waiter) == 0) {
            pte_wait_queue_remove(&lot->waiters, &waiter);
            pte_mutex_forget_waiter(mutex, lot);
            pte_lot_unlock(lot);
            return error;
        }
        pte_lot_unlock(lot);
        /* Chosen just before the time was up.  Whoever released the mutex
         * counts on this thread, so it has to try once more. */
        pte_park_settle(&waiter);
        error = waiter.result;
    }
    if (error == 0)
        (void)__atomic_load_n(mutex, __ATOMIC_ACQUIRE);
    return error;
}

static int pte_mutex_relock(pte_pthread_mutex_t *mutex, uintptr_t state)
{
    do {
        if ((state & (uintptr_t)PTE_MUTEX_DEPTH_MASK) ==
            (uintptr_t)PTE_MUTEX_DEPTH_MASK)
            return EAGAIN;
    } while (!pte_mutex_enter(mutex, &state, state + 1U));
    return 0;
}

/* Takes a free mutex, keeping the mark that others wait for it. */
static inline uintptr_t pte_mutex_taken(uintptr_t state, uint32_t owner)
{
    if (pte_mutex_is_unlocked(state))
        return pte_mutex_locked(pte_mutex_type(state), owner);
    return state | ((uintptr_t)owner << PTE_MUTEX_OWNER_SHIFT);
}

static int pte_mutex_contend(pte_pthread_mutex_t *mutex,
                             struct pte_thread *current, uintptr_t state,
                             const struct timespec *absolute)
{
    uint32_t owner = pte_thread_owner(current);
    pte_os_time_us_t started = 0U;
    int spins = 0;

    for (;;) {
        if (pte_mutex_is_free(state)) {
            if (pte_mutex_enter(mutex, &state, pte_mutex_taken(state, owner)))
                return 0;
            continue;
        }
        if (!pte_mutex_is_locked(state))
            return EINVAL;
        /* A holder on another core usually leaves soon.  Do not overtake
         * threads that already sleep, unless this one was just woken. */
        if (spins < PTE_MUTEX_SPINS &&
            (started != 0U ||
             (state & (uintptr_t)PTE_MUTEX_WAITERS) == 0U)) {
            ++spins;
            pte_cpu_relax();
        } else {
            int error = pte_mutex_park(mutex, current, absolute, &started);

            if (error != PTE_GRANT_COMPETE)
                return error;
            spins = 0;
        }
        state = pte_mutex_load(mutex);
    }
}

uintptr_t pte_mutex_held_by(pte_pthread_t token)
{
    return pte_mutex_locked(PTE_PTHREAD_MUTEX_NORMAL,
                            token & PTE_OWNER_MASK);
}

/*
 * The two cases that make up nearly all calls: taking a free mutex and giving
 * back one that nobody waits for.  They are apart from the rest so that they
 * need no stack frame, and guess that the mutex is a normal one, because
 * reading it first takes longer.  Anything else, errors included, returns zero.
 */
static inline int pte_mutex_try_quickly(pte_pthread_mutex_t *mutex)
{
    const struct pte_thread *current = pte_os_thread_cache_peek();
    uintptr_t state = pte_mutex_unlocked(PTE_PTHREAD_MUTEX_NORMAL);

    if (mutex == NULL || current == NULL)
        return 0;
    if (pte_mutex_enter(mutex, &state, current->mutex_held))
        return 1;
    return pte_mutex_is_unlocked(state) &&
           pte_mutex_enter(mutex, &state,
                           pte_mutex_locked(pte_mutex_type(state),
                                            pte_thread_owner(current)));
}

static inline int pte_mutex_leave_quickly(pte_pthread_mutex_t *mutex)
{
    const struct pte_thread *current = pte_os_thread_cache_peek();
    uintptr_t state;

    if (mutex == NULL || current == NULL)
        return 0;
    state = current->mutex_held;
    return pte_mutex_change(mutex, &state,
                            pte_mutex_unlocked(PTE_PTHREAD_MUTEX_NORMAL));
}

__attribute__((noinline)) static int pte_mutex_acquire(
    pte_pthread_mutex_t *mutex, int try_only, const struct timespec *absolute)
{
    struct pte_thread *current;
    uintptr_t state;
    uint32_t owner;

    if (mutex == NULL)
        return EINVAL;
    current = pte_thread_current_record();
    if (current == NULL)
        return EAGAIN;
    owner = pte_thread_owner(current);
    state = pte_mutex_load(mutex);
    while (pte_mutex_is_free(state)) {
        if (pte_mutex_enter(mutex, &state, pte_mutex_taken(state, owner)))
            return 0;
    }
    if (!pte_mutex_is_locked(state))
        return EINVAL;
    if (pte_mutex_owner(state) == owner &&
        pte_mutex_type(state) == PTE_PTHREAD_MUTEX_RECURSIVE)
        return pte_mutex_relock(mutex, state);
    if (try_only != 0)
        return EBUSY;
    if (pte_mutex_owner(state) == owner &&
        pte_mutex_type(state) == PTE_PTHREAD_MUTEX_ERRORCHECK)
        return EDEADLK;
    return pte_mutex_contend(mutex, current, state, absolute);
}

/* Releases a mutex that has waiters, and picks the one to wake. */
static void pte_mutex_release(pte_pthread_mutex_t *mutex, int type)
{
    struct pte_lot *lot = pte_lot_lock(mutex);
    struct pte_waiter *waiter = pte_lot_first(lot, mutex);
    struct pte_wakes wakes;
    int more;

    wakes.count = 0U;
    if (waiter == NULL) {
        pte_mutex_store(mutex, pte_mutex_unlocked(type));
    } else {
        pte_wait_queue_remove(&lot->waiters, waiter);
        more = pte_lot_first(lot, mutex) != NULL;
        if (waiter->kind == PTE_WAITER_URGENT) {
            pte_mutex_store(
                mutex,
                pte_mutex_locked(type, pte_thread_owner(waiter->thread)) |
                    (more != 0 ? (uintptr_t)PTE_MUTEX_WAITERS : 0U));
            pte_park_grant(waiter, 0, &wakes);
        } else {
            pte_mutex_store(mutex, pte_mutex_free(type, more));
            pte_park_grant(waiter, PTE_GRANT_COMPETE, &wakes);
        }
    }
    pte_lot_unlock(lot);
    pte_park_send(&wakes);
}

/*
 * Queues a thread that was just signaled for the mutex its signaler holds,
 * instead of waking it up only to block again.  Returns zero if the calling
 * thread does not hold the mutex.
 */
int pte_mutex_adopt_waiter(pte_pthread_mutex_t *mutex,
                           const struct pte_thread *current,
                           struct pte_waiter *waiter)
{
    uintptr_t state = pte_mutex_load(mutex);
    struct pte_lot *lot;

    if (!pte_mutex_is_locked(state) ||
        pte_mutex_owner(state) != pte_thread_owner(current))
        return 0;
    waiter->owner = mutex;
    waiter->moved = 1;
    lot = pte_lot_lock(mutex);
    while ((state & (uintptr_t)PTE_MUTEX_WAITERS) == 0U &&
           !pte_mutex_change(mutex, &state,
                             state | (uintptr_t)PTE_MUTEX_WAITERS))
        continue;
    pte_wait_queue_append(&lot->waiters, waiter);
    pte_lot_unlock(lot);
    return 1;
}

/* Reports the hold that the calling thread may release, or why it may not. */
static int pte_mutex_check_owner(const pte_pthread_mutex_t *mutex,
                                 uintptr_t *result)
{
    struct pte_thread *current;
    uintptr_t state;

    if (mutex == NULL)
        return EINVAL;
    state = pte_mutex_load(mutex);
    if (pte_mutex_is_free(state))
        return EPERM;
    if (!pte_mutex_is_locked(state))
        return EINVAL;
    *result = state;
    if (pte_mutex_type(state) == PTE_PTHREAD_MUTEX_NORMAL)
        return 0;
    current = pte_thread_current_record();
    if (current == NULL)
        return EAGAIN;
    return pte_mutex_owner(state) == pte_thread_owner(current) ? 0 : EPERM;
}

__attribute__((noinline)) static int pte_mutex_leave(
    pte_pthread_mutex_t *mutex)
{
    uintptr_t state;
    int error = pte_mutex_check_owner(mutex, &state);

    if (error == EPERM &&
        pte_mutex_type(pte_mutex_load(mutex)) == PTE_PTHREAD_MUTEX_NORMAL)
        return 0;
    if (error != 0)
        return error;
    for (;;) {
        uintptr_t desired;

        if ((state & (uintptr_t)PTE_MUTEX_DEPTH_MASK) != 0U) {
            desired = state - 1U;
        } else if ((state & (uintptr_t)PTE_MUTEX_WAITERS) != 0U) {
            pte_mutex_release(mutex, pte_mutex_type(state));
            return 0;
        } else {
            desired = pte_mutex_unlocked(pte_mutex_type(state));
        }
        if (pte_mutex_change(mutex, &state, desired))
            return 0;
    }
}

int PTE_API(pthread_mutexattr_init)(pte_pthread_mutexattr_t *attr)
{
    struct pte_mutex_attr *object;

    if (attr == NULL)
        return EINVAL;
    object = malloc(sizeof(*object));
    if (object == NULL)
        return ENOMEM;
    object->magic = PTE_MUTEX_ATTR_MAGIC;
    object->type = PTE_PTHREAD_MUTEX_NORMAL;
    object->pshared = PTE_PTHREAD_PROCESS_PRIVATE;
    *attr = object;
    return 0;
}

int PTE_API(pthread_mutexattr_destroy)(pte_pthread_mutexattr_t *attr)
{
    struct pte_mutex_attr *object;
    int error = pte_mutexattr_validate(attr, &object);

    if (error != 0)
        return error;
    object->magic = 0;
    free(object);
    *attr = NULL;
    return 0;
}

int PTE_API(pthread_mutexattr_getpshared)(
    const pte_pthread_mutexattr_t *attr, int *pshared)
{
    struct pte_mutex_attr *object;
    int error;

    if (pshared == NULL)
        return EINVAL;
    error = pte_mutexattr_validate(attr, &object);
    if (error != 0)
        return error;
    *pshared = object->pshared;
    return 0;
}

int PTE_API(pthread_mutexattr_setpshared)(pte_pthread_mutexattr_t *attr,
                                          int pshared)
{
    struct pte_mutex_attr *object;
    int error;

    if (pte_pshared_is_valid(pshared) == 0)
        return EINVAL;
    error = pte_mutexattr_validate(attr, &object);
    if (error != 0)
        return error;
    object->pshared = pshared;
    return 0;
}

int PTE_API(pthread_mutexattr_gettype)(const pte_pthread_mutexattr_t *attr,
                                       int *type)
{
    struct pte_mutex_attr *object;
    int error;

    if (type == NULL)
        return EINVAL;
    error = pte_mutexattr_validate(attr, &object);
    if (error != 0)
        return error;
    *type = object->type;
    return 0;
}

int PTE_API(pthread_mutexattr_settype)(pte_pthread_mutexattr_t *attr,
                                       int type)
{
    struct pte_mutex_attr *object;
    int error = pte_mutexattr_validate(attr, &object);

    if (error != 0)
        return error;
    if (type != PTE_PTHREAD_MUTEX_NORMAL &&
        type != PTE_PTHREAD_MUTEX_RECURSIVE &&
        type != PTE_PTHREAD_MUTEX_ERRORCHECK)
        return EINVAL;
    object->type = type;
    return 0;
}

int PTE_API(pthread_mutexattr_getkind_np)(
    const pte_pthread_mutexattr_t *attr, int *kind)
{
    return PTE_API(pthread_mutexattr_gettype)(attr, kind);
}

int PTE_API(pthread_mutexattr_setkind_np)(pte_pthread_mutexattr_t *attr,
                                          int kind)
{
    return PTE_API(pthread_mutexattr_settype)(attr, kind);
}

int PTE_API(pthread_mutex_init)(pte_pthread_mutex_t *mutex,
                                const pte_pthread_mutexattr_t *attr)
{
    struct pte_mutex_attr *attributes;
    int type = PTE_PTHREAD_MUTEX_NORMAL;

    if (mutex == NULL)
        return EINVAL;
    if (attr != NULL) {
        int error = pte_mutexattr_validate(attr, &attributes);

        if (error != 0)
            return error;
        type = attributes->type;
    }
    pte_mutex_store(mutex, pte_mutex_unlocked(type));
    return 0;
}

int PTE_API(pthread_mutex_destroy)(pte_pthread_mutex_t *mutex)
{
    uintptr_t state;

    if (mutex == NULL)
        return EINVAL;
    state = pte_mutex_load(mutex);
    do {
        if (pte_mutex_is_locked(state))
            return EBUSY;
        if (!pte_mutex_is_unlocked(state))
            return EINVAL;
    } while (!pte_mutex_change(mutex, &state, 0U));
    return 0;
}

int PTE_API(pthread_mutex_lock)(pte_pthread_mutex_t *mutex)
{
    if (pte_mutex_try_quickly(mutex) != 0)
        return 0;
    return pte_mutex_acquire(mutex, 0, NULL);
}

int PTE_API(pthread_mutex_trylock)(pte_pthread_mutex_t *mutex)
{
    if (pte_mutex_try_quickly(mutex) != 0)
        return 0;
    return pte_mutex_acquire(mutex, 1, NULL);
}

int PTE_API(pthread_mutex_timedlock)(pte_pthread_mutex_t *mutex,
                                     const struct timespec *absolute)
{
    /* As in VitaSDK's library, NULL means no deadline at all. */
    if (absolute != NULL && pte_timespec_validate(absolute) != 0)
        return EINVAL;
    return pte_mutex_acquire(mutex, 0, absolute);
}

int PTE_API(pthread_mutex_unlock)(pte_pthread_mutex_t *mutex)
{
    if (pte_mutex_leave_quickly(mutex) != 0)
        return 0;
    return pte_mutex_leave(mutex);
}

int pte_mutex_wait_validate(const pte_pthread_mutex_t *mutex)
{
    uintptr_t state;
    int error = pte_mutex_check_owner(mutex, &state);

    if (error != 0)
        return error;
    /* Waiting would keep a recursively held mutex locked forever. */
    return (state & (uintptr_t)PTE_MUTEX_DEPTH_MASK) == 0U ? 0 : EINVAL;
}

int pte_mutex_wait_unlock(pte_pthread_mutex_t *mutex)
{
    return pte_mutex_leave(mutex);
}

int pte_mutex_wait_reacquire(pte_pthread_mutex_t *mutex)
{
    return pte_mutex_acquire(mutex, 0, NULL);
}
