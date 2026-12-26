/*
 * Functions that VitaSDK's library lacks.  A C++ test file is compiled as a
 * whole, so one missing declaration would keep every test in it from building.
 * With these, only a test that calls such a function fails to link.
 */
#ifndef PTE_SHIM_SDK_MISSING_H
#define PTE_SHIM_SDK_MISSING_H

#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

int pthread_getattr_np(pthread_t thread, pthread_attr_t *attr);
int pthread_setname_np(pthread_t thread, const char *name);
int pthread_getname_np(pthread_t thread, char *name, size_t size);
int pthread_attr_setaffinity_np(pthread_attr_t *attr, size_t size,
                                const cpu_set_t *set);
int pthread_attr_getaffinity_np(const pthread_attr_t *attr, size_t size,
                                cpu_set_t *set);
int pthread_cond_clockwait(pthread_cond_t *cond, pthread_mutex_t *mutex,
                           clockid_t clock_id,
                           const struct timespec *absolute);
int pthread_setschedprio(pthread_t thread, int priority);
int sched_getscheduler(pid_t pid);
int sched_setaffinity(pid_t pid, size_t size, const cpu_set_t *set);
int sched_getaffinity(pid_t pid, size_t size, cpu_set_t *set);

#ifdef __cplusplus
}
#endif

#endif
