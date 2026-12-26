# Hardening

This page covers the Vita-specific failure modes that desktop pthread suites do
not reach, the defects they exposed, and what was taken from
[vita-pthread-ng](https://github.com/frangarcj/vita-pthread-ng).

## Status

| Evidence | State |
|---|---|
| Unfixed library on a retail console | Crashed or failed in most groups; see below |
| 58 hardening cases on that console | 58 of 58 pass, in one process |
| Upstream suites on that console | 581 of 581 selected programs pass, including 86 from Bionic |
| Benchmark on that console | At least as fast as VitaSDK's library in every row; see below |
| A C++ game, Café Tin Heart, on that console | Loads as fast as with VitaSDK's library and keeps running |
| 58 hardening cases in an emulator | 58 of 58 pass, each in a process of its own |
| Host: debug, ASan + UBSan, TSan, stress | Pass |
| Upstream suites on the host, including Bionic | 345 of 345 selected tests pass |
| Open POSIX inventories on Linux | Every test passes or has a recorded reason; see `conformance.md` |
| All of these suites built for the Vita, in an emulator | See `comparison.md` |

Core 3 was checked both ways on that console. With CapUnlocker, threads really run
on it. Without the plugin the kernel refuses it with `EINVAL`, for a running
thread and in `pthread_create`.

### Measured on the console

| | Before | After |
|---|---:|---:|
| Creating and joining 10,000 threads | crash | 7.1 s |
| 5,000 raw SCE threads that use pthread calls | crash | 5 kernel objects kept |
| Worst delay of an unrelated thread under core contention | 20,241 us | 81 us |
| 150,000 contended mutex operations on three cores | 6,708 ms | 80 ms |
| 150,000 contended spinlock operations on three cores | 5,216 ms | 71 ms |
| 150,000 contended rwlock operations on three cores | 11,560 ms | 79 ms |
| 37,500 contended semaphore operations on three cores | 4,349 ms | 54 ms |

All seven dumps of the crashing cases show the same data abort, with `r0` at
`0xfffffffc`: the address that newlib returns once its thread table is full.

## Running on a console

The runners need vitacompanion (FTP on 1337, commands on 1338).

```sh
./tools/verify-official-vitasdk.sh
./tools/vita/run_hardening.py <console address>
```

A case that crashes, hangs, or fails is recorded, and the title is relaunched at
the next case. `--prefix time_` selects a group.

To find mistakes before a console is needed, the same cases also run in an
emulator, each in a process of its own:

```sh
python3 tools/vita/emulate_hardening.py [name prefix]
```

```sh
./tools/conformance/fetch-sources.sh
./tools/vitasdk-run.sh python3 tools/conformance/upstream.py vita
./tools/vita/run_upstream.py <console address>
```

The titles are `VPTST0002`, `VPTST0003`, and, for the benchmark, `VPTST0004`.
Their data is in `ux0:data/pte-hardening`, `ux0:data/pte-upstream`, and
`ux0:data/pte-benchmark`.

A title that shows no picture is ended by the console about 14 seconds after its
launch. There is no crash dump, so this looks like a crash of whatever test
was running. A title that only slept was ended in the same way.
`tests/vita/stay_alive.h` shows an empty screen, which prevents it, and
postpones standby.

Before that, the console itself went off twice during long runs, once with the
old library and once with the new one. Standby is a likely reason but not a
proven one: after the first time, a crash dump of SceShell was listed, and it was
gone before it could be copied. It has not happened since.

## Defects and fixes

"Console" means the unfixed library failed on a retail console. "Bionic" means an
Android test failed on the host. "Review" means the defect was found by reading
the code. Host regression tests are in `tests/host/test_hardening.c`.

| Defect | Seen on | Fix |
|---|---|---|
| Creating and joining threads in a loop crashed, as did threads that only used `errno` and `printf`. newlib keeps per-thread state in 256 entries that nobody released, and the failure is an offset from NULL that passed the NULL check | Console | Every exit path releases the entry; the lookup recognizes the failure and retries |
| `pthread_cond_destroy` right after a broadcast returned `EBUSY` and leaked the object. Semaphores, barriers, and mutexes had the same race | Console (condition variables) | Destruction only looks at blocked threads; the last thread to leave frees the object |
| One lock inside the library was taken by every call on every object. A low-priority thread preempted while holding it stalled an unrelated thread on another core for 20 ms, the length of the preempting burst | Console | Hot paths no longer take a shared lock. The two that remain, for the thread table and for creating keys, use the kernel's priority ceiling |
| `pthread_key_create` failed forever after 128 create/delete cycles | Console | Keys are recycled, with a generation so that a stale key stays invalid |
| `pthread_mutex_timedlock` with a past deadline failed even when the mutex was free | Console | The deadline only matters once the thread has to wait |
| `pthread_create` returned `EIO` instead of `EAGAIN` at the kernel's limit, seen at 126 live threads | Console | Every unclassified creation failure is reported as `EAGAIN` |
| Raw SCE threads that called pthread functions left records behind until the registry was full | Console (crashed, possibly through the newlib table) | Records of threads that no longer exist are reclaimed |
| `pthread_rwlock_trywrlock` and `pthread_rwlock_tryrdlock` returned `EDEADLK` to the thread that holds the lock | Bionic | They return `EBUSY` |
| `pthread_mutex_timedlock` on a normal mutex the caller holds returned `EDEADLK` | Bionic | It waits and returns `ETIMEDOUT`, as elsewhere |
| `PTHREAD_THREADS_MAX` promised 2019 threads | Console | 64, as in the SDK; the kernel allows 128 for a whole process |
| `std::mutex` and `std::shared_mutex` leaked kernel objects, because C++ never destroys a statically initialized mutex | Review | Mutex, rwlock, and spinlock state lives in the 4-byte handle, with no heap block or kernel object |
| `thread_local` and `_Thread_local` were shared by the whole process, because libgcc's emulated TLS only separates threads when `pthread_cancel` is linked | SDK binary | The library provides per-thread emulated TLS |
| TSD destructors saw NULL for every other key | Console | A key is cleared only right before its own destructor |
| New waiters could not use another mutex while woken ones were still returning | Review | The binding ends when the last waiter is chosen, not when it runs |
| With a plain `-lpthread`, C++ threads were on but `pthread_once` and the condition variables were left out: `std::thread` programs aborted or hung | Console | Using any part of the library brings in everything libstdc++ needs |
| `_pthread_stack_default_user` was ignored, so programs that set it got 32 KB stacks | Homebrew | It sets the stack size of threads created without attributes |
| `ftime`, `sem_wait_nocancel`, `__sched_cpucount`, `pthread_terminate` and `pthread_timechange_handler_np` were missing | Review | They are back |
| `-lpthread` together with `-pthread` or `--whole-archive` failed with duplicate definitions once the first had taken something | Homebrew | All definitions are weak |
| An exception from a `std::call_once` callable could not pass through `pthread_once` | Review | The file is built with unwind tables and resets the control |
| A thread on a stack provided by the program ended the whole process when it left through `pthread_exit` or cancellation. The kernel knows the limits of a thread's stack, and they still named the provided one | Console (this library; VitaSDK's does not support such stacks) | The limits are restored on every way out. The host tests and the emulator now check this |
| Deadlines before 1970 returned `EINVAL`, and very distant ones `EOVERFLOW` | Review | The first is a timeout, the second waits |

