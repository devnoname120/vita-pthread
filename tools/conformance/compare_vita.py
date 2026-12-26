#!/usr/bin/env python3
"""Run the upstream tests on Vita builds of this library and of VitaSDK's.

    compare_vita.py build ours|sdk     in the VitaSDK image
    compare_vita.py run ours|sdk       on this machine, in vita_emulator.py
    compare_vita.py report             the table, and every difference

Each library is used with its own headers.  C tests link it as "-lpthread"
does.  libstdc++ only refers to pthread functions weakly, so C++ tests are
linked in three ways: "plain", as most homebrew does; "package", with the
-Wl,-u,pthread_cancel that this library's CMake package adds; and "whole", as
the compiler's -pthread option does.

Tests that upstream-suites.json skips are run as well, wherever they build: a
reason that holds for one library need not hold for the other.  The results
are the emulator's, not a console's.
"""
from __future__ import annotations

import argparse
import concurrent.futures
from collections import Counter, defaultdict
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
import run_open_posix
import upstream

ROOT = upstream.ROOT
OUTPUT = ROOT / "build/compare"
SDK = Path(os.environ.get("VITASDK", "/usr/local/vitasdk"))
ARCHIVES = {
    "ours": ROOT / "build/official-vitasdk/libpthread.a",
    "sdk": SDK / "arm-vita-eabi/lib/libpthread.a",
}
LIBRARIES = ["-lSceKernelThreadMgr_stub", "-lSceProcessmgr_stub",
             "-lSceDisplay_stub", "-lSceAppMgr_stub", "-lm"]
OPEN_POSIX = {0: "pass", 1: "fail", 2: "unresolved", 4: "unsupported",
              5: "untested"}
SEEDS = (1, 2)
LONG = 1_600_000_000            # instructions, for the second try
MARKER = "<!-- Written by compare_vita.py report -->"
LINKS = {
    "plain": lambda archive: [archive],
    "package": lambda archive: ["-Wl,-u,pthread_cancel", archive],
    "whole": lambda archive: ["-Wl,--whole-archive", archive,
                              "-Wl,--no-whole-archive"],
}


def open_posix_tests() -> list[dict]:
    tests = []
    for name in ("ltp-open-posix", "bytecode-open-posix"):
        suite = run_open_posix.load_suite(name)
        for row in run_open_posix.inventory(suite, {"pthread", "sem_",
                                                    "sched_"}):
            if not row["runnable"]:
                continue
            tests.append({
                "suite": name, "id": f"{name}:" + row["id"].removeprefix(
                    "conformance/interfaces/"),
                "source": suite["root"] / row["source"],
                "root": suite["root"], "ltp": suite["runner"] == "ltp"})
    return tests


def upstream_tests() -> list[dict]:
    tests = []
    for suite in upstream.CONFIG:
        chosen, skipped = upstream.select(suite)
        upstream.CHECK_SKIPS = not upstream.CONFIG[suite].get("gtest")
        if upstream.CHECK_SKIPS:
            chosen += [{**test, "skip": skipped[test["name"]]}
                       for test in upstream.select(suite)[0]]
        upstream.CHECK_SKIPS = False
        tests += chosen
    return tests


def merge(old: list[dict], new: list[dict]) -> list[dict]:
    rows = {(row["id"], row["link"]): row for row in old}
    rows.update({(row["id"], row["link"]): row for row in new})
    return list(rows.values())


def isolate(test: dict, folder: Path) -> Path:
    """A GoogleTest source with only one of its tests."""
    lines = test["source"].read_text().split("\n")
    index = 0
    while index < len(lines):
        match = upstream.TEST.match(lines[index])
        end = index
        if match is not None and not lines[index].rstrip().endswith("}"):
            while not lines[end].startswith("}"):
                end += 1
        if match is not None and f"{match[1]}.{match[2]}" != test["gtest"]:
            lines[index:end + 1] = [""] * (end + 1 - index)
        index = end + 1
    output = folder / f"{upstream.safe_name(test)}.cpp"
    output.write_text("\n".join(lines))
    return output


def is_cxx(test: dict) -> bool:
    return (test["suite"] in upstream.CONFIG and
            (upstream.CONFIG[test["suite"]].get("language") == "c++" or
             test["source"].suffix in (".cpp", ".cc")))


