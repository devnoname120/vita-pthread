# vita-pthread

`vita-pthread` is a clean-room POSIX pthread compatibility layer for PS Vita.
Its synchronization and lifecycle core is independent of the platform API; the
Vita backend maps that core directly to public SCE thread-manager primitives.

The implementation preserves VitaSDK's 32-bit `pthread_t`, pointer-based object
handles, 16-byte `pthread_once_t`, static initializer encodings, cancellation
constants, and the 116-function standard/compatibility surface used by VitaSDK
consumers. It does not reuse the previous VitaSDK pthread implementation.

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
  --families pthread \
  --output build/conformance/ltp-pthread
```

The two inventories produced 782 classified executions with zero unclassified
results. Five external assertions exposed three POSIX semantic defects, and two
additional tests exposed barrier handle-lifecycle defects; all now have project
RED/GREEN regressions. A 34-test portable subset passes in both Vita3K and a
physical firmware-3.65 devkit. See `docs/conformance.md` and the per-test
`docs/conformance-results.json` evidence. This is testing of the documented
supported subset, not a claim of complete POSIX conformance.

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

Install into a staging prefix before replacing an existing VitaSDK pthread
package:

```sh
cmake --install build/vita --prefix "$PWD/dist"
```

Copy `dist/lib/libpthread.a` and `dist/include/` into the intended target
sysroot after reviewing the staged files. The CMake target propagates
`SceKernelThreadMgr_stub` and `SceProcessmgr_stub`; manual link lines must
include both libraries. Consumers include the normal POSIX headers:

```c
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
```

The historical VitaSDK declaration of `sem_open` returns `int`, rather than the
POSIX `sem_t *`; this source-level ABI is retained. Named semaphores themselves
remain unsupported and fail with `ENOSYS`.

## Support summary

| Area | Status | Notes |
|---|---|---|
| Thread lifecycle | Supported | Generation-checked `pthread_t`, create, return/exit, join, detach, self, and equality |
| Mutexes | Supported | Normal, recursive, error-checking, try, timed, ownership checks, and static initializers |
| Condition variables | Supported | FIFO waiters, signal/broadcast, realtime or monotonic clock, timed waits, cancellation-safe mutex reacquisition |
| Read/write locks | Supported | Native SCE rwlocks, try/timed operations, writer progress, and static initialization |
| Spinlocks | Supported | Bounded spinning followed by an SCE scheduler yield |
| Barriers | Supported | Reusable generations and one serial-thread result per generation |
| Once and TSD | Supported | Retry after initializer exit/cancellation; bounded destructor passes |
| Unnamed semaphores | Supported | FIFO grants, timed waits, cancellation-safe token transfer, and `sem_post_multiple` |
| Deferred cancellation | Supported | Join, condition waits, semaphore waits, `pthread_delay_np`, and `pthread_testcancel` are cancellation points |
| Asynchronous cancellation | Unsupported | `pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, ...)` returns `ENOTSUP` |
| Scheduling and affinity | Partial | `SCHED_OTHER`, priorities 128–191, and the three user CPU bits; `SCHED_FIFO`/`SCHED_RR` return `ENOTSUP` |
| Process-shared objects | Unsupported | Pointer-backed process-local objects reject `PTHREAD_PROCESS_SHARED` with `ENOTSUP` |
| Custom stack address / guards | Partial | Stack size is honored; arbitrary stack addresses and nonzero guards make `pthread_create` return `ENOTSUP` |
| Signals and fork | Partial | `pthread_kill(thread, 0)` validates existence; nonzero signals and `pthread_sigmask` return `ENOTSUP`; `pthread_atfork` returns `ENOSYS` |
| Named semaphores | Unsupported | ABI symbols are retained and fail deterministically with `ENOSYS` |
| Foreign SCE threads | Partial | Lazily adopted as detached and non-joinable; see `docs/compatibility.md` |

## Backend policy

- Threads, mutexes, event flags, and rwlocks use public SCE kernel APIs.
- Monotonic time uses `sceKernelGetProcessTimeWide`; realtime deadlines use
  `clock_gettime(CLOCK_REALTIME, ...)`.
- Logical user CPU masks `1..7` are translated to Vita's bits 16 through 18.
- Zero-duration sleeps complete in userspace because SCE rejects a zero delay;
  `sched_yield` uses a one-microsecond kernel delay as the closest public
  scheduler primitive.
- `vitasdk_get_pthread_data(0)` is used only as a current-thread record cache;
  authoritative identity and lifecycle state remain generation-checked.

Compatibility limits and exact verification evidence are documented under
`docs/compatibility.md`, `docs/testing.md`, and `docs/conformance.md`.
