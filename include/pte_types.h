#ifndef VITA_PTHREAD_PTE_TYPES_H
#define VITA_PTHREAD_PTE_TYPES_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

typedef int cpu_set_t;

#define CPU_SETSIZE 3

static inline void pte_cpu_zero(cpu_set_t *set)
{
    *set = 0;
}

static inline void pte_cpu_set(unsigned int cpu, cpu_set_t *set)
{
    if (cpu < CPU_SETSIZE)
        *set |= (cpu_set_t)(1U << cpu);
}

static inline void pte_cpu_clear(unsigned int cpu, cpu_set_t *set)
{
    if (cpu < CPU_SETSIZE)
        *set &= (cpu_set_t)~(1U << cpu);
}

static inline int pte_cpu_isset(unsigned int cpu, const cpu_set_t *set)
{
    if (cpu >= CPU_SETSIZE)
        return 0;
    return (*set & (cpu_set_t)(1U << cpu)) != 0;
}

static inline int pte_cpu_count(const cpu_set_t *set)
{
    unsigned int mask = (unsigned int)*set & 0x07U;
    int count = 0;

    while (mask != 0U) {
        count += (int)(mask & 1U);
        mask >>= 1U;
    }
    return count;
}

#define CPU_ZERO(set) pte_cpu_zero((set))
#define CPU_SET(cpu, set) pte_cpu_set((unsigned int)(cpu), (set))
#define CPU_CLR(cpu, set) pte_cpu_clear((unsigned int)(cpu), (set))
#define CPU_ISSET(cpu, set) pte_cpu_isset((unsigned int)(cpu), (set))
#define CPU_COUNT(set) pte_cpu_count((set))
#define CPU_EQUAL(first, second) (*(first) == *(second))

#endif
