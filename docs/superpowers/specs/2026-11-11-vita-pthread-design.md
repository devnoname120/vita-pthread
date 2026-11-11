# Vita pthread: clean-room SCE-native design

**Date:** 2026-11-11  
**Status:** implementation specification  
**Target:** VitaSDK user-mode applications on PS Vita firmware 3.60 and later

## 1. Objective

Replace the current VitaSDK `pthread-embedded` port with a new implementation whose synchronization and thread lifecycle are designed around PS Vita kernel primitives rather than around the polling-oriented portability layer inherited from pthreads-win32.

The implementation must remain source- and ABI-compatible with the pthread surface currently exposed by VitaSDK/newlib where that surface is technically sound. Where the existing surface is impossible to implement safely or is already non-conforming, the implementation must fail explicitly and document the limitation rather than emulate success with unsafe behavior.

## 2. Constraints

- `pthread_t` remains a 32-bit opaque value.
- Attribute, mutex, condition-variable, read/write-lock, spinlock, barrier, key, and semaphore objects retain the pointer-based layouts defined by VitaSDK newlib's `sys/_pthreadtypes.h`.
- Existing static initializer sentinel values remain valid:
  - normal mutex: `(pthread_mutex_t)-1`
  - recursive mutex: `(pthread_mutex_t)-2`
  - error-checking mutex: `(pthread_mutex_t)-3`
  - condition variable, read/write lock, and spinlock: `(type)-1`
- `pthread_once_t` retains its current four-field, 16-byte Vita ABI.
- The library remains a static archive named `libpthread.a` and installs `pthread.h`, `semaphore.h`, `sched.h`, and `pte_types.h`.
- No private firmware-only API is required for correctness. Public SCE thread-manager APIs are the target backend.
- Process-shared synchronization is not supported because ordinary VitaSDK heap objects are process-local and the public ABI does not carry the naming/shared-memory contract needed to make pointer-backed objects safely process-shared.

## 3. Evidence from the current implementation

The existing Vita OS abstraction has failure modes that cannot be repaired locally:

- cancellation, semaphore waits, and joins poll in bounded sleep loops;
- timeout accounting uses the low 32 bits of process time and can wrap;
- several SCE return values are discarded or collapsed into a generic failure;
- TLS keys are random numbers with neither collision detection nor lifetime tracking;
- thread deletion and per-thread-data cleanup can race with stale pointers;
- cancellable waits have no atomic registration/wakeup protocol;
- resource allocation failures are incompletely checked;
- thread identity is coupled to raw implementation pointers or kernel identifiers, both of which can be reused.

These are architectural defects. The old sources are therefore used only to inventory symbols, constants, and compatibility expectations.

## 4. Considered architectures

### 4.1 Patch the existing pthreads-embedded OSAL

Rejected. Its cancellation, lifecycle, timeout, and TLS assumptions are distributed through the upstream pthreads-win32-derived core. Replacing only `vita_osal.c` would retain state machines designed around polling semaphores and foreign object ownership.

### 4.2 Thin one-to-one wrappers over native SCE objects

Rejected as the complete design, although direct wrappers are used where semantics align.

Native SCE mutexes and read/write locks match the required pthread operations well. Native SCE condition variables, however, are permanently bound to one SCE mutex, while POSIX condition variables are dynamically associated with a mutex only while waiters exist. More importantly, deferred pthread cancellation requires a race-free way to interrupt a condition wait, semaphore wait, or join. Registering a wait and then calling `sceKernelWaitCond()` leaves a signal-before-wait window; bounded retrying would recreate the current polling defect.

### 4.3 SCE-native parking queues with direct native fast paths

Chosen.

- SCE threads implement pthread threads.
- SCE mutexes implement pthread mutexes.
- SCE read/write locks implement pthread read/write locks.
- Each pthread thread owns a private SCE event flag used as a persistent parking channel.
- Cancellable or dynamically associated abstractions use explicit FIFO waiter queues guarded by SCE mutexes.
- A wake bit and a cancellation bit share the per-thread event flag. Bits persist if set before the target enters the kernel wait, eliminating the registration race without polling.

This design uses kernel scheduling for every blocking operation while retaining enough userspace state to implement POSIX lifecycle and cancellation semantics.

### 4.4 Pure userspace atomics and spinning

