#include "pte_internal.h"

/* Functions of the VitaSDK library that POSIX does not have. */

int PTE_API(__sched_cpucount)(const pte_cpu_set_t *set)
{
    unsigned int mask = (unsigned int)*set & 0x0FU;
    int count = 0;

    for (; mask != 0U; mask >>= 1U)
        count += (int)(mask & 1U);
    return count;
}

/* The SDK's frees the library's global state, for programs that unload it.
 * Nothing here has to be freed, and other threads may still be using it. */
void PTE_API(pthread_terminate)(void)
{
}

/* The SDK's makes timed waits look at the clock again after it was set.  Here
 * they do so only when their timeout ends. */
void *PTE_API(pthread_timechange_handler_np)(void *arg)
{
    (void)arg;
    return NULL;
}
