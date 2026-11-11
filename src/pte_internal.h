#ifndef VITA_PTHREAD_INTERNAL_H
#define VITA_PTHREAD_INTERNAL_H

#include "pte_api.h"
#include "pte_backend.h"

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

struct pte_thread {
    atomic_uint references;
    atomic_int removed;
    pte_pthread_t token;
    pte_os_uid_t os_thread;
    pte_os_uid_t state_mutex;
    pte_os_uid_t park_event;
    int adopted;
    int detached;
    struct pte_os_thread_info identity;
};

int pte_runtime_ensure(void);
pte_os_uid_t pte_runtime_registry_mutex(void);
pte_os_uid_t pte_runtime_key_mutex(void);
pte_os_uid_t pte_runtime_once_mutex(void);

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
