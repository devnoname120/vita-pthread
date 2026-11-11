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

enum {
    PTE_ATTR_MAGIC = 0x43545452U,
    PTE_THREAD_EVENT_EXITED = 0x00000001U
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
    void *result;
    void *(*start_routine)(void *);
    void *start_argument;
    jmp_buf unwind;
    struct pte_os_thread_info identity;
};

int pte_runtime_ensure(void);
pte_os_uid_t pte_runtime_registry_mutex(void);
pte_os_uid_t pte_runtime_key_mutex(void);
pte_os_uid_t pte_runtime_once_mutex(void);

void pte_attr_set_defaults(struct pte_attr *attr);
int pte_attr_copy(const pte_pthread_attr_t *attr, struct pte_attr *result);

struct pte_thread *pte_thread_record_create(pte_os_uid_t os_thread,
                                            int adopted);
void pte_thread_record_retain(struct pte_thread *record);
void pte_thread_record_release(struct pte_thread *record);
int pte_registry_publish(struct pte_thread *record, pte_pthread_t *token);
int pte_registry_lookup(pte_pthread_t token, struct pte_thread **record);
int pte_registry_reap_token(pte_pthread_t token);
size_t pte_registry_live_count(void);
struct pte_thread *pte_thread_current_record(void);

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
