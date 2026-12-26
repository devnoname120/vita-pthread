#ifndef VITA_PTHREAD_INTERNAL_H
#define VITA_PTHREAD_INTERNAL_H

#include "pte_api.h"
#include "pte_backend.h"

#include <errno.h>
#include <setjmp.h>
#include <signal.h>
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

enum pte_waiter_phase {
    PTE_WAITER_AWAKE,
    PTE_WAITER_ASLEEP,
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
    PTE_COND_ATTR_MAGIC = 0x43415454U,
    PTE_COND_MAGIC = 0x434f4e44U,
    PTE_SEM_MAGIC = 0x53454d41U,
    PTE_RWLOCK_ATTR_MAGIC = 0x52415454U,
    PTE_BARRIER_ATTR_MAGIC = 0x42415454U,
    PTE_BARRIER_MAGIC = 0x42415252U,
    PTE_PARK_WAKE = 0x00000001U,
    PTE_PARK_CANCEL = 0x00000002U
};

/* Mutex, rwlock, and spinlock handles carry their own state.  A held lock is
 * tagged 01 in its top two bits, which is neither NULL, nor a small negative
 * static initializer, nor a newlib heap address. */
enum {
    PTE_HANDLE_LOCKED = 0x40000000,
    PTE_HANDLE_LOCKED_MASK = 0x3fffffff
};

/* A lock names its owner by the low bits of the thread token: the registry
 * slot plus enough of its generation to tell apart successive occupants.  Slots
 * count from one in a token, so no owner is ever zero. */
#define PTE_OWNER_MASK 0x7fffU

enum pte_waiter_kind {
    PTE_WAITER_READ,
    PTE_WAITER_WRITE,
    /* A mutex waiter that must be given the mutex, not just a chance. */
    PTE_WAITER_URGENT
};

/* Result of a grant that lets a mutex waiter compete for the free mutex. */
#define PTE_GRANT_COMPETE EINTR

/*
 * Guards a few memory accesses, and never a kernel call: an SCE mutex costs
 * 15 microseconds to lock and unlock, this costs two atomic instructions.
 * Whoever waits spins briefly and then sleeps, so that a preempted holder on
 * the same core can finish.
 */
struct pte_tiny_lock {
    atomic_uint held;
};

struct pte_thread;

struct pte_waiter {
    struct pte_waiter *previous;
    struct pte_waiter *next;
    struct pte_thread *thread;
    void *owner;
    int kind;
    int queued;
    int moved;
    int slept;
    int woken;
    int result;
    atomic_int phase;
};

struct pte_wait_queue {
    struct pte_waiter *head;
    struct pte_waiter *tail;
};

/* Threads granted under a lock, to be woken after it is released.  A process
 * cannot have more than 128 threads. */
enum {
    PTE_WAKES_MAX = 128
};

struct pte_wakes {
    unsigned int count;
    pte_os_uid_t events[PTE_WAKES_MAX];
};

/* Counts one patient spin; starts out zeroed. */
struct pte_spin {
    unsigned int rounds;
    pte_os_time_us_t limit;
};

enum {
    PTE_LOT_COUNT = 64,
    PTE_READ_HOLDS_INLINE = 4,
    /* Includes the terminator.  As on Linux and Android, because ported code
     * passes pthread_getname_np a buffer of this size. */
    PTE_THREAD_NAME_SIZE = 16
};

struct pte_lot {
    struct pte_tiny_lock lock;
    struct pte_wait_queue waiters;
};

struct pte_read_hold {
    struct pte_read_hold *next;
    const void *rwlock;
    unsigned int depth;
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
    /* Zero, or the cores the thread may run on. */
    int affinity;
    /* Whether stack_address is the lowest address of stack_size bytes.
     * pthread_attr_setstackaddr leaves open which end it means. */
    int stack_provided;
};

