#ifndef VITA_PTHREAD_INTERNAL_H
#define VITA_PTHREAD_INTERNAL_H

#include "pte_api.h"
#include "pte_backend.h"

#include <setjmp.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

enum pte_thread_lifecycle {
    PTE_THREAD_NEW,
    PTE_THREAD_RUNNING,
    PTE_THREAD_EXITED
};

enum pte_unwind_reason {
    PTE_UNWIND_NORMAL,
    PTE_UNWIND_EXIT,
    PTE_UNWIND_CANCEL
};

enum pte_waiter_state {
    PTE_WAITER_IDLE,
    PTE_WAITER_QUEUED,
    PTE_WAITER_GRANTED
};

enum pte_park_cancel_mode {
    PTE_PARK_CANCEL_IGNORE,
    PTE_PARK_CANCEL_DELIVER,
    PTE_PARK_CANCEL_RETURN
};

enum {
    PTE_ATTR_MAGIC = 0x43545452U,
    PTE_MUTEX_ATTR_MAGIC = 0x4d415454U,
    PTE_MUTEX_MAGIC = 0x4d555458U,
    PTE_COND_ATTR_MAGIC = 0x43415454U,
    PTE_COND_MAGIC = 0x434f4e44U,
    PTE_SEM_MAGIC = 0x53454d41U,
    PTE_RWLOCK_ATTR_MAGIC = 0x52415454U,
    PTE_RWLOCK_MAGIC = 0x52574c4bU,
    PTE_SPIN_MAGIC = 0x5350494eU,
    PTE_BARRIER_ATTR_MAGIC = 0x42415454U,
    PTE_BARRIER_MAGIC = 0x42415252U,
    PTE_KEY_MAGIC = 0x4b455931U,
    PTE_PARK_WAKE = 0x00000001U,
    PTE_PARK_CANCEL = 0x00000002U
};

struct pte_thread;

struct pte_waiter {
    struct pte_waiter *previous;
    struct pte_waiter *next;
    struct pte_thread *thread;
    void *owner;
    int state;
    int result;
};

struct pte_wait_queue {
    struct pte_waiter *head;
    struct pte_waiter *tail;
};

struct pte_attr {
    uint32_t magic;
    void *stack_address;
    size_t stack_size;
    size_t guard_size;
    int detach_state;
    struct pte_sched_param sched_param;
    int sched_policy;
    int inherit_sched;
    int scope;
};

struct pte_mutex_attr {
    uint32_t magic;
    int type;
    int pshared;
};

struct pte_mutex {
    uint32_t magic;
    atomic_uint references;
    atomic_int removed;
    pte_os_uid_t native;
    int type;
    atomic_uint_fast64_t ownership;
};

struct pte_cond_attr {
    uint32_t magic;
    int pshared;
    clockid_t clock_id;
};

struct pte_cond {
    uint32_t magic;
    atomic_uint references;
    atomic_int removed;
    pte_os_uid_t queue_mutex;
    struct pte_wait_queue waiters;
    size_t waiter_count;
    struct pte_mutex *bound_mutex;
    enum pte_os_clock clock_id;
};

struct pte_sem {
    uint32_t magic;
    atomic_uint references;
    atomic_int removed;
    pte_os_uid_t queue_mutex;
    struct pte_wait_queue waiters;
    size_t queued_count;
    unsigned int value;
};

struct pte_rwlock_attr {
    uint32_t magic;
    int pshared;
};

struct pte_rwlock_reader {
    struct pte_rwlock_reader *next;
    pte_os_uid_t thread;
    unsigned int depth;
};

struct pte_rwlock {
    uint32_t magic;
    atomic_uint references;
    atomic_int removed;
    pte_os_uid_t native;
    pte_os_uid_t readers_mutex;
    struct pte_rwlock_reader *readers;
    atomic_int write_owner;
    atomic_uint write_depth;
};

struct pte_spin {
    uint32_t magic;
    atomic_uint references;
    atomic_int removed;
    atomic_int owner;
};

struct pte_barrier_attr {
    uint32_t magic;
    int pshared;
};

struct pte_barrier {
    uint32_t magic;
    atomic_uint references;
    atomic_int removed;
    struct pte_barrier *object_next;
    pte_os_uid_t mutex;
    struct pte_wait_queue waiters;
    size_t waiter_count;
    unsigned int threshold;
    unsigned int arrived;
    uint64_t generation;
};

