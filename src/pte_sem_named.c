#include "pte_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/*
 * Named semaphores, within the one process that a Vita title has.  A name stays
 * until sem_unlink removes it, and the semaphore until nobody has it open.
 */
struct pte_named_sem {
    struct pte_named_sem *next;
    /* What sem_open returns the address of. */
    pte_sem_t sem;
    unsigned int opens;
    int unlinked;
    char name[];
};

enum {
    PTE_SEM_NAME_MAX = 255
};

static struct pte_tiny_lock pte_named_sem_lock;
static struct pte_named_sem *pte_named_sems;

static int pte_named_sem_fail(int error)
{
    errno = error;
    return -1;
}

/* With the lock held. */
static struct pte_named_sem *pte_named_sem_find(const char *name)
{
    struct pte_named_sem *entry = pte_named_sems;

    while (entry != NULL &&
           (entry->unlinked != 0 || strcmp(entry->name, name) != 0))
        entry = entry->next;
    return entry;
}

/* With the lock held.  Returns the entry if it has no use any more. */
static struct pte_named_sem *pte_named_sem_retire(struct pte_named_sem *entry)
{
    struct pte_named_sem **link = &pte_named_sems;

    if (entry->unlinked == 0 || entry->opens != 0U)
        return NULL;
    while (*link != entry)
        link = &(*link)->next;
    *link = entry->next;
    return entry;
}

static void pte_named_sem_free(struct pte_named_sem *entry)
{
    if (entry == NULL)
        return;
    (void)PTE_API(sem_destroy)(&entry->sem);
    free(entry);
}

static struct pte_named_sem *pte_named_sem_create(const char *name,
                                                  size_t length,
                                                  unsigned int value)
{
    struct pte_named_sem *entry = malloc(sizeof(*entry) + length + 1U);

    if (entry == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    if (PTE_API(sem_init)(&entry->sem, 0, value) != 0) {
        free(entry);
        return NULL;
    }
    entry->opens = 1U;
    entry->unlinked = 0;
    memcpy(entry->name, name, length + 1U);
    return entry;
}

pte_sem_t *PTE_API(sem_open)(const char *name, int oflag, ...)
{
    struct pte_named_sem *created = NULL;
    struct pte_named_sem *entry;
    unsigned int value = 0U;
    size_t length;

    if (name == NULL || *name == '\0') {
        errno = EINVAL;
        return PTE_SEM_FAILED;
    }
    length = strlen(name);
    if (length > (size_t)PTE_SEM_NAME_MAX) {
        errno = ENAMETOOLONG;
        return PTE_SEM_FAILED;
    }
    if ((oflag & O_CREAT) != 0) {
        va_list arguments;

        va_start(arguments, oflag);
        /* The mode, which has no meaning without users. */
        (void)va_arg(arguments, unsigned int);
        value = va_arg(arguments, unsigned int);
        va_end(arguments);
    }

    /* The second time around there is a new one to add, if still needed. */
    for (;;) {
        pte_tiny_lock(&pte_named_sem_lock);
        entry = pte_named_sem_find(name);
        if (entry != NULL &&
            (oflag & (O_CREAT | O_EXCL)) != (O_CREAT | O_EXCL)) {
            ++entry->opens;
            pte_tiny_unlock(&pte_named_sem_lock);
            pte_named_sem_free(created);
            return &entry->sem;
        }
        if (entry == NULL && created != NULL) {
            created->next = pte_named_sems;
            pte_named_sems = created;
            pte_tiny_unlock(&pte_named_sem_lock);
            return &created->sem;
        }
        pte_tiny_unlock(&pte_named_sem_lock);
        if (entry != NULL || (oflag & O_CREAT) == 0) {
            pte_named_sem_free(created);
            errno = entry == NULL ? ENOENT : EEXIST;
            return PTE_SEM_FAILED;
        }
        created = pte_named_sem_create(name, length, value);
        if (created == NULL)
            return PTE_SEM_FAILED;
    }
}

int PTE_API(sem_close)(pte_sem_t *sem)
{
    struct pte_named_sem *entry;

    pte_tiny_lock(&pte_named_sem_lock);
    entry = pte_named_sems;
    while (entry != NULL && (&entry->sem != sem || entry->opens == 0U))
        entry = entry->next;
    if (entry == NULL) {
        pte_tiny_unlock(&pte_named_sem_lock);
        return pte_named_sem_fail(EINVAL);
    }
    --entry->opens;
    entry = pte_named_sem_retire(entry);
    pte_tiny_unlock(&pte_named_sem_lock);
    pte_named_sem_free(entry);
    return 0;
}

int PTE_API(sem_unlink)(const char *name)
{
    struct pte_named_sem *entry;

    if (name == NULL)
        return pte_named_sem_fail(EINVAL);
    if (strlen(name) > (size_t)PTE_SEM_NAME_MAX)
        return pte_named_sem_fail(ENAMETOOLONG);
    pte_tiny_lock(&pte_named_sem_lock);
    entry = pte_named_sem_find(name);
    if (entry == NULL) {
        pte_tiny_unlock(&pte_named_sem_lock);
        return pte_named_sem_fail(ENOENT);
    }
    entry->unlinked = 1;
    entry = pte_named_sem_retire(entry);
    pte_tiny_unlock(&pte_named_sem_lock);
    pte_named_sem_free(entry);
    return 0;
}
