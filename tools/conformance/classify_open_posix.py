#!/usr/bin/env python3
from __future__ import annotations

import argparse
from collections import Counter
import json
from pathlib import Path
import re


ROOT = Path(__file__).resolve().parents[2]
SOURCES = json.loads((ROOT / "tools/conformance/sources.json").read_text())


EXACT: dict[tuple[str, str], tuple[str, str]] = {
    ("ltp-open-posix", "conformance/interfaces/pthread_cond_timedwait/2-3"):
        ("upstream-test-defect", "The waiter exits while retaining the mutex, then the main thread attempts a non-owner unlock."),
    ("ltp-open-posix", "conformance/interfaces/pthread_rwlock_trywrlock/speculative/3-1"):
        ("upstream-test-defect", "The cleanup path unlocks after a failed try-lock and treats the required ownership error as failure."),
    ("ltp-open-posix", "conformance/interfaces/pthread_spin_unlock/3-1"):
        ("upstream-test-defect", "The test prose permits EPERM for non-owner unlock but its implementation rejects every nonzero result."),
    ("ltp-open-posix", "conformance/interfaces/pthread_create/1-3"):
        ("harness-limitation", "The test waits in the host libc sleep implementation, which is not a vita-pthread cancellation point."),
    ("ltp-open-posix", "conformance/interfaces/pthread_join/3-1"):
        ("harness-limitation", "The test waits in the host libc sleep implementation, which is not a vita-pthread cancellation point."),
    ("ltp-open-posix", "conformance/interfaces/pthread_mutexattr_settype/2-1"):
        ("documented-deviation", "vita-pthread returns EDEADLK for an explicit normal-mutex self-lock instead of entering the permitted deadlock."),
    ("bytecode-open-posix", "conformance/interfaces/pthread_cond_timedwait/2-3"):
        ("upstream-test-defect", "The waiter exits while retaining the mutex, then the main thread attempts a non-owner unlock."),
    ("bytecode-open-posix", "conformance/interfaces/pthread_join/3-1"):
        ("harness-limitation", "The test waits in the host libc sleep implementation, which is not a vita-pthread cancellation point."),
    ("bytecode-open-posix", "conformance/interfaces/pthread_mutexattr_settype/2-1"):
        ("documented-deviation", "vita-pthread returns EDEADLK for an explicit normal-mutex self-lock instead of entering the permitted deadlock."),
    ("bytecode-open-posix", "conformance/interfaces/pthread_spin_unlock/3-1"):
        ("upstream-test-defect", "The test prose permits EPERM for non-owner unlock but its implementation rejects every nonzero result."),

    ("bytecode-open-posix", "conformance/interfaces/pthread_cond_signal/1-1"):
        ("upstream-test-defect", "The WASI-edited source references an undeclared sigaction object."),
    ("bytecode-open-posix", "conformance/interfaces/pthread_cond_signal/2-1"):
        ("upstream-test-defect", "The WASI-edited source references an undeclared sigaction object."),
    ("bytecode-open-posix", "conformance/interfaces/pthread_cond_signal/4-1"):
        ("upstream-test-defect", "The WASI-edited source references an undeclared sigaction object."),
    ("bytecode-open-posix", "conformance/interfaces/pthread_cond_wait/1-1"):
        ("upstream-test-defect", "The WASI-edited source references an undeclared sigaction object."),
    ("bytecode-open-posix", "conformance/interfaces/pthread_cond_wait/2-1"):
        ("upstream-test-defect", "The WASI-edited source references an undeclared sigaction object."),
    ("bytecode-open-posix", "conformance/interfaces/pthread_join/1-2"):
        ("upstream-test-defect", "The modified scenario helper references an undeclared scheduling-policy variable."),
    ("bytecode-open-posix", "conformance/interfaces/pthread_join/4-1"):
        ("upstream-test-defect", "The modified scenario helper references an undeclared scheduling-policy variable."),
    ("bytecode-open-posix", "conformance/interfaces/pthread_cond_timedwait/2-2"):
        ("upstream-test-defect", "The test passes an int object as a void ** join-result destination, overwriting the host stack on 64-bit systems."),
    ("bytecode-open-posix", "conformance/interfaces/pthread_rwlock_timedwrlock/2-1"):
        ("upstream-test-defect", "The test constructs its absolute deadline from an uninitialized zero-valued time and therefore passes a negative tv_sec."),
}


