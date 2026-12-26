#include "pte_internal.h"

#include <errno.h>
#include <stdlib.h>

/*
 * A key is a token rather than an address: slot number in the low byte,
 * generation above it.  Deleted slots are reused, and a value stored under a
 * deleted key can never be read through the key that later occupies its slot.
 *
 * Values belong to one thread and only that thread touches them, so reading
 * and writing them takes no lock.
 */
enum {
    PTE_KEY_SLOT_BITS = 8,
    PTE_KEY_SLOT_MASK = (1 << PTE_KEY_SLOT_BITS) - 1,
    PTE_KEY_GENERATION_MASK = 0xffffff
};

struct pte_key_slot {
    uintptr_t current;
    uint32_t generation;
    void (*destructor)(void *);
};

static struct pte_key_slot pte_key_slots[PTE_PTHREAD_KEYS_MAX];
static size_t pte_key_next_slot;

static int pte_key_lock(void)
{
    int result = pte_runtime_ensure();

    if (result != 0)
        return result;
    result = pte_os_mutex_lock(pte_runtime_key_mutex(), 1, NULL);
    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_key_unlock(void)
{
    (void)pte_os_mutex_unlock(pte_runtime_key_mutex(), 1);
}

static struct pte_key_slot *pte_key_find(pte_pthread_key_t key)
{
    uintptr_t slot = (uintptr_t)key & (uintptr_t)PTE_KEY_SLOT_MASK;

    if (slot == 0U || slot > (uintptr_t)PTE_PTHREAD_KEYS_MAX)
        return NULL;
    if (__atomic_load_n(&pte_key_slots[slot - 1U].current,
                        __ATOMIC_ACQUIRE) != (uintptr_t)key)
        return NULL;
    return &pte_key_slots[slot - 1U];
}

static struct pte_tsd_assoc *pte_tsd_find(struct pte_thread *record,
                                          pte_pthread_key_t key)
{
    struct pte_tsd_assoc *assoc = record->tsd;

    while (assoc != NULL && assoc->key != key)
        assoc = assoc->next;
    return assoc;
}

int PTE_API(pthread_key_create)(pte_pthread_key_t *key,
                                void (*destructor)(void *))
{
    size_t attempt;
    int error;

    if (key == NULL)
        return EINVAL;
    *key = NULL;
    error = pte_key_lock();
    if (error != 0)
        return error;
    error = EAGAIN;
    /* Take slots in turn, so that a stale key stays detectable longest. */
    for (attempt = 0; attempt < (size_t)PTE_PTHREAD_KEYS_MAX; ++attempt) {
        size_t index = pte_key_next_slot;
        struct pte_key_slot *slot = &pte_key_slots[index];
        uintptr_t token;

        pte_key_next_slot = (index + 1U) % (size_t)PTE_PTHREAD_KEYS_MAX;
        if (slot->current != 0U)
            continue;
        slot->generation = (slot->generation + 1U) &
                           (uint32_t)PTE_KEY_GENERATION_MASK;
        if (slot->generation == 0U)
            slot->generation = 1U;
        __atomic_store_n(&slot->destructor, destructor, __ATOMIC_RELEASE);
        token = ((uintptr_t)slot->generation << PTE_KEY_SLOT_BITS) |
                (index + 1U);
        __atomic_store_n(&slot->current, token, __ATOMIC_RELEASE);
        *key = (pte_pthread_key_t)token;
        error = 0;
        break;
    }
    pte_key_unlock();
    return error;
}

int PTE_API(pthread_key_delete)(pte_pthread_key_t key)
{
    struct pte_key_slot *slot;
    int error = pte_key_lock();

    if (error != 0)
        return error;
    slot = pte_key_find(key);
    if (slot != NULL) {
        __atomic_store_n(&slot->current, (uintptr_t)0, __ATOMIC_RELEASE);
    }
    pte_key_unlock();
    return slot != NULL ? 0 : EINVAL;
}

int PTE_API(pthread_setspecific)(pte_pthread_key_t key,
                                 const void *value)
{
    struct pte_thread *record = pte_thread_current_record();
    struct pte_tsd_assoc *assoc;

    if (record == NULL)
        return EAGAIN;
    if (pte_key_find(key) == NULL)
        return EINVAL;
    assoc = pte_tsd_find(record, key);
    if (assoc == NULL) {
        if (value == NULL)
            return 0;
        /* Entries never move or disappear while the thread runs, because its
         * destructors may store values while the list is being walked. */
        for (assoc = record->tsd; assoc != NULL; assoc = assoc->next) {
            if (assoc->value == NULL || pte_key_find(assoc->key) == NULL)
                break;
        }
        if (assoc == NULL) {
            assoc = malloc(sizeof(*assoc));
            if (assoc == NULL)
                return ENOMEM;
            assoc->next = record->tsd;
            record->tsd = assoc;
        }
        assoc->key = key;
        assoc->pass = 0U;
    }
    assoc->value = (void *)value;
    return 0;
}

void *PTE_API(pthread_getspecific)(pte_pthread_key_t key)
{
    struct pte_thread *record = pte_thread_current_record();
    struct pte_tsd_assoc *assoc;

    if (record == NULL || pte_key_find(key) == NULL)
        return NULL;
    assoc = pte_tsd_find(record, key);
    return assoc == NULL ? NULL : assoc->value;
}

/* The destructor to run for this entry now, if any.  The key is checked again
 * after reading the destructor, in case it was deleted or replaced between. */
static void (*pte_tsd_destructor(const struct pte_tsd_assoc *assoc))(void *)
{
    void (*destructor)(void *);
    struct pte_key_slot *slot;

    if (assoc->value == NULL)
        return NULL;
    slot = pte_key_find(assoc->key);
    if (slot == NULL)
        return NULL;
    destructor = __atomic_load_n(&slot->destructor, __ATOMIC_ACQUIRE);
    return pte_key_find(assoc->key) == slot ? destructor : NULL;
}

/*
 * A key becomes NULL right before its own destructor and at no other time.  A
 * destructor must still see every other key, including those that have none:
 * C++ thread_local objects refer to each other this way.
 */
void pte_tsd_run_destructors(struct pte_thread *record)
{
    unsigned int pass;

    if (record == NULL)
        return;
    for (pass = 1U; pass <= (unsigned int)PTE_PTHREAD_DESTRUCTOR_ITERATIONS;
         ++pass) {
        struct pte_tsd_assoc *assoc = record->tsd;
        int called = 0;

        while (assoc != NULL) {
            void (*destructor)(void *) =
                assoc->pass == pass ? NULL : pte_tsd_destructor(assoc);

            if (destructor != NULL) {
                void *value = assoc->value;

                assoc->value = NULL;
                assoc->pass = pass;
                called = 1;
                destructor(value);
            }
            assoc = assoc->next;
        }
        if (called == 0)
            break;
    }
    pte_tsd_discard(record);
}

void pte_tsd_discard(struct pte_thread *record)
{
    struct pte_tsd_assoc *assoc;

    if (record == NULL)
        return;
    assoc = record->tsd;
    record->tsd = NULL;
    while (assoc != NULL) {
        struct pte_tsd_assoc *next = assoc->next;

        free(assoc);
        assoc = next;
    }
}
