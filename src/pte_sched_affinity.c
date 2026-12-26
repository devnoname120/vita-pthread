#include "pte_internal.h"

#include <errno.h>
#include <unistd.h>

/* The Linux functions, for the calling thread.  Linux calls it 0, or by its
 * process number if it is the main thread. */
static int pte_sched_is_caller(pid_t pid)
{
    return pid == 0 || pid == getpid();
}

int PTE_API(sched_setaffinity)(pid_t pid, size_t cpusetsize,
                               const pte_cpu_set_t *cpuset)
{
    int result = pte_sched_is_caller(pid) == 0
                     ? ESRCH
                     : PTE_API(pthread_setaffinity_np)(
                           PTE_API(pthread_self)(), cpusetsize, cpuset);

    if (result == 0)
        return 0;
    errno = result;
    return -1;
}

int PTE_API(sched_getaffinity)(pid_t pid, size_t cpusetsize,
                               pte_cpu_set_t *cpuset)
{
    int result = pte_sched_is_caller(pid) == 0
                     ? ESRCH
                     : PTE_API(pthread_getaffinity_np)(
                           PTE_API(pthread_self)(), cpusetsize, cpuset);

    if (result == 0)
        return 0;
    errno = result;
    return -1;
}
