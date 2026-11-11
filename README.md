# vita-pthread

`vita-pthread` is a clean-room POSIX pthread compatibility layer for PS Vita.
Its synchronization and lifecycle core is independent of the platform API; the
Vita backend maps that core directly to public SCE thread-manager primitives.

The implementation preserves VitaSDK's 32-bit `pthread_t`, pointer-based object
handles, 16-byte `pthread_once_t`, static initializer encodings, cancellation
constants, and public function names. It does not reuse the previous VitaSDK
pthread implementation.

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

## Integration

Install or copy `libpthread.a` and the headers under `include/` into the target
sysroot. The CMake target propagates `SceKernelThreadMgr_stub` and
`SceProcessmgr_stub`; manual link lines must include both libraries. Consumers
include the normal POSIX headers:

```c
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
```

The historical VitaSDK declaration of `sem_open` returns `int`, rather than the
POSIX `sem_t *`; this source-level ABI is retained. Named semaphores themselves
remain unsupported and fail with `ENOSYS`.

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
`docs/`.
