# Verification and stress testing

The host tests execute the production pthread state machines against a host
backend implementing the same thread, mutex, event, rwlock, clock, and TLS-cache
contract as the SCE backend. They are not a separate behavioral model. The same
build also compiles the production SCE translation layer against target-like
headers and links every backend entry point.

## Host build matrix

Normal debug build:

```sh
cmake -S . -B build/final-debug -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DPTE_BUILD_TESTS=ON
cmake --build build/final-debug --parallel
ctest --test-dir build/final-debug --output-on-failure
```

AddressSanitizer and UndefinedBehaviorSanitizer:

```sh
cmake -S . -B build/final-asan -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DPTE_BUILD_TESTS=ON \
  -DPTE_SANITIZE=address,undefined
cmake --build build/final-asan --parallel
ctest --test-dir build/final-asan --output-on-failure
```

ThreadSanitizer:

```sh
cmake -S . -B build/final-tsan -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DPTE_BUILD_TESTS=ON \
  -DPTE_SANITIZE=thread
cmake --build build/final-tsan --parallel
ctest --test-dir build/final-tsan --output-on-failure
```

All targets compile with strict warnings including `-Werror`, `-Wconversion`,
`-Wshadow`, and `-Wpedantic`. The host matrix includes C11 and C++17
freestanding-header fixtures, the public library core, SCE backend translation
tests, a complete backend link contract, and target-runner compilation.

## Aggregate stress suite

`tests/host/test_stress.c` runs seven seeded subtests. Each subtest has an
independent watchdog, reports its seed before starting, reports progress on
failure, and terminates the process with status 124 rather than allowing a
softlock to make CI hang indefinitely.

| Subtest | Required work | Invariant |
|---|---:|---|
| Lifecycle | 50,000 create cycles in batches of 64 | Every worker completes; join results match; detached records are reclaimed |
| Condition | 100,000 signal/cancel decisions across 8 waiters | Signals equal consumed permits; cancellation neither loses a signal nor leaves a locked mutex |
| Semaphore | 100,000 post/cancel decisions across 8 waiters | Posts equal successful acquisitions; no token is consumed by cancellation |
| Once | 10,000 initializer exit/cancel retries | Failed initializer resets the control; exactly one later attempt completes |
| Barrier | 10,000 generations with 8 participants | Exactly one serial-thread return per generation |
| Rwlock | Reader churn plus a 10-second writer deadline | A queued writer completes despite continuous reader activity |
| Registry | 20,000 forced slot-reuse cycles with a 64-token stale ring | Every stale token remains `ESRCH`; live-record count returns to baseline |

The default base seed is `0x6a09e667f3bcc909`. The default derived seeds are:

| Subtest | Seed |
|---|---|
| Lifecycle | `0x4e368cef761fc1da` |
| Condition | `0x79106c49f0ccba4d` |
| Semaphore | `0xce00de45da23f8d9` |
| Once | `0x62271cff1ff2a580` |
| Barrier | `0x2f21c781cb6cda7e` |
| Rwlock | `0xd45d80a8c755c565` |
| Registry | `0xaaa5cfd03ac099d4` |

Set a nonzero base seed to reproduce an operation sequence or expand scheduling
coverage:

```sh
PTE_STRESS_SEED=0x123456789abcdef0 \
  ./build/final-debug/vita-pthread-tests
```

An invalid or zero `PTE_STRESS_SEED` fails the stress suite instead of silently
falling back to another sequence.

The seed reproduces operation choices and requested yield points. It does not
make the host or Vita kernel scheduler's exact thread interleaving deterministic.

## Focused host coverage

The non-stress suites cover:

- generation-safe thread lookup, stale-token rejection, join/detach races, and
  lifecycle rollback on backend failure;
- cleanup ordering and deferred cancellation before enqueue, during a wait,
  concurrent with signal/grant/exit, and while disabled;
- condition dynamic binding, broadcast, timeout races, and recursive-mutex
  rejection;
- semaphore FIFO ordering, overflow, timed waits, grant transfer, and atomic
  `sem_post_multiple` behavior;
- mutex types, ownership, static initialization, and timed operations;
- rwlock contention, writer progress, try/timed paths, and incorrect unlock;
- barrier reuse, once retry, TSD deletion/destructor passes, scheduling,
  affinity, and checked 64-bit deadline conversion;
- public ABI constants, sizes, function declarations, and C/C++ header use.

## Vita backend and device runner

On a host without a complete VitaSDK toolchain, the default build still:

- compiles every core source and `src/backend/pte_backend_vita.c` against
  freestanding target-like Vita headers;
- links a backend contract that references every `pte_os_*` entry point;
- runs SCE translation tests against deterministic stubs;
- compiles and links the Vita device runner against the same stubs.

With a complete VitaSDK installation:

```sh
cmake -S . -B build/vita -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" \
  -DPTE_BUILD_TESTS=OFF \
  -DPTE_BUILD_VITA_TESTS=ON
cmake --build build/vita --parallel
```

The expected outputs are `libpthread.a`, `vita-pthread-tests.self`, and
`vita-pthread-tests.vpk`. The device runner uses a direct-SCE watchdog outside
the pthread implementation and prints a monotonically numbered phase before
each high-risk group:

1. lifecycle and stale-handle behavior;
2. deferred cancellation and cleanup;
3. condition signal and timeout behavior;
4. semaphore handoff and timeout behavior;
5. once, TSD, and barrier generations;
6. scheduling and affinity.

The watchdog terminates with the active phase if a softlock occurs. Passing the
host or stub matrix is not a substitute for executing the SELF on hardware.

## Recorded evidence

The final clean verification on 2026-11-11 used AppleClang 21.0.0 and fresh
build directories:

| Configuration | `vita-pthread-tests` | Backend stub tests | Result |
|---|---:|---:|---|
| Debug | 7.99 s | 0.20 s | Passed |
| ASan + UBSan | 12.32 s | 0.20 s | Passed with no sanitizer diagnostic |
| TSan | 33.14 s | 0.15 s | Passed with no race diagnostic |

The default seed and three additional base seeds (`0x1`,
`0x123456789abcdef0`, and `0xdeadbeefcafebabe`) completed every aggregate
subtest with the exact lifecycle, condition, semaphore, once, barrier, and
registry progress counts. The rwlock subtest completed its bounded writer
deadline in every run.

The C ABI fixture referenced 116 public functions. The final host archive and a
separate `armv7a-none-eabi` strict-warning compilation of every core/backend
source each defined the same 116-symbol set with no missing or additional public
API symbol. The ARM pass also compiled the Vita device runner. Aggregate archive
references outside the implementation were limited to expected C/compiler
runtime functions, public SCE thread-manager/process-manager calls, and
`vitasdk_get_pthread_data`.

No complete VitaSDK toolchain was installed in the verification environment:
`arm-vita-eabi-gcc`, `vita-elf-create`, `vita-make-fself`, and `vita-pack-vpk`
were unavailable and `VITASDK` was unset. Consequently, generation of a real
SELF/VPK and execution on Vita hardware remain unexecuted external checks. The
target-like SCE backend contract, ARM object build, stub runner, and host
sanitizer matrix do not substitute for that hardware run.