GENUINE_FIXED = {
    "conformance/interfaces/pthread_mutex_trylock/4-1",
    "conformance/interfaces/pthread_mutex_timedlock/5-1",
    "conformance/interfaces/pthread_mutex_timedlock/5-2",
    "conformance/interfaces/pthread_rwlock_timedrdlock/5-1",
    "conformance/interfaces/pthread_rwlock_timedwrlock/5-1",
}


ROBUSTNESS_FIXED = {
    ("bytecode-open-posix", "conformance/interfaces/pthread_barrier_init/4-1"):
        "Reinitializing a live barrier now returns EBUSY without replacing the handle or stranding waiters.",
    ("bytecode-open-posix", "conformance/interfaces/pthread_barrier_wait/6-1"):
        "Barrier handles are resolved through the live-object registry, so an invalid uninitialized handle returns EINVAL instead of being dereferenced.",
}


MISSING_APIS = re.compile(
    r"vpthread_(?:getcpuclockid|setschedprio|getattr_np|"
    r"rwlockattr_setkind_np|mutex(?:attr)?_(?:get|set)(?:prioceiling|protocol))"
)


def load_source(suite: str, row: dict) -> str:
    metadata = SOURCES[suite]
    path = ROOT / metadata["checkout"] / metadata["suite_root"] / row["source"]
    return path.read_text(errors="replace")


def load_log(path: str) -> str:
    if not path:
        return ""
    value = Path(path)
    if value.is_absolute() and value.parts[:2] == ("/", "workspace"):
        value = ROOT.joinpath(*value.parts[2:])
    elif not value.is_absolute():
        value = ROOT / value
    return value.read_text(errors="replace") if value.exists() else ""


def unsupported_reason(row: dict, source: str, logs: str) -> str | None:
    interface = row["interface"]
    combined = source + "\n" + logs
    if interface == "pthread_atfork" or re.search(r"\bfork\s*\(", source):
        return "Vita has no POSIX fork lifecycle."
    if interface == "pthread_sigmask":
        return "Per-thread POSIX signal masks are intentionally unsupported."
    if interface == "pthread_kill" and row["run_status"] != "pass":
        return "Only pthread_kill(thread, 0) existence checks are supported."
    if (
        "pthread_sigmask" in source
        or re.search(r"pthread_kill\s*\(", source)
    ) and re.search(r"SIG(?:USR|ALRM|TERM|INT|CHLD|PROF|VTALRM)", combined):
        return "The assertion requires per-thread POSIX signal delivery or masking."
    if re.search(
        r"Unable to block SIG|could not block SIG|send SIG|fire SIG|"
        r"pthread_kill\(\)|Pthread_kill", logs, re.IGNORECASE
    ):
        return "The test could not establish its required POSIX signal behavior."
    if "PTHREAD_CANCEL_ASYNCHRONOUS" in source:
        return "Safe asynchronous cancellation is intentionally unsupported."
    if "PTHREAD_PROCESS_SHARED" in source or "MAP_SHARED" in source:
        return "Process-shared pthread objects are intentionally unsupported."
    if re.search(r"\bSCHED_(?:FIFO|RR)\b", source):
        return "The test requires unsupported POSIX FIFO or round-robin scheduling."
    if "FIFO Policy" in logs or "RR Policy" in logs:
        return "The scenario requires unsupported POSIX FIFO or round-robin scheduling."
    if interface in {
        "pthread_getcpuclockid", "pthread_setschedprio",
        "pthread_mutex_getprioceiling", "pthread_mutex_setprioceiling",
        "pthread_mutexattr_getprioceiling", "pthread_mutexattr_setprioceiling",
        "pthread_mutexattr_getprotocol", "pthread_mutexattr_setprotocol",
    }:
        return "The required optional POSIX scheduling or CPU-clock API is not in the retained VitaSDK ABI."
    if interface in {"pthread_attr_setstack", "pthread_attr_setstackaddr"}:
        return "Application-selected stack addresses are intentionally unsupported by the public SCE creation path."
    if "pthread_getattr_np" in source or "pthread_rwlockattr_setkind_np" in source:
        return "The assertion depends on a GNU non-portable API absent from the retained VitaSDK ABI."
    if interface == "pthread_condattr_setclock" and (
        "CLOCK_THREAD_CPUTIME_ID" in source
        or "CLOCK_PROCESS_CPUTIME_ID" in source
    ):
        return "Only CLOCK_REALTIME and CLOCK_MONOTONIC are supported for condition variables."
    if row["run_status"] in {"unsupported", "untested"}:
        return "The upstream test reported an unavailable optional prerequisite."
    return None