struct pte_mutex_attr {
    uint32_t magic;
    int type;
    int pshared;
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
    struct pte_tiny_lock lock;
    struct pte_wait_queue waiters;
    atomic_uint waiter_count;
    atomic_uint spin_skips;
    pte_pthread_mutex_t *bound_mutex;
    enum pte_os_clock clock_id;
};

struct pte_sem {
    uint32_t magic;
    atomic_uint references;
    atomic_int removed;
    struct pte_tiny_lock lock;
    struct pte_wait_queue waiters;
    size_t queued_count;
    atomic_uint spin_skips;
    atomic_uint state;
};

struct pte_rwlock_attr {
    uint32_t magic;
    int pshared;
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
    struct pte_tiny_lock lock;
    struct pte_wait_queue waiters;
    atomic_uint spin_skips;
    unsigned int threshold;
    unsigned int arrived;
};

struct pte_tsd_assoc {
    struct pte_tsd_assoc *next;
    pte_pthread_key_t key;
    void *value;
    unsigned int pass;
};

/* GCC's description of one emulated-TLS variable; the layout is its ABI. */
struct pte_emutls_object {
    size_t size;
    size_t align;
    uintptr_t number;
    void *initial;
};

/* One thread's emulated-TLS variables, indexed by object number. */
struct pte_emutls_slots {
    size_t capacity;
    void *variables[];
};

struct pte_thread {
    atomic_uint references;
    atomic_int removed;
    atomic_int lifecycle;
    pte_pthread_t token;
    /* What a normal mutex contains while this thread holds it once. */
    uintptr_t mutex_held;
    pte_os_uid_t os_thread;
    struct pte_tiny_lock lock;
    pte_os_uid_t park_event;
    int adopted;
    int detached;
    int join_claimed;
    int sched_policy;
    int sched_priority;
    int affinity;
    int unwind_ready;
    int unwind_reason;
    atomic_int cancel_state;
    int cancel_type;
    atomic_int cancel_pending;
    void *result;
    void *(*start_routine)(void *);
    void *start_argument;
    /* The stack and guard that pthread_create was asked for. */
    void *stack_address;
    size_t stack_size;
    size_t guard_size;
    /* Of the thread's own stack, while it runs on stack_address. */
    struct pte_os_stack_limits stack_limits;
    char name[PTE_THREAD_NAME_SIZE];
    /* POSIX has threads inherit these two from their creator. */
    sigset_t signal_mask;
    uint32_t fpu_state;
    pte_cleanup_t *cleanup_stack;
    struct pte_tsd_assoc *tsd;
    struct pte_emutls_slots *emutls;
    struct pte_read_hold read_holds[PTE_READ_HOLDS_INLINE];
    struct pte_read_hold *more_read_holds;
    struct pte_wait_queue join_waiters;
    struct pte_thread *reap_next;
    jmp_buf unwind;
    struct pte_os_thread_info identity;
};

/*
 * Objects can be declared shared between processes, as with VitaSDK's library.
 * That changes nothing: a title has one process, which cannot share memory with
 * others, so whoever can reach an object is in this process.
 */
static inline int pte_pshared_is_valid(int pshared)
{
    return pshared == PTE_PTHREAD_PROCESS_PRIVATE ||
           pshared == PTE_PTHREAD_PROCESS_SHARED;
}

int pte_runtime_ensure(void);
pte_os_uid_t pte_runtime_registry_mutex(void);
pte_os_uid_t pte_runtime_key_mutex(void);

void pte_attr_set_defaults(struct pte_attr *attr);
int pte_attr_copy(const pte_pthread_attr_t *attr, struct pte_attr *result);
int pte_attr_find(const pte_pthread_attr_t *attr, struct pte_attr **result);
int pte_affinity_validate(size_t cpusetsize, const pte_cpu_set_t *cpuset);

uintptr_t pte_mutex_held_by(pte_pthread_t token);
int pte_mutex_wait_validate(const pte_pthread_mutex_t *mutex);
int pte_mutex_wait_unlock(pte_pthread_mutex_t *mutex);
int pte_mutex_wait_reacquire(pte_pthread_mutex_t *mutex);
int pte_mutex_adopt_waiter(pte_pthread_mutex_t *mutex,
                           const struct pte_thread *current,
                           struct pte_waiter *waiter);
