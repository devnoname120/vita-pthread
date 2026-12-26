#!/usr/bin/env python3
from __future__ import annotations

import argparse
import concurrent.futures
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import time


ROOT = Path(__file__).resolve().parents[2]
SOURCES_FILE = ROOT / "tools/conformance/sources.json"
REDIRECT = ROOT / "tools/conformance/redirect.h"
TEST_NAME = re.compile(r"^[0-9]+(?:-[0-9]+)*(?:-buildonly)?\.c$")


# Ways to run a test whose first step the library refuses, so that the rest of
# it still gets tested.  They change that step, never an assertion.
ADAPTATIONS = {
    "": [],
    # SCHED_OTHER stands in for SCHED_FIFO and SCHED_RR.
    "policy": ["-DPTE_CONFORMANCE_ANY_POLICY=1"],
    # Threads that ask for asynchronous cancellation are canceled at the next
    # cancellation point.
    "deferred": ["-DPTE_CONFORMANCE_DEFERRED=1"],
}


CONCERNS = {
    "policy": re.compile("SCHED_(FIFO|RR)"),
    "deferred": re.compile("PTHREAD_CANCEL_ASYNCHRONOUS"),
}


def concerned(suite: dict, row: dict, adaptation: str) -> bool:
    """Whether a test uses what an adaptation replaces."""
    source = suite["root"] / row["source"]
    text = source.read_text(errors="replace")
    for name in re.findall(r'#\s*include\s+"([^"]+\.c)"', text):
        if (source.parent / name).is_file():
            text += (source.parent / name).read_text(errors="replace")
    return CONCERNS[adaptation].search(text) is not None


def run_checked(command: list[str]) -> None:
    subprocess.run(command, cwd=ROOT, check=True)


def build_library(output: Path) -> Path:
    build = output / "host-library"
    run_checked([
        "cmake", "-S", str(ROOT), "-B", str(build), "-G", "Ninja",
        "-DPTE_BUILD_TESTS=OFF", "-DPTE_BUILD_CONFORMANCE_HOST=ON",
        "-DCMAKE_BUILD_TYPE=Debug",
    ])
    run_checked([
        "cmake", "--build", str(build),
        "--target", "vita-pthread-conformance-host", "--parallel",
    ])
    return build / "libvita-pthread-conformance-host.a"


def load_suite(name: str) -> dict:
    sources = json.loads(SOURCES_FILE.read_text())
    metadata = sources[name]
    checkout = ROOT / metadata["checkout"]
    revision = subprocess.check_output(
        ["git", "-C", str(checkout), "rev-parse", "HEAD"], text=True
    ).strip()
    if revision != metadata["revision"]:
        raise SystemExit(
            f"{checkout} is at {revision}, expected {metadata['revision']}"
        )
    suite_root = (checkout / metadata["suite_root"]).resolve()
    return {**metadata, "name": name, "root": suite_root}


def inventory(suite: dict, families: set[str]) -> list[dict]:
    interfaces_root = suite["root"] / "conformance/interfaces"
    interface_names = {
        path.name
        for path in interfaces_root.iterdir()
        if path.is_dir()
        and any(path.name.startswith(prefix) for prefix in families)
    }
    rows: list[dict] = []
    for interface in sorted(interface_names):
        directory = interfaces_root / interface
        for source in sorted(directory.rglob("*.c")):
            if not TEST_NAME.match(source.name):
                continue
            relative = source.relative_to(suite["root"])
            text = source.read_text(errors="replace")
            runnable = (
                "buildonly" not in source.name
                and re.search(r"\b(?:test_main|main)\s*\(", text) is not None
            )
            rows.append({
                "suite": suite["name"],
                "revision": suite["revision"],
                "id": relative.with_suffix("").as_posix(),
                "source": relative.as_posix(),
                "interface": interface,
                "runnable": runnable,
                "sha256": hashlib.sha256(source.read_bytes()).hexdigest(),
            })
    return rows