def compile_command(test: dict, library: str, folder: Path) -> list[str]:
    if "root" in test:
        defines = ["-D_GNU_SOURCE"]
        if test["ltp"]:
            defines.append("-Dtest_main=main")
        else:
            text = test["source"].read_text(errors="replace")
            defines = [f"-D{name}={match[1]}"
                       for name in ("_XOPEN_SOURCE", "_POSIX_C_SOURCE")
                       if (match := re.search(
                           rf"^\s*#\s*define\s+{name}\s+([^\s/]+)", text,
                           re.MULTILINE))]
        command = ["arm-vita-eabi-gcc", "-std=gnu11", "-O2", "-w",
                   "-Werror=implicit-function-declaration", *defines,
                   "-include", str(TOOLS / "shim/open_posix_vita.h"),
                   "-I", str(ROOT / "include"),
                   "-I", str(TOOLS / "shim/open_posix"),
                   "-I", str(test["root"] / "include"),
                   "-I", str(test["source"].parent), str(test["source"])]
    else:
        if "gtest" in test:
            test = {**test, "source": isolate(test, folder)}
        command = upstream.compile_command(test, vita=True)
    if library == "sdk":
        index = command.index(str(ROOT / "include"))
        del command[index - 1:index + 1]
        if is_cxx(test):
            command[1:1] = ["-include", str(TOOLS / "shim/sdk_missing.h")]
    return command


def build(library: str, jobs: int, only: str) -> int:
    archive = ARCHIVES[library]
    folder = OUTPUT / library
    for name in ("elf", "log", "isolated"):
        (folder / name).mkdir(parents=True, exist_ok=True)
    tests = [test for test in open_posix_tests() + upstream_tests()
             if re.search(only, test["id"])]

    def one(test: dict) -> list[dict]:
        name = upstream.safe_name(test)
        compiled = compile_command(test, library, folder / "isolated")
        rows = []
        for link in LINKS if is_cxx(test) else ("plain",):
            elf = folder / "elf" / f"{name}.{link}"
            log = folder / "log" / f"{name}.{link}.log"
            given = LINKS[link](str(archive))
            code = upstream.run_logged(
                [*compiled, *given, *LIBRARIES, "-Wl,-q", "-Wl,-S",
                 "-Wl,-z,nocopyreloc", "-o", str(elf)], log, 300)
            rows.append({"id": test["id"], "suite": test["suite"],
                         "link": link, "built": code == 0,
                         "skip": test.get("skip"),
                         "adapted": test.get("adapted"),
                         "elf": str(elf.relative_to(ROOT)),
                         "log": str(log.relative_to(ROOT))})
        return rows

    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        rows = [row for some in pool.map(one, tests) for row in some]
    print(library, len(rows), "programs,",
          sum(not row["built"] for row in rows), "do not build")
    store = folder / "build.json"
    if only and store.exists():
        rows = merge(json.loads(store.read_text())["tests"], rows)
    versions = SDK / "version_info.txt"
    record = {
        "library": library,
        "archive_sha256": hashlib.sha256(archive.read_bytes()).hexdigest(),
        "sdk": dict(line.split(None, 1) for line in
                    versions.read_text().splitlines()
                    if not line.startswith("Built")),
        "image": os.environ.get("PTE_VITASDK_IMAGE", re.search(
            r"vitasdk/vitasdk@sha256:\w+",
            (ROOT / "tools/vitasdk-run.sh").read_text())[0]),
        "tests": rows,
    }
    store.write_text(json.dumps(record, indent=1) + "\n")
    return 0


def outcome(suite: str, ending: str) -> str:
    if ending.startswith("exit "):
        code = int(ending[5:]) & 0xFF
        return (OPEN_POSIX.get(code, "fail") if suite.endswith("open-posix")
                else "pass" if code == 0 else "fail")
    if ending.startswith("abort"):
        return "fail"
    if ending.startswith("CRASH"):
        return "crash"
    # HANG means that every thread waits forever.  The other two may be a loop
    # without an end, or just a lot of work.
    if ending.startswith("HANG"):
        return "hang"
    if ending.startswith(("STILL RUNNING", "TIMEOUT")):
        return "too-long"
    return "not-emulated"


def emulate(row: dict, limit: int | None) -> dict:
    environment = dict(os.environ)
    if limit is not None:
        environment["PTE_EMULATOR_LIMIT"] = str(limit)
    result, detail = "", ""
    for seed in SEEDS:
        try:
            text = subprocess.run(
                [sys.executable, str(TOOLS / "vita_emulator.py"),
                 str(ROOT / row["elf"]), str(seed)], env=environment,
                capture_output=True, timeout=1200).stdout.decode(
                    errors="replace")
        except subprocess.TimeoutExpired:
            text = "\n== TIMEOUT of the emulator"
        written, _, ending = text.rpartition("\n== ")
        result = outcome(row["suite"], ending.strip())
        if result != "pass":
            last = written.strip().splitlines()[-1:] or [""]
            detail = f"{ending.strip()[:160]} | {last[0][:160]}"
            break
    return {"result": result, "detail": detail, "limit": limit}


