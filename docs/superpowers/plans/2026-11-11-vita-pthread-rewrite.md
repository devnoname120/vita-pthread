# Vita pthread Rewrite Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build a clean-room VitaSDK pthread library whose blocking, timing, cancellation, and lifecycle semantics are implemented with public SCE thread-manager primitives and verified by the same state machines running against a host backend.

**Architecture:** Public pthread symbols are implemented by focused C modules over an internal SCE-shaped backend. The Vita backend is a thin direct wrapper; the host backend supplies the same thread, mutex, event-flag, clock, and read/write-lock contract so lifecycle and synchronization tests exercise production state machines unchanged. Direct SCE mutex and read/write-lock paths are used where semantics align; cancellable abstractions use per-thread SCE event flags and explicit queues.

**Tech Stack:** C11, CMake, Ninja, public VitaSDK `psp2/kernel/threadmgr` APIs, CTest, host pthreads for the test backend, AddressSanitizer, UndefinedBehaviorSanitizer, ThreadSanitizer where supported.

---

## File map

### Build and packaging

- `CMakeLists.txt`: target selection, library/test targets, install rules, sanitizer options, Vita test artifact.
- `cmake/VitaPthreadWarnings.cmake`: warning policy shared by host and Vita builds.
- `LICENSE`: permissive license for the clean-room implementation.
- `README.md`: support matrix, integration, compatibility differences, build/test instructions.

### Public headers

- `include/pthread.h`: VitaSDK-compatible pthread constants, cleanup macros, and declarations.
- `include/semaphore.h`: existing VitaSDK semaphore ABI and declarations.
- `include/sched.h`: scheduler and CPU-set declarations.
- `include/pte_types.h`: Vita-compatible `pid_t` and integer CPU-set type.

### Internal runtime

- `src/pte_api.h`: host-prefixed/target-public symbol macro, internal ABI-compatible typedefs, public function declarations used by tests.
- `src/pte_backend.h`: SCE-shaped backend contract and backend-neutral object-info structures.
- `src/pte_internal.h`: shared records, queue nodes, constants, lock ordering, and internal prototypes.
- `src/pte_runtime.c`: one-time global runtime initialization/termination and current-thread adoption.
- `src/pte_registry.c`: generation-tagged `pthread_t` allocation, lookup, references, and reap.
- `src/pte_time.c`: checked `timespec` conversion, absolute-deadline accounting, and chunked waits.
- `src/pte_error.c`: operation-specific SCE-to-POSIX error mapping.
- `src/pte_park.c`: per-thread persistent event-flag wait primitive and FIFO waiter helpers.

### Threading and state

- `src/pte_attr.c`: thread and synchronization attribute objects.
- `src/pte_thread.c`: create, trampoline, return, exit, join, detach, self, equality.
- `src/pte_cancel.c`: cleanup stack, pending cancellation, state/type, cancellation delivery.
- `src/pte_tsd.c`: key registry, per-thread values, destructor passes.
- `src/pte_once.c`: retryable once state machine.
- `src/pte_sched.c`: scheduling, affinity, yield/delay, signal-validation stubs.

### Synchronization

- `src/pte_mutex.c`: native SCE-backed mutexes and mutex attributes.
- `src/pte_cond.c`: dynamically bound condition variables over parking queues.
- `src/pte_sem.c`: unnamed semaphore count/queue and named-semaphore stubs.
- `src/pte_rwlock.c`: native SCE read/write locks and attributes.
- `src/pte_barrier.c`: generation barrier over a parking queue.
- `src/pte_spin.c`: bounded atomic spinning with SCE yield.

### Backends

- `src/backend/pte_backend_vita.c`: direct public SCE mappings and VitaSDK per-thread cache access.
- `tests/host/pte_backend_host.c`: host implementation of the SCE-shaped backend.

### Tests

- `tests/host/test.h`: assertion helpers, watchdog, and deterministic scheduling hooks.
- `tests/host/test_main.c`: suite runner.
- `tests/host/test_time.c`: deadline and overflow tests.
- `tests/host/test_registry.c`: token generation and stale-handle tests.
- `tests/host/test_thread.c`: lifecycle and join/detach tests.
- `tests/host/test_cancel.c`: cancellation/cleanup race tests.
- `tests/host/test_mutex.c`: mutex type/ownership/timing tests.
- `tests/host/test_cond.c`: condition-variable race and binding tests.
- `tests/host/test_sem.c`: semaphore grant/cancel/overflow tests.
- `tests/host/test_rwlock.c`: native read/write-lock behavior tests.
- `tests/host/test_barrier.c`: multi-generation barrier tests.
- `tests/host/test_once.c`: initializer contention/failure tests.
- `tests/host/test_tsd.c`: key/destructor tests.
- `tests/host/test_sched.c`: priority/affinity validation tests.
- `tests/host/test_stress.c`: randomized high-iteration lifecycle and queue races.
- `tests/abi/freestanding/*`: minimal target-like headers for public-header ABI compilation without host pthread typedef collisions.
- `tests/abi/header_c.c`: C public-header compile assertions.
- `tests/abi/header_cpp.cpp`: C++ public-header/cleanup-macro compile assertions.
- `tests/vita/main.c`: device-side progress-reporting stress runner.
- `tests/vita/sce_sys/param.sfo`: generated by VitaSDK packaging rather than checked in.

---

### Task 1: Establish repository, build graph, and a deliberately failing test runner

**Files:**
- Create: `CMakeLists.txt`
- Create: `cmake/VitaPthreadWarnings.cmake`
- Create: `LICENSE`
- Create: `tests/host/test.h`
- Create: `tests/host/test_main.c`

