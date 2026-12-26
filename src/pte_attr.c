#include "pte_internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

int pte_attr_find(const pte_pthread_attr_t *attr, struct pte_attr **result)
{
    struct pte_attr *object;

    if (attr == NULL || *attr == NULL)
        return EINVAL;
    object = *attr;
    if (object->magic != PTE_ATTR_MAGIC)
        return EINVAL;
    if (result != NULL)
        *result = object;
    return 0;
}

void pte_attr_set_defaults(struct pte_attr *attr)
{
    memset(attr, 0, sizeof(*attr));
    attr->magic = PTE_ATTR_MAGIC;
    attr->detach_state = PTE_PTHREAD_CREATE_JOINABLE;
    attr->sched_param.sched_priority = PTE_PTHREAD_PRIORITY_DEFAULT;
    attr->sched_policy = PTE_SCHED_OTHER;
    attr->inherit_sched = PTE_PTHREAD_EXPLICIT_SCHED;
    attr->scope = PTE_PTHREAD_SCOPE_SYSTEM;
    attr->stack_size = (size_t)PTE_PTHREAD_STACK_MIN;
    attr->guard_size = PTE_OS_GUARD_SIZE;
}

int pte_attr_copy(const pte_pthread_attr_t *attr, struct pte_attr *result)
{
    struct pte_attr *object;
    int status;

    if (result == NULL)
        return EINVAL;
    if (attr == NULL) {
        pte_attr_set_defaults(result);
        return 0;
    }
    status = pte_attr_find(attr, &object);
    if (status != 0)
        return status;
    *result = *object;
    return 0;
}

int PTE_API(pthread_attr_init)(pte_pthread_attr_t *attr)
{
    struct pte_attr *object;

    if (attr == NULL)
        return EINVAL;
    object = malloc(sizeof(*object));
    if (object == NULL)
        return ENOMEM;
    pte_attr_set_defaults(object);
    *attr = object;
    return 0;
}

int PTE_API(pthread_attr_destroy)(pte_pthread_attr_t *attr)
{
    struct pte_attr *object;
    int status = pte_attr_find(attr, &object);

    if (status != 0)
        return status;
    object->magic = 0;
    free(object);
    *attr = NULL;
    return 0;
}

int PTE_API(pthread_attr_getdetachstate)(const pte_pthread_attr_t *attr,
                                         int *detachstate)
{
    struct pte_attr *object;
    int status;

    if (detachstate == NULL)
        return EINVAL;
    status = pte_attr_find(attr, &object);
    if (status != 0)
        return status;
    *detachstate = object->detach_state;
    return 0;
}

int PTE_API(pthread_attr_setdetachstate)(pte_pthread_attr_t *attr,
                                         int detachstate)
{
    struct pte_attr *object;
    int status = pte_attr_find(attr, &object);

    if (status != 0)
        return status;
    if (detachstate != PTE_PTHREAD_CREATE_DETACHED &&
        detachstate != PTE_PTHREAD_CREATE_JOINABLE)
        return EINVAL;
    object->detach_state = detachstate;
    return 0;
}

int PTE_API(pthread_attr_getstackaddr)(const pte_pthread_attr_t *attr,
                                       void **stackaddr)
{
    struct pte_attr *object;
    int status;

    if (stackaddr == NULL)
        return EINVAL;
    status = pte_attr_find(attr, &object);
    if (status != 0)
        return status;
    *stackaddr = object->stack_address;
    return 0;
}

int PTE_API(pthread_attr_setstackaddr)(pte_pthread_attr_t *attr,
                                       void *stackaddr)
{
    struct pte_attr *object;
    int status = pte_attr_find(attr, &object);

    if (status != 0)
        return status;
    object->stack_address = stackaddr;
    object->stack_provided = 0;
    return 0;
}

int PTE_API(pthread_attr_getstacksize)(const pte_pthread_attr_t *attr,
                                       size_t *stacksize)
{
    struct pte_attr *object;
    int status;

    if (stacksize == NULL)
        return EINVAL;
    status = pte_attr_find(attr, &object);
    if (status != 0)
        return status;
    *stacksize = object->stack_size;
    return 0;
}

int PTE_API(pthread_attr_setstacksize)(pte_pthread_attr_t *attr,
                                       size_t stacksize)
{
    struct pte_attr *object;
    int status = pte_attr_find(attr, &object);

    if (status != 0)
        return status;
    if (stacksize < (size_t)PTE_PTHREAD_STACK_MIN)
        return EINVAL;
    object->stack_size = stacksize;
    return 0;
}

int PTE_API(pthread_attr_getstack)(const pte_pthread_attr_t *attr,
                                   void **stackaddr, size_t *stacksize)
{
    int status;

    if (stackaddr == NULL || stacksize == NULL)
        return EINVAL;
    status = PTE_API(pthread_attr_getstackaddr)(attr, stackaddr);
    if (status != 0)
        return status;
    return PTE_API(pthread_attr_getstacksize)(attr, stacksize);
}

