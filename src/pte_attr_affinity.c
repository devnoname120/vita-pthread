#include "pte_internal.h"

#include <errno.h>
#include <string.h>

/* As in glibc, an empty set goes back to the default. */
int PTE_API(pthread_attr_setaffinity_np)(pte_pthread_attr_t *attr,
                                         size_t cpusetsize,
                                         const pte_cpu_set_t *cpuset)
{
    struct pte_attr *object;
    int result = pte_attr_find(attr, &object);

    if (result != 0)
        return result;
    if (cpuset == NULL || cpusetsize == 0U) {
        object->affinity = 0;
        return 0;
    }
    result = pte_affinity_validate(cpusetsize, cpuset);
    if (result != 0)
        return result;
    object->affinity = *cpuset;
    return 0;
}

int PTE_API(pthread_attr_getaffinity_np)(const pte_pthread_attr_t *attr,
                                         size_t cpusetsize,
                                         pte_cpu_set_t *cpuset)
{
    struct pte_attr *object;
    int result = pte_attr_find(attr, &object);

    if (result != 0)
        return result;
    if (cpuset == NULL || cpusetsize < sizeof(*cpuset))
        return EINVAL;
    memset(cpuset, 0, cpusetsize);
    *cpuset = object->affinity == 0 ? PTE_OS_AFFINITY_USER : object->affinity;
    return 0;
}