Rejected except for short initialization and spinlock paths. It would waste CPU time, amplify priority inversion, and reproduce timing-sensitive behavior under load.

## 5. Backend boundary

The target backend is a small internal interface whose Vita implementation is a direct mapping to public SCE APIs. It exists so the same state machines can be stress-tested on a host implementation; it is not a generic portability layer and does not reproduce pthreads-embedded's OSAL.

The backend provides:

- thread create/start/wait/delete/exit and current-thread identity;
- current and requested priority and CPU affinity;
- mutex create/lock/try/timed-lock/unlock/delete and state inspection;
- event-flag create/set/clear/wait/delete;
- read/write-lock create/read/write/try/timed/unlock/delete and state inspection;
- realtime and monotonic clocks in 64-bit microseconds;
- delay/yield;
- a per-thread cache slot supplied by VitaSDK newlib, with registry lookup as the authority.

No timeout is represented internally as a 32-bit duration. Absolute deadlines and clock reads use 64-bit arithmetic. A backend wait is issued in at most `UINT32_MAX` microseconds because that is the SCE ABI limit; waits longer than one chunk are continued against the original absolute deadline.

## 6. Initialization

Global initialization uses an atomic three-state gate: uninitialized, initializing, initialized. The initializing thread creates the registry lock, key lock, once lock, and once wait queue. Contenders yield through `sceKernelDelayThread(0)` until initialization completes. If initialization fails, the state returns to uninitialized and the error is propagated.

The constructor invokes `pthread_init()` before ordinary application constructors. Every public entry point also calls the initialization gate, so correctness does not depend on constructor ordering.

## 7. Thread identity and registry

Raw `SceUID` values are not exposed as `pthread_t` because kernel identifiers can be reused.

`pthread_t` encodes:

- a registry slot in the low 10 bits (`slot + 1`, with zero reserved as invalid);
- a generation in the upper 22 bits.

The registry supports up to 1023 simultaneously retained thread records. A slot generation advances whenever a record is reaped. Lookup validates both components and takes a reference while holding the registry mutex. Removed records are freed only after their final transient reference is released.

Every thread record stores:

- public token and SCE thread ID;
- origin: pthread-created or adopted foreign SCE thread;
- lifecycle state, detached/joinable state, and one-joiner ownership;
- return value and kernel exit status;
- requested scheduling policy/priority and affinity;
- cancellation state, pending flag, and cleanup stack;
- private parking event flag;
- thread-specific-data associations;
- start routine, argument, and unwind context for pthread-created threads;
- an identity snapshot for adopted threads (entry point, stack base, and stack size) to detect kernel-ID reuse when possible.

VitaSDK newlib's per-thread extension slot is used only as a cache from the current SCE thread to its thread record. The registry token and generation remain authoritative. A thread that first calls a pthread function outside `pthread_create()` is adopted lazily as detached and non-joinable.

## 8. Thread lifecycle

### 8.1 Creation

`pthread_create()`:

1. validates attributes and allocates a thread record;
2. creates its state mutex and private event flag;
3. reserves a registry token;
4. creates an SCE thread whose entry is the library trampoline;
5. starts it with a copied pointer to the record;
6. rolls back every completed step on failure.

The trampoline installs the per-thread cache, establishes a `setjmp` unwind boundary, invokes the user routine, performs pthread cleanup, publishes the result, wakes a joiner if present, and then either becomes dormant for a joiner or self-deletes when detached.

### 8.2 Exit

Normal return runs TSD destructors but does not execute still-pushed cleanup handlers. `pthread_exit()` and cancellation unwind to the trampoline and execute cleanup handlers in LIFO order before TSD destructors.

TSD destructors run for at most `PTHREAD_DESTRUCTOR_ITERATIONS` passes. The value is cleared before invoking its destructor so the destructor may intentionally install a new value for a subsequent pass.

### 8.3 Join and detach

Only one joiner may claim a joinable target. A joiner enqueues its parking node in the target record and waits on its own event flag. Target exit marks the node complete and sets the wake bit. Cancellation removes the join claim before being delivered, so another thread can join later.

After the userspace exit notification, the joiner calls `sceKernelWaitThreadEnd()` to cross the final kernel transition to dormant state, then deletes the SCE thread and reaps the registry record. This final wait is normally immediate and avoids racing `sceKernelDeleteThread()` against the trampoline's last instructions.

