#include "pte_internal.h"

#include <errno.h>
#include <stdint.h>

/*
 * The handle is the lock: PTHREAD_SPINLOCK_INITIALIZER while free, or the
 * owner's identity while held.
 *
 * SCE schedules by strict priority, so a waiter that only spins would starve a
 * lower-priority holder on its own core forever.  Waiters therefore sleep
 * between short bursts, for longer the longer the lock stays held.
 */
enum {
    PTE_SPIN_BURST = 64,
    PTE_SPIN_MAX_DELAY_US = 128
};

#define PTE_SPIN_FREE (~(uintptr_t)0)

static int pte_spin_is_held(uintptr_t state)
{
    return (state & ~(uintptr_t)PTE_HANDLE_LOCKED_MASK) ==
           (uintptr_t)PTE_HANDLE_LOCKED;
}

/* EBUSY and EDEADLK tell someone else's hold from the caller's own. */
static int pte_spin_attempt(pte_pthread_spinlock_t *spin, uintptr_t held)
{
    pte_pthread_spinlock_t expected = PTE_PTHREAD_SPINLOCK_INITIALIZER;

    if (__atomic_compare_exchange_n(spin, &expected,
                                    (pte_pthread_spinlock_t)held, 0,
                                    __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return 0;
    if ((uintptr_t)expected == held)
        return EDEADLK;
    return pte_spin_is_held((uintptr_t)expected) ? EBUSY : EINVAL;
}

static int pte_spin_identify(const pte_pthread_spinlock_t *spin,
                             uintptr_t *held)
{
    struct pte_thread *current;

    if (spin == NULL)
        return EINVAL;
    current = pte_thread_current_record();
    if (current == NULL)
        return EAGAIN;
    *held = (uintptr_t)PTE_HANDLE_LOCKED |
            (uintptr_t)pte_thread_owner(current);
    return 0;
}

int PTE_API(pthread_spin_init)(pte_pthread_spinlock_t *spin, int pshared)
{
    if (spin == NULL)
        return EINVAL;
    if (pte_pshared_is_valid(pshared) == 0)
        return EINVAL;
    __atomic_store_n(spin, PTE_PTHREAD_SPINLOCK_INITIALIZER,
                     __ATOMIC_RELEASE);
    return 0;
}

int PTE_API(pthread_spin_destroy)(pte_pthread_spinlock_t *spin)
{
    pte_pthread_spinlock_t expected = PTE_PTHREAD_SPINLOCK_INITIALIZER;

    if (spin == NULL)
        return EINVAL;
    if (__atomic_compare_exchange_n(spin, &expected, NULL, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return 0;
    return pte_spin_is_held((uintptr_t)expected) ? EBUSY : EINVAL;
}

int PTE_API(pthread_spin_trylock)(pte_pthread_spinlock_t *spin)
{
    uintptr_t held;
    int error = pte_spin_identify(spin, &held);

    if (error != 0)
        return error;
    error = pte_spin_attempt(spin, held);
    return error == EDEADLK ? EBUSY : error;
}

int PTE_API(pthread_spin_lock)(pte_pthread_spinlock_t *spin)
{
    uint32_t delay = 1U;
    uintptr_t held;
    int error = pte_spin_identify(spin, &held);

    if (error != 0)
        return error;
    for (;;) {
        int attempt;

        for (attempt = 0; attempt < PTE_SPIN_BURST; ++attempt) {
            error = pte_spin_attempt(spin, held);
            if (error != EBUSY)
                return error;
            pte_cpu_relax();
        }
        if (pte_os_delay_us(delay) != PTE_OS_OK)
            return EIO;
        if (delay < (uint32_t)PTE_SPIN_MAX_DELAY_US)
            delay *= 2U;
    }
}

/* As on most systems, any thread may release the lock, and releasing a free one
 * does nothing. */
int PTE_API(pthread_spin_unlock)(pte_pthread_spinlock_t *spin)
{
    pte_pthread_spinlock_t expected;

    if (spin == NULL)
        return EINVAL;
    expected = __atomic_load_n(spin, __ATOMIC_RELAXED);
    while (pte_spin_is_held((uintptr_t)expected)) {
        if (__atomic_compare_exchange_n(spin, &expected,
                                        PTE_PTHREAD_SPINLOCK_INITIALIZER, 0,
                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED))
            return 0;
    }
    return (uintptr_t)expected == PTE_SPIN_FREE ? 0 : EINVAL;
}
