# vita-pthread

`vita-pthread` is a clean-room POSIX pthread compatibility layer for PS Vita.
Its synchronization and lifecycle core is independent of the platform API; the
Vita backend maps that core directly to public SCE thread-manager primitives.

The implementation preserves VitaSDK's 32-bit `pthread_t`, pointer-based object
handles, 16-byte `pthread_once_t`, static initializer encodings, cancellation
constants, and the 116-function standard/compatibility surface used by VitaSDK
consumers. On top of that come `pthread_setschedprio`, `pthread_cond_clockwait`,
`pthread_getattr_np`, `pthread_setname_np`, `pthread_getname_np`, and affinity in
attributes. It does not reuse the previous VitaSDK pthread implementation.

## Host verification

```sh
cmake -S . -B build/host -G Ninja -DPTE_BUILD_TESTS=ON
cmake --build build/host
ctest --test-dir build/host --output-on-failure
```

The default build also compiles:

- strict freestanding C11 and C++17 public-header ABI fixtures;
- every core source plus the Vita backend into a target-like archive;
- a link-time backend contract covering every `pte_os_*` function;
- SCE translation tests for result codes, CPU masks, object information,
  clocks, timeouts, and current-thread cache access;
- the device stress runner against target-like headers.

## Independent conformance tests

Pinned Open POSIX pthread inventories from Linux Test Project and the Bytecode
Alliance fork run unchanged against a prefixed host build:

```sh
./tools/conformance/run-host.sh \
  --suite ltp-open-posix \
  --output build/conformance/ltp-run
```

Of 1,084 tests in the two inventories, 709 pass as they are and 29 more with one
unsupported option replaced. Each of the other 346 has a recorded reason. An
earlier version passed a 34-test portable subset in both Vita3K and a physical
firmware-3.65 devkit. See `docs/conformance.md` and the per-test
`docs/conformance-results.json` evidence. This is testing of the documented
supported subset, not a claim of complete POSIX conformance.

`docs/comparison.md` runs these and six more suites against both this library and
the pthread that VitaSDK ships.

## Hardening tests

`tests/vita/hardening` covers kernel-object leaks, static-initializer races,
timeout arithmetic, raw SCE threads, newlib's per-thread state, strict-priority
scheduling, and what libstdc++ needs. Subsets of Bionic, libc-test,
pthreads4w, winpthreads, Zephyr, and GCC's `30_threads` run alongside it. See
`docs/hardening.md` for the results on a retail console, and for a benchmark
against the pthread that VitaSDK ships.

## Vita build

Set `VITASDK` to a complete VitaSDK installation, then configure with its
toolchain:

```sh
cmake -S . -B build/vita -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" \
  -DPTE_BUILD_TESTS=OFF \
  -DPTE_BUILD_VITA_TESTS=ON
cmake --build build/vita
```

This produces `libpthread.a`, `vita-pthread-tests.self`, and
`vita-pthread-tests.vpk`. The device runner prints a phase number before each
high-risk test and uses a direct-SCE watchdog to terminate a softlocked phase.

For a reproducible build without a host VitaSDK installation, use the pinned
official image:

```sh
./tools/verify-official-vitasdk.sh
```

The script records its image digest in source and rebuilds the archive, SELF,
and VPK from a fresh CMake configuration. Set `PTE_VITASDK_IMAGE` only when
deliberately validating another official image.

## Integration

The library is optional and leaves VitaSDK's own pthread alone. It installs into
folders of its own, and a project that does not ask for it keeps using VitaSDK's:

```sh
cmake --install build/vita
```

This installs into `$VITASDK/arm-vita-eabi`; `--prefix` selects another place.
`packaging/VITABUILD` makes the same files a vdpm package:

```sh
cd packaging && vita-makepkg
vdpm pacman -- -U vita-pthread-*.pkg.tar.xz
```

In a CMake project:

```cmake
find_package(vita-pthread REQUIRED)
target_link_libraries(app pthread)
```

`add_subdirectory()` on a checkout works in place of `find_package()`. Either has
to come before the first target that links `pthread`, in the same directory or
one above it. After it, `pthread` means this library, also where a dependency
adds `-lpthread` or `-pthread`. C++ threads and locks work without further
options.