## Consequences for callers

- Normal mutexes and spinlocks do not check their owner. Any thread can unlock
  them, and locking a normal mutex twice waits. An earlier version returned
  `EPERM` and `EDEADLK`, which broke programs that use a mutex like a signal.
- `sleep` and `usleep` come from this library and are cancellation points. A
  canceled thread that sleeps ends at once instead of afterwards.
- Mutex, rwlock, and spinlock handles are no longer pointers. Copying a handle
  never was valid POSIX, but copies used to alias the original and no longer do.
- `pthread_mutex_init` and `pthread_rwlock_init` cannot run out of resources.
- A recursive mutex can be held 4096 times by one thread. The next lock returns
  `EAGAIN`.
- A contended mutex, or an rwlock with a waiting writer, goes to whoever takes it
  first, as in most other implementations. A thread that has waited for more
  than a millisecond is handed the lock.
- A thread signaled by a thread that holds the mutex wakes up when that mutex is
  unlocked, not before.
- A process keeps running after `main` calls `pthread_exit`, even when the last
  pthread ends. The library cannot see raw SCE threads and must not stop them.
- `std::thread::hardware_concurrency()` returns 0, because newlib's `sysconf`
  does not know the number of processors. `pthread_num_processors_np()` returns 3.
- C++ programs can link with a plain `-lpthread`. libstdc++ refers to pthread
  functions weakly, and weak references do not pull anything out of an archive.
  With VitaSDK's library most of them are then left out: `std::mutex` does not
  lock and `std::thread` throws. Here, using any part of the library other than
  the `pthread_attr_*` functions brings in all that libstdc++ needs.
