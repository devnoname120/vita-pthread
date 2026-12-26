# Independent pthread conformance testing

This report records independent POSIX-oriented pthread testing of
`vita-pthread`. It supplements the project-authored unit, race, stress, ABI,
VitaSDK, Vita3K, and hardware tests described in `testing.md`.

The result is **not** a claim of complete POSIX conformance. The tested suites
contain optional facilities that the public Vita APIs and the retained VitaSDK
ABI cannot implement, Linux-specific assumptions, speculative tests, and some
defective test sources. Every external test is therefore recorded with both its
raw outcome and an explicit classification. The complete machine-readable
inventory is `conformance-results.json`.

## Pinned upstream sources

External sources are fetched into the ignored `build/external/` directory. They
are not copied into this repository and are not patched by the harness.

| Suite | Upstream | Pinned revision | License provenance |
|---|---|---|---|
| Linux Test Project Open POSIX Test Suite | `https://github.com/linux-test-project/ltp.git` | release `20260930`, commit `2279d708c817db657611a30c427c7d06c4360049` | Mixed GPL-2.0-or-later and BSD-2-Clause; each upstream file retains its own notice |
| Bytecode Alliance Open POSIX Test Suite | `https://github.com/bytecodealliance/open-posix-test-suite.git` | commit `d59ca0323d2ed0884cb104676986923abaaa84ca` | GPL-2.0; each upstream file retains its own notice |

`tools/conformance/sources.json` is the authoritative source manifest.
`tools/conformance/fetch-sources.sh` verifies the exact commit and requires each
checkout to have no tracked modifications.

The Bytecode Alliance tree descends from the Open POSIX suite and overlaps
substantially with the LTP copy. The 1,084 host executions below are therefore
two pinned inventories, not 1,084 independent specifications.

## Host harness isolation

The production pthread core is compiled as a separate host-only archive with
the existing `PTE_HOST_TEST` symbol prefix. External sources remain unchanged.
A preincluded redirect header maps their POSIX calls to that archive while the
backend itself continues using native host pthreads.

This separation is important:

- the external test exercises `vpthread_*`, `vsem_*`, and `vsched_*` entry
  points, not glibc's implementation;
- absent Vita APIs are redirected to intentionally unresolved `v*` symbols, so
  an unsupported call cannot silently fall through to glibc;
- `sysconf()` reports Vita's actual optional-feature boundary rather than the
  Linux host's capabilities;
- all interfaces that start with `pthread_`, `sem_`, or `sched_` are included;
- each test runs in its own process group with a bounded timeout;
- compile output, raw process result, source hash, classification, and rationale
  are emitted as JSON.

The relevant entry points are:

```sh
for adaptation in "" policy deferred; do
    ./tools/conformance/run-host.sh --suite ltp-open-posix \
        ${adaptation:+--adapt $adaptation} \
        --output "build/conformance/ltp-run${adaptation:+-$adaptation}"
done

python3 tools/conformance/classify_open_posix.py \
    --suite ltp-open-posix \
    --results build/conformance/ltp-run/results.json \
    --adapted policy=build/conformance/ltp-run-policy/results.json \
    --adapted deferred=build/conformance/ltp-run-deferred/results.json \
    --output build/conformance/ltp-classified
```

Use `--suite bytecode-open-posix` for the second pinned inventory.

## Classification

A test that passes counts as passed. Every other one needs an entry of its own in
`tools/conformance/open-posix-decisions.json`, with the reason. No rule excuses
whole groups of tests. The classifier fails when a test has no entry, and reports
entries whose test passes by now, so an exclusion cannot outlive its reason.

Two kinds of tests are run a second time with one thing replaced, because they
refuse to start on this library although they check something else:

- `policy`: tests that use `SCHED_FIFO` or `SCHED_RR` get `SCHED_OTHER`;
- `deferred`: tests that ask for asynchronous cancellation get deferred
  cancellation.

