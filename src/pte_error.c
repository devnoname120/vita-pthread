#include "pte_internal.h"

#include <errno.h>

static int pte_map_common_error(int os_error)
{
    switch (os_error) {
    case PTE_OS_OK:
        return 0;
    case PTE_OS_ERROR_NO_MEMORY:
        return ENOMEM;
    case PTE_OS_ERROR_TIMEOUT:
        return ETIMEDOUT;
    case PTE_OS_ERROR_BUSY:
        return EBUSY;
    case PTE_OS_ERROR_NOT_OWNER:
        return EPERM;
    case PTE_OS_ERROR_RECURSIVE:
        return EDEADLK;
    case PTE_OS_ERROR_OVERFLOW:
        return EOVERFLOW;
    case PTE_OS_ERROR_CANNOT_WAIT:
        return EAGAIN;
    case PTE_OS_ERROR_INVALID:
    case PTE_OS_ERROR_NOT_FOUND:
    case PTE_OS_ERROR_DELETED:
    case PTE_OS_ERROR_NOT_DORMANT:
    case PTE_OS_ERROR_DORMANT:
    case PTE_OS_ERROR_INVALID_PRIORITY:
    case PTE_OS_ERROR_INVALID_AFFINITY:
    case PTE_OS_ERROR_INVALID_STACK:
        return EINVAL;
    default:
        return EIO;
    }
}

int pte_map_thread_error(int os_error)
{
    if (os_error == PTE_OS_ERROR_NOT_FOUND ||
        os_error == PTE_OS_ERROR_DELETED)
        return ESRCH;
    if (os_error == PTE_OS_ERROR_NO_MEMORY)
        return EAGAIN;
    return pte_map_common_error(os_error);
}

int pte_map_mutex_error(int os_error, int try_only)
{
    if (try_only != 0 && os_error == PTE_OS_ERROR_TIMEOUT)
        return EBUSY;
    return pte_map_common_error(os_error);
}

int pte_map_wait_error(int os_error)
{
    return pte_map_common_error(os_error);
}

int pte_map_rwlock_error(int os_error, int try_only)
{
    if (try_only != 0 && os_error == PTE_OS_ERROR_TIMEOUT)
        return EBUSY;
    return pte_map_common_error(os_error);
}
