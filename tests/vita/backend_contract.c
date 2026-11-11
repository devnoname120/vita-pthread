#include "pte_backend.h"

pte_os_uid_t (*const pte_contract_thread_create)(
    const char *, pte_os_thread_entry_t, int, size_t, unsigned, int) =
    pte_os_thread_create;
int (*const pte_contract_thread_start)(pte_os_uid_t, size_t,
                                       const void *) =
    pte_os_thread_start;
int (*const pte_contract_thread_wait)(pte_os_uid_t, int *, uint32_t *) =
    pte_os_thread_wait;
int (*const pte_contract_thread_delete)(pte_os_uid_t) =
    pte_os_thread_delete;
void (*const pte_contract_thread_exit)(int, int) = pte_os_thread_exit;
pte_os_uid_t (*const pte_contract_thread_current)(void) =
    pte_os_thread_current;
int (*const pte_contract_thread_get_info)(
    pte_os_uid_t, struct pte_os_thread_info *) =
    pte_os_thread_get_info;
int (*const pte_contract_thread_change_priority)(pte_os_uid_t, int) =
    pte_os_thread_change_priority;
int (*const pte_contract_thread_current_priority)(void) =
    pte_os_thread_current_priority;
int (*const pte_contract_thread_change_affinity)(pte_os_uid_t, int) =
    pte_os_thread_change_affinity;
int (*const pte_contract_thread_get_affinity)(pte_os_uid_t) =
    pte_os_thread_get_affinity;
void *(*const pte_contract_thread_cache_get)(void) =
    pte_os_thread_cache_get;
void (*const pte_contract_thread_cache_set)(void *) =
    pte_os_thread_cache_set;

pte_os_uid_t (*const pte_contract_mutex_create)(const char *, unsigned,
                                                int) =
    pte_os_mutex_create;
int (*const pte_contract_mutex_delete)(pte_os_uid_t) =
    pte_os_mutex_delete;
int (*const pte_contract_mutex_lock)(pte_os_uid_t, int, uint32_t *) =
    pte_os_mutex_lock;
int (*const pte_contract_mutex_try_lock)(pte_os_uid_t, int) =
    pte_os_mutex_try_lock;
int (*const pte_contract_mutex_unlock)(pte_os_uid_t, int) =
    pte_os_mutex_unlock;
int (*const pte_contract_mutex_get_info)(
    pte_os_uid_t, struct pte_os_mutex_info *) =
    pte_os_mutex_get_info;

pte_os_uid_t (*const pte_contract_event_create)(const char *, uint32_t) =
    pte_os_event_create;
int (*const pte_contract_event_delete)(pte_os_uid_t) =
    pte_os_event_delete;
int (*const pte_contract_event_set)(pte_os_uid_t, uint32_t) =
    pte_os_event_set;
int (*const pte_contract_event_clear)(pte_os_uid_t, uint32_t) =
    pte_os_event_clear;
int (*const pte_contract_event_poll)(pte_os_uid_t, uint32_t, unsigned,
                                     uint32_t *) =
    pte_os_event_poll;
int (*const pte_contract_event_wait)(pte_os_uid_t, uint32_t, unsigned,
                                     uint32_t *, uint32_t *) =
    pte_os_event_wait;

pte_os_uid_t (*const pte_contract_rwlock_create)(const char *, unsigned) =
    pte_os_rwlock_create;
int (*const pte_contract_rwlock_delete)(pte_os_uid_t) =
    pte_os_rwlock_delete;
int (*const pte_contract_rwlock_read_lock)(pte_os_uid_t, uint32_t *) =
    pte_os_rwlock_read_lock;
int (*const pte_contract_rwlock_write_lock)(pte_os_uid_t, uint32_t *) =
    pte_os_rwlock_write_lock;
int (*const pte_contract_rwlock_try_read_lock)(pte_os_uid_t) =
    pte_os_rwlock_try_read_lock;
int (*const pte_contract_rwlock_try_write_lock)(pte_os_uid_t) =
    pte_os_rwlock_try_write_lock;
int (*const pte_contract_rwlock_read_unlock)(pte_os_uid_t) =
    pte_os_rwlock_read_unlock;
int (*const pte_contract_rwlock_write_unlock)(pte_os_uid_t) =
    pte_os_rwlock_write_unlock;
int (*const pte_contract_rwlock_get_info)(
    pte_os_uid_t, struct pte_os_rwlock_info *) =
    pte_os_rwlock_get_info;

int (*const pte_contract_clock_get)(enum pte_os_clock,
                                    pte_os_time_us_t *) =
    pte_os_clock_get;
int (*const pte_contract_delay_us)(uint32_t) = pte_os_delay_us;
int (*const pte_contract_yield)(void) = pte_os_yield;

int main(void)
{
    return 0;
}
