# Compatibility and semantics

This document describes the deliberate compatibility boundary of
`vita-pthread`. The implementation preserves the public VitaSDK pthread ABI but
does not pretend that PS Vita exposes every process, signal, or memory-management
facility assumed by a complete desktop POSIX environment.

## ABI preserved

The public headers retain the VitaSDK-facing surface required by existing
consumers and Android NDK/so-loader ports:

- 32-bit `pthread_t` values;
- pointer-sized synchronization-object handles and their historical static
  initializer encodings;
- the 16-byte `pthread_once_t` layout;
- the existing cancellation, scheduling, mutex-kind, and barrier constants;
- the historical `sem_open` declaration returning `int`;
- C and C++ compatibility for `pthread.h`, `sched.h`, and `semaphore.h`.

Two non-POSIX extensions exported by the older pthreads-win32-derived VitaSDK
library are not retained: `pthread_terminate()` and
`pthread_timechange_handler_np()`. The former resets process-global library
state and is unsafe while any pthread object or thread remains live. The latter
is a Windows `WM_TIMECHANGE` compatibility callback that broadcasts all known
condition variables. `vita-pthread` instead recomputes absolute deadlines after
bounded kernel waits and exposes neither process-global reset nor a manual
clock-change callback. Consumers that call either extension require adaptation.

Internally, `pthread_t` is a registry token rather than a raw `SceUID`. Its low
bits identify a slot and its upper bits identify a generation. Reusing a kernel
thread ID or a registry slot therefore cannot make an old public token refer to
a new thread.

## Supported behavior

### Thread lifecycle

`pthread_create`, normal return, `pthread_exit`, join, detach, self, and equality
are implemented. A joinable thread retains its SCE thread until the sole joiner
crosses the final kernel transition, deletes the SCE object, and reaps the
registry token. A detached thread cleans up and self-deletes on exit.

Only one joiner can claim a target at a time. Cancellation of a joiner removes
that claim before cancellation is delivered, allowing another thread to join.
Joining self returns `EDEADLK`; joining or detaching an adopted, already
detached, or already-claimed thread returns the documented pthread error rather
than blocking indefinitely.

### Synchronization

- Mutexes support normal/default, recursive, and error-checking types. Non-owner
  unlock returns `EPERM`. Error-checking self-lock returns `EDEADLK`. The
  implementation also returns `EDEADLK` for normal/default self-lock instead of
  allowing an unrecoverable deadlock in behavior POSIX otherwise leaves
  undefined or implementation-dependent.
- Condition variables use FIFO parking queues and dynamic mutex binding. Wait
  registration precedes mutex release, so a signal in the transition window is
  persistent rather than lost. Cancellation and timeout paths reacquire the
  user mutex before returning or unwinding.
- Read/write locks map to native SCE rwlocks. Native writer queuing prevents new
  readers from indefinitely starving a writer.
- Spinlocks use atomic ownership with bounded spinning and then yield through a
  one-microsecond SCE delay.
- Barriers are reusable and advance a generation only after the configured
  participant count arrives. Exactly one participant receives
  `PTHREAD_BARRIER_SERIAL_THREAD` per completed generation.
- `pthread_once` resets an in-progress control when the initializer exits or is
  canceled, allowing a later caller to retry.
- Thread-specific data supports key deletion, up to
  `PTHREAD_DESTRUCTOR_ITERATIONS` destructor passes, and stale-key protection by
  not recycling deleted key objects during the process lifetime.

Destroy functions reject live use rather than freeing storage still referenced
by waiters or owners. Depending on the object, active destruction returns
`EBUSY`, `EINVAL`, or the corresponding POSIX semaphore failure with `errno`.

### Cancellation

Deferred cancellation is supported. The cancellation points are:

- `pthread_join`;
- `pthread_cond_wait` and `pthread_cond_timedwait`;
- `sem_wait` and `sem_timedwait`;
- `pthread_delay_np`;
- `pthread_testcancel`.

Mutex and rwlock acquisition are not cancellation points. A disabled request
remains pending; re-enabling cancellation does not itself unwind the thread, and
delivery occurs at the next cancellation point. Cleanup handlers run in LIFO
order before TSD destructors. Condition signals and semaphore grants assigned to
a canceled waiter are transferred to another waiter or returned to the object,
so cancellation cannot consume a wakeup or token.

True asynchronous cancellation is unsupported. Arbitrarily terminating an SCE
thread cannot preserve application invariants or reliably execute cleanup
handlers. `pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, ...)` returns
`ENOTSUP` and leaves the existing type unchanged.

### Time and timed waits

All public `timespec` inputs validate nonnegative seconds and nanoseconds in
`[0, 1,000,000,000)`. Internal clocks and absolute deadlines use checked 64-bit
microseconds. SCE waits are chunked at `UINT32_MAX` microseconds while retaining
the original deadline, avoiding the old 32-bit elapsed-time wraparound failure.