A running thread detached by `pthread_detach()` self-deletes on exit. Detaching an already exited thread waits for dormant state, deletes it, and reaps the record.

## 9. Parking protocol

Every thread record owns one event flag with two bits:

- `WAKE`: the current queued operation made progress;
- `CANCEL`: a cancellation request is pending.

Every queued operation uses a stack-resident waiter node containing the target thread record, queue links, operation state, and an operation-specific result.

The protocol is:

1. At a cancellation point, deliver any already-pending enabled cancellation before queueing.
2. While holding the object's SCE mutex, clear only a stale `WAKE` bit, initialize the waiter, and append it.
3. Release any POSIX mutex required by the operation.
4. Wait for `WAKE | CANCEL` with `OR | CLEAR_PATTERN` semantics and an optional absolute deadline.
5. Reacquire the object's mutex and resolve signal, cancellation, and timeout races from the waiter state while still serialized with signalers.
6. Restore any POSIX mutex required by the operation.
7. Deliver cancellation only after required state restoration.

The signal path marks/removes the waiter and sets `WAKE` before releasing the object mutex. Consequently, a signal cannot arrive late from a previous operation after the waiter has begun another operation. Cancellation only sets the target's pending flag and persistent `CANCEL` event bit; it never needs to locate or cancel a kernel object.

If cancellation and a condition-variable signal coincide, the canceled waiter transfers an already-assigned condition signal to the next eligible waiter before cancellation is delivered. Semaphore grants are likewise returned or transferred. This avoids consuming a resource solely because the recipient was canceled.

## 10. Cancellation

Deferred cancellation is supported. Cancellation points are:

- `pthread_join()`;
- `pthread_cond_wait()` and `pthread_cond_timedwait()`;
- `sem_wait()` and `sem_timedwait()`;
- `pthread_delay_np()`;
- explicit `pthread_testcancel()`.

Mutex and read/write-lock acquisition are not cancellation points.

True asynchronous cancellation is intentionally unsupported. Suspending or terminating an arbitrary SCE thread cannot preserve C invariants, release application locks, or guarantee cleanup-handler execution. `pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, ...)` therefore returns `ENOTSUP` without changing the type. The historical numeric values in the existing VitaSDK header are retained for ABI/source compatibility even though they differ from common libc implementations.

Cancellation disabled on a thread remains pending. A cancellation event may produce one internal spurious wake, after which the waiter continues. Re-enabling deferred cancellation does not itself deliver; the next cancellation point does.

## 11. Mutexes

Each pthread mutex owns a native SCE mutex and small metadata block.

- normal/default: non-recursive SCE mutex;
- recursive: `SCE_KERNEL_MUTEX_ATTR_RECURSIVE`;
- error-checking: non-recursive SCE mutex plus explicit owner validation.

Owner and recursion metadata are updated only after a successful kernel operation. Non-owner unlock returns `EPERM`. Error-checking self-lock returns `EDEADLK`. For normal/default self-lock, the implementation also returns `EDEADLK` rather than entering an unrecoverable kernel-independent deadlock; this is a deliberate stricter behavior in an area where POSIX permits undefined behavior for default mutexes and deadlock for normal mutexes.

Timed locking uses an absolute realtime deadline and native `sceKernelLockMutex()` waits in deadline-derived chunks. Static initializers are materialized by compare-and-exchange; losing racers delete their unused native object.

A condition wait requires exactly one level of ownership. Waiting with an unlocked mutex, a mutex owned by another thread, or a recursively held depth greater than one returns `EPERM` or `EINVAL` instead of silently retaining the mutex and deadlocking signalers.

## 12. Condition variables

A condition variable owns a queue mutex, FIFO waiter list, selected clock, and a temporary bound-mutex pointer.

The first waiter binds the condition variable to its mutex. Further waiters must use that mutex until the waiter list becomes empty, at which point the binding is cleared. This implements POSIX dynamic binding without requiring an SCE condition object permanently tied to one mutex.

Wait registration occurs before the user mutex is released, so a signal in the transition window sets a persistent event bit rather than being lost. The waiter always reacquires the user mutex before returning or delivering cancellation.

