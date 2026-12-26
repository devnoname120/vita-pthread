# Compared with VitaSDK's pthread

The same external tests, built twice for the Vita: with this library and its
headers, and with the pthread that VitaSDK ships and its headers.

**These results come from an emulator, not from a console.** The comparison on a
console has not been run. `tools/conformance/vita_emulator.py` executes the real
ARM code of a test and models the kernel functions it calls: threads with strict
priorities on three cores, event flags, semaphores, mutexes, and time. It says
nothing about speed, and little about races that depend on the timing of real
cores. Every program that passes did so with two different schedules.

What can be checked is this library's half. The 581 programs that were selected
for a console all pass on a retail one. In the emulator 579 of them pass too, and
the other two, both named `eyal1.c`, are too long for it.

How to read the tables:

- libstdc++ refers to pthread functions weakly, so for C++ it matters how a
  program is linked. "Plain" is `-lpthread` alone, as in most homebrew.
  "Package" adds `-Wl,-u,pthread_cancel`, which is what this library's CMake
  package and `pkg-config` file do. "Whole" is the whole archive, as with the
  compiler's `-pthread` option, which is what VitaSDK's library needs. C tests
  are linked with a plain `-lpthread`.
- Nothing is left out in favor of this library: tests that
  `tools/conformance/upstream-suites.json` skips are run as well wherever they
  build. Only Bionic's are not, because they share one file ("Not run").
- "Cannot tell" means that an Open POSIX test gave up before its check, mostly
  because `SCHED_FIFO`, `SCHED_RR`, or asynchronous cancellation is refused, as
  both libraries do.
- "Too long" is a program that is not done after 16 simulated seconds of
  computing. For some this is a loop without an end, for `eyal1.c` just a lot of
  work.
- Tests that need `fork`, `mmap`, or signals other than `SIGALRM` do not build
  with either library. The handler of `SIGALRM` runs on a thread of its own. So
  it cannot stop a thread, as `pthread_spin_lock/1-1` and `3-1` want it to; the
  latter can only pass here because relocking a spinlock is an error.
- Everything that does not pass with this library has a reason in
  `upstream-suites.json` or `open-posix-decisions.json`, is in the list of tests
  that only pass with VitaSDK's library, or is one of these: `sem_init/3-1` and
  `sem_destroy/3-1` end `main` with `pthread_exit` and expect the process to end
  with its last thread, which neither library does. `setpshared/3-1` uses an
  attribute object that was never initialized, and crashes with both.

```sh
./tools/conformance/fetch-sources.sh
./tools/verify-official-vitasdk.sh
for library in ours sdk; do
    ./tools/vitasdk-run.sh python3 tools/conformance/compare_vita.py build $library
    python3 tools/conformance/compare_vita.py run $library
done
python3 tools/conformance/compare_vita.py report --output docs/comparison.md
```

The emulator needs the Python package `unicorn`.

<!-- Written by compare_vita.py report -->

| Of 1,802 tests | vita-pthread | VitaSDK |
|---|---:|---:|
| Pass, linked as each library recommends | 1,269 | 1,002 |
| Pass, with a plain `-lpthread` | 1,217 | 883 |

## By suite

