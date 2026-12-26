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

## Independent conformance-oriented coverage

The project also runs two pinned Open POSIX inventories without editing their
semantic assertions. The harness redirects their public calls to a
prefixed production build, prevents unsupported APIs from falling through to
the host libc, and emits per-test JSON classifications. The inventories contain
527 LTP tests and 557 Bytecode-fork tests, with zero unclassified results. With an
earlier version, a 34-test portable subset passed in Vita3K and on the physical
devkit. See `conformance.md` and `conformance-results.json` for revisions, category
counts, discovered defects, source hashes, and runtime evidence.

`comparison.md` shows the results of all external suites with this library next to
those with VitaSDK's, from Vita builds that run in an emulator.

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

The repository also provides a reproducible official-container build:

```sh
./tools/verify-official-vitasdk.sh
```

By default the script uses the exact official image digest recorded in the
script, mounts the checkout at `/workspace`, and creates a fresh Release build
under `build/official-vitasdk`. `PTE_VITASDK_IMAGE` can override the image when
testing a newer official snapshot intentionally.

It ends with `tools/vita/check-links.sh`, which compares the exported functions
with those of VitaSDK's library and checks that a plain `-lpthread` leaves out
nothing that libstdc++ or libgcc refers to. It also links programs that name the
library twice, as a plain `-lpthread` and as a whole, and one that brings its own
versions of two functions. Finally it checks that newlib cannot silently replace
a function of the library that has the same name, as it did with `nanosleep`.

`tools/vita/check-package.sh` then builds small projects against the installed
files. Those that ask for the library, through `find_package`, `add_subdirectory`
or `pkg-config`, must get all of it and nothing of VitaSDK's. One that does not
ask must get VitaSDK's.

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

## Hardening suites

`docs/hardening.md` describes the console-only hardening title, the additional
upstream suites, and how to run both on a retail console.

## Recorded evidence

The results in this section predate the changes described in `hardening.md`,
which rewrote mutexes, rwlocks, spinlocks, and TSD. The host matrix was repeated
afterwards; the Vita3K and devkit runs were not.

The final clean host verification on 2026-11-11 used AppleClang 21.0.0 and
fresh build directories:

| Configuration | `vita-pthread-tests` | Backend stub tests | Result |
|---|---:|---:|---|
| Debug | 9.45 s | 0.15 s | Passed |
| ASan + UBSan | 13.15 s | 0.27 s | Passed with no sanitizer diagnostic |
| TSan | 38.33 s | 0.15 s | Passed with no race diagnostic |

The default seed and three additional base seeds (`0x1`,
`0x123456789abcdef0`, and `0xdeadbeefcafebabe`) completed every aggregate
subtest with the exact lifecycle, condition, semaphore, once, barrier, and
registry progress counts. The rwlock subtest completed its bounded writer
deadline in every run.

The C ABI fixture referenced 116 public functions. The final host archive, the
independent `armv7a-none-eabi` strict-warning pass, and the production VitaSDK
archive each defined the same 116-symbol set with no missing or additional
public API symbol. Aggregate archive references outside the implementation were
limited to expected C/compiler-runtime functions, public SCE
thread-manager/process-manager calls, and `vitasdk_get_pthread_data`.

### Official VitaSDK image

The production build used the official full image:

```text
vitasdk/vitasdk@sha256:8f3dff1177e42cfda69f4737fb54c97fcb2e251781784e67bca21424ee49fd40
```

Its metadata identified channel `2026.08`, sequence `2026111076`, core release
`sdk-snapshot-20260825.611.1`, package release
`packages-2026.08-snapshot-20261110.63.1`, GCC 15.2.0, and CMake 3.28.3. The
strict Release build produced `libpthread.a`, the executable ELF and VELF, a
SELF, and a VPK. The executable is ELF32 ARM EABI5 hard-float. The VPK contains
only `sce_sys/param.sfo` and the matching `eboot.bin`; its title ID is
`VPTST0001`. The tested SELF SHA-256 is:

```text
be99c45a96462ac16c3ef2a819764a5d9be342b8983e4510e9b66a4b11db3c18
```

### Vita3K execution

The VPK was installed and run with Vita3K v0.2.1 build 4178, commit `2c2c8bf1`,
using the SDL frontend. The log reported phases 1 through 6 in order, followed
by `PASS phases=6`; Vita3K then reported application exit code zero. No `FAIL`
or `WATCHDOG` record was emitted.

### Physical devkit execution

The identical SELF was served over `host0:` and launched through LOADP on a PS
Vita development kit running firmware 3.65. Its TTY stream reported phases 1
through 6 in order and `PASS phases=6`; LOADP reported process exit status zero.
The session controller then confirmed that the target was powered off.

On this LOADP/AppMgr implementation, adding an extra `-titleid VPTST0001`
argument to a direct `host0:` SELF launch returns `0x30083`, corresponding to
`SCE_ERROR_ERRNO_ENOSYS`. Launching the same SELF without that argument is the
validated path; installed titles continue to launch by title ID.

These runtime checks cover the high-risk integration phases on one Vita3K build
and one 3.65 devkit. They complement rather than replace the larger host stress
matrix and do not, by themselves, establish behavior on every firmware or
hardware variant.
