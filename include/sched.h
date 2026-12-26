#ifndef VITA_PTHREAD_SCHED_H
#define VITA_PTHREAD_SCHED_H

#include <errno.h>
#include <pte_types.h>
#include <sys/sched.h>
#include <time.h>

#ifndef SCHED_OTHER
#define SCHED_OTHER 0
#endif
#ifndef SCHED_FIFO
#define SCHED_FIFO 1
#endif
#ifndef SCHED_RR
#define SCHED_RR 2
#endif

#define SCHED_MIN SCHED_OTHER
#define SCHED_MAX SCHED_RR

#ifdef __cplusplus
extern "C" {
#endif

int sched_yield(void);
int sched_get_priority_min(int policy);
int sched_get_priority_max(int policy);
int sched_setscheduler(pid_t pid, int policy);
int sched_getscheduler(pid_t pid);
/* For the calling thread: pid is 0 or getpid(). */
int sched_setaffinity(pid_t pid, size_t cpusetsize, const cpu_set_t *cpuset);
int sched_getaffinity(pid_t pid, size_t cpusetsize, cpu_set_t *cpuset);
int __sched_cpucount(const cpu_set_t *set);

#ifdef __cplusplus
}
#endif

#define sched_rr_get_interval(pid, interval) \
    ((void)(pid), (void)(interval), errno = ENOTSUP, -1)

#endif
