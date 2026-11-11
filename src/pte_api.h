#ifndef VITA_PTHREAD_API_H
#define VITA_PTHREAD_API_H

#include <stddef.h>
#include <stdint.h>

#if defined(PTE_HOST_TEST)
#define PTE_API(name) v##name
#else
#define PTE_API(name) name
#endif

typedef uint32_t pte_pthread_t;
typedef struct pte_attr *pte_pthread_attr_t;
typedef struct pte_mutex *pte_pthread_mutex_t;
typedef struct pte_mutex_attr *pte_pthread_mutexattr_t;
typedef struct pte_cond *pte_pthread_cond_t;
typedef struct pte_cond_attr *pte_pthread_condattr_t;
typedef struct pte_rwlock *pte_pthread_rwlock_t;
typedef struct pte_rwlock_attr *pte_pthread_rwlockattr_t;
typedef struct pte_barrier *pte_pthread_barrier_t;
typedef struct pte_barrier_attr *pte_pthread_barrierattr_t;
typedef struct pte_spin *pte_pthread_spinlock_t;
typedef struct pte_key *pte_pthread_key_t;
typedef struct pte_sem *pte_sem_t;

enum {
    PTE_PTHREAD_SCOPE_PROCESS = 0,
    PTE_PTHREAD_SCOPE_SYSTEM = 1,
    PTE_PTHREAD_INHERIT_SCHED = 1,
    PTE_PTHREAD_EXPLICIT_SCHED = 2,
    PTE_PTHREAD_CREATE_DETACHED = 0,
    PTE_PTHREAD_CREATE_JOINABLE = 1,
    PTE_SCHED_OTHER = 0,
    PTE_SCHED_FIFO = 1,
    PTE_SCHED_RR = 2,
    PTE_PTHREAD_PRIORITY_MIN = 128,
    PTE_PTHREAD_PRIORITY_MAX = 191,
    PTE_PTHREAD_PRIORITY_DEFAULT = 160,
    PTE_PTHREAD_STACK_MIN = 32 * 1024
};

struct pte_sched_param {
    int sched_priority;
};

int PTE_API(pthread_init)(void);
int PTE_API(pthread_attr_init)(pte_pthread_attr_t *attr);
int PTE_API(pthread_attr_destroy)(pte_pthread_attr_t *attr);
int PTE_API(pthread_attr_getdetachstate)(const pte_pthread_attr_t *attr,
                                         int *detachstate);
int PTE_API(pthread_attr_setdetachstate)(pte_pthread_attr_t *attr,
                                         int detachstate);
int PTE_API(pthread_attr_getstackaddr)(const pte_pthread_attr_t *attr,
                                       void **stackaddr);
int PTE_API(pthread_attr_setstackaddr)(pte_pthread_attr_t *attr,
                                       void *stackaddr);
int PTE_API(pthread_attr_getstacksize)(const pte_pthread_attr_t *attr,
                                       size_t *stacksize);
int PTE_API(pthread_attr_setstacksize)(pte_pthread_attr_t *attr,
                                       size_t stacksize);
int PTE_API(pthread_attr_getstack)(const pte_pthread_attr_t *attr,
                                   void **stackaddr, size_t *stacksize);
int PTE_API(pthread_attr_setstack)(pte_pthread_attr_t *attr,
                                   void *stackaddr, size_t stacksize);
int PTE_API(pthread_attr_getguardsize)(const pte_pthread_attr_t *attr,
                                       size_t *guardsize);
int PTE_API(pthread_attr_setguardsize)(pte_pthread_attr_t *attr,
                                       size_t guardsize);
int PTE_API(pthread_attr_getschedparam)(const pte_pthread_attr_t *attr,
                                        struct pte_sched_param *param);
int PTE_API(pthread_attr_setschedparam)(pte_pthread_attr_t *attr,
                                        const struct pte_sched_param *param);
int PTE_API(pthread_attr_getschedpolicy)(const pte_pthread_attr_t *attr,
                                         int *policy);
int PTE_API(pthread_attr_setschedpolicy)(pte_pthread_attr_t *attr,
                                         int policy);
int PTE_API(pthread_attr_getinheritsched)(const pte_pthread_attr_t *attr,
                                          int *inheritsched);
int PTE_API(pthread_attr_setinheritsched)(pte_pthread_attr_t *attr,
                                          int inheritsched);
int PTE_API(pthread_attr_getscope)(const pte_pthread_attr_t *attr,
                                   int *scope);
int PTE_API(pthread_attr_setscope)(pte_pthread_attr_t *attr, int scope);

int PTE_API(pthread_create)(pte_pthread_t *thread,
                            const pte_pthread_attr_t *attr,
                            void *(*start_routine)(void *), void *arg);
int PTE_API(pthread_join)(pte_pthread_t thread, void **value_ptr);
int PTE_API(pthread_detach)(pte_pthread_t thread);
int PTE_API(pthread_equal)(pte_pthread_t first, pte_pthread_t second);
_Noreturn void PTE_API(pthread_exit)(void *value_ptr);

pte_pthread_t PTE_API(pthread_self)(void);

#endif