- So C++ locks that did nothing with VitaSDK's library now lock. Code that locks
  a `std::mutex` twice on one thread, unnoticed until now, no longer gets away
  with it.
- This includes programs that never use `std::thread` or a pthread function but
  have a `thread_local` variable, their own or a library's. `thread_local` needs
  `__emutls_get_address`, which this library has and VitaSDK's has not. Their
  locks between threads made with `sceKernelCreateThread` start to work as well.
- All definitions in the library are weak. It can be linked with `-lpthread` and
  `-pthread` or `--whole-archive` at once, and a program can define a pthread
  function itself. The library then uses that version too, so a program that
  replaces, say, `pthread_mutex_lock` has to replace the functions that go with it.
- A program that uses neither `std::thread` nor `thread_local` and does not call
  the library gives the linker no reason to look into it. C++ threads then stay
  off, as with VitaSDK's library: C++ locks do nothing, `std::call_once` throws,
  `std::promise` and `std::future` throw or hang, and waiting on a condition
  variable returns at once. Link such a program with `-Wl,-u,pthread_cancel` or
  the compiler's `-pthread` option. Use the former only together with
  `-lpthread`: without the library, C++ programs no longer link.
  The CMake target and `pkg-config` file add it by themselves.
- Per-thread `thread_local` comes from this library when it precedes libgcc on
  the link line, as it does when named explicitly. With only the compiler's
  `-pthread` option libgcc's own version is used, which then also separates
  threads.
- Any change in code size can make `vita-elf-create` crash or report
  "segment 1 overlaps": it appends data after the code, and fails when the code
  ends just below a 64 KB boundary. This happens with VitaSDK's library as well.
  Linking with `-Wl,--defsym,__sce_headroom=0x1000` leaves room for that data.

## Performance

`tests/vita/benchmark` runs the same source against this library and against the
pthread that VitaSDK ships, in one title:

```sh
./tools/verify-official-vitasdk.sh
./tools/vitasdk-run.sh python3 tools/vita/build_benchmark.py
./tools/vita/run_benchmark.py <console address>
```

Nanoseconds per operation on a retail console at 333 MHz, best of five runs:

| | This library | VitaSDK |
|---|---:|---:|
| `pthread_self` | 69 | 245 |
| `pthread_getspecific` | 153 | 250 |
| `pthread_once`, already done | 98 | 159 |
| Mutex lock and unlock | 354 | 385 |
| Recursive mutex, locked twice | 1,537 | 1,788 |
| Mutex init, use, and destroy | 599 | 35,294 |
| Rwlock, read | 656 | 904 |
| Rwlock, write | 412 | 909 |
| Spinlock | 316 | 444 |
| Semaphore wait and post | 1,163 | 6,993 |
| Condition signal without waiters | 147 | 509 |
| Condition init and destroy | 2,829 | 2,537,145 |
| Semaphore init and destroy | 2,448 | 1,250,934 |
| `sched_yield` | 368,980 | 1,168,800 |
| Thread create and join | 696,705 | 884,570 |
| Mutex, three cores, short sections | 718 | 1,412 |
| Mutex, three cores, held for 10 us | 12,469 | 14,025 |
| Mutex, three threads on one core | 2,994 | 3,261 |
| Rwlock, three cores, 90% reads | 1,514 | 6,463 |
| Rwlock, three cores, writes | 810 | 3,792 |
| Semaphore, three cores, short sections | 1,455 | 15,655 |
| Condition round trip, two cores | 9,726 | does not finish |
| Condition round trip, one core | 51,027 | 139,573 |
| Semaphore round trip, two cores | 2,322 | 27,369 |
| Bounded queue, per item | 3,779 | 6,025 |
| Barrier, three cores | 4,159 | 41,057 |

The uncontended mutex varied between 354 and 427 ns from build to build, and
VitaSDK's between 382 and 389. Treat the two as equal. This library
does more in that time: it records the owner, which VitaSDK's normal mutex does
not.