def compile_test(
    row: dict, suite: dict, archive: Path, output: Path, adapt: str = ""
) -> dict:
    source = suite["root"] / row["source"]
    safe = row["id"].replace("/", "__")
    binary = output / "bin" / safe
    compile_log = output / "logs" / f"{safe}.compile.log"
    source_text = source.read_text(errors="replace")
    feature_defines: list[str] = []
    if suite["runner"] == "ltp":
        feature_defines.append("-D_GNU_SOURCE")
    else:
        for name in ("_XOPEN_SOURCE", "_POSIX_C_SOURCE"):
            match = re.search(
                rf"^\s*#\s*define\s+{name}\s+([^\s/]+)",
                source_text, re.MULTILINE,
            )
            if match is not None:
                feature_defines.append(f"-D{name}={match.group(1)}")
    command = [
        "cc", "-std=gnu11", *feature_defines, "-DPTE_HOST_TEST=1",
        "-Wall", "-Wextra", "-Werror=implicit-function-declaration",
        "-I", str(ROOT / "src"),
        "-I", str(suite["root"] / "include"),
        "-I", str(source.parent),
        "-include", str(REDIRECT),
        *ADAPTATIONS[adapt],
        str(source),
    ]
    if row["runnable"]:
        command.append(str(ROOT / "tools/conformance/compat.c"))
        if suite["runner"] == "ltp":
            command.append(str(suite["root"] / "lib/common.c"))
        command.extend([str(archive), "-pthread", "-lrt", "-lm",
                        "-o", str(binary)])
    else:
        command.extend(["-c", "-o", f"{binary}.o"])
    started = time.monotonic()
    completed = subprocess.run(
        command, cwd=ROOT, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True
    )
    compile_log.write_text(completed.stdout)
    return {
        **row,
        "compile_status": "pass" if completed.returncode == 0 else "fail",
        "compile_exit_code": completed.returncode,
        "compile_seconds": round(time.monotonic() - started, 4),
        "compile_log": compile_log.relative_to(ROOT).as_posix(),
        "binary": binary.as_posix(),
    }


def run_test(row: dict, output: Path, timeout: int) -> dict:
    if row["compile_status"] != "pass" or not row["runnable"]:
        return {
            **row, "run_status": "not-run", "run_exit_code": None,
            "run_seconds": 0, "run_log": "",
        }
    safe = row["id"].replace("/", "__")
    run_log = output / "logs" / f"{safe}.run.log"
    started = time.monotonic()
    process = subprocess.Popen(
        [row["binary"]], cwd=ROOT, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, start_new_session=True
    )
    try:
        stdout, _ = process.communicate(timeout=timeout)
        exit_code = process.returncode
        status = {
            0: "pass", 1: "fail", 2: "unresolved",
            4: "unsupported", 5: "untested",
        }.get(exit_code, "crash")
    except subprocess.TimeoutExpired:
        os.killpg(process.pid, signal.SIGKILL)
        stdout, _ = process.communicate()
        exit_code = None
        status = "timeout"
    run_log.write_text(stdout)
    return {
        **row,
        "run_status": status,
        "run_exit_code": exit_code,
        "run_seconds": round(time.monotonic() - started, 4),
        "run_log": run_log.relative_to(ROOT).as_posix(),
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--suite", choices=("ltp-open-posix", "bytecode-open-posix"),
        default="ltp-open-posix",
    )
    parser.add_argument(
        "--families", default="pthread,sem_,sched_",
        help="comma-separated interface prefixes",
    )
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--timeout", type=int, default=20)
    parser.add_argument("--only", default="")
    parser.add_argument("--adapt", choices=tuple(ADAPTATIONS), default="")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()

    suite = load_suite(args.suite)
    output = args.output or (
        ROOT / "build/conformance" / args.suite
    )
    output = output.resolve()
    (output / "bin").mkdir(parents=True, exist_ok=True)
    (output / "logs").mkdir(parents=True, exist_ok=True)
    archive = build_library(output)
    rows = inventory(suite, set(args.families.split(",")))
    if args.adapt:
        rows = [row for row in rows if concerned(suite, row, args.adapt)]
    if args.only:
        matcher = re.compile(args.only)
        rows = [row for row in rows if matcher.search(row["id"])]

    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        compiled = list(pool.map(
            lambda row: compile_test(row, suite, archive, output,
                                     args.adapt), rows
        ))
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        results = list(pool.map(
            lambda row: run_test(row, output, args.timeout), compiled
        ))
    results.sort(key=lambda row: row["id"])
    (output / "results.json").write_text(
        json.dumps(results, indent=2) + "\n"
    )
    summary = {
        "suite": suite["name"],
        "revision": suite["revision"],
        "tests": len(results),
        "compile": dict(Counter(row["compile_status"] for row in results)),
        "run": dict(Counter(row["run_status"] for row in results)),
    }
    (output / "summary.json").write_text(
        json.dumps(summary, indent=2) + "\n"
    )
    print(json.dumps(summary, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
