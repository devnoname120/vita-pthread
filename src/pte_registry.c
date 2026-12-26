#include "pte_internal.h"

#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum {
    PTE_ADOPTED_REAP_MINIMUM = 16
};

enum {
    PTE_TOKEN_SLOT_BITS = 10,
    PTE_TOKEN_SLOT_MASK = (1U << PTE_TOKEN_SLOT_BITS) - 1U,
    PTE_TOKEN_GENERATION_BITS = 32 - PTE_TOKEN_SLOT_BITS,
    PTE_TOKEN_GENERATION_MASK =
        (1U << PTE_TOKEN_GENERATION_BITS) - 1U,
    PTE_REGISTRY_CAPACITY = PTE_TOKEN_SLOT_MASK
};

struct pte_registry_slot {
    struct pte_thread *record;
    uint32_t generation;
};

static struct pte_registry_slot pte_registry[PTE_REGISTRY_CAPACITY];
static size_t pte_adopted_count;
static size_t pte_adopted_reap_at = PTE_ADOPTED_REAP_MINIMUM;

static int pte_registry_lock(void)
{
    int result = pte_os_mutex_lock(pte_runtime_registry_mutex(), 1, NULL);

    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_registry_unlock(void)
{
    (void)pte_os_mutex_unlock(pte_runtime_registry_mutex(), 1);
}

static uint32_t pte_next_generation(uint32_t generation)
{
    generation = (generation + 1U) & PTE_TOKEN_GENERATION_MASK;
    return generation == 0U ? 1U : generation;
}

static pte_pthread_t pte_make_token(size_t slot, uint32_t generation)
{
    return (pte_pthread_t)((generation << PTE_TOKEN_SLOT_BITS) |
                           ((uint32_t)slot + 1U));
}

static int pte_decode_token(pte_pthread_t token, size_t *slot,
                            uint32_t *generation)
{
    uint32_t encoded_slot = token & PTE_TOKEN_SLOT_MASK;
    uint32_t encoded_generation = token >> PTE_TOKEN_SLOT_BITS;

    if (encoded_slot == 0U || encoded_generation == 0U)
        return ESRCH;
    *slot = (size_t)(encoded_slot - 1U);
    *generation = encoded_generation;
    return 0;
}

static void pte_thread_record_destroy(struct pte_thread *record)
{
    pte_tsd_discard(record);
    pte_emutls_discard(record);
    pte_rwlock_discard_holds(record);
    if (record->park_event > 0)
        (void)pte_os_event_delete(record->park_event);
    free(record);
}

struct pte_thread *pte_thread_record_create(pte_os_uid_t os_thread,
                                            int adopted)
{
    struct pte_thread *record;

    if (pte_runtime_ensure() != 0)
        return NULL;

    record = calloc(1, sizeof(*record));
    if (record == NULL)
        return NULL;

    atomic_init(&record->references, 1U);
    atomic_init(&record->removed, 0);
    atomic_init(&record->lifecycle, PTE_THREAD_NEW);
    record->os_thread = os_thread;
    record->adopted = adopted != 0;
    record->detached = adopted != 0;
    record->sched_policy = PTE_SCHED_OTHER;
    record->sched_priority = PTE_PTHREAD_PRIORITY_DEFAULT;
    record->cancel_state = PTE_PTHREAD_CANCEL_ENABLE;
    record->cancel_type = PTE_PTHREAD_CANCEL_DEFERRED;
    record->unwind_reason = PTE_UNWIND_NORMAL;

    record->park_event = pte_os_event_create("pte-park", 0);
    if (record->park_event < 0) {
        free(record);
        return NULL;
    }
    return record;
}

void pte_thread_record_retain(struct pte_thread *record)
{
    (void)atomic_fetch_add_explicit(&record->references, 1U,
                                    memory_order_relaxed);
}

void pte_thread_record_release(struct pte_thread *record)
{
    if (record != NULL &&
        atomic_fetch_sub_explicit(&record->references, 1U,
                                  memory_order_acq_rel) == 1U)
        pte_thread_record_destroy(record);
}

static int pte_registry_publish_locked(struct pte_thread *record,
                                       pte_pthread_t *token)
{
    size_t slot;

    for (slot = 0; slot < PTE_REGISTRY_CAPACITY; ++slot) {
        struct pte_registry_slot *entry = &pte_registry[slot];

        if (entry->record != NULL)
            continue;
        if (entry->generation == 0U)
            entry->generation = 1U;

        record->token = pte_make_token(slot, entry->generation);
        record->mutex_held = pte_mutex_held_by(record->token);
        atomic_store_explicit(&record->removed, 0, memory_order_relaxed);
        pte_thread_record_retain(record);
        entry->record = record;
        if (record->adopted != 0)
            ++pte_adopted_count;
        *token = record->token;
        return 0;
    }
    return EAGAIN;
}

static struct pte_thread *pte_registry_clear_slot_locked(
    struct pte_registry_slot *entry)
{
    struct pte_thread *record = entry->record;

    entry->record = NULL;
    entry->generation = pte_next_generation(entry->generation);
    atomic_store_explicit(&record->removed, 1, memory_order_release);
    if (record->adopted != 0)
        --pte_adopted_count;
    return record;
}

/*
 * Reclaims the records of foreign threads that no longer exist.
 *
 * Nothing announces that a raw SCE thread ended without pthread_exit, so its
 * record, two kernel objects, and registry slot would otherwise stay forever.
 * The threshold doubles with the survivors, which keeps the cost per adoption
 * constant however many foreign threads are alive.
 */
static void pte_registry_reap_adopted(int force)
{
    struct pte_thread *dead = NULL;
    size_t slot;

    if (pte_registry_lock() != 0)
        return;
    if (force == 0 && pte_adopted_count < pte_adopted_reap_at) {
        pte_registry_unlock();
        return;
    }
    for (slot = 0; slot < PTE_REGISTRY_CAPACITY; ++slot) {
        struct pte_thread *record = pte_registry[slot].record;
        struct pte_os_thread_info info;

        if (record == NULL || record->adopted == 0 ||
            pte_os_thread_get_info(record->os_thread, &info) !=
                PTE_OS_ERROR_NOT_FOUND)
            continue;
        (void)pte_registry_clear_slot_locked(&pte_registry[slot]);
        record->reap_next = dead;
        dead = record;
    }
    pte_adopted_reap_at = pte_adopted_count * 2U;
    if (pte_adopted_reap_at < (size_t)PTE_ADOPTED_REAP_MINIMUM)
        pte_adopted_reap_at = PTE_ADOPTED_REAP_MINIMUM;
    pte_registry_unlock();
    while (dead != NULL) {
        struct pte_thread *next = dead->reap_next;

        pte_thread_record_release(dead);
        dead = next;
    }
}

int pte_registry_publish(struct pte_thread *record, pte_pthread_t *token)
{
    int result;

    if (record == NULL || token == NULL)
        return EINVAL;
    *token = 0;
    if (record->token != 0U ||
        atomic_load_explicit(&record->removed, memory_order_acquire) != 0)
        return EINVAL;
    result = pte_runtime_ensure();
    if (result != 0)
        return result;
    result = pte_registry_lock();
    if (result != 0)
        return result;
    result = pte_registry_publish_locked(record, token);
    pte_registry_unlock();
    if (result == EAGAIN) {
        pte_registry_reap_adopted(1);
        result = pte_registry_lock();
        if (result != 0)
            return result;
        result = pte_registry_publish_locked(record, token);
        pte_registry_unlock();
    }
    return result;
}

int pte_registry_lookup(pte_pthread_t token, struct pte_thread **record)
{
    size_t slot;
    uint32_t generation;
    struct pte_registry_slot *entry;
    int result;

    if (record == NULL)
        return EINVAL;
    *record = NULL;
    result = pte_decode_token(token, &slot, &generation);
    if (result != 0)
        return result;
    result = pte_runtime_ensure();
    if (result != 0)
        return result;
    result = pte_registry_lock();
    if (result != 0)
        return result;

    entry = &pte_registry[slot];
    if (entry->record == NULL || entry->generation != generation ||
        atomic_load_explicit(&entry->record->removed,
                             memory_order_acquire) != 0) {
        pte_registry_unlock();
        return ESRCH;
    }

    pte_thread_record_retain(entry->record);
    *record = entry->record;
    pte_registry_unlock();
    return 0;
}

int pte_registry_reap_token(pte_pthread_t token)
{
    size_t slot;
    uint32_t generation;
    struct pte_registry_slot *entry;
    struct pte_thread *record;
    int result;

    result = pte_decode_token(token, &slot, &generation);
    if (result != 0)
        return result;
    result = pte_runtime_ensure();
    if (result != 0)
        return result;
    result = pte_registry_lock();
    if (result != 0)
        return result;

    entry = &pte_registry[slot];
    if (entry->record == NULL || entry->generation != generation) {
        pte_registry_unlock();
        return ESRCH;
    }

    record = pte_registry_clear_slot_locked(entry);
    pte_registry_unlock();
    pte_thread_record_release(record);
    return 0;
}

size_t pte_registry_live_count(void)
{
    size_t slot;
    size_t count = 0;

    if (pte_runtime_ensure() != 0 || pte_registry_lock() != 0)
        return 0;
    for (slot = 0; slot < PTE_REGISTRY_CAPACITY; ++slot) {
        if (pte_registry[slot].record != NULL)
            ++count;
    }
    pte_registry_unlock();
    return count;
}

static int pte_identity_matches(const struct pte_thread *record,
                                const struct pte_os_thread_info *identity)
{
    return record->adopted != 0 && record->os_thread == identity->uid &&
           record->identity.entry == identity->entry &&
           record->identity.stack_base == identity->stack_base &&
           record->identity.stack_size == identity->stack_size;
}

static struct pte_thread *pte_find_adopted_locked(
    const struct pte_os_thread_info *identity)
{
    size_t slot;

    for (slot = 0; slot < PTE_REGISTRY_CAPACITY; ++slot) {
        struct pte_thread *record = pte_registry[slot].record;

        if (record != NULL && pte_identity_matches(record, identity))
            return record;
    }
    return NULL;
}

struct pte_thread *pte_thread_find_current(void)
{
    struct pte_thread *cached = pte_os_thread_cache_get();
    struct pte_os_thread_info identity;
    struct pte_thread *candidate;
    struct pte_thread *record;
    pte_pthread_t token;
    pte_os_uid_t self;
    int result;

    if (cached != NULL)
        return cached;
    if (pte_runtime_ensure() != 0)
        return NULL;

    self = pte_os_thread_current();
    if (self < 0)
        return NULL;
    memset(&identity, 0, sizeof(identity));
    if (pte_os_thread_get_info(self, &identity) != PTE_OS_OK)
        return NULL;

    pte_registry_reap_adopted(0);
    candidate = pte_thread_record_create(self, 1);
    if (candidate == NULL) {
        pte_registry_reap_adopted(1);
        candidate = pte_thread_record_create(self, 1);
    }
    if (candidate == NULL)
        return NULL;
    candidate->identity = identity;
    candidate->affinity = identity.affinity;
    if (identity.priority >= 128 && identity.priority <= 191)
        candidate->sched_priority = 319 - identity.priority;
    atomic_store_explicit(&candidate->lifecycle, PTE_THREAD_RUNNING,
                          memory_order_release);

    result = pte_registry_lock();
    if (result != 0) {
        pte_thread_record_release(candidate);
        return NULL;
    }

    record = pte_find_adopted_locked(&identity);
    if (record == NULL) {
        result = pte_registry_publish_locked(candidate, &token);
        if (result == 0)
            record = candidate;
    }
    pte_registry_unlock();

    if (record == NULL) {
        pte_thread_record_release(candidate);
        return NULL;
    }
    pte_thread_record_release(candidate);

    pte_os_thread_cache_set(record);
    return record;
}

pte_pthread_t PTE_API(pthread_self)(void)
{
    struct pte_thread *record = pte_thread_current_record();

    return record == NULL ? 0U : record->token;
}
