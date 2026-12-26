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

/*
 * Bit n is core n.  Threads run on the first three cores unless they ask for
 * something else.  The kernel keeps core 3 for the system and refuses it to a
 * game, unless a plugin such as CapUnlocker lifts that, so asking is allowed.
 */
enum pte_os_affinity {
    PTE_OS_AFFINITY_USER = 0x07,
    PTE_OS_AFFINITY_ALL = 0x0f
};

/* The kernel puts one inaccessible page below every stack it allocates. */
#define PTE_OS_GUARD_SIZE ((size_t)4096)

struct pte_os_thread_info {
    pte_os_uid_t uid;
    uintptr_t entry;
    uintptr_t stack_base;
    size_t stack_size;
    int priority;
    int affinity;
    int dormant;
};

pte_os_uid_t pte_os_thread_create(const char *name,
                                  pte_os_thread_entry_t entry,
                                  int priority,
                                  size_t stack_size,
                                  unsigned attr,
                                  int affinity);
int pte_os_thread_start(pte_os_uid_t thread, size_t args, const void *argp);

/*
 * The kernel allocates every stack itself.  To run on memory that the program
 * provides, a thread moves to it with pte_os_call_on_stack, and moves back
 * before it ends.  pte_os_thread_provide_stack announces that memory between
 * the thread's creation and its start, for backends that need it so early.
 */
int pte_os_thread_provide_stack(pte_os_uid_t thread, void *address,
                                size_t size);
/* What the kernel knows about the stack that a thread runs on. */
struct pte_os_stack_limits {
    uintptr_t *words;
    uintptr_t top;
    uintptr_t bottom;
};
void *pte_os_call_on_stack(void *(*function)(void *), void *argument,
                           void *address, size_t size,
                           struct pte_os_stack_limits *previous);
/* Must follow on the previous stack, before any other call to the backend,
 * whether the function returned or was left with longjmp. */
void pte_os_stack_returned(const struct pte_os_stack_limits *previous);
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

/*
 * The cached value again, or NULL if the fast way is not available.
 *
 * Nearly every pthread call asks for the current thread.  newlib keeps its
 * pointer to per-thread data in the thread's TLS area, and our slot lies right
 * in front of what it points to.  Two loads replace three function calls.
 * pte_os_thread_cache_get checks this layout on every thread before the thread
 * can use the shortcut, and turns the shortcut off if it does not hold.
 */
#if defined(__vita__)
extern int pte_vita_tls_offset;

static inline void *pte_os_thread_cache_peek(void)
{
    uintptr_t thread_register;
    uintptr_t data;

    if (pte_vita_tls_offset == 0)
        return NULL;
    __asm__("mrc p15, 0, %0, c13, c0, 3" : "=r"(thread_register));
    data = *(const uintptr_t *)(thread_register +
                                (uintptr_t)pte_vita_tls_offset);
    return data == 0U ? NULL : *(void **)(data - sizeof(void *));
}
#else
static inline void *pte_os_thread_cache_peek(void)
{
    return pte_os_thread_cache_get();
}
#endif
void pte_os_thread_cache_set(void *value);

pte_os_uid_t pte_os_mutex_create(const char *name, unsigned attr, int initial_count);
int pte_os_mutex_delete(pte_os_uid_t mutex);
int pte_os_mutex_lock(pte_os_uid_t mutex, int count, uint32_t *timeout_us);
int pte_os_mutex_unlock(pte_os_uid_t mutex, int count);

pte_os_uid_t pte_os_event_create(const char *name, uint32_t initial_pattern);
int pte_os_event_delete(pte_os_uid_t event);
int pte_os_event_set(pte_os_uid_t event, uint32_t bits);
int pte_os_event_clear(pte_os_uid_t event, uint32_t mask);
int pte_os_event_poll(pte_os_uid_t event, uint32_t bits, unsigned mode,
                      uint32_t *result);
int pte_os_event_wait(pte_os_uid_t event, uint32_t bits, unsigned mode,
                      uint32_t *result, uint32_t *timeout_us);

/* The floating-point modes and flags of the calling thread. */
uint32_t pte_os_fpu_get(void);
void pte_os_fpu_set(uint32_t state);

int pte_os_clock_get(enum pte_os_clock clock_id, pte_os_time_us_t *time_us);
int pte_os_delay_us(uint32_t delay_us);
int pte_os_yield(void);

#endif