int PTE_API(pthread_attr_setstack)(pte_pthread_attr_t *attr,
                                   void *stackaddr, size_t stacksize)
{
    struct pte_attr *object;
    int status = pte_attr_find(attr, &object);

    if (status != 0)
        return status;
    /* What does not fill a whole number of double words is left unused. */
    if (stackaddr == NULL)
        return EACCES;
    if (stacksize < (size_t)PTE_PTHREAD_STACK_MIN)
        return EINVAL;
    object->stack_address = stackaddr;
    object->stack_size = stacksize;
    object->stack_provided = 1;
    return 0;
}

int PTE_API(pthread_attr_getguardsize)(const pte_pthread_attr_t *attr,
                                       size_t *guardsize)
{
    struct pte_attr *object;
    int status;

    if (guardsize == NULL)
        return EINVAL;
    status = pte_attr_find(attr, &object);
    if (status != 0)
        return status;
    *guardsize = object->guard_size;
    return 0;
}

int PTE_API(pthread_attr_setguardsize)(pte_pthread_attr_t *attr,
                                       size_t guardsize)
{
    struct pte_attr *object;
    int status = pte_attr_find(attr, &object);

    if (status != 0)
        return status;
    /* Rounding up to whole pages must not overflow. */
    if (guardsize > SIZE_MAX - (size_t)4095)
        return EINVAL;
    object->guard_size = guardsize;
    return 0;
}

int PTE_API(pthread_attr_getschedparam)(const pte_pthread_attr_t *attr,
                                        struct pte_sched_param *param)
{
    struct pte_attr *object;
    int status;

    if (param == NULL)
        return EINVAL;
    status = pte_attr_find(attr, &object);
    if (status != 0)
        return status;
    *param = object->sched_param;
    return 0;
}

int PTE_API(pthread_attr_setschedparam)(pte_pthread_attr_t *attr,
                                        const struct pte_sched_param *param)
{
    struct pte_attr *object;
    int status;

    if (param == NULL)
        return EINVAL;
    status = pte_attr_find(attr, &object);
    if (status != 0)
        return status;
    if (param->sched_priority < PTE_PTHREAD_PRIORITY_MIN ||
        param->sched_priority > PTE_PTHREAD_PRIORITY_MAX)
        return EINVAL;
    object->sched_param = *param;
    return 0;
}

int PTE_API(pthread_attr_getschedpolicy)(const pte_pthread_attr_t *attr,
                                         int *policy)
{
    struct pte_attr *object;
    int status;

    if (policy == NULL)
        return EINVAL;
    status = pte_attr_find(attr, &object);
    if (status != 0)
        return status;
    *policy = object->sched_policy;
    return 0;
}

int PTE_API(pthread_attr_setschedpolicy)(pte_pthread_attr_t *attr,
                                         int policy)
{
    struct pte_attr *object;
    int status = pte_attr_find(attr, &object);

    if (status != 0)
        return status;
    if (policy == PTE_SCHED_FIFO || policy == PTE_SCHED_RR)
        return ENOTSUP;
    if (policy != PTE_SCHED_OTHER)
        return EINVAL;
    object->sched_policy = policy;
    return 0;
}

int PTE_API(pthread_attr_getinheritsched)(const pte_pthread_attr_t *attr,
                                          int *inheritsched)
{
    struct pte_attr *object;
    int status;

    if (inheritsched == NULL)
        return EINVAL;
    status = pte_attr_find(attr, &object);
    if (status != 0)
        return status;
    *inheritsched = object->inherit_sched;
    return 0;
}

int PTE_API(pthread_attr_setinheritsched)(pte_pthread_attr_t *attr,
                                          int inheritsched)
{
    struct pte_attr *object;
    int status = pte_attr_find(attr, &object);

    if (status != 0)
        return status;
    if (inheritsched != PTE_PTHREAD_INHERIT_SCHED &&
        inheritsched != PTE_PTHREAD_EXPLICIT_SCHED)
        return EINVAL;
    object->inherit_sched = inheritsched;
    return 0;
}

int PTE_API(pthread_attr_getscope)(const pte_pthread_attr_t *attr,
                                   int *scope)
{
    struct pte_attr *object;
    int status;

    if (scope == NULL)
        return EINVAL;
    status = pte_attr_find(attr, &object);
    if (status != 0)
        return status;
    *scope = object->scope;
    return 0;
}

int PTE_API(pthread_attr_setscope)(pte_pthread_attr_t *attr, int scope)
{
    struct pte_attr *object;
    int status = pte_attr_find(attr, &object);

    if (status != 0)
        return status;
    if (scope == PTE_PTHREAD_SCOPE_PROCESS)
        return ENOTSUP;
    if (scope != PTE_PTHREAD_SCOPE_SYSTEM)
        return EINVAL;
    object->scope = scope;
    return 0;
}
