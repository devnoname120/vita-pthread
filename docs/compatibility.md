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
  initializer encodings. Mutex, rwlock, and spinlock handles hold the lock state
  itself, so a copied handle does not refer to the original object;
- the 16-byte `pthread_once_t` layout;
- the existing cancellation, scheduling, mutex-kind, and barrier constants;
- C and C++ compatibility for `pthread.h`, `sched.h`, and `semaphore.h`.

One declaration differs: `sem_open` returns `sem_t *`, as in POSIX. VitaSDK
declares it as returning `int`, and its version always fails. Compiled code sees
no difference, because both use the same registers.

Every function of the older pthreads-win32-derived VitaSDK library is available.
Two of them do nothing here. `pthread_terminate()` reset process-global library
state, which is unsafe while any thread or pthread object is in use; there is no
such state to free. `pthread_timechange_handler_np()` woke all condition
variables after a clock change; `vita-pthread` recomputes absolute deadlines
after bounded kernel waits instead.

A program that defines `unsigned int _pthread_stack_default_user` sets the stack
size of threads created without attributes, including those of `std::thread`.
Values below `PTHREAD_STACK_MIN` are raised to it. As with VitaSDK's library, an
attributes object always wins, even one whose stack size was never set.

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

- Mutexes support normal/default, recursive, and error-checking types. The last
  two return `EPERM` to a thread that unlocks what it does not hold, and
  error-checking self-lock returns `EDEADLK`. A normal mutex does not check its
  owner, as with VitaSDK's library, glibc, and Bionic: any thread can unlock it,
  and locking it twice waits until some thread does, or until the deadline of
  `pthread_mutex_timedlock`. Unlocking a normal mutex that is free returns zero.
  Threads may overtake a waiting one. After about a millisecond of waiting, the
  next unlock hands the mutex over.
- Condition variables use FIFO parking queues and dynamic mutex binding. Wait
  registration precedes mutex release, so a signal in the transition window is
  persistent rather than lost. Cancellation and timeout paths reacquire the
  user mutex before returning or unwinding.
- Read/write locks queue new readers behind a waiting writer, so readers cannot
  starve it. A thread that already reads may read again past that writer.
  Waiting writers compete like threads that wait for a mutex.
- Spinlocks use atomic ownership with bounded spinning and then sleep through SCE
  delays of 1 to 128 microseconds, so a lower-priority holder can finish. Any
  thread can unlock them.
- Another thread can end a write lock, but not a read lock.
- `sem_timedwait`, `pthread_mutex_timedlock`, and the timed rwlock calls take a
  NULL deadline as no deadline, as with VitaSDK's library.
- Named semaphores exist within the process. The name stays until `sem_unlink`.
- `PTHREAD_PROCESS_SHARED`, and a nonzero `pshared` in `sem_init`, are accepted
  and have no effect, as with VitaSDK's library. A Vita title has one process, so
  every object already reaches all threads that can see it.
- Barriers are reusable and advance a generation only after the configured
  participant count arrives. Exactly one participant receives
  `PTHREAD_BARRIER_SERIAL_THREAD` per completed generation.
- `pthread_once` resets an in-progress control when the initializer exits or is
  canceled, allowing a later caller to retry.
- Thread-specific data supports key deletion, up to
  `PTHREAD_DESTRUCTOR_ITERATIONS` destructor passes, and stale-key protection by
  a generation in every key. Deleted slots are reused.

Destroy functions reject an object that is held or that has blocked threads. A
thread that was already released but is still returning does not count, as POSIX
requires; the last one to leave frees the storage. Depending on the object,
active destruction returns `EBUSY`, `EINVAL`, or the corresponding POSIX
semaphore failure with `errno`.

### Cancellation

Deferred cancellation is supported. The cancellation points are:

- `pthread_join`;
- `pthread_cond_wait`, `pthread_cond_timedwait`, and `pthread_cond_clockwait`;
- `sem_wait` and `sem_timedwait`;
- `pthread_delay_np`;
- `sleep` and `usleep`, which the library provides for that purpose;
- `pthread_testcancel`.

Other blocking calls that POSIX lists, such as `read` or `recv`, are not
cancellation points. Neither is `nanosleep`, and with it
`std::this_thread::sleep_for`: newlib keeps it in one object with
`clock_gettime`, so the library cannot replace one without the other.

Mutex and rwlock acquisition are not cancellation points. A disabled request
remains pending; re-enabling cancellation does not itself unwind the thread, and
delivery occurs at the next cancellation point. Cleanup handlers run in LIFO
order before TSD destructors. C++ destructors of objects on the stack do not run,
neither here nor after `pthread_exit`. Condition signals and semaphore grants assigned to
a canceled waiter are transferred to another waiter or returned to the object,
so cancellation cannot consume a wakeup or token.

True asynchronous cancellation is unsupported. Arbitrarily terminating an SCE
thread cannot preserve application invariants or reliably execute cleanup
handlers. `pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, ...)` returns
`ENOTSUP` and leaves the existing type unchanged.

### Time and timed waits

All public `timespec` inputs validate nanoseconds in `[0, 1,000,000,000)`. An
absolute time with negative seconds has simply passed; a negative duration is
invalid. Internal clocks and absolute deadlines use checked 64-bit
microseconds. SCE waits are chunked at `UINT32_MAX` microseconds while retaining
the original deadline, avoiding the old 32-bit elapsed-time wraparound failure.

