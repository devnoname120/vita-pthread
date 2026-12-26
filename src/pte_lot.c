#include "pte_internal.h"

#include <stdint.h>

/*
 * Waiters parked by the address of the object they block on.
 *
 * Mutexes and rwlocks keep their whole state in the public handle, so they
 * have nowhere to store a queue.  Contended threads queue here instead, and an
 * uncontended object owns no heap block and no kernel object.  That matters
 * beyond speed: C++ constructs std::mutex from the static initializer and
 * never destroys it, so anything allocated for one would leak.
 *
 * Unrelated objects may share a lot, so its lock covers only list operations.
 */

static struct pte_lot pte_lots[PTE_LOT_COUNT];

struct pte_lot *pte_lot_lock(const void *address)
{
    uintptr_t key = (uintptr_t)address >> 2;
    struct pte_lot *lot;

    key ^= (key >> 6) ^ (key >> 12);
    lot = &pte_lots[key % (uintptr_t)PTE_LOT_COUNT];
    pte_tiny_lock(&lot->lock);
    return lot;
}

void pte_lot_unlock(struct pte_lot *lot)
{
    pte_tiny_unlock(&lot->lock);
}

struct pte_waiter *pte_lot_first(const struct pte_lot *lot,
                                 const void *address)
{
    struct pte_waiter *waiter = lot->waiters.head;

    while (waiter != NULL && waiter->owner != address)
        waiter = waiter->next;
    return waiter;
}

size_t pte_lot_waiter_count(const void *address)
{
    struct pte_lot *lot = pte_lot_lock(address);
    struct pte_waiter *waiter;
    size_t count = 0U;

    for (waiter = lot->waiters.head; waiter != NULL; waiter = waiter->next) {
        if (waiter->owner == address)
            ++count;
    }
    pte_lot_unlock(lot);
    return count;
}