void pte_rwlock_discard_holds(struct pte_thread *thread);

struct pte_lot *pte_lot_lock(const void *address);
void pte_lot_unlock(struct pte_lot *lot);
struct pte_waiter *pte_lot_first(const struct pte_lot *lot,
                                 const void *address);
size_t pte_lot_waiter_count(const void *address);

/* Without a clock, the one that the condition was created with. */
int pte_cond_wait_until(pte_pthread_cond_t *cond, pte_pthread_mutex_t *mutex,
                        const enum pte_os_clock *clock_id,
                        const struct timespec *absolute);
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
struct pte_thread *pte_thread_find_current(void);

static inline struct pte_thread *pte_thread_current_record(void)
{
    struct pte_thread *record = pte_os_thread_cache_peek();

    return record != NULL ? record : pte_thread_find_current();
}

static inline uint32_t pte_thread_owner(const struct pte_thread *record)
{
    return record->token & PTE_OWNER_MASK;
}

void pte_tiny_lock_wait(struct pte_tiny_lock *lock);

static inline void pte_tiny_lock(struct pte_tiny_lock *lock)
{
    if (atomic_exchange_explicit(&lock->held, 1U, memory_order_acquire) != 0U)
        pte_tiny_lock_wait(lock);
}

static inline void pte_tiny_unlock(struct pte_tiny_lock *lock)
{
    atomic_store_explicit(&lock->held, 0U, memory_order_release);
}

static inline void pte_cpu_relax(void)
{
#if defined(__arm__) || defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#else
    atomic_signal_fence(memory_order_seq_cst);
#endif
}

void pte_wait_queue_append(struct pte_wait_queue *queue,
                           struct pte_waiter *waiter);
void pte_wait_queue_prepend(struct pte_wait_queue *queue,
                            struct pte_waiter *waiter);
void pte_wait_queue_remove(struct pte_wait_queue *queue,
                           struct pte_waiter *waiter);
struct pte_waiter *pte_wait_queue_pop(struct pte_wait_queue *queue);
int pte_park_prepare(struct pte_waiter *waiter, struct pte_thread *thread,
                     void *owner);
int pte_park_may_spin(atomic_uint *skips);
int pte_park_keep_spinning(struct pte_spin *spin, atomic_uint *skips);
void pte_park_spin(struct pte_waiter *waiter, atomic_uint *skips);
int pte_park_wait(struct pte_waiter *waiter, enum pte_os_clock clock_id,
                  const struct timespec *absolute, int cancel_mode);
void pte_park_grant(struct pte_waiter *waiter, int result,
                    struct pte_wakes *wakes);
void pte_park_send(const struct pte_wakes *wakes);
int pte_park_granted(struct pte_waiter *waiter);
void pte_park_settle(struct pte_waiter *waiter);

void pte_cleanup_run_all(struct pte_thread *record);
int pte_cancel_pending_enabled(struct pte_thread *record);
int pte_cancel_sleep(uint64_t duration_us);
_Noreturn void pte_cancel_deliver(struct pte_thread *record);
void pte_tsd_run_destructors(struct pte_thread *record);
void pte_tsd_discard(struct pte_thread *record);
void pte_emutls_discard(struct pte_thread *record);

int pte_timespec_validate(const struct timespec *value);
int pte_timespec_to_us_ceil(const struct timespec *value, uint64_t *result);
int pte_deadline_remaining(enum pte_os_clock clock_id,
                           const struct timespec *absolute,
                           uint64_t *remaining_us);
uint32_t pte_wait_chunk(uint64_t remaining_us);

int pte_map_thread_error(int os_error);
int pte_map_mutex_error(int os_error, int try_only);
int pte_map_wait_error(int os_error);

#endif