`pthread_cond_signal()` wakes one FIFO waiter; `pthread_cond_broadcast()` wakes all current waiters. Destroy returns `EBUSY` while waiters exist.

## 13. Semaphores

Unnamed semaphores use an SCE mutex, a bounded count, and a FIFO waiter list.

`sem_post()` directly grants a token to the oldest waiter when one exists; otherwise it increments the count. `sem_post_multiple()` validates overflow before changing state and then grants/increments atomically under the semaphore mutex. A canceled waiter transfers a granted token to the next waiter or returns it to the count.

`sem_trywait()` never blocks. `sem_timedwait()` uses an absolute realtime deadline. Semaphore functions follow the POSIX convention of returning `-1` and setting `errno`, unlike pthread functions, which return error numbers directly.

Named semaphores remain unsupported because the existing VitaSDK API already returns `ENOSYS` and exposes a non-standard fixed `sem_open()` signature. The symbols remain present and fail deterministically with `ENOSYS`.

## 14. Read/write locks

Pthread read/write locks map directly to native SCE read/write locks. Native SCE behavior blocks new readers while a writer is queued, preventing unbounded writer starvation.

Try and timed operations call the corresponding native APIs. `pthread_rwlock_unlock()` selects write unlock for the recorded write owner and otherwise requests a native read unlock; SCE ownership/underflow errors map to `EPERM`. Destruction checks the native lock/waiter state and returns `EBUSY` while active.

Process-shared attributes return `ENOTSUP`.

## 15. Barriers

Barriers use an SCE mutex, generation number, arrival count, and FIFO parking queue. The final arriving thread advances the generation and wakes all waiters; it returns `PTHREAD_BARRIER_SERIAL_THREAD`, while the others return zero. Cancellation requests do not break a barrier because `pthread_barrier_wait()` is not a cancellation point.

Destroy returns `EBUSY` while a generation has waiters.

## 16. Spinlocks

Spinlocks use sequentially consistent atomic compare/exchange for ownership. After a bounded number of failed attempts, the thread yields with `sceKernelDelayThread(0)` to avoid monopolizing a Vita CPU. Unlock by a non-owner returns `EPERM`. Process-shared initialization returns `ENOTSUP`.

## 17. Once initialization

`pthread_once_t.state` is the atomic state: uninitialized, running, or complete. A single global SCE mutex and parking queue serialize waiters across all once controls; waiters re-check the specific control after every wake.

If an initializer returns normally, the control becomes complete. If it exits or is canceled, an internal cleanup handler resets the control to uninitialized and wakes waiters so another thread may attempt initialization. The retained `pthread_once_t` fields not needed by the new algorithm remain ABI-compatible and are initialized deterministically.

## 18. Thread-specific data

Keys are allocated from a bounded process registry and are never identified by random numbers. A key object is not recycled during the process lifetime after deletion, preventing stale pointer keys from aliasing a newly created key. `pthread_key_delete()` marks the key inactive and does not invoke destructors, as required by POSIX.

Each thread stores only values it has set. Key deletion and TSD destruction tolerate concurrent operations because key liveness and destructor pointers are read atomically from non-recycled key records.

## 19. Scheduling and affinity

Only `SCHED_OTHER` is supported. For compatibility with the existing Vita port, pthread-visible priorities remain 128 through 191, with larger values representing higher pthread priority. They map to SCE priorities using `sce_priority = 319 - pthread_priority`. Default pthread priority remains 160.

`pthread_setschedparam()` and `pthread_getschedparam()` preserve the requested pthread-visible value while applying/querying the native thread. `pthread_setaffinity_np()` and `pthread_getaffinity_np()` map the existing integer `cpu_set_t` directly to Vita user CPU masks after validating the size and mask. `pthread_num_processors_np()` reports the three user-accessible CPUs.

## 20. Time semantics

All `timespec` values are validated (`tv_sec >= 0`, `0 <= tv_nsec < 1,000,000,000`). Conversion uses checked 64-bit arithmetic and rounds relative waits up to the next microsecond so a sub-microsecond positive duration is not treated as an immediate timeout.

- mutex and read/write-lock timed operations: `CLOCK_REALTIME`;
- semaphore timed wait: `CLOCK_REALTIME`;
- condition-variable timed wait: the clock selected by its attributes, restricted to `CLOCK_REALTIME` or `CLOCK_MONOTONIC`;
- internal duration accounting: monotonic process time.