def run(library: str, jobs: int, only: str) -> int:
    folder = OUTPUT / library
    record = json.loads((folder / "build.json").read_text())
    store = folder / "results.json"
    before = json.loads(store.read_text())["tests"] if store.exists() else []
    # The emulator is deterministic, so an unchanged program needs no new run.
    emulator = (TOOLS / "vita_emulator.py").read_bytes() + repr(SEEDS).encode()
    known = {row["key"]: {name: row.get(name)
                          for name in ("result", "detail", "limit")}
             for row in before if "key" in row}

    def one(row: dict) -> dict:
        if not row["built"]:
            log = (ROOT / row["log"]).read_text(errors="replace")
            lines = [line for line in log.splitlines()
                     if "error" in line or "undefined" in line]
            return {**row, "result": "does-not-build",
                    "detail": (lines or [log[-200:]])[0][-200:]}
        elf = (ROOT / row["elf"]).read_bytes()
        key = hashlib.sha256(emulator + elf).hexdigest()
        final = known.get(key) or emulate(row, None)
        # What takes too long gets more time, unless it is excluded anyway.
        if (final["result"] == "too-long" and final["limit"] != LONG and
                not row["skip"]):
            final = emulate(row, LONG)
        return {**row, **final, "key": key}

    chosen = [row for row in record["tests"] if re.search(only, row["id"])]
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        rows = list(pool.map(one, chosen))
    print(library, dict(Counter(row["result"] for row in rows)))
    if only:
        rows = merge(before, rows)
    store.write_text(json.dumps({**record, "tests": rows}, indent=1) + "\n")
    return 0


COLUMNS = {
    "Pass": ("pass",), "Fail": ("fail",), "Crash": ("crash",),
    "Hang": ("hang",), "Too long": ("too-long",),
    "Cannot tell": ("unresolved", "unsupported", "untested", "not-emulated"),
    "Does not build": ("does-not-build",),
}
NAMES = {"ours": "vita-pthread", "sdk": "VitaSDK"}
ENDINGS = {"does-not-build": "do not build", "too-long": "take too long",
           "unresolved": "cannot tell"}
# Every test that passes with VitaSDK's library only needs a reason here.
ONLY_SDK = {
    "pthread_attr_setdetachstate/2-1": "Joins a detached thread that has "
    "already ended. That is `ESRCH` here; the test wants the `EINVAL` of a "
    "detached thread that still runs, and does not make sure that it does.",
    "pthread_join/speculative/6-1": "The same.",
    "pthread_attr_setschedpolicy/speculative/5-1": "Wants `ENOTSUP` for the "
    "policy -1. Here that is `EINVAL`, for a value that is not a policy at "
    "all. POSIX has both errors.",
    "pthread_spinlock/spinlock-static-race.c": "Compares copies of a lock that "
    "two threads took in turn. Here the value of a lock names its holder.",
}