These are never counted as plain passes.

| Category | Meaning |
|---|---|
| `pass` | The unmodified test passes |
| `pass-after-fix` | It passes, and once showed a defect that a project test covers now |
| `adapted-pass` | It passes with one of the two replacements only |
| `build-only-pass` | It only has to compile, and does |
| `unsupported-on-vita` | It needs something that the kernel does not offer to user code, such as signals, `fork`, or a second process |
| `not-provided` | It needs an optional facility that neither this library nor VitaSDK's has, such as priority-inheriting mutexes |
| `test-assumption` | It expects something that POSIX leaves open, and the library does something else |
| `upstream-test-defect` | The test is wrong or has a race of its own |
| `host-limitation` | Only the host run cannot do it |
| `proves-nothing` | It passes whatever the library does |

## Host results

| Category | LTP | Bytecode Alliance |
|---|---:|---:|
| `pass` | 340 | 335 |
| `pass-after-fix` | 15 | 14 |
| `adapted-pass` | 15 | 14 |
| `build-only-pass` | 3 | 2 |
| `unsupported-on-vita` | 66 | 70 |
| `not-provided` | 68 | 63 |
| `test-assumption` | 13 | 9 |
| `upstream-test-defect` | 3 | 44 |
| `host-limitation` | 2 | 4 |
| `proves-nothing` | 2 | 2 |
| **Total** | **527** | **557** |
| **Unclassified** | **0** | **0** |

Earlier versions of this report covered 782 tests, without `sem_` and `sched_`,
and excluded 368 of them by keywords in the source. That hid tests that could
pass and functions that could be supported. Each test was then looked at by
itself. What came out of it:

- process-shared attributes and semaphores are accepted, as with VitaSDK's
  library, instead of being refused;
- a normal mutex and a spinlock can be unlocked by any thread, and locking a
  normal mutex twice waits instead of returning `EDEADLK`, as with VitaSDK's
  library, glibc, and Bionic;
- `pthread_sigmask` keeps a mask for each thread;
- stacks provided by the program, `pthread_getattr_np`, and guards of up to one
  page work;
- named semaphores work within the process;
- `sleep` and `usleep` are cancellation points;
- threads inherit the floating-point modes and the signal mask of their creator.

## Defects found and fixed

### Mutex try-lock self semantics

`pthread_mutex_trylock()` on a normal mutex already owned by the caller returned
`EDEADLK`. POSIX requires the nonblocking operation to report that the mutex is
busy. The implementation now returns `EBUSY`; LTP
`pthread_mutex_trylock/4-1` and the new project regression pass.

### Timed-mutex argument validation precedence

`pthread_mutex_timedlock()` checked self-deadlock before validating `tv_nsec`.
Invalid absolute times could therefore return `EDEADLK` instead of `EINVAL`.
Validation now precedes object acquisition and ownership checks. LTP
`pthread_mutex_timedlock/5-1` and `5-2` pass.

### Expired rwlock deadlines with immediate availability

Timed read/write locking rejected an already expired deadline before attempting
an immediately available lock. POSIX permits successful immediate acquisition
when no wait is required. The implementation now performs a native try-lock
first and evaluates the deadline only when the lock is busy. LTP
`pthread_rwlock_timedrdlock/5-1` and
`pthread_rwlock_timedwrlock/5-1` pass.

### Barrier reinitialization and invalid handles

Reinitializing a barrier that still had a waiter could replace the public handle
and strand the existing generation. Separately, arbitrary invalid barrier
values could be dereferenced before validation. Barriers now participate in a
live-object registry protected by the existing object lock. Live
reinitialization returns `EBUSY` without changing the handle, and acquisition or
destruction first resolves the handle through the registry. Deterministic
project regressions and Bytecode tests `pthread_barrier_init/4-1` and
`pthread_barrier_wait/6-1` pass.

## What stays excluded

Most of it comes down to a few facts about the Vita:

