#include "pte_internal.h"

#include <errno.h>
#include <string.h>

/*
 * The kernel takes a thread's name when it creates it, and offers no way to
 * change it.  The name set here is therefore only known to
 * pthread_getname_np; crash dumps keep showing the one from pthread_create.
 */
int PTE_API(pthread_setname_np)(pte_pthread_t thread, const char *name)
{
    struct pte_thread *record;
    size_t length;
    int result;

    if (name == NULL)
        return EINVAL;
    length = strlen(name);
    if (length >= (size_t)PTE_THREAD_NAME_SIZE)
        return ERANGE;
    result = pte_registry_lookup(thread, &record);
    if (result != 0)
        return result;
    pte_tiny_lock(&record->lock);
    memcpy(record->name, name, length + 1U);
    pte_tiny_unlock(&record->lock);
    pte_thread_record_release(record);
    return 0;
}

int PTE_API(pthread_getname_np)(pte_pthread_t thread, char *name, size_t size)
{
    char copy[PTE_THREAD_NAME_SIZE];
    struct pte_thread *record;
    size_t length;
    int result;

    if (name == NULL)
        return EINVAL;
    result = pte_registry_lookup(thread, &record);
    if (result != 0)
        return result;
    pte_tiny_lock(&record->lock);
    memcpy(copy, record->name, sizeof(copy));
    pte_tiny_unlock(&record->lock);
    pte_thread_record_release(record);
    length = strlen(copy);
    if (length >= size)
        return ERANGE;
    memcpy(name, copy, length + 1U);
    return 0;
}