Other build systems can ask `arm-vita-eabi-pkg-config --cflags --libs
vita-pthread`, which is the same as:

```sh
-I$VITASDK/arm-vita-eabi/include/vita-pthread
-L$VITASDK/arm-vita-eabi/lib/vita-pthread -Wl,-u,pthread_cancel -lpthread
-lSceKernelThreadMgr_stub -lSceProcessmgr_stub
```

Sources include the normal POSIX headers:

```c
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
```

Only `sem_open` is declared differently: it returns `sem_t *`, as POSIX has it.
VitaSDK declares it as returning `int`, and its version always fails.

## Support summary

| Area | Status | Notes |
|---|---|---|
| Thread lifecycle | Supported | Generation-checked `pthread_t`, create, return/exit, join, detach, self, and equality |
| Mutexes | Supported | Normal, recursive, error-checking, try, timed, and static initializers; only the last two types check their owner |
| Condition variables | Supported | FIFO waiters, signal/broadcast, realtime or monotonic clock, timed and clock waits, cancellation-safe mutex reacquisition |
| Read/write locks | Supported | Try/timed operations, recursive reads, writer progress, and static initialization |
| Spinlocks | Supported | Bounded spinning followed by short SCE delays |
| `thread_local` | Supported | Per-thread emulated TLS |
| C++ threads and locks | Supported | With a plain `-lpthread`; see `docs/hardening.md` for programs that only use raw SCE threads |
| Barriers | Supported | Reusable generations and one serial-thread result per generation |
| Once and TSD | Supported | Retry after initializer exit/cancellation; bounded destructor passes |
| Semaphores | Supported | FIFO grants, timed waits, cancellation-safe token transfer, and `sem_post_multiple`; named ones within the process |
| Deferred cancellation | Supported | Join, condition waits, semaphore waits, `sleep`, `usleep`, `pthread_delay_np`, and `pthread_testcancel` are cancellation points |
| Asynchronous cancellation | Unsupported | `pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, ...)` returns `ENOTSUP` |
| Scheduling and affinity | Partial | `SCHED_OTHER`, priorities 128–191, and any core the kernel allows, for running threads and in attributes; `SCHED_FIFO`/`SCHED_RR` return `ENOTSUP` |
| Process-shared objects | Partial | `PTHREAD_PROCESS_SHARED` is accepted, as with VitaSDK's library; a title has one process only |
| Stacks | Supported | Any size, stacks provided by the program, `pthread_getattr_np`, and the one guard page that the kernel gives every stack |
| Thread names | Partial | `pthread_setname_np` and `pthread_getname_np`; crash dumps show the start routine instead |
| Signals and fork | Partial | `pthread_kill(thread, 0)` validates existence; other signals return `EINVAL`; `pthread_sigmask` stores a mask without further effect; `pthread_atfork` returns `ENOSYS` |
| Foreign SCE threads | Partial | Lazily adopted as detached and non-joinable; see `docs/compatibility.md` |

## Backend policy

- Threads and event flags use public SCE kernel APIs. Kernel mutexes guard only
  the thread table and the creation of TSD keys.
- Mutexes, rwlocks, and spinlocks keep their state in the public handle and own
  no kernel object; contended threads park on their own event flag.
- Monotonic time uses `sceKernelGetProcessTimeWide`; realtime deadlines use
  `clock_gettime(CLOCK_REALTIME, ...)`.
- Logical CPU masks `1..15` are translated to Vita's bits 16 through 19.
- Zero-duration sleeps complete in userspace because SCE rejects a zero delay;
  `sched_yield` uses a one-microsecond kernel delay as the closest public
  scheduler primitive.
- `vitasdk_get_pthread_data(0)` is used only as a current-thread record cache;
  authoritative identity and lifecycle state remain generation-checked.

Compatibility limits and exact verification evidence are documented under
`docs/compatibility.md`, `docs/testing.md`, `docs/conformance.md`,
`docs/comparison.md`, and `docs/hardening.md`.