struct pte_key {
    uint32_t magic;
    unsigned int id;
    int active;
    void (*destructor)(void *);
};

struct pte_tsd_assoc {
    struct pte_tsd_assoc *next;
    struct pte_key *key;
    void *value;
    void (*pending_destructor)(void *);
};

struct pte_thread {
    atomic_uint references;
    atomic_int removed;
    atomic_int lifecycle;
    pte_pthread_t token;
    pte_os_uid_t os_thread;
    pte_os_uid_t state_mutex;
    pte_os_uid_t park_event;
    int adopted;
    int detached;
    int join_claimed;
    int sched_policy;
    int sched_priority;
    int affinity;
    int unwind_ready;
    int unwind_reason;
    int cancel_state;
    int cancel_type;
    int cancel_pending;
    void *result;
    void *(*start_routine)(void *);
    void *start_argument;
    pte_cleanup_t *cleanup_stack;
    struct pte_tsd_assoc *tsd;
    struct pte_wait_queue join_waiters;
    jmp_buf unwind;
    struct pte_os_thread_info identity;
};

int pte_runtime_ensure(void);
pte_os_uid_t pte_runtime_registry_mutex(void);
pte_os_uid_t pte_runtime_key_mutex(void);
pte_os_uid_t pte_runtime_once_mutex(void);
pte_os_uid_t pte_runtime_object_mutex(void);

void pte_attr_set_defaults(struct pte_attr *attr);
int pte_attr_copy(const pte_pthread_attr_t *attr, struct pte_attr *result);

int pte_mutex_acquire(pte_pthread_mutex_t *mutex,
                      struct pte_mutex **object);
void pte_mutex_release(struct pte_mutex *object);
int pte_mutex_wait_validate(pte_pthread_mutex_t *mutex,
                            struct pte_mutex **object);
int pte_mutex_wait_unlock(struct pte_mutex *object);
int pte_mutex_wait_release(pte_pthread_mutex_t *mutex,
                           struct pte_mutex **object);
int pte_mutex_wait_reacquire(struct pte_mutex *object);

size_t pte_cond_waiter_count(pte_pthread_cond_t *cond);
size_t pte_barrier_waiter_count(pte_pthread_barrier_t *barrier);
size_t pte_once_waiter_count(pte_pthread_once_t *once_control);

struct pte_thread *pte_thread_record_create(pte_os_uid_t os_thread,
                                            int adopted);
void pte_thread_record_retain(struct pte_thread *record);
void pte_thread_record_release(struct pte_thread *record);
int pte_registry_publish(struct pte_thread *record, pte_pthread_t *token);
int pte_registry_lookup(pte_pthread_t token, struct pte_thread **record);
int pte_registry_reap_token(pte_pthread_t token);
size_t pte_registry_live_count(void);
struct pte_thread *pte_thread_current_record(void);

void pte_wait_queue_append(struct pte_wait_queue *queue,
                           struct pte_waiter *waiter);
void pte_wait_queue_remove(struct pte_wait_queue *queue,
                           struct pte_waiter *waiter);
struct pte_waiter *pte_wait_queue_pop(struct pte_wait_queue *queue);
int pte_park_prepare(struct pte_waiter *waiter, struct pte_thread *thread,
                     void *owner);
int pte_park_wait(struct pte_waiter *waiter, enum pte_os_clock clock_id,
                  const struct timespec *absolute, int cancel_mode);
int pte_park_wake(struct pte_waiter *waiter, int result);

void pte_cleanup_run_all(struct pte_thread *record);
int pte_cancel_pending_enabled(struct pte_thread *record);
_Noreturn void pte_cancel_deliver(struct pte_thread *record);
void pte_tsd_run_destructors(struct pte_thread *record);
void pte_tsd_discard(struct pte_thread *record);

int pte_timespec_validate(const struct timespec *value);
int pte_timespec_to_us_ceil(const struct timespec *value, uint64_t *result);
int pte_deadline_remaining(enum pte_os_clock clock_id,
                           const struct timespec *absolute,
                           uint64_t *remaining_us);
uint32_t pte_wait_chunk(uint64_t remaining_us);

int pte_map_thread_error(int os_error);
int pte_map_mutex_error(int os_error, int try_only);
int pte_map_wait_error(int os_error);
int pte_map_rwlock_error(int os_error, int try_only);

#endif
