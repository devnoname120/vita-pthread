#!/usr/bin/env python3
"""Sort the results of an Open POSIX inventory.

A test that passes counts as passed.  Every other one needs an entry of its own
in open-posix-decisions.json, with the reason; there are no rules that excuse
whole groups of tests.  Entries for tests that pass by now are reported too, so
that an exclusion cannot outlive its reason.
"""
from __future__ import annotations

import argparse
from collections import Counter
import json
from pathlib import Path

import run_open_posix


ROOT = Path(__file__).resolve().parents[2]
SOURCES = json.loads((ROOT / "tools/conformance/sources.json").read_text())
DECISIONS = json.loads(
    (ROOT / "tools/conformance/open-posix-decisions.json").read_text())

ADAPTED = {
    "policy": "Passes with SCHED_OTHER in the place of SCHED_FIFO and "
              "SCHED_RR, which are refused.",
    "deferred": "Passes when a request for asynchronous cancellation, which "
                "is refused, is treated as deferred cancellation.",
}

# Tests that showed a defect in this library.  Each has a regression test.
FIXED = {
    "pthread_mutex_trylock/4-1", "pthread_mutex_timedlock/5-1",
    "pthread_mutex_timedlock/5-2", "pthread_rwlock_timedrdlock/5-1",
    "pthread_rwlock_timedwrlock/5-1", "bytecode:pthread_barrier_init/4-1",
    "bytecode:pthread_barrier_wait/6-1", "pthread_mutexattr_settype/2-1",
    "pthread_create/1-3", "pthread_join/3-1", "pthread_cond_broadcast/1-2",
    "pthread_cond_broadcast/2-3", "pthread_cond_signal/1-2",
    "pthread_cancel/1-1", "pthread_cancel/2-1", "pthread_cleanup_push/1-2",
    "pthread_kill/7-1",
}


def names(suite: str, row: dict) -> tuple[str, str]:
    name = row["id"].removeprefix("conformance/interfaces/")
    return f"{suite.split('-')[0]}:{name}", name


def classify(suite: str, row: dict,
             adapted: dict[str, dict[str, dict]]) -> tuple[str, str]:
    keys = names(suite, row)
    decision = next((DECISIONS[key] for key in keys if key in DECISIONS), None)
    if not row["runnable"] and row["compile_status"] == "pass":
        return "build-only-pass", "Only has to compile, and does."
    if decision is not None and decision.get("varies"):
        return decision["category"], decision["reason"]
    if row["run_status"] == "pass":
        if decision is not None and decision["category"] == "proves-nothing":
            return decision["category"], decision["reason"]
        if any(key in FIXED for key in keys):
            return "pass-after-fix", "Showed a defect that is now fixed."
        return "pass", ""
    if decision is not None:
        return decision["category"], decision["reason"]
    for name, rows in adapted.items():
        other = rows.get(row["id"])
        if (other is not None and other["run_status"] == "pass" and
                run_open_posix.concerned(
                    run_open_posix.load_suite(suite), row, name)):
            return "adapted-pass", ADAPTED[name]
    return "unclassified", "No decision has been recorded for this test."


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--suite", required=True, choices=tuple(SOURCES))
    parser.add_argument("--results", type=Path, required=True)
    parser.add_argument("--adapted", action="append", default=[],
                        metavar="NAME=RESULTS",
                        help="results of a run with --adapt NAME")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()

    rows = json.loads(args.results.read_text())
    adapted = {}
    for item in args.adapted:
        name, _, file = item.partition("=")
        adapted[name] = {row["id"]: row
                         for row in json.loads(Path(file).read_text())}
    classified, stale = [], []
    for row in rows:
        category, rationale = classify(args.suite, row, adapted)
        classified.append({**row, "category": category,
                           "rationale": rationale})
        for key in names(args.suite, row):
            if (key in DECISIONS and category in ("pass", "pass-after-fix",
                                                  "adapted-pass")):
                stale.append(key)
    counts = Counter(row["category"] for row in classified)
    args.output.mkdir(parents=True, exist_ok=True)
    (args.output / "classified-results.json").write_text(
        json.dumps(classified, indent=2) + "\n")
    summary = {
        "suite": args.suite,
        "revision": SOURCES[args.suite]["revision"],
        "tests": len(classified),
        "categories": dict(sorted(counts.items())),
        "unclassified": [row["id"] for row in classified
                         if row["category"] == "unclassified"],
        "decisions_that_no_longer_apply": stale,
    }
    (args.output / "classification-summary.json").write_text(
        json.dumps(summary, indent=2) + "\n")
    print(json.dumps(summary, indent=2))
    return 1 if summary["unclassified"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