Realtime clock adjustments affect realtime absolute deadlines as POSIX requires. Monotonic waits use `sceKernelGetProcessTimeWide()` through newlib's clock semantics.

## 21. Error mapping

SCE errors are mapped by operation rather than by a single lossy global conversion. Principal mappings include:

| SCE result | pthread/POSIX result |
|---|---|
| wait timeout | `ETIMEDOUT` or `errno = ETIMEDOUT` |
| failed try-lock / empty semaphore | `EBUSY` or `errno = EAGAIN` |
| recursive lock on non-recursive object | `EDEADLK` |
| not owned / unlock underflow | `EPERM` |
| unknown/deleted UID | `EINVAL` for objects, `ESRCH` for threads |
| wait deletion/cancellation not initiated by pthread cancellation | `EINVAL` |
| invalid priority, affinity, size, or attributes | `EINVAL` |
| kernel or heap allocation failure | `ENOMEM` or `EAGAIN` for thread creation |
| unsupported process sharing, policy, stack address, or async cancellation | `ENOTSUP` |

No public function returns a raw SCE error code.

## 22. Compatibility decisions

The following behavior is intentionally explicit:

- custom stack addresses are stored by attribute functions but `pthread_create()` returns `ENOTSUP` when one is requested because the public SCE create-thread API does not accept an arbitrary stack pointer;
- guard size is accepted only as zero; nonzero guard size returns `ENOTSUP` at creation;
- `pthread_atfork()` returns `ENOSYS` because Vita has no process fork;
- nonzero `pthread_kill()` signals return `ENOTSUP`; signal zero validates thread existence;
- `pthread_sigmask()` returns `ENOTSUP`;
- `sched_setscheduler()` retains the existing failure convention;
- named semaphore calls retain their existing deterministic `ENOSYS` behavior;
- true asynchronous cancellation is unsupported;
- adopted foreign SCE threads are detached/non-joinable. Their records may remain until process teardown if they terminate without passing through `pthread_exit()`; this is bounded by the registry and does not permit stale public tokens to alias newly created pthread threads.

## 23. Test strategy

The implementation core is backend-independent only at the SCE call boundary. A host backend implements the same mutex, event, thread, clock, and read/write-lock contract using native host primitives. Tests exercise the actual pthread state machines, not a separate model.

Required deterministic tests:

- ABI sizes, constants, and static initializer materialization;
- registry generation and stale-token rejection;
- create/return/join, explicit exit, detach-before-exit, detach-after-exit, and competing joiners;
- cancellation before wait, during enqueue, during kernel wait, concurrent with signal/grant/exit, disabled cancellation, and cleanup order;
- condition signal/broadcast, dynamic mutex binding, timeout races, recursive-mutex rejection, and no lost wakeups;
- semaphore FIFO grants, overflow, timeout, cancellation grant transfer, and post-multiple atomicity;
- mutex normal/recursive/error-checking ownership and timed operations;
- read/write-lock contention, writer progress, timed operations, try operations, and incorrect unlock;
- barriers over many generations;
- once contention, initializer cancellation/exit, and retry;
- TSD deletion, destructor ordering, repeated destructor passes, and key exhaustion;
- affinity and priority validation/mapping;
- checked deadline conversion around nanosecond, microsecond, 32-bit-duration, and 64-bit-overflow boundaries.

Stress tests run each queue/lifecycle race for thousands of iterations with randomized scheduling yields and hard watchdog timeouts. A Vita-target test executable mirrors the highest-risk tests and reports progress before every potentially blocking phase so a device softlock is diagnosable.

## 24. Acceptance criteria

- No library wait uses periodic polling for cancellation or ordinary progress.
- No timeout uses 32-bit elapsed-time subtraction.
- Every allocation and SCE call that can fail is checked and translated.
- Thread and object destruction cannot free storage still referenced by a concurrent API call.
- Stale `pthread_t` values fail after registry-slot reuse.
- Cancellation cannot strand a mutex, consume a condition signal, consume a semaphore grant, or permanently claim a join target.
- Host functional and stress tests pass under sanitizers where available.
- The Vita archive and test executable cross-build with the VitaSDK toolchain when available.
- Public headers compile as C and C++ and preserve the documented Vita ABI.