- mutex and rwlock timed operations use `CLOCK_REALTIME`;
- semaphore timed waits use `CLOCK_REALTIME`;
- condition variables support `CLOCK_REALTIME` and `CLOCK_MONOTONIC` selected by
  their attributes;
- internal duration accounting uses monotonic process time.

Realtime clock adjustment therefore affects realtime absolute deadlines, while
monotonic condition waits remain independent of wall-clock changes.

### Scheduling and affinity

Only `SCHED_OTHER` is implemented. Pthread-visible priorities 128 through 191
map to SCE priorities as `319 - pthread_priority`; the default is 160.
`pthread_setschedparam` and `pthread_getschedparam` apply and report that public
value. `SCHED_FIFO` and `SCHED_RR` return `ENOTSUP`.

The historical integer `cpu_set_t` is retained. Logical masks `1..7` map to the
three user-accessible Vita CPUs. Invalid sizes or masks return `EINVAL`.
`pthread_num_processors_np` reports three.

## Intentional limitations

| Facility | Behavior | Reason |
|---|---|---|
| Process-shared mutexes, conditions, rwlocks, spinlocks, barriers, and semaphores | Attribute/init call returns `ENOTSUP` or `-1` with `errno = ENOTSUP` | Pointer-backed heap objects have no cross-process naming or shared-memory ownership contract |
| Custom stack address | Attribute stores the value; `pthread_create` returns `ENOTSUP` while it is non-NULL | Public SCE thread creation accepts a stack size, not an arbitrary application stack pointer |
| Guard pages | Attribute stores the value; `pthread_create` returns `ENOTSUP` while it is nonzero | The public creation path cannot install a POSIX guard region around an application-selected stack |
| Asynchronous cancellation | `pthread_setcanceltype` returns `ENOTSUP` | Safe arbitrary-thread unwind is not available |
| `pthread_kill` | Signal zero validates the token; nonzero signals return `ENOTSUP` | No compatible per-thread POSIX signal-delivery model is exposed |
| `pthread_sigmask` | Returns `ENOTSUP` | Per-thread POSIX signal masks are not implemented |
| `pthread_atfork` | Returns `ENOSYS` | Vita has no POSIX `fork` lifecycle to coordinate |
| Named semaphores | `sem_open`, `sem_close`, and `sem_unlink` fail with `ENOSYS` | The retained VitaSDK ABI has no compatible named-semaphore implementation contract |
| `PTHREAD_SCOPE_PROCESS` | Returns `ENOTSUP` | Threads are scheduled by the system scope exposed by SCE |

Stack size itself is supported and is passed to SCE thread creation. A value of
zero selects the library minimum of 32 KiB; explicit values below that minimum
return `EINVAL`.

## Adopted foreign SCE threads

An SCE thread not created through `pthread_create` is lazily adopted the first
time it calls an API requiring a pthread record. The record is cached in the
VitaSDK newlib per-thread extension slot, but the generation-checked registry
remains authoritative.

Adopted threads are always detached and non-joinable. Their identity snapshot
includes SCE UID, entry point, stack base, and stack size to reduce kernel-ID
reuse ambiguity. They may use self, cancellation state, cleanup, TSD, and
synchronization APIs. Calling `pthread_exit` runs cleanup/TSD teardown and reaps
the record before exiting the SCE thread.

If a foreign thread terminates directly through SCE without passing through
`pthread_exit`, the library cannot observe that final transition. Its adopted
record may remain until process teardown. This is bounded by the 1023-slot
registry, does not allow stale tokens to alias newly created pthread threads,
and is the principal compatibility limit for foreign-thread-heavy ports.

## Error conventions

Pthread functions return error numbers directly. Semaphore functions follow the
POSIX convention of returning `-1` and setting `errno`. Raw SCE error values are
never exposed. The important mappings are:

- timeout to `ETIMEDOUT`;
- failed try-lock to `EBUSY`, and empty semaphore to `EAGAIN`;
- non-owner/underflow to `EPERM`;
- stale thread token to `ESRCH`;
- invalid object or attributes to `EINVAL`;
- allocation failure to `ENOMEM`, or `EAGAIN` for thread creation;
- unsupported facilities to `ENOTSUP` or `ENOSYS` as listed above.

## Porting checklist

For Android NDK or so-loader based ports, verify that dependencies do not rely
on asynchronous cancellation, process-shared synchronization, named semaphores,
custom stack addresses, nonzero guards, POSIX signals, or fork handlers. Replace
those assumptions before treating a successful link as evidence of runtime
compatibility. Prefer unnamed semaphores and deferred cancellation, and ensure
foreign SCE threads call `pthread_exit` when they need deterministic TSD and
registry cleanup.