def classify(suite: str, row: dict) -> tuple[str, str]:
    source = load_source(suite, row)
    compile_log = load_log(row.get("compile_log", ""))
    run_log = load_log(row.get("run_log", ""))
    logs = compile_log + "\n" + run_log
    exact = EXACT.get((suite, row["id"]))
    if exact is not None:
        return exact
    if row["id"] in GENUINE_FIXED and row["run_status"] == "pass":
        return (
            "genuine-failure-fixed",
            "The external test originally exposed a project defect; a deterministic RED/GREEN regression now passes.",
        )
    fixed = ROBUSTNESS_FIXED.get((suite, row["id"]))
    if fixed is not None and row["run_status"] == "pass":
        return "robustness-failure-fixed", fixed
    reason = unsupported_reason(row, source, logs)
    if reason is not None:
        return "intentional-unsupported", reason
    if MISSING_APIS.search(compile_log):
        return (
            "intentional-unsupported",
            "Compilation was deliberately prevented from falling through to a native host implementation of an absent Vita API.",
        )
    if not row["runnable"] and row["compile_status"] == "pass":
        return "build-only-pass", "The upstream source is a compile-only assertion and compiled successfully."
    if row["run_status"] == "pass":
        return "applicable-pass", "The unmodified external semantic assertion passed."
    if "/speculative/" in row["id"]:
        return (
            "platform-specific-assumption",
            "The upstream test is explicitly speculative and its asserted behavior is not a POSIX requirement.",
        )
    if not row["runnable"] and row["compile_status"] == "fail":
        return "harness-limitation", "The compile-only source could not be represented by the current one-output harness."
    return "unclassified", "No classification rule matched this result."


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--suite", required=True, choices=tuple(SOURCES))
    parser.add_argument("--results", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()

    rows = json.loads(args.results.read_text())
    classified = []
    for row in rows:
        category, rationale = classify(args.suite, row)
        classified.append({**row, "category": category, "rationale": rationale})
    counts = Counter(row["category"] for row in classified)
    args.output.mkdir(parents=True, exist_ok=True)
    (args.output / "classified-results.json").write_text(
        json.dumps(classified, indent=2) + "\n"
    )
    summary = {
        "suite": args.suite,
        "revision": SOURCES[args.suite]["revision"],
        "tests": len(classified),
        "categories": dict(sorted(counts.items())),
        "unclassified": [
            row["id"] for row in classified
            if row["category"] == "unclassified"
        ],
    }
    (args.output / "classification-summary.json").write_text(
        json.dumps(summary, indent=2) + "\n"
    )
    print(json.dumps(summary, indent=2))
    return 1 if summary["unclassified"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
