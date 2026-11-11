#include "pte_internal.h"

#include <errno.h>
#include <stdlib.h>

static struct pte_key pte_keys[PTE_PTHREAD_KEYS_MAX];
static size_t pte_key_count;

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

static struct pte_key *pte_key_find_locked(pte_pthread_key_t key)
{
    size_t index;

    for (index = 0; index < pte_key_count; ++index) {
        if (&pte_keys[index] == key)
            return &pte_keys[index];
    }
    return NULL;
}

static struct pte_key *pte_key_validate_locked(pte_pthread_key_t key)
{
    struct pte_key *object = pte_key_find_locked(key);

    if (object == NULL || object->magic != PTE_KEY_MAGIC ||
        object->active == 0)
        return NULL;
    return object;
}

static struct pte_tsd_assoc *pte_tsd_find(
    struct pte_thread *record, struct pte_key *key,
    struct pte_tsd_assoc **previous)
{
    struct pte_tsd_assoc *prior = NULL;
    struct pte_tsd_assoc *assoc = record->tsd;

    while (assoc != NULL) {
        if (assoc->key == key)
            break;
        prior = assoc;
        assoc = assoc->next;
    }
    if (previous != NULL)
        *previous = prior;
    return assoc;
}

int PTE_API(pthread_key_create)(pte_pthread_key_t *key,
                                void (*destructor)(void *))
{
    struct pte_key *object;
    int error;

    if (key == NULL)
        return EINVAL;
    *key = NULL;
    error = pte_key_lock();
    if (error != 0)
        return error;
    if (pte_key_count == PTE_PTHREAD_KEYS_MAX) {
        pte_key_unlock();
        return EAGAIN;
    }
    object = &pte_keys[pte_key_count];
    object->magic = PTE_KEY_MAGIC;
    object->id = (unsigned int)pte_key_count + 1U;
    object->active = 1;
    object->destructor = destructor;
    ++pte_key_count;
    *key = object;
    pte_key_unlock();
    return 0;
}

int PTE_API(pthread_key_delete)(pte_pthread_key_t key)
{
    struct pte_key *object;
    int error = pte_key_lock();

    if (error != 0)
        return error;
    object = pte_key_validate_locked(key);
    if (object == NULL) {
        pte_key_unlock();
        return EINVAL;
    }
    object->active = 0;
    object->destructor = NULL;
    pte_key_unlock();
    return 0;
}

int PTE_API(pthread_setspecific)(pte_pthread_key_t key,
                                 const void *value)
{
    struct pte_thread *record = pte_thread_current_record();
    struct pte_key *object;
    struct pte_tsd_assoc *assoc;
    struct pte_tsd_assoc *previous;
    int error;

    if (record == NULL)
        return EAGAIN;
    error = pte_key_lock();
    if (error != 0)
        return error;
    object = pte_key_validate_locked(key);
    if (object == NULL) {
        pte_key_unlock();
        return EINVAL;
    }
    assoc = pte_tsd_find(record, object, &previous);
    if (value == NULL) {
        if (assoc != NULL) {
            if (previous == NULL)
                record->tsd = assoc->next;
            else
                previous->next = assoc->next;
            free(assoc);
        }
        pte_key_unlock();
        return 0;
    }
    if (assoc != NULL) {
        assoc->value = (void *)value;
        pte_key_unlock();
        return 0;
    }
    assoc = malloc(sizeof(*assoc));
    if (assoc == NULL) {
        pte_key_unlock();
        return ENOMEM;
    }
    assoc->key = object;
    assoc->value = (void *)value;
    assoc->pending_destructor = NULL;
    assoc->next = record->tsd;
    record->tsd = assoc;
    pte_key_unlock();
    return 0;
}

void *PTE_API(pthread_getspecific)(pte_pthread_key_t key)
{
    struct pte_thread *record = pte_thread_current_record();
    struct pte_key *object;
    struct pte_tsd_assoc *assoc;
    void *value = NULL;

    if (record == NULL || pte_key_lock() != 0)
        return NULL;
    object = pte_key_validate_locked(key);
    if (object != NULL) {
        assoc = pte_tsd_find(record, object, NULL);
        if (assoc != NULL)
            value = assoc->value;
    }
    pte_key_unlock();
    return value;
}

static struct pte_tsd_assoc *pte_tsd_collect_pass(
    struct pte_thread *record)
{
    struct pte_tsd_assoc **cursor = &record->tsd;
    struct pte_tsd_assoc *work = NULL;

    while (*cursor != NULL) {
        struct pte_tsd_assoc *assoc = *cursor;
        struct pte_key *key = pte_key_validate_locked(assoc->key);

        *cursor = assoc->next;
        if (key != NULL && key->destructor != NULL &&
            assoc->value != NULL) {
            assoc->pending_destructor = key->destructor;
            assoc->next = work;
            work = assoc;
        } else {
            free(assoc);
        }
    }
    return work;
}

void pte_tsd_run_destructors(struct pte_thread *record)
{
    int pass;

    if (record == NULL)
        return;
    for (pass = 0; pass < PTE_PTHREAD_DESTRUCTOR_ITERATIONS; ++pass) {
        struct pte_tsd_assoc *work;
        int error = pte_key_lock();

        if (error != 0)
            break;
        work = pte_tsd_collect_pass(record);
        pte_key_unlock();
        if (work == NULL)
            break;
        while (work != NULL) {
            struct pte_tsd_assoc *assoc = work;
            void (*destructor)(void *) = assoc->pending_destructor;
            void *value = assoc->value;

            work = assoc->next;
            free(assoc);
            destructor(value);
        }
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