What the kernel charges explains the design: 15 us to lock and unlock an SCE
mutex, 5 us to set an event, 44 us for a round trip between two threads, and
370 us for the shortest delay.

- Uncontended operations, signaling without waiters, TSD access, and
  cancellation checks make no kernel call.
- Finding the current thread takes two loads from its TLS area. Each thread
  checks the assumed layout first and falls back to newlib's functions.
- Queues are guarded by a small atomic lock that covers only list operations.
  Threads are woken after it is released, and one that has not gone to sleep yet
  needs no wakeup.
- A woken thread competes for a mutex. Reserving the mutex for the 20 us that
  waking takes made short sections on three cores twenty times slower.
- Condition variables, semaphores, and barriers spin for up to 40 us before they
  sleep, but only once in 16 waits unless it works. Then they keep doing it.

`sched_yield` sleeps for the shortest possible time. A delay of zero and setting
one's own priority are cheaper, but measurably let no other thread run.

## Compared with vita-pthread-ng

Adopted, as new implementations rather than copied code:

- releasing newlib's per-thread entry on every exit path;
- recognizing the failed lookup that is not NULL;
- keys that carry a generation and recycle their slots;
- an uncontended mutex path without a kernel wait, here without any kernel call;
- barrier destruction that tolerates participants still leaving;
- its tests for emulated TLS, handle reuse, and condition-variable rebinding;
- `pthread_setschedprio`, and `EINVAL` for guard sizes that overflow a page.

Not adopted:

| Idea | Reason |
|---|---|
| Asynchronous cancellation by rewriting a suspended thread's context | Its own notes say the calls need a capability that retail homebrew lacks |
| Current thread in native TLS | Needs a toolchain that the released SDK is not |
| Robust and priority-inheriting mutexes | Absent from VitaSDK's headers, so nothing can call them |
| Polling in `pthread_join` and contended locks every 2 ms | Waits here are woken directly |
| Busy flags guarding internal lists | They can livelock under strict-priority scheduling |

## Suites

| Suite | For the console | Left out | On the host |
|---|---:|---:|---|
| Hardening cases (`tests/vita/hardening`) | 58 | 0 | In the emulator only |
| Bionic (Android 16) | 86 | 108 | Pass; three are left out on the host only |
| libc-test | 15 | 13 | Pass, with three more than on the console |
| pthreads4w | 111 | 46 | Pass, with four others and one left out |
| winpthreads | 115 | 78 | Pass, with four others and three left out |
| Zephyr POSIX | 14 | 1 | Pass, with 13 individual cases left out |
| GCC 15.2 libstdc++ `30_threads` | 240 | 4 | Console only |

Bionic keeps all its pthread tests in a few large files. The harness removes the
tests that cannot apply, leaves every other line as it is, and builds each
remaining test as a program of its own. A third of those left out skip themselves
outside Android.

Tests are fetched at pinned revisions. `tools/conformance/upstream-suites.json`
gives the reason for each one left out. The most common ones:

| Reason | Tests |
|---|---:|
| Skips itself outside Android | 36 |
| Robust mutexes | 32 |
| Expects an abort when given an invalid thread | 23 |
| Tests clock functions of the C library | 21 |
| Is a benchmark, or checks nothing when compiled as C | 19 |
| Win32 or pthreads-win32 internals | 25 |
| Asynchronous cancellation | 9 |
| Priority protocols | 9 |
| POSIX signals | 9 |
| `fork`, `clone`, or a child process | 10 |

The same file lists every change made to a test before it is compiled. Each of
them replaces something that belongs to the library a test was written for, such
as the type of `pthread_t`, or a documented choice of that library.

Left out because of a choice of this library:

- `pthread_exit` and cancellation run cleanup handlers, but not the destructors
  of C++ objects on the stack. VitaSDK's pthread behaves the same. A
  `std::async` function that calls `pthread_exit` leaves its future waiting
  forever.
- The process keeps running when its last pthread ends.
- Another thread can unlock a spinlock, as with VitaSDK's pthread.

```sh
python3 tools/conformance/upstream.py list
python3 tools/conformance/upstream.py host
```

C++ tests are linked with `-Wl,-u,pthread_cancel`, as the CMake package does it.
Without that option, 52 of the libstdc++ tests get no threads, because they only
refer to the library weakly.