def report(output: Path | None) -> int:
    records = {library: json.loads(
        (OUTPUT / library / "results.json").read_text())
        for library in ARCHIVES}
    tables = {library: {(row["id"], row["link"]): row
                        for row in record["tests"]}
              for library, record in records.items()}
    if tables["ours"].keys() != tables["sdk"].keys():
        raise SystemExit("the two libraries were not given the same tests")
    counts = defaultdict(Counter)
    for library, rows in tables.items():
        for (_, link), row in rows.items():
            counts[row["suite"], link, library][row["result"]] += 1
    skipped = {suite: len(upstream.select(suite)[1])
               for suite in upstream.CONFIG
               if upstream.CONFIG[suite].get("gtest")}
    lines = ["| Suite | Library | " + " | ".join(COLUMNS) + " | Not run |",
             "|---|---|" + "---:|" * (len(COLUMNS) + 1)]
    order = {"ours": 0, "sdk": 1}
    links = list(LINKS)
    for suite, link, library in sorted(counts, key=lambda key: (
            key[0], links.index(key[1]), order[key[2]])):
        found = counts[suite, link, library]
        label = suite if (suite, "whole", library) not in counts or (
            suite == "zephyr") else f"{suite}, {link}"
        if suite == "zephyr" and link != "plain":
            label = f"zephyr C++, {link}"
        lines.append(f"| {label} | {NAMES[library]} | " + " | ".join(
            str(sum(found[name] for name in names))
            for names in COLUMNS.values()) + f" | {skipped.get(suite, 0)} |")

    # The differences are between the best way to link each library.
    only_ours, only_sdk, both = defaultdict(list), [], []
    passes = Counter()
    pairs = {name: (row, tables["sdk"][name, "plain"])
             for (name, link), row in tables["ours"].items()
             if link == "plain"}
    for library in tables:
        passes[library, "plain"] = sum(
            tables[library][name, "plain"]["result"] == "pass"
            for name in pairs)
    pairs.update({name: (row, tables["sdk"][name, "whole"])
                  for (name, link), row in tables["ours"].items()
                  if link == "package"})
    for name, (ours, sdk) in sorted(pairs.items()):
        passes["ours", "best"] += ours["result"] == "pass"
        passes["sdk", "best"] += sdk["result"] == "pass"
        if ours["result"] == sdk["result"]:
            continue
        test = name.split(":", 1)[1]
        if ours["result"] == "pass":
            only_ours[ours["suite"], sdk["result"]].append(test)
        elif sdk["result"] == "pass":
            only_sdk.append((ours, test))
        else:
            both.append((ours, sdk, test))
    lines[:0] = [
        f"| Of {len(pairs):,} tests | vita-pthread | VitaSDK |",
        "|---|---:|---:|",
        "| Pass, linked as each library recommends | "
        f"{passes['ours', 'best']:,} | {passes['sdk', 'best']:,} |",
        "| Pass, with a plain `-lpthread` | "
        f"{passes['ours', 'plain']:,} | {passes['sdk', 'plain']:,} |",
        "", "## By suite", ""]
    lines += ["", f"## Passes with VitaSDK's library only ({len(only_sdk)})",
              "", "| Test | Here | Why |", "|---|---|---|"]
    lines += [f"| {ours['suite']}: {test} | {ours['result']} | "
              f"{ONLY_SDK.get(test, '**No reason recorded**')} |"
              for ours, test in only_sdk]
    total = sum(map(len, only_ours.values()))
    lines += ["", f"## Passes with this library only ({total})", "",
              "| Suite | With VitaSDK's library | Tests |", "|---|---|---|"]
    lines += [f"| {suite} | {len(names)} "
              f"{ENDINGS.get(result, result.replace('-', ' '))} | "
              f"{', '.join(names)} |"
              for (suite, result), names in sorted(only_ours.items())]
    lines += ["", "## Passes with neither, for different reasons "
              f"({len(both)})", "", "| Test | Here | VitaSDK |",
              "|---|---|---|"]
    lines += [f"| {ours['suite']}: {test} | {ours['result']} | "
              f"{sdk['result']} |" for ours, sdk, test in both]
    lines += ["", "## Versions", "", "| | |", "|---|---|",
              f"| Image | `{records['ours']['image']}` |"]
    lines += [f"| {name} | `{revision}` |"
              for name, revision in records["sdk"]["sdk"].items()]
    lines += [f"| {NAMES[library]} `libpthread.a`, SHA-256 | "
              f"`{record['archive_sha256']}` |"
              for library, record in records.items()]
    lines += [f"| {repository.rstrip('/')} | `{revision}` |"
              for repository, revision in re.findall(
                  r"^fetch_checkout \\\n\s*(\S+) \\\n\s*(\w+)",
                  (TOOLS / "fetch-sources.sh").read_text(), re.MULTILINE)]
    text = "\n".join(lines) + "\n"
    if output is None:
        print(text)
        return 0
    # Everything above the marker is written by hand.
    before = output.read_text() if output.exists() else ""
    head = before.split(MARKER)[0] if MARKER in before else before
    output.write_text(head + MARKER + "\n\n" + text)
    print(f"wrote {output}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("build", "run", "report"))
    parser.add_argument("library", nargs="?", choices=tuple(ARCHIVES))
    parser.add_argument("--only", default="", help="regular expression")
    parser.add_argument("--jobs", type=int,
                        default=max(1, (os.cpu_count() or 2) - 2))
    parser.add_argument("--archive", type=Path,
                        help="another build of the library")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.action == "report":
        return report(args.output)
    if args.library is None:
        parser.error("name a library")
    if args.archive is not None:
        ARCHIVES[args.library] = args.archive.resolve()
    return (build if args.action == "build" else run)(
        args.library, args.jobs, args.only)


if __name__ == "__main__":
    sys.exit(main())