| Suite | Library | Pass | Fail | Crash | Hang | Too long | Cannot tell | Does not build | Not run |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| bionic, plain | vita-pthread | 86 | 0 | 0 | 0 | 0 | 0 | 0 | 108 |
| bionic, plain | VitaSDK | 44 | 18 | 4 | 1 | 2 | 0 | 17 | 108 |
| bionic, package | vita-pthread | 86 | 0 | 0 | 0 | 0 | 0 | 0 | 108 |
| bionic, package | VitaSDK | 42 | 15 | 10 | 1 | 1 | 0 | 17 | 108 |
| bionic, whole | vita-pthread | 86 | 0 | 0 | 0 | 0 | 0 | 0 | 108 |
| bionic, whole | VitaSDK | 48 | 15 | 4 | 1 | 1 | 0 | 17 | 108 |
| bytecode-open-posix | vita-pthread | 336 | 12 | 1 | 2 | 1 | 62 | 141 | 0 |
| bytecode-open-posix | VitaSDK | 247 | 35 | 4 | 3 | 3 | 78 | 185 | 0 |
| libc-test | vita-pthread | 15 | 0 | 0 | 0 | 1 | 0 | 12 | 0 |
| libc-test | VitaSDK | 8 | 4 | 0 | 0 | 2 | 0 | 14 | 0 |
| libstdc++, plain | vita-pthread | 188 | 49 | 0 | 2 | 4 | 0 | 1 | 0 |
| libstdc++, plain | VitaSDK | 121 | 117 | 0 | 0 | 5 | 0 | 1 | 0 |
| libstdc++, package | vita-pthread | 240 | 1 | 0 | 2 | 0 | 0 | 1 | 0 |
| libstdc++, package | VitaSDK | 148 | 22 | 71 | 0 | 2 | 0 | 1 | 0 |
| libstdc++, whole | vita-pthread | 240 | 1 | 0 | 2 | 0 | 0 | 1 | 0 |
| libstdc++, whole | VitaSDK | 236 | 2 | 1 | 0 | 4 | 0 | 1 | 0 |
| ltp-open-posix | vita-pthread | 340 | 10 | 1 | 1 | 1 | 37 | 134 | 0 |
| ltp-open-posix | VitaSDK | 252 | 33 | 3 | 2 | 2 | 54 | 178 | 0 |
| pthreads4w | vita-pthread | 116 | 6 | 0 | 1 | 4 | 0 | 30 | 0 |
| pthreads4w | VitaSDK | 102 | 11 | 3 | 1 | 5 | 0 | 35 | 0 |
| winpthreads | vita-pthread | 122 | 33 | 0 | 1 | 4 | 0 | 33 | 0 |
| winpthreads | VitaSDK | 104 | 44 | 3 | 1 | 7 | 0 | 34 | 0 |
| zephyr | vita-pthread | 14 | 1 | 0 | 0 | 0 | 0 | 0 | 0 |
| zephyr | VitaSDK | 5 | 3 | 4 | 0 | 0 | 0 | 3 | 0 |
| zephyr C++, package | vita-pthread | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| zephyr C++, package | VitaSDK | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| zephyr C++, whole | vita-pthread | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| zephyr C++, whole | VitaSDK | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |

## Passes with VitaSDK's library only (6)

| Test | Here | Why |
|---|---|---|
| bytecode-open-posix: pthread_attr_setdetachstate/2-1 | fail | Joins a detached thread that has already ended. That is `ESRCH` here; the test wants the `EINVAL` of a detached thread that still runs, and does not make sure that it does. |
| bytecode-open-posix: pthread_attr_setschedpolicy/speculative/5-1 | unresolved | Wants `ENOTSUP` for the policy -1. Here that is `EINVAL`, for a value that is not a policy at all. POSIX has both errors. |
| bytecode-open-posix: pthread_join/speculative/6-1 | fail | The same. |
| ltp-open-posix: pthread_attr_setdetachstate/2-1 | fail | Joins a detached thread that has already ended. That is `ESRCH` here; the test wants the `EINVAL` of a detached thread that still runs, and does not make sure that it does. |
| ltp-open-posix: pthread_join/speculative/6-1 | fail | The same. |
| winpthreads: pthread_spinlock/spinlock-static-race.c | fail | Compares copies of a lock that two threads took in turn. Here the value of a lock names its holder. |

## Passes with this library only (273)

