#ifndef VITA_PTHREAD_BACKEND_H
#define VITA_PTHREAD_BACKEND_H

#include <stddef.h>
#include <stdint.h>

typedef int32_t pte_os_uid_t;
typedef uint64_t pte_os_time_us_t;
typedef int (*pte_os_thread_entry_t)(size_t args, void *argp);

enum pte_os_result {
    PTE_OS_OK = 0,
    PTE_OS_ERROR_GENERIC = -1,
    PTE_OS_ERROR_NO_MEMORY = -2,
    PTE_OS_ERROR_INVALID = -3,
    PTE_OS_ERROR_TIMEOUT = -4,
    PTE_OS_ERROR_BUSY = -5,
    PTE_OS_ERROR_NOT_OWNER = -6,
    PTE_OS_ERROR_RECURSIVE = -7,
    PTE_OS_ERROR_NOT_FOUND = -8,
    PTE_OS_ERROR_DELETED = -9,
    PTE_OS_ERROR_OVERFLOW = -10,
    PTE_OS_ERROR_NOT_DORMANT = -11,
    PTE_OS_ERROR_DORMANT = -12,
    PTE_OS_ERROR_INVALID_PRIORITY = -13,
    PTE_OS_ERROR_INVALID_AFFINITY = -14,
    PTE_OS_ERROR_INVALID_STACK = -15,
    PTE_OS_ERROR_CANNOT_WAIT = -16
};

enum pte_os_clock {
    PTE_OS_CLOCK_REALTIME,
    PTE_OS_CLOCK_MONOTONIC
};

enum pte_os_wait_mode {
    PTE_OS_WAIT_AND = 0,
    PTE_OS_WAIT_OR = 1,
    PTE_OS_WAIT_CLEAR_PATTERN = 4
};

enum pte_os_mutex_attr {
    PTE_OS_MUTEX_RECURSIVE = 0x02
};

struct pte_os_thread_info {
    pte_os_uid_t uid;
    uintptr_t entry;
    uintptr_t stack_base;
    size_t stack_size;
    int priority;
    int affinity;
    int dormant;
};

struct pte_os_mutex_info {
    int lock_count;
    pte_os_uid_t owner;
    unsigned waiters;
};

struct pte_os_rwlock_info {
    int lock_count;
    pte_os_uid_t write_owner;
    unsigned read_waiters;
    unsigned write_waiters;
};

pte_os_uid_t pte_os_thread_create(const char *name,
                                  pte_os_thread_entry_t entry,
                                  int priority,
                                  size_t stack_size,
                                  unsigned attr,
                                  int affinity);
int pte_os_thread_start(pte_os_uid_t thread, size_t args, const void *argp);
int pte_os_thread_wait(pte_os_uid_t thread, int *status, uint32_t *timeout_us);
int pte_os_thread_delete(pte_os_uid_t thread);
_Noreturn void pte_os_thread_exit(int status, int delete_self);
pte_os_uid_t pte_os_thread_current(void);
int pte_os_thread_get_info(pte_os_uid_t thread, struct pte_os_thread_info *info);
int pte_os_thread_change_priority(pte_os_uid_t thread, int priority);
int pte_os_thread_current_priority(void);
int pte_os_thread_change_affinity(pte_os_uid_t thread, int affinity);
int pte_os_thread_get_affinity(pte_os_uid_t thread);
void *pte_os_thread_cache_get(void);
void pte_os_thread_cache_set(void *value);

pte_os_uid_t pte_os_mutex_create(const char *name, unsigned attr, int initial_count);
int pte_os_mutex_delete(pte_os_uid_t mutex);
int pte_os_mutex_lock(pte_os_uid_t mutex, int count, uint32_t *timeout_us);
int pte_os_mutex_try_lock(pte_os_uid_t mutex, int count);
int pte_os_mutex_unlock(pte_os_uid_t mutex, int count);
int pte_os_mutex_get_info(pte_os_uid_t mutex, struct pte_os_mutex_info *info);

pte_os_uid_t pte_os_event_create(const char *name, uint32_t initial_pattern);
int pte_os_event_delete(pte_os_uid_t event);
int pte_os_event_set(pte_os_uid_t event, uint32_t bits);
int pte_os_event_clear(pte_os_uid_t event, uint32_t mask);
int pte_os_event_poll(pte_os_uid_t event, uint32_t bits, unsigned mode,
                      uint32_t *result);
int pte_os_event_wait(pte_os_uid_t event, uint32_t bits, unsigned mode,
                      uint32_t *result, uint32_t *timeout_us);

pte_os_uid_t pte_os_rwlock_create(const char *name, unsigned attr);
int pte_os_rwlock_delete(pte_os_uid_t rwlock);
int pte_os_rwlock_read_lock(pte_os_uid_t rwlock, uint32_t *timeout_us);
int pte_os_rwlock_write_lock(pte_os_uid_t rwlock, uint32_t *timeout_us);
int pte_os_rwlock_try_read_lock(pte_os_uid_t rwlock);
int pte_os_rwlock_try_write_lock(pte_os_uid_t rwlock);
int pte_os_rwlock_read_unlock(pte_os_uid_t rwlock);
int pte_os_rwlock_write_unlock(pte_os_uid_t rwlock);
int pte_os_rwlock_get_info(pte_os_uid_t rwlock, struct pte_os_rwlock_info *info);

int pte_os_clock_get(enum pte_os_clock clock_id, pte_os_time_us_t *time_us);
int pte_os_delay_us(uint32_t delay_us);
int pte_os_yield(void);

#endif
