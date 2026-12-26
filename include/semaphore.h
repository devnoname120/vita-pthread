#ifndef VITA_PTHREAD_SEMAPHORE_H
#define VITA_PTHREAD_SEMAPHORE_H

#include <sys/types.h>
#include <time.h>

#ifndef _POSIX_SEMAPHORES
#define _POSIX_SEMAPHORES 200112L
#endif

#ifdef SEM_NSEMS_MAX
#undef SEM_NSEMS_MAX
#endif
#ifdef SEM_VALUE_MAX
#undef SEM_VALUE_MAX
#endif

#define SEM_NSEMS_MAX 1024
#define SEM_VALUE_MAX 32767

typedef struct sem_t_ *sem_t;

#ifndef SEM_FAILED
#define SEM_FAILED ((sem_t *)0)
#endif

#ifdef __cplusplus
extern "C" {
#endif

int sem_init(sem_t *sem, int pshared, unsigned int value);
int sem_destroy(sem_t *sem);
int sem_trywait(sem_t *sem);
int sem_wait(sem_t *sem);
int sem_timedwait(sem_t *sem, const struct timespec *absolute);
int sem_post(sem_t *sem);
int sem_post_multiple(sem_t *sem, int count);
/* Names are known within this process only.  With O_CREAT, a mode_t and an
 * unsigned int with the initial value follow. */
sem_t *sem_open(const char *name, int oflag, ...);
int sem_close(sem_t *sem);
int sem_unlink(const char *name);
int sem_getvalue(sem_t *sem, int *value);

#ifdef __cplusplus
}
#endif

#endif
