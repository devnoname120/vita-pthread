#ifndef VITA_PTHREAD_API_H
#define VITA_PTHREAD_API_H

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

pte_pthread_t PTE_API(pthread_self)(void);

#endif