- [ ] **Step 1: Initialize the local repository and remove the inspection-only script**

Run:

```sh
rm -f safe-script-9f2a.sh
git init
git branch -M main
```

Expected: an empty `main` repository with only the design and plan documents untracked.

- [ ] **Step 2: Write a runner that calls a missing foundation suite**

Create `tests/host/test_main.c` with this exact initial dependency:

```c
#include "test.h"

int test_foundation_suite(void);

int main(void)
{
    return test_foundation_suite();
}
```

Create `tests/host/test.h` with assertion functions that return a nonzero suite result rather than aborting, so cleanup and watchdog output remain visible:

```c
#ifndef VITA_PTHREAD_TEST_H
#define VITA_PTHREAD_TEST_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

int pte_test_fail(const char *file, int line, const char *expr,
                  long long actual, long long expected);

#define PTE_EXPECT_EQ(actual, expected)                                      \
    do {                                                                     \
        long long pte_actual_ = (long long)(actual);                          \
        long long pte_expected_ = (long long)(expected);                      \
        if (pte_actual_ != pte_expected_)                                     \
            return pte_test_fail(__FILE__, __LINE__, #actual,                 \
                                 pte_actual_, pte_expected_);                  \
    } while (0)

#define PTE_EXPECT_TRUE(expr)                                                 \
    do {                                                                     \
        if (!(expr))                                                          \
            return pte_test_fail(__FILE__, __LINE__, #expr, 0, 1);            \
    } while (0)

#endif
```

- [ ] **Step 3: Add the host build before a suite implementation exists**

`CMakeLists.txt` must configure C11, create `vita-pthread-tests` from `test_main.c`, enable CTest, and register one test. It must not yet define `test_foundation_suite`.

- [ ] **Step 4: Configure and build to verify RED**

Run:

```sh
cmake -S . -B build/host -G Ninja -DPTE_BUILD_TESTS=ON
cmake --build build/host
```

Expected: link failure with an undefined reference to `test_foundation_suite`.

- [ ] **Step 5: Add the minimal foundation suite and assertion implementation**

Add `tests/host/test_foundation.c`:

```c
#include "test.h"

int pte_test_fail(const char *file, int line, const char *expr,
                  long long actual, long long expected)
{
    fprintf(stderr, "%s:%d: %s: got %lld, expected %lld\n",
            file, line, expr, actual, expected);
    return 1;
}

int test_foundation_suite(void)
{
    PTE_EXPECT_EQ(sizeof(uint32_t), 4);
    return 0;
}
```

Add the file to the test target.

- [ ] **Step 6: Build and run to verify GREEN**

Run:

```sh
cmake --build build/host
ctest --test-dir build/host --output-on-failure
```

Expected: one passing test and no compiler warnings.

- [ ] **Step 7: Commit the foundation**

```sh
git add CMakeLists.txt cmake LICENSE tests docs
git commit -m "build: establish clean-room pthread project"
```

---

### Task 2: Define the SCE-shaped backend contract and host backend

**Files:**
- Create: `src/pte_backend.h`
- Create: `tests/host/pte_backend_host.c`
- Create: `tests/host/test_backend.c`
- Modify: `tests/host/test_main.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write failing backend tests**

Tests must require these behaviors from real host threads:

```c
static int backend_mutex_excludes_other_thread(void);
static int backend_event_preserves_preposted_bits(void);
static int backend_event_wait_clears_only_requested_bits(void);
static int backend_thread_wait_reports_completion(void);
static int backend_rwlock_allows_parallel_readers(void);
```

The preposted event test must set `0x01` before waiting and assert that the wait returns immediately with `0x01`. The clear test must start with `0x03`, wait for `0x01` using clear-pattern mode, and then poll `0x02` successfully.

- [ ] **Step 2: Build to verify RED**

Run:

```sh
cmake --build build/host
```

Expected: compile failure because `pte_backend.h` and backend functions do not exist.

- [ ] **Step 3: Define the exact backend contract**

`src/pte_backend.h` must define fixed-width public-neutral types and functions in these groups:

```c
typedef int32_t pte_os_uid_t;
typedef uint64_t pte_os_time_us_t;
typedef int (*pte_os_thread_entry_t)(size_t, void *);

enum pte_os_clock {
    PTE_OS_CLOCK_REALTIME,
    PTE_OS_CLOCK_MONOTONIC
};