| Suite | With VitaSDK's library | Tests |
|---|---|---|
| bionic | 4 crash | pthread_test.cpp:pthread.pthread_getaffinity_np_failure, pthread_test.cpp:pthread.pthread_key_create, pthread_test.cpp:pthread.pthread_key_delete, pthread_test.cpp:pthread.pthread_setaffinity_np_failure |
| bionic | 17 do not build | pthread_test.cpp:pthread.pthread_attr_getstack_18908062, pthread_test.cpp:pthread.pthread_attr_setguardsize_tiny, pthread_test.cpp:pthread.pthread_attr_setstacksize, pthread_test.cpp:pthread.pthread_cleanup_push__pthread_cleanup_pop, pthread_test.cpp:pthread.pthread_no_join_after_detach, pthread_test.cpp:pthread.pthread_no_op_detach_after_join, pthread_test.cpp:pthread.pthread_setname_np__pthread_getname_np__other, pthread_test.cpp:pthread.pthread_setname_np__pthread_getname_np__self, pthread_test.cpp:pthread.pthread_setschedprio, sched_test.cpp:sched.cpu_clr, sched_test.cpp:sched.cpu_op, sched_test.cpp:sched.cpu_set, sched_test.cpp:sched.cpu_zero, sched_test.cpp:sched.sched_getaffinity, sched_test.cpp:sched.sched_getaffinity_failure, sched_test.cpp:sched.sched_setaffinity, sched_test.cpp:sched.sched_setaffinity_failure |
| bionic | 15 fail | pthread_test.cpp:pthread.pthread_attr_getscope, pthread_test.cpp:pthread.pthread_barrier_destroy, pthread_test.cpp:pthread.pthread_cond_timedwait_timeout, pthread_test.cpp:pthread.pthread_condattr_init, pthread_test.cpp:pthread.pthread_join_self, pthread_test.cpp:pthread.pthread_key_not_exceed_PTHREAD_KEYS_MAX, pthread_test.cpp:pthread.pthread_mutex_init_same_as_static_initializers, pthread_test.cpp:pthread.pthread_mutex_timedlock, pthread_test.cpp:pthread.pthread_rwlock_init_same_as_PTHREAD_RWLOCK_INITIALIZER, pthread_test.cpp:pthread.pthread_rwlock_timedrdlock_timeout, pthread_test.cpp:pthread.pthread_rwlock_timedwrlock_timeout, pthread_test.cpp:pthread.pthread_setaffinity, pthread_test.cpp:pthread_CondWakeupTest.signal_timedwait_CLOCK_MONOTONIC, sched_test.cpp:sched.cpu_count, semaphore_test.cpp:semaphore.sem_timedwait |
| bionic | 1 hang | pthread_test.cpp:pthread.pthread_rwlock_smoke |
| bionic | 1 take too long | pthread_test.cpp:pthread.pthread_join__multijoin |
| bytecode-open-posix | 3 crash | pthread_barrier_wait/6-1, pthread_spin_lock/3-2, pthread_spin_trylock/4-1 |
| bytecode-open-posix | 42 do not build | pthread_attr_setstack/2-1, pthread_attr_setstacksize/2-1, sched_getscheduler/1-1, sched_getscheduler/3-1, sched_getscheduler/4-1, sem_close/1-1, sem_close/2-1, sem_close/3-1, sem_close/3-2, sem_getvalue/1-1, sem_getvalue/2-1, sem_getvalue/4-1, sem_getvalue/5-1, sem_open/1-1, sem_open/1-2, sem_open/1-3, sem_open/1-4, sem_open/10-1, sem_open/15-1, sem_open/2-1, sem_open/2-2, sem_open/4-1, sem_open/5-1, sem_open/6-1, sem_post/1-1, sem_post/1-2, sem_post/2-1, sem_post/4-1, sem_post/5-1, sem_post/6-1, sem_unlink/1-1, sem_unlink/2-1, sem_unlink/5-1, sem_unlink/6-1, sem_unlink/7-1, sem_unlink/9-1, sem_wait/1-1, sem_wait/1-2, sem_wait/11-1, sem_wait/12-1, sem_wait/3-1, sem_wait/5-1 |
| bytecode-open-posix | 25 fail | pthread_attr_setschedpolicy/4-1, pthread_attr_setscope/4-1, pthread_cancel/1-1, pthread_cancel/2-1, pthread_cond_wait/2-3, pthread_create/2-1, pthread_create/4-1, pthread_detach/4-2, pthread_key_create/speculative/5-1, pthread_mutex_timedlock/5-1, pthread_mutex_timedlock/5-2, pthread_rwlock_init/1-1, pthread_rwlock_init/3-1, pthread_self/1-1, pthread_sigmask/16-1, pthread_sigmask/7-1, pthread_sigmask/8-1, pthread_sigmask/8-2, pthread_sigmask/8-3, sched_get_priority_max/2-1, sched_get_priority_min/2-1, sem_timedwait/6-1, sem_timedwait/6-2, sem_unlink/4-1, sem_unlink/4-2 |
| bytecode-open-posix | 1 hang | pthread_rwlock_wrlock/3-1 |
| bytecode-open-posix | 2 take too long | pthread_barrier_init/4-1, pthread_spin_lock/3-1 |
| bytecode-open-posix | 16 cannot tell | pthread_attr_setscope/1-1, pthread_cleanup_push/1-2, pthread_cond_timedwait/2-5, pthread_cond_timedwait/2-6, pthread_create/1-4, pthread_create/1-6, pthread_detach/1-2, pthread_detach/2-2, pthread_exit/1-2, pthread_exit/2-2, pthread_exit/3-2, pthread_exit/4-1, pthread_exit/5-1, pthread_join/3-1, pthread_rwlockattr_init/2-1, pthread_sigmask/12-1 |
| bytecode-open-posix | 3 unsupported | pthread_rwlock_rdlock/2-1, pthread_rwlock_rdlock/2-2, pthread_rwlock_unlock/3-1 |
| libc-test | 2 do not build | functional/sem_open.c, regression/sem_close-unmap.c |
| libc-test | 4 fail | functional/sem_init.c, functional/tls_init.c, regression/pthread_cancel-sem_wait.c, regression/pthread_cond-smasher.c |
| libc-test | 1 take too long | regression/pthread_cond_wait-cancel_ignored.c |
| libstdc++ | 1 crash | condition_variable/54185.cc |
| libstdc++ | 1 fail | future/members/poll.cc |
| libstdc++ | 2 take too long | barrier/arrive_and_wait.cc, barrier/completion.cc |
| ltp-open-posix | 2 crash | pthread_spin_lock/3-2, pthread_spin_trylock/4-1 |
| ltp-open-posix | 42 do not build | pthread_attr_setstack/2-1, pthread_attr_setstacksize/2-1, sched_getscheduler/1-1, sched_getscheduler/3-1, sched_getscheduler/4-1, sem_close/1-1, sem_close/2-1, sem_close/3-1, sem_close/3-2, sem_getvalue/1-1, sem_getvalue/2-1, sem_getvalue/4-1, sem_getvalue/5-1, sem_open/1-1, sem_open/1-2, sem_open/1-3, sem_open/1-4, sem_open/10-1, sem_open/15-1, sem_open/2-1, sem_open/2-2, sem_open/4-1, sem_open/5-1, sem_open/6-1, sem_post/1-1, sem_post/1-2, sem_post/2-1, sem_post/4-1, sem_post/5-1, sem_post/6-1, sem_unlink/1-1, sem_unlink/2-1, sem_unlink/5-1, sem_unlink/6-1, sem_unlink/7-1, sem_unlink/9-1, sem_wait/1-1, sem_wait/1-2, sem_wait/11-1, sem_wait/12-1, sem_wait/3-1, sem_wait/5-1 |
| ltp-open-posix | 25 fail | pthread_attr_setschedpolicy/4-1, pthread_attr_setscope/4-1, pthread_attr_setscope/5-1, pthread_cancel/1-1, pthread_cancel/2-1, pthread_cond_wait/2-3, pthread_create/1-3, pthread_create/4-1, pthread_detach/4-2, pthread_mutex_timedlock/5-1, pthread_mutex_timedlock/5-2, pthread_rwlock_init/1-1, pthread_rwlock_init/3-1, pthread_self/1-1, pthread_sigmask/16-1, pthread_sigmask/7-1, pthread_sigmask/8-1, pthread_sigmask/8-2, pthread_sigmask/8-3, sched_get_priority_max/2-1, sched_get_priority_min/2-1, sem_timedwait/6-1, sem_timedwait/6-2, sem_unlink/4-1, sem_unlink/4-2 |
| ltp-open-posix | 1 hang | pthread_rwlock_wrlock/3-1 |
| ltp-open-posix | 1 take too long | pthread_spin_lock/3-1 |
| ltp-open-posix | 17 cannot tell | pthread_attr_setscope/1-1, pthread_cleanup_push/1-2, pthread_cond_timedwait/2-5, pthread_cond_timedwait/2-6, pthread_detach/2-2, pthread_exit/1-2, pthread_exit/2-2, pthread_exit/3-2, pthread_exit/4-1, pthread_exit/5-1, pthread_join/1-2, pthread_join/3-1, pthread_join/4-1, pthread_key_create/speculative/5-1, pthread_once/3-1, pthread_rwlockattr_init/2-1, pthread_sigmask/12-1 |
| ltp-open-posix | 2 unsupported | pthread_barrier_destroy/2-1, pthread_rwlock_unlock/3-1 |
| pthreads4w | 3 crash | cancel7.c, cancel8.c, exit5.c |
| pthreads4w | 5 do not build | affinity1.c, affinity2.c, affinity3.c, affinity6.c, name_np1.c |
| pthreads4w | 5 fail | exit4.c, mutex4.c, mutex7.c, rwlock6_t.c, spin3.c |
| pthreads4w | 1 take too long | barrier5.c |
| winpthreads | 3 crash | pthread_cancel/cancel7.c, pthread_cancel/cancel8.c, pthread_exit/exit5.c |
| winpthreads | 1 do not build | pthread_misc/name.c |
| winpthreads | 12 fail | pthread_cond/condvar3_1.c, pthread_create/fenv-inherit.c, pthread_exit/exit4.c, pthread_mutex/default-basic.c, pthread_mutex/default-static.c, pthread_mutex/default-trylock-recursive.c, pthread_mutex/default-unlock.c, pthread_mutex/normal-basic.c, pthread_mutex/normal-static.c, pthread_mutex/normal-trylock-recursive.c, pthread_mutex/normal-unlock.c, pthread_rwlock/rwlock6.c |
| winpthreads | 3 take too long | pthread_barrier/barrier5.c, pthread_spinlock/spinlock-basic.c, pthread_spinlock/spinlock-static-basic.c |
| zephyr | 4 crash | barriers/src/main.c, threads_base/src/mutex_attr.c, threads_base/src/pthread_attr.c, xsi_threads_ext/src/main.c |
| zephyr | 3 do not build | non_portable/src/main.c, semaphores/src/main.c, threads_base/src/pthread.c |
| zephyr | 2 fail | spinlocks/src/main.c, threads_ext/src/main.c |