- mutex and rwlock timed operations use `CLOCK_REALTIME`;
- semaphore timed waits use `CLOCK_REALTIME`;
- condition variables support `CLOCK_REALTIME` and `CLOCK_MONOTONIC` selected by
  their attributes, or for one wait by `pthread_cond_clockwait`. VitaSDK's
  prebuilt libstdc++ was built without that function, so C++ waits do not use it;
- internal duration accounting uses monotonic process time.

Realtime clock adjustment therefore affects realtime absolute deadlines, while
monotonic condition waits remain independent of wall-clock changes.

### Scheduling and affinity

Only `SCHED_OTHER` is implemented. Pthread-visible priorities 128 through 191
map to SCE priorities as `319 - pthread_priority`; the default is 160.
`pthread_setschedparam` and `pthread_getschedparam` apply and report that public
value. `SCHED_FIFO` and `SCHED_RR` return `ENOTSUP`, but
`sched_get_priority_min` and `sched_get_priority_max` give the same range for
all three, as with VitaSDK's library. New threads inherit the signal mask and
the floating-point modes of their creator.

The historical integer `cpu_set_t` is retained. Bit *n* stands for core *n*, and
threads use the first three cores by default. `pthread_setaffinity_np`,
`pthread_attr_setaffinity_np`, and `sched_setaffinity` accept core 3 as well and
leave the decision to the kernel. It refuses that core to a game with `EINVAL`,
unless a plugin such as CapUnlocker allows it.

To use four cores, let each thread call `pthread_setaffinity_np` with mask 15,
because new threads do not inherit the mask. If the call fails, core 3 is not
available, and three worker threads are the right number.
`pthread_num_processors_np` always reports three, because that is where threads
run unless they ask for something else.

`PTHREAD_THREADS_MAX` is 64, the minimum of POSIX and the value of VitaSDK. The
library does not enforce it. The kernel allows 128 threads in a process,
including those that were not created here.

### Stacks and names

Every stack that the kernel allocates has an inaccessible page of 4 KiB below
it, so guard sizes up to that are accepted. `pthread_attr_setstack` lets a thread
run on memory of the program, which then has to provide a guard itself. The
thread needs a small stack from the kernel as well, for starting and ending.
`pthread_getattr_np` describes the actual stack of any thread.

The kernel takes a thread's name when it is created and offers no way to change
it. The library calls threads `pthread_0x` followed by the address of their start
routine, which shows up in crash dumps. The name set by `pthread_setname_np`, of
at most 15 characters, is only known to `pthread_getname_np`.

## Intentional limitations

| Facility | Behavior | Reason |
|---|---|---|
| Synchronizing two processes | The attribute is accepted, but an object works in one process only | A title cannot start a second process that shares its memory |
| Stack address from `pthread_attr_setstackaddr` | `pthread_create` returns `ENOTSUP` | The obsolete function does not say which end of the stack it means; `pthread_attr_setstack` does |
| Guards larger than 4 KiB | `pthread_create` returns `ENOTSUP` | The kernel adds exactly one page, and user code cannot protect memory |
| Asynchronous cancellation | `pthread_setcanceltype` returns `ENOTSUP` | Safe arbitrary-thread unwind is not available |
| `pthread_kill` | Signal zero validates the token; other signals return `EINVAL`, the error POSIX has for unsupported signals | User code cannot interrupt another thread |
| `pthread_sigmask` | Stores a mask for each thread, without further effect | There are no signals to hold back, and newlib's `raise` calls the handler without looking at the mask |
| `SCHED_FIFO` and `SCHED_RR` | Setting them returns `ENOTSUP`, as with VitaSDK's library | The kernel has no time slices for `SCHED_RR`. Its strict priorities are what `SCHED_FIFO` means, but accepting that would change how existing programs run |
| Robust mutexes, priority inheritance, `pthread_getcpuclockid`, `pthread_timedjoin_np` | Not declared | VitaSDK's library does not have them either |
| `pthread_atfork` | Returns `ENOSYS` | Vita has no POSIX `fork` lifecycle to coordinate |
| `PTHREAD_SCOPE_PROCESS` | Returns `ENOTSUP` | Threads are scheduled by the system scope exposed by SCE |

Stack size itself is supported and is passed to SCE thread creation. The default
is the library minimum of 32 KiB; explicit values below that minimum return
`EINVAL`.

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
`pthread_exit`, the library cannot observe that final transition, and its TSD
destructors do not run. Its record is reclaimed later: adopting further foreign
threads, or running out of registry slots, frees the records of threads that the
kernel no longer knows. Stale tokens never alias newly created threads.

## Error conventions

Pthread functions return error numbers directly. Semaphore functions follow the
POSIX convention of returning `-1` and setting `errno`. Raw SCE error values are
never exposed. The important mappings are:

- timeout to `ETIMEDOUT`;
- failed try-lock to `EBUSY`, and empty semaphore to `EAGAIN`;
- unlocking a recursive or error-checking mutex that another thread holds to
  `EPERM`;
- stale thread token to `ESRCH`;
- invalid object or attributes to `EINVAL`;
- allocation failure to `ENOMEM`, or `EAGAIN` for thread creation;
- unsupported facilities to `ENOTSUP` or `ENOSYS` as listed above.

## Porting checklist

For Android NDK or so-loader based ports, verify that dependencies do not rely
on asynchronous cancellation, guards larger than 4 KiB, POSIX signals, or fork
handlers. Replace those assumptions before treating
a successful link as evidence of runtime compatibility. Ensure that
foreign SCE threads call `pthread_exit` when they need deterministic TSD and
registry cleanup.