enum pte_os_wait_mode {
    PTE_OS_WAIT_OR = 1,
    PTE_OS_WAIT_CLEAR_PATTERN = 4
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
```

Declare create/start/wait/delete/current-thread functions; mutex functions; event functions; read/write-lock functions; clock/yield functions; priority/affinity functions; and current-thread cache get/set functions. Every function returns zero/success or a negative backend error. Define backend error constants mirroring only the SCE classes the core needs.

- [ ] **Step 4: Implement the host backend minimally**

The host backend must maintain a mutex-protected UID table for threads and synchronization objects. Event flags use a host mutex and condition variable with a persistent `uint32_t pattern`. `pte_os_event_wait()` must test the current pattern before blocking and apply clear-pattern semantics while still holding the event mutex.

Host thread objects keep `pthread_t`, completion state, status, priority, and affinity. Thread start copies the argument bytes before launch, matching `sceKernelStartThread()`.

- [ ] **Step 5: Run backend tests to verify GREEN**

Run:

```sh
cmake --build build/host
ctest --test-dir build/host --output-on-failure
```

Expected: foundation and backend tests pass.

- [ ] **Step 6: Commit**

```sh
git add src/pte_backend.h tests/host CMakeLists.txt
git commit -m "test: add SCE-shaped host backend"
```

---

### Task 3: Implement checked time/deadline arithmetic and error mapping

**Files:**
- Create: `src/pte_time.c`
- Create: `src/pte_error.c`
- Create: `src/pte_internal.h`
- Create: `tests/host/test_time.c`
- Modify: `tests/host/test_main.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write failing time tests**

Tests must cover:

```c
PTE_EXPECT_EQ(pte_timespec_validate(&(struct timespec){0, 0}), 0);
PTE_EXPECT_EQ(pte_timespec_validate(&(struct timespec){-1, 0}), EINVAL);
PTE_EXPECT_EQ(pte_timespec_validate(&(struct timespec){0, 1000000000L}), EINVAL);
PTE_EXPECT_EQ(pte_timespec_to_us_ceil(&(struct timespec){0, 1}, &us), 0);
PTE_EXPECT_EQ(us, 1);
```

Add cases for exact microseconds, nanosecond rounding, negative values, `UINT64_MAX` overflow, already-expired absolute deadlines, a remaining duration larger than `UINT32_MAX`, and realtime versus monotonic clock selection.

- [ ] **Step 2: Build to verify RED**

Expected: undefined time-helper symbols.

- [ ] **Step 3: Implement minimal checked helpers**

Required internal signatures:

```c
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
```

Use overflow checks before multiplication/addition. `pte_wait_chunk()` returns `UINT32_MAX` for larger values and at least one for a positive nonzero duration.

- [ ] **Step 4: Run tests to verify GREEN**

Expected: all time/error tests pass without signed-overflow sanitizer findings.

- [ ] **Step 5: Commit**

```sh
git add src/pte_time.c src/pte_error.c src/pte_internal.h tests/host/test_time.c CMakeLists.txt
git commit -m "feat: add checked timeout and error translation"
```

---

### Task 4: Implement runtime initialization and generation-tagged registry

**Files:**
- Create: `src/pte_api.h`
- Create: `src/pte_runtime.c`
- Create: `src/pte_registry.c`
- Create: `tests/host/test_registry.c`
- Modify: `src/pte_internal.h`
- Modify: `tests/host/test_main.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write failing registry tests**

Tests must establish:

- token zero is never issued;
- two live records have distinct tokens;
- lookup increments a reference and reap removes the slot without freeing while a reference remains;
- reusing a slot changes the upper generation bits;
- the stale token returns `ESRCH` after reuse;
- concurrent initialization creates one set of global backend objects;
- a host thread with no cached record is adopted exactly once under concurrent `vpthread_self()` calls.

- [ ] **Step 2: Build to verify RED**

Expected: missing runtime and registry symbols.

- [ ] **Step 3: Define internal ABI-compatible types and symbol prefixing**

`src/pte_api.h` must use:

```c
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
```

The host prefix intentionally turns `pthread_create` into `vpthread_create`, avoiding collisions with the host backend's real pthread library.

- [ ] **Step 4: Implement runtime initialization**

Use an atomic integer with states 0, 1, 2. The winning thread creates global registry/key/once mutexes. Waiting threads call `pte_os_yield()` while state is 1. Failed initialization deletes completed objects and resets to 0.

- [ ] **Step 5: Implement token registry and references**

Use 1023 slots. Encode token as:

```c
token = (generation << 10) | (slot + 1);
```

Each slot stores a record pointer and 22-bit nonzero generation. Lookup validates token components under the registry mutex, increments `record->references`, and rejects removed records. Reap clears the slot, advances generation, marks the record removed, and frees only when no references remain.

- [ ] **Step 6: Implement current-thread adoption**

Use backend cache get/set first. On a miss, capture the current SCE-shaped thread identity, allocate a detached foreign record, create its state mutex and parking event, register it, and install the cache. Serialize duplicate adoption by current OS UID and identity snapshot.

- [ ] **Step 7: Run tests to verify GREEN under sanitizers**

Run:

```sh
cmake -S . -B build/asan -G Ninja -DPTE_BUILD_TESTS=ON -DPTE_SANITIZE=address,undefined
cmake --build build/asan
ctest --test-dir build/asan --output-on-failure
```

Expected: all registry tests pass with no sanitizer diagnostics.

- [ ] **Step 8: Commit**

```sh
git add src tests/host CMakeLists.txt
git commit -m "feat: add pthread runtime and stale-safe thread registry"
```

---

### Task 5: Implement attributes, priority mapping, and thread creation/exit/join/detach

**Files:**
- Create: `src/pte_attr.c`
- Create: `src/pte_thread.c`
- Create: `tests/host/test_thread.c`
- Modify: `src/pte_api.h`
- Modify: `src/pte_internal.h`
- Modify: `tests/host/test_main.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write failing attribute tests**

Cover init/destroy, joinable default, 160 default priority, explicit scheduling default, system scope, stack-size minimum, invalid detach state, invalid policy, unsupported nonzero guard size at creation, and unsupported custom stack address at creation.

- [ ] **Step 2: Build to verify attribute tests fail**

Expected: missing `vpthread_attr_*` symbols.

- [ ] **Step 3: Implement attribute objects**

Store a magic value, stack pointer/size, detach state, `sched_param`, policy, inherit mode, scope, and guard size. Attribute getters validate both outer pointer and live object. Destroy clears the caller's pointer and frees the object.

- [ ] **Step 4: Run attribute tests to verify GREEN**

- [ ] **Step 5: Write failing lifecycle tests**

Create tests for:

```c
static void *return_argument(void *value) { return value; }
static void *call_explicit_exit(void *value) { vpthread_exit(value); }
```

Required cases: create/join return value; explicit exit value; detached thread cannot be joined; detach while running; detach after exit; self-join returns `EDEADLK`; two competing joiners yield one success and one `EINVAL`; stale token after join returns `ESRCH`; repeated create/join cycles reuse slots without token aliasing; start failure rolls back every backend object.

- [ ] **Step 6: Build to verify lifecycle tests fail**

Expected: missing thread symbols.

- [ ] **Step 7: Implement the thread trampoline and normal return**

The trampoline installs the current-record cache, calls `setjmp(record->unwind)`, invokes the user start routine on the initial pass, and funnels both normal return and longjmp exits through one finalizer. Publish result under the record state mutex and set the joiner's wake bit before releasing the mutex.

- [ ] **Step 8: Implement join/detach and kernel-state handoff**

Join claims one waiter, blocks through the parking primitive added in Task 6 initially as a simple event wait, calls backend thread-wait after userspace exit publication, deletes the backend thread, reaps the record, and returns the stored pointer. Detach marks running records for self-delete and reaps already-exited records after backend wait/delete.

- [ ] **Step 9: Run lifecycle tests repeatedly**

Run:

```sh
for i in $(seq 1 100); do ctest --test-dir build/asan --output-on-failure || exit 1; done
```

Expected: 100 clean passes.

- [ ] **Step 10: Commit**

```sh
git add src/pte_attr.c src/pte_thread.c src/pte_api.h src/pte_internal.h tests/host/test_thread.c CMakeLists.txt
git commit -m "feat: implement pthread thread lifecycle"
```

---

### Task 6: Implement parking, deferred cancellation, and cleanup handlers

**Files:**
- Create: `src/pte_park.c`
- Create: `src/pte_cancel.c`
- Create: `tests/host/test_cancel.c`
- Modify: `src/pte_thread.c`
- Modify: `src/pte_internal.h`
- Modify: `src/pte_api.h`
- Modify: `tests/host/test_main.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write failing persistent-wake tests**

Test that a wake posted after queue insertion but before the backend wait is entered is observed without timeout. Add a barrier hook in the host backend that pauses immediately before event wait; post the wake while paused, release the hook, and assert completion.

- [ ] **Step 2: Build to verify RED**

- [ ] **Step 3: Implement waiter queue and event wait**

Define `struct pte_waiter` with links, thread pointer, state, result, and owner pointer. Implement append/remove/pop, `pte_park_prepare()`, `pte_park_wait()`, and `pte_park_wake()`. Clear only `PTE_PARK_WAKE` before queue insertion. Wait for `PTE_PARK_WAKE | PTE_PARK_CANCEL` with OR and clear-pattern flags. Recompute absolute deadline after every `UINT32_MAX` chunk.

- [ ] **Step 4: Run persistent-wake tests to verify GREEN**

- [ ] **Step 5: Write failing cancellation tests**

Required cases:

- cancellation pending before `pthread_testcancel()` exits with `PTHREAD_CANCELED`;
- disabled cancellation remains pending through a cancellation point;
- re-enable plus a later cancellation point delivers;
- cleanup handlers execute LIFO on cancellation and explicit exit;
- cleanup handlers do not execute after normal balanced pop with execute zero;
- async cancellation request returns `ENOTSUP` and leaves deferred type unchanged;
- join cancellation clears the join claim so a second joiner succeeds;
- cancel racing target exit never strands the target or double-reaps it.

- [ ] **Step 6: Build to verify cancellation tests fail**

- [ ] **Step 7: Implement cancellation state and delivery**

`pthread_cancel()` takes a thread reference, sets `cancel_pending` under its state mutex, and sets the target event's cancel bit. `pthread_testcancel()` checks enabled/pending and calls a no-return delivery function. Delivery records `PTHREAD_CANCELED`, marks the unwind reason, and longjmps for pthread-created threads. External threads run cleanup/TSD and call backend thread exit.

Implement `pte_push_cleanup()` and `pte_pop_cleanup()` against the current record. The finalizer executes the remaining stack only for explicit exit or cancellation.

- [ ] **Step 8: Refactor join onto the cancellation-safe parking protocol**

Before waiting, join installs a cleanup handler whose argument is the target record. On cancellation it removes the wait node and clears `join_claimed` while holding the target state mutex. Pop it without execution after successful join.

- [ ] **Step 9: Run cancellation tests and stress loop**

Expected: all tests pass for 10,000 cancel/exit race iterations with a watchdog under 30 seconds.

- [ ] **Step 10: Commit**

```sh
git add src/pte_park.c src/pte_cancel.c src/pte_thread.c src/pte_internal.h src/pte_api.h tests/host/test_cancel.c CMakeLists.txt
git commit -m "feat: add race-free deferred cancellation"
```

---

### Task 7: Implement native-backed mutexes and mutex attributes

**Files:**
- Create: `src/pte_mutex.c`
- Create: `tests/host/test_mutex.c`
- Modify: `src/pte_api.h`
- Modify: `src/pte_internal.h`
- Modify: `tests/host/test_main.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write failing mutex tests**

Cover explicit and static initialization, concurrent static-init race, normal lock/unlock, mutual exclusion counter stress, recursive depth, error-check self-lock, non-owner unlock, try-lock busy, absolute timeout, already-expired timeout, destroy-unlocked, destroy-locked `EBUSY`, process-shared `ENOTSUP`, and condition-wait ownership validation helper behavior.

- [ ] **Step 2: Build to verify RED**

- [ ] **Step 3: Implement lazy materialization and attributes**

Atomically load the caller's pointer. For a sentinel, allocate/create a candidate and compare-exchange it into place. Delete/free a losing candidate. Preserve distinct static sentinels for normal, recursive, and error-checking types.

- [ ] **Step 4: Implement lock paths**

Use the backend native mutex for blocking, try, timed, and unlock operations. Track owner OS UID and depth only after successful backend calls. Map self-lock to `EDEADLK` for normal/error-check and allow native recursion only for recursive mutexes. Reject non-owner unlock with `EPERM` before the backend call.

- [ ] **Step 5: Run mutex tests under ThreadSanitizer**

Run:

```sh
cmake -S . -B build/tsan -G Ninja -DPTE_BUILD_TESTS=ON -DPTE_SANITIZE=thread
cmake --build build/tsan
ctest --test-dir build/tsan --output-on-failure
```

Expected: no data-race reports in mutex metadata or lazy initialization.

- [ ] **Step 6: Commit**

```sh
git add src/pte_mutex.c src/pte_api.h src/pte_internal.h tests/host/test_mutex.c CMakeLists.txt
git commit -m "feat: implement SCE-backed pthread mutexes"
```

---

### Task 8: Implement dynamically bound condition variables

**Files:**
- Create: `src/pte_cond.c`
- Create: `tests/host/test_cond.c`
- Modify: `src/pte_internal.h`
- Modify: `src/pte_api.h`
- Modify: `tests/host/test_main.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write failing condition tests**

Required cases:

- signal after waiter is blocked;
- signal in the enqueue-before-kernel-wait window;
- signal before enqueue is not retained;
- broadcast wakes every current waiter once;
- timed wait returns `ETIMEDOUT` with the user mutex reacquired;
- cancellation returns through cleanup with the user mutex reacquired;
- a canceled waiter assigned a signal transfers it to the next waiter;
- concurrent waits with different mutexes return `EINVAL` while binding exists;
- binding clears when the last waiter leaves;
- wait without ownership returns `EPERM`;
- recursive depth greater than one returns `EINVAL`;
- destroy with waiters returns `EBUSY`;
- monotonic and realtime attributes select the correct backend clock.

- [ ] **Step 2: Build to verify RED**

- [ ] **Step 3: Implement condition attributes and materialization**

Condition records contain a magic, queue mutex UID, FIFO waiter list, waiter count, bound mutex pointer, and clock ID. Static initialization uses compare-and-exchange. Attribute clock accepts only realtime and monotonic; shared returns `ENOTSUP`.

- [ ] **Step 4: Implement wait/signal/broadcast**

Wait validates exactly one mutex ownership level, locks the condition queue, establishes or validates binding, prepares/enqueues its waiter, unlocks the user mutex, then parks. On wake/timeout/cancel it reacquires the queue mutex, resolves node state, transfers a consumed signal if canceling, clears binding when empty, unlocks the queue, reacquires the user mutex, and only then delivers cancellation.

Signal removes and marks the FIFO head before setting its wake event. Broadcast does the same for every current node.

- [ ] **Step 5: Run race tests with forced scheduling hooks**

Run the condition suite 5,000 times with host-backend hooks at enqueue, user-mutex release, pre-wait, wake, and timeout return. Expected: no hangs and no lost-wake assertion.

- [ ] **Step 6: Commit**

```sh
git add src/pte_cond.c src/pte_api.h src/pte_internal.h tests/host/test_cond.c CMakeLists.txt
git commit -m "feat: add cancellation-safe condition variables"
```

---

### Task 9: Implement unnamed semaphores and named-semaphore compatibility stubs

**Files:**
- Create: `src/pte_sem.c`
- Create: `tests/host/test_sem.c`
- Modify: `src/pte_api.h`
- Modify: `src/pte_internal.h`
- Modify: `tests/host/test_main.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write failing semaphore tests**

Cover initial value, try-wait success/`EAGAIN`, blocking FIFO order, post-before-kernel-wait persistence, timed wait, cancellation before/during wait, cancellation after direct grant with grant transfer, overflow with no partial mutation, post-multiple atomicity, destroy with waiters `EBUSY`, process-shared `ENOTSUP`, value reporting, and named functions returning `-1`/`ENOSYS`.

- [ ] **Step 2: Build to verify RED**

- [ ] **Step 3: Implement semaphore queue and count**

Use a queue mutex and `unsigned value`. A post grants directly to the FIFO head, setting its node result before wake. Validate `value + count` against `SEM_VALUE_MAX` after accounting for queued grants and before changing state. On cancellation after grant, transfer to the next waiter or increment the count.

- [ ] **Step 4: Preserve POSIX return convention**

Every semaphore API returns zero or `-1`; failures set current-thread `errno`. Pthread helper failures must be translated rather than returned directly.

- [ ] **Step 5: Run tests and 10,000 grant/cancel races**

Expected: token conservation invariant holds after every iteration.

- [ ] **Step 6: Commit**

```sh
git add src/pte_sem.c src/pte_api.h src/pte_internal.h tests/host/test_sem.c CMakeLists.txt
git commit -m "feat: implement queued POSIX semaphores"
```

---

### Task 10: Implement native read/write locks and atomic spinlocks

**Files:**
- Create: `src/pte_rwlock.c`
- Create: `src/pte_spin.c`
- Create: `tests/host/test_rwlock.c`
- Modify: `src/pte_api.h`
- Modify: `src/pte_internal.h`
- Modify: `tests/host/test_main.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write failing read/write-lock tests**

Cover static/explicit initialization, parallel readers, exclusive writer, try-read/try-write busy, timed read/write, writer progress while readers churn, write-owner unlock, incorrect unlock `EPERM`, destruction while active/waited `EBUSY`, and process-shared attributes.

- [ ] **Step 2: Write failing spinlock tests**

Cover static/explicit initialization, contention counter, try busy, non-owner unlock, process-shared rejection, destruction while locked, and a host-backend yield counter proving long contention eventually yields.

- [ ] **Step 3: Build to verify RED**

- [ ] **Step 4: Implement direct native RW-lock mapping**

Materialize a backend RW lock lazily. Record successful write owner/depth. Timed operations use checked realtime deadlines and backend duration chunks. Unlock uses write unlock for the recorded owner and otherwise native read unlock; ownership/underflow errors map to `EPERM`.

- [ ] **Step 5: Implement spinlocks**

Use an atomic owner token. Try-lock is one compare-exchange. Lock retries with processor relax and calls `pte_os_yield()` after a bounded attempt count. Unlock compares owner before storing zero with release semantics.

- [ ] **Step 6: Run tests under ASan/UBSan/TSan**

- [ ] **Step 7: Commit**

```sh
git add src/pte_rwlock.c src/pte_spin.c src/pte_api.h src/pte_internal.h tests/host/test_rwlock.c CMakeLists.txt
git commit -m "feat: add native rwlocks and bounded spinlocks"
```

---

### Task 11: Implement barriers and retryable once initialization

**Files:**
- Create: `src/pte_barrier.c`
- Create: `src/pte_once.c`
- Create: `tests/host/test_barrier.c`
- Create: `tests/host/test_once.c`
- Modify: `src/pte_api.h`
- Modify: `src/pte_internal.h`
- Modify: `tests/host/test_main.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write failing barrier tests**

Run 2, 3, 8, and 32 threads over at least 1,000 generations. Assert exactly one serial return per generation and no thread enters generation N+1 before all participants completed N. Test zero count `EINVAL`, destroy with waiters `EBUSY`, and process-shared rejection.

- [ ] **Step 2: Build to verify barrier RED**

- [ ] **Step 3: Implement generation barrier**

Under the barrier mutex, nonfinal arrivals enqueue with the current generation. The final arrival resets count, increments generation, marks/wakes every waiter from the completed generation, and returns the serial constant. Cancellation event bits are ignored because barrier wait is not a cancellation point.

- [ ] **Step 4: Run barrier tests to verify GREEN**

- [ ] **Step 5: Write failing once tests**

Cover 64 concurrent callers executing one initializer; repeated calls after completion; initializer calling `pthread_exit()`; initializer cancellation at a controlled cancellation point; retry by another thread after exit/cancel; and waiters targeting two independent once controls without cross-completion.

- [ ] **Step 6: Build to verify once RED**

- [ ] **Step 7: Implement once with global queue**

Use atomic states 0/1/2 in `pthread_once_t.state`. Under the global once mutex, enqueue waiters with the control pointer when state is running. The initializer pushes an internal cleanup record that resets state to zero and wakes matching waiters on exit/cancel. On normal return it marks state complete, sets `done`, wakes matching waiters, and removes cleanup without executing it.

- [ ] **Step 8: Run once tests to verify GREEN**

- [ ] **Step 9: Commit**

```sh
git add src/pte_barrier.c src/pte_once.c src/pte_api.h src/pte_internal.h tests/host/test_barrier.c tests/host/test_once.c CMakeLists.txt
git commit -m "feat: implement barriers and retryable pthread_once"
```

---

### Task 12: Implement thread-specific data and destructor iteration

**Files:**
- Create: `src/pte_tsd.c`
- Create: `tests/host/test_tsd.c`
- Modify: `src/pte_thread.c`
- Modify: `src/pte_internal.h`
- Modify: `src/pte_api.h`
- Modify: `tests/host/test_main.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write failing TSD tests**

Cover create/get-null/set/get/replace, null value removal, deleted key rejection, key delete not invoking destructor, destructor on normal return, explicit exit, and cancellation, destructor value cleared before call, destructor reinstalling a value for exactly four passes, multiple-key destructor traversal, and bounded key exhaustion without random collisions.

- [ ] **Step 2: Build to verify RED**

- [ ] **Step 3: Implement bounded non-recycled key registry**

Allocate key records under the global key mutex with active flag, monotonic ID, and destructor. Deleted records become inactive tombstones and are retained through process termination, preventing a stale key pointer from aliasing a later key.

- [ ] **Step 4: Implement per-thread sparse associations**

Store a linked list only for values actually set. `setspecific(NULL)` removes/frees the association. `getspecific()` returns null for an inactive key.

- [ ] **Step 5: Integrate destructor passes into finalization**

For each pass, find active keys with nonnull values and destructors, clear the association before the call, release internal locks, and invoke the destructor. Stop early when a complete pass invokes none; stop after four passes otherwise.

- [ ] **Step 6: Run tests under sanitizers**

- [ ] **Step 7: Commit**

```sh
git add src/pte_tsd.c src/pte_thread.c src/pte_internal.h src/pte_api.h tests/host/test_tsd.c CMakeLists.txt
git commit -m "feat: add deterministic thread-specific data"
```

---

### Task 13: Implement scheduler, affinity, delay, signal-validation, and compatibility functions

**Files:**
- Create: `src/pte_sched.c`
- Create: `tests/host/test_sched.c`
- Modify: `src/pte_attr.c`
- Modify: `src/pte_api.h`
- Modify: `tests/host/test_main.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write failing scheduler tests**

Cover priority min/max 128/191; mapping 128→191, 160→159, 191→128; invalid policies; set/get preserving requested priority; affinity size/mask validation; three reported processors; yield; cancellable `pthread_delay_np`; `pthread_kill(thread, 0)` validation; nonzero signal `ENOTSUP`; `pthread_sigmask` `ENOTSUP`; `pthread_atfork` `ENOSYS`; and concurrency getter/setter behavior.

- [ ] **Step 2: Build to verify RED**

- [ ] **Step 3: Implement scheduler and affinity mapping**

Support only `SCHED_OTHER`. Apply `319 - requested_priority` to the backend. Store the requested value in the thread record after successful change. CPU sets are integer masks restricted to the three user CPUs and require `cpusetsize >= sizeof(cpu_set_t)`.

- [ ] **Step 4: Implement cancellable delay**

Validate a relative `timespec`, compute a monotonic deadline, clear stale wake state, and wait only for the cancel bit until timeout. Timeout is success; enabled cancellation delivers.

- [ ] **Step 5: Run tests to verify GREEN**

- [ ] **Step 6: Commit**

```sh
git add src/pte_sched.c src/pte_attr.c src/pte_api.h tests/host/test_sched.c CMakeLists.txt
git commit -m "feat: add Vita pthread scheduling and compatibility APIs"
```

---

### Task 14: Write public headers and verify C/C++ ABI compatibility

**Files:**
- Create: `include/pthread.h`
- Create: `include/semaphore.h`
- Create: `include/sched.h`
- Create: `include/pte_types.h`
- Create: `tests/abi/freestanding/stddef.h`
- Create: `tests/abi/freestanding/stdint.h`
- Create: `tests/abi/freestanding/time.h`
- Create: `tests/abi/freestanding/signal.h`
- Create: `tests/abi/freestanding/sys/types.h`
- Create: `tests/abi/freestanding/sys/sched.h`
- Create: `tests/abi/freestanding/sys/_pthreadtypes.h`
- Create: `tests/abi/freestanding/bits/posix_opt.h`
- Create: `tests/abi/header_c.c`
- Create: `tests/abi/header_cpp.cpp`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write public-header compile fixtures before headers exist**

The C fixture must assert:

```c
_Static_assert(sizeof(pthread_t) == 4, "pthread_t ABI");
_Static_assert(sizeof(pthread_once_t) == 16, "pthread_once_t ABI");
_Static_assert(PTHREAD_CANCEL_ENABLE == 0, "cancel state ABI");
_Static_assert(PTHREAD_CANCEL_DISABLE == 1, "cancel state ABI");
_Static_assert(PTHREAD_CANCEL_ASYNCHRONOUS == 0, "cancel type ABI");
_Static_assert(PTHREAD_CANCEL_DEFERRED == 1, "cancel type ABI");
```

It must instantiate every static initializer and assign every public function to a correctly typed function pointer. The C++ fixture must compile nested `pthread_cleanup_push/pop` scopes and `extern "C"` declarations.

- [ ] **Step 2: Compile to verify RED**

Run the ABI targets with `-nostdinc` and only `tests/abi/freestanding` plus `include`. Expected: missing public headers.

- [ ] **Step 3: Implement concise clean-room headers**

Retain the existing constants, pointer-based typedef source, static initializer values, cleanup-node ABI, cleanup macros, API declarations, GNU compatibility aliases, and `_GTHREAD_USE_MUTEX_INIT_FUNC=1`. Do not copy old implementation prose or LGPL text.

The headers must be self-contained and include every type they name. Preserve the historical fixed-signature `int sem_open(...)` declaration for VitaSDK source compatibility and document it in `README.md`.

- [ ] **Step 4: Compile C and C++ fixtures to verify GREEN**

Expected: clean compilation with `-Wall -Wextra -Werror -pedantic` in C11 and C++17 modes.

- [ ] **Step 5: Compare exported API declarations against the inventory**

Generate a sorted declaration/symbol list and compare it against the inventory captured from VitaSDK's pinned pthread package. Expected: all existing symbols present; any added helper remains hidden/internal.

- [ ] **Step 6: Commit**

```sh
git add include tests/abi CMakeLists.txt
git commit -m "feat: publish VitaSDK-compatible pthread headers"
```

---

### Task 15: Implement direct Vita backend and target packaging

**Files:**
- Create: `src/backend/pte_backend_vita.c`
- Create: `tests/vita/main.c`
- Modify: `CMakeLists.txt`
- Modify: `src/pte_backend.h`
- Modify: `README.md`

- [ ] **Step 1: Write a compile-only Vita backend contract test**

Add a target that compiles every backend function with the VitaSDK headers and links all public pthread objects into `libpthread.a`. The target must fail if any backend contract function is missing.

- [ ] **Step 2: Verify RED with a Vita toolchain or target-header stub build**

Expected: missing Vita backend implementation.

- [ ] **Step 3: Map backend operations directly to SCE APIs**

Use:

- `sceKernelCreateThread`, `sceKernelStartThread`, `sceKernelWaitThreadEnd`, `sceKernelDeleteThread`, `sceKernelExitThread`, `sceKernelExitDeleteThread`;
- `sceKernelCreateMutex`, lock/try/unlock/delete/info;
- `sceKernelCreateEventFlag`, set/clear/wait/delete;
- `sceKernelCreateRWLock`, read/write/try/unlock/delete/info;
- `sceKernelGetThreadId`, info, priority, affinity, priority/affinity change;
- `sceKernelGetProcessTimeWide` for monotonic time and `clock_gettime` for realtime;
- `sceKernelDelayThread(0)` for yield;
- `vitasdk_get_pthread_data(0)` only as the current-thread record cache.

Translate raw SCE results to the backend error classes in this file, preserving operation context in the core.

- [ ] **Step 4: Build device-side high-risk tests**

`tests/vita/main.c` must print a monotonically increasing phase number before each lifecycle/cancellation/condition/semaphore test, enforce an outer watchdog thread, and return nonzero on the first invariant failure. Package a VPK only when VitaSDK's CMake helpers are present.

- [ ] **Step 5: Cross-build**

Run:

```sh
cmake -S . -B build/vita -G Ninja -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" -DPTE_BUILD_VITA_TESTS=ON
cmake --build build/vita
```

Expected: `libpthread.a`, Vita test SELF, and VPK. If no VitaSDK toolchain exists locally, run the target-header stub build and record the missing external toolchain as an unexecuted verification item rather than claiming a cross-build.

- [ ] **Step 6: Commit**

```sh
git add src/backend/pte_backend_vita.c tests/vita CMakeLists.txt README.md
git commit -m "feat: add direct SCE backend and Vita stress target"
```

---

### Task 16: Add full stress matrix, documentation, and release verification

**Files:**
- Create: `tests/host/test_stress.c`
- Create: `README.md` if not already created; otherwise complete it
- Create: `docs/compatibility.md`
- Create: `docs/testing.md`
- Modify: `tests/host/test_main.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write failing aggregate invariants**

The stress suite must run randomized scheduling for at least:

- 50,000 create/join/detach cycles across worker pools;
- 100,000 condition enqueue/signal/cancel races;
- 100,000 semaphore grant/cancel races with token conservation checks;
- 10,000 once initializer exit/cancel retries;
- 10,000 barrier generations;
- sustained reader churn with a bounded writer-completion deadline;
- stale-token probes after forced registry-slot reuse.

Each subtest has a watchdog and emits its seed on failure.

- [ ] **Step 2: Run to expose any remaining failures**

Run debug, ASan/UBSan, and TSan configurations. Any failure must first be minimized into a deterministic regression test in the owning suite before changing production code.

- [ ] **Step 3: Fix each reproduced defect through RED/GREEN cycles**

For every failure: add the smallest deterministic test, confirm it fails for the observed reason, make the minimum implementation change, rerun the owning suite, then rerun the full stress seed.

- [ ] **Step 4: Complete documentation**

`README.md` must include build/install/use instructions and a concise support table. `docs/compatibility.md` must enumerate async cancellation, process-shared objects, custom stacks/guards, signals/fork, named semaphores, and adopted-thread limitations. `docs/testing.md` must record exact commands, sanitizer availability, Vita build/device status, and reproducible stress seeds.

- [ ] **Step 5: Run final verification from clean build directories**

Run:

```sh
rm -rf build/final-debug build/final-asan build/final-tsan
cmake -S . -B build/final-debug -G Ninja -DPTE_BUILD_TESTS=ON
cmake --build build/final-debug
ctest --test-dir build/final-debug --output-on-failure

cmake -S . -B build/final-asan -G Ninja -DPTE_BUILD_TESTS=ON -DPTE_SANITIZE=address,undefined
cmake --build build/final-asan
ctest --test-dir build/final-asan --output-on-failure

cmake -S . -B build/final-tsan -G Ninja -DPTE_BUILD_TESTS=ON -DPTE_SANITIZE=thread
cmake --build build/final-tsan
ctest --test-dir build/final-tsan --output-on-failure
```

Expected: all supported configurations pass with zero warnings and zero sanitizer diagnostics.

- [ ] **Step 6: Audit symbols and working tree**

Run:

```sh
nm -gU build/final-debug/libpthread.a | awk '{print $3}' | sort -u
git status --short
git diff --check
```

Expected: public symbol inventory matches the compatibility list, no whitespace errors, and only intended files remain.

- [ ] **Step 7: Commit final verification and docs**

```sh
git add tests docs README.md CMakeLists.txt
git commit -m "test: complete pthread stress and compatibility verification"
```

---

## Self-review results

### Spec coverage

- ABI/layout/static initializers: Tasks 4 and 14.
- Native SCE thread, mutex, event, and RW-lock integration: Tasks 2, 7, 10, and 15.
- Generation-safe thread identity and lifecycle: Tasks 4 and 5.
- Deferred cancellation and cleanup: Task 6 plus cancellation-specific cases in Tasks 8 and 9.
- Conditions, semaphores, barriers, spinlocks, and once: Tasks 7 through 11.
- TSD/destructors: Task 12.
- Scheduling, affinity, signals, and compatibility stubs: Task 13.
- 64-bit clocks and timeout chunking: Task 3 and every timed-object task.
- Host stress/sanitizers and Vita-target verification: Tasks 15 and 16.
- Documentation of intentional limitations: Tasks 14 through 16.

### Placeholder scan

The plan contains no `TBD`, deferred implementation marker, or unspecified “handle errors” step. Every unsupported behavior has a required return value and test. Every production subsystem begins with an explicit failing test and expected failure mode.

### Type consistency

All public-neutral implementation types use the `pte_` prefix. Host public symbols use the `v` prefix through `PTE_API`, producing names such as `vpthread_create`; Vita builds emit the normal symbols. Backend UIDs are signed 32-bit values, deadlines are unsigned 64-bit microseconds, and public `pthread_t` remains an unsigned 32-bit token throughout.