## Passes with neither, for different reasons (10)

| Test | Here | VitaSDK |
|---|---|---|
| bytecode-open-posix: pthread_getschedparam/1-3 | unresolved | does-not-build |
| bytecode-open-posix: pthread_mutex_init/3-2 | unresolved | fail |
| bytecode-open-posix: pthread_rwlock_rdlock/2-3 | fail | unsupported |
| bytecode-open-posix: pthread_setschedprio/1-1 | unresolved | does-not-build |
| libstdc++: async/forced_unwind.cc | hang | too-long |
| libstdc++: packaged_task/forced_unwind.cc | hang | too-long |
| ltp-open-posix: pthread_getschedparam/1-3 | unresolved | does-not-build |
| ltp-open-posix: pthread_mutex_init/3-2 | unresolved | fail |
| ltp-open-posix: pthread_rwlock_rdlock/2-3 | fail | unsupported |
| ltp-open-posix: pthread_setschedprio/1-1 | unresolved | does-not-build |

## Versions

| | |
|---|---|
| Image | `vitasdk/vitasdk@sha256:8f3dff1177e42cfda69f4737fb54c97fcb2e251781784e67bca21424ee49fd40` |
| newlib | `64aa7aa33d4f380451a1f100d19589226cdad334` |
| pthread-embedded | `11d2e5722d98c86f33c908fc47b2cf6e55205db5` |
| samples | `fe8fbef570f3280586c0c20157146e3faefb2181` |
| vita-headers | `ebc8f4f7ac8313fe4f74ca95724116b224bad184` |
| vita-toolchain | `c527abce028df33f5281e9ed4994c25fcef53c7d` |
| vita-pthread `libpthread.a`, SHA-256 | `8db6b08fee2ae4d5eb9ba6519df53d5858ecdd195f57e840e31c946d81d5acf9` |
| VitaSDK `libpthread.a`, SHA-256 | `207c1848aaa3b0a47443299ed6aecc0196d3402de6c496013c5880bfe679325b` |
| https://github.com/linux-test-project/ltp.git | `2279d708c817db657611a30c427c7d06c4360049` |
| https://github.com/bytecodealliance/open-posix-test-suite.git | `d59ca0323d2ed0884cb104676986923abaaa84ca` |
| git://repo.or.cz/libc-test.git | `63e36e934e8f2bedf645303a90b64098e2af6c8f` |
| https://git.code.sf.net/p/pthreads4w/code | `8e467a62a14fd9de15af33beec0a913d23f4d2f9` |
| https://github.com/mingw-w64/mingw-w64.git | `6944a25db1fa10a7a145ec75f1f3fb48476e20f1` |
| https://github.com/zephyrproject-rtos/zephyr.git | `f285ae545bc1e2abcad517376df7b996c4b074ad` |
| https://android.googlesource.com/platform/bionic | `f22516cbc67e81c13cf943ce02f01b8929a98726` |
| https://github.com/gcc-mirror/gcc.git | `5115c7e447fc07457443df874bf57840e8316d5f` |