- user code cannot interrupt a thread, so there are no POSIX signals and no
  asynchronous cancellation;
- a title has one process and no `fork`;
- threads have no time slices, so `SCHED_RR` has no meaning, and the other
  policies are refused, as with VitaSDK's library;
- priority protocols, robust mutexes, and CPU clocks of threads are missing from
  VitaSDK's headers as well.

## Vita external subset

The complete host inventories are too Linux-dependent to cross-build unchanged.
`tools/conformance/vita-subset.json` selects 34 portable assertions spanning:

- attributes and lifecycle;
- normal and timed mutex behavior;
- condition signal, broadcast, timed wait, and clock selection;
- once and thread-specific data;
- read/write locks;
- barriers and spinlocks;
- deferred cancellation and cleanup handlers;
- all five host defect-regression tests;
- both barrier robustness tests.

Each source is compiled unchanged into its own SELF. The wrapper only:

- gives the external entry point a process `main`;
- redirects text output to `sceClibPrintf` for deterministic capture;
- supplies VitaSDK/newlib compatibility for aligned allocation and target
  `sysconf()` values used by test setup;
- starts an independent direct-SCE 45-second watchdog;
- prints a unique start and result record.

The build manifest records the upstream revision, source SHA-256, generated SELF
SHA-256, entry style, and portability defines for every test.

```sh
./tools/conformance/build-vita-subset.sh
```

The final artifacts are:

```text
Title ID:        VPCONF001
Tests:           34
VPK SHA-256:     906220d75155aa0023808eb87b7774c42e0578003351b73949834dd10ddf5d1d
Manifest SHA-256:f7965e4042ae5a33eef5d7dbd19484792d615913c22e1ff4deffbf0af45b063b
```

The Vita3K and devkit results below were recorded before the changes described
in `hardening.md` and have not been repeated. The host inventories were. All
tests that build for the Vita have also run in an emulator, with this library and
with VitaSDK's; see `comparison.md`.

## Vita3K result

The final hashed inventory ran with Vita3K
`v0.2.1 4178-2c2c8bf1-Vita3K/waw-low-address-vulkan` using its SDL frontend.

| Result | Count |
|---|---:|
| Pass | 34 |
| Fail | 0 |
| Timeout/watchdog | 0 |

Every process emitted its expected `PTECONF RESULT ... 0` record and exited with
application status zero.

## Physical devkit result

The identical 34 SELF files were transferred with SHA-256 verification and run
through LOADP on a PS Vita development kit running firmware 3.65. A dedicated
runner waited for shell readiness, matched each unique TTY result record, and
required the corresponding PID-specific LOADP exit status.

| Result | Count |
|---|---:|
| Launch code zero | 34 |
| External result code zero | 34 |
| LOADP exit status zero | 34 |
| Watchdog/harness/failure marker | 0 |

The CP controller confirmed that the target was powered off after the run.

## Machine-readable evidence

`docs/conformance-results.json` contains all 1,084 host records and all 34 runtime
records, including source hashes, raw compile/run status, final category,
rationale, SELF hashes, and Vita3K/devkit exit data. Regenerate it after running
the inventories and both runtime subsets:

```sh
python3 tools/conformance/export_report.py
```

`--host-only` replaces the host records and keeps the rest.

## Interpretation and residual limits

The external evidence materially increases confidence in the supported pthread
surface, but it does not establish universal POSIX certification:

- many optional POSIX facilities are intentionally unavailable on Vita;
- the two inventories substantially overlap;
- the hardware subset contains 34 portable tests rather than all 1,084 host
  executions;
- only one Vita3K build and one firmware-3.65 devkit were exercised;
- native host libc calls cannot participate in the prefixed library's deferred
  cancellation protocol;
- no result here replaces application-specific soak testing for a large Android
  NDK port.

Claims should therefore be phrased as independent conformance-oriented testing
of the documented supported subset, not full POSIX conformance.
