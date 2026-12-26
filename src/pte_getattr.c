#include "pte_internal.h"

#include <errno.h>

/* Describes a running thread.  The caller destroys the attributes. */
int PTE_API(pthread_getattr_np)(pte_pthread_t thread, pte_pthread_attr_t *attr)
{
    struct pte_os_thread_info info;
    struct pte_attr *object;
    struct pte_thread *record;
    int result;

    if (attr == NULL)
        return EINVAL;
    result = pte_registry_lookup(thread, &record);
    if (result != 0)
        return result;
    result = pte_os_thread_get_info(record->os_thread, &info);
    if (result != PTE_OS_OK) {
        pte_thread_record_release(record);
        return pte_map_thread_error(result);
    }
    result = PTE_API(pthread_attr_init)(attr);
    if (result != 0) {
        pte_thread_record_release(record);
        return result;
    }
    object = *attr;
    pte_tiny_lock(&record->lock);
    object->detach_state = record->detached != 0
                               ? PTE_PTHREAD_CREATE_DETACHED
                               : PTE_PTHREAD_CREATE_JOINABLE;
    object->sched_policy = record->sched_policy;
    object->sched_param.sched_priority = record->sched_priority;
    if (record->stack_address != NULL) {
        object->stack_address = record->stack_address;
        object->stack_size = record->stack_size;
        object->guard_size = record->guard_size;
    } else {
        object->stack_address = (void *)info.stack_base;
        object->stack_size = info.stack_size;
        /* Always there, whether it was asked for or not. */
        object->guard_size = PTE_OS_GUARD_SIZE;
    }
    pte_tiny_unlock(&record->lock);
    object->stack_provided = 1;
    object->affinity = info.affinity == 0 ? PTE_OS_AFFINITY_USER
                                          : info.affinity;
    pte_thread_record_release(record);
    return 0;
}
