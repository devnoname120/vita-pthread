#!/usr/bin/env python3
"""Build and run the pinned upstream pthread suites.

    upstream.py host            run on this machine against the host backend
    upstream.py vita            cross-build a self-chaining title (VitaSDK image)

Test sources are used unmodified.  upstream-suites.json selects them and gives
the reason for everything it leaves out.
"""
from __future__ import annotations

import argparse
import concurrent.futures
from collections import Counter
import fnmatch
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]
TOOLS = ROOT / "tools/conformance"
CONFIG = json.loads((TOOLS / "upstream-suites.json").read_text())
OUTPUT = ROOT / "build/conformance/upstream"
TITLE_ID = "VPTST0003"
# With --skipped, run what is normally left out, to see whether the reasons
# still hold.  Does not cover GoogleTest sources, which are cut to size.
CHECK_SKIPS = False


def select(suite_name: str,
           target: str = "vita") -> tuple[list[dict], dict[str, str]]:
    """The tests of a suite, and the skipped ones with their reasons."""
    suite = CONFIG[suite_name]
    skip = {**suite["skip"], **suite.get(f"{target}_skip", {})}
    root = ROOT / suite["checkout"]
    tests, skipped = [], {}
    for pattern in suite["tests"]:
        for source in sorted(root.glob(pattern)):
            name = source.relative_to(root / suite["base"]).as_posix()
            if suite.get("gtest"):
                more, others = slice_gtest(suite_name, source, name, target,
                                           skip)
                tests += more
                skipped.update(others)
                continue
            reason = next((text for glob, text in skip.items()
                           if fnmatch.fnmatch(name, glob)), None)
            if reason is None and suite.get("dejagnu"):
                text = source.read_text(errors="replace")
                if re.search(r"dg-do run", text) is None:
                    continue  # compile-time checks do not involve the library
            if reason is not None:
                skipped[name] = reason
                if not CHECK_SKIPS:
                    continue
            elif CHECK_SKIPS:
                continue
            test = {"suite": suite_name, "name": name, "source": source,
                    "id": f"{suite_name}:{name}"}
            adapt(test, target)
            tests.append(test)
    return tests, skipped


TEST = re.compile(r"^TEST(?:_F)?\((\w+), (\w+)\)")


def slice_gtest(suite_name: str, source: Path, relative: str, target: str,
                skip: dict[str, str]) -> tuple[list[dict], dict[str, str]]:
    """Cut the tests that cannot apply out of a GoogleTest source.

    Everything that stays is the upstream text, on its original lines.  Each
    remaining test becomes a program of its own, so that a crash or a hang
    affects nothing else.
    """
    suite = CONFIG[suite_name]
    lines = source.read_text().splitlines()
    dropped = [name for key in ("drop_blocks", f"{target}_drop_blocks")
               for name in suite.get(key, {}).get(relative, [])]
    block = re.compile(r"^[A-Za-z].*\b(?:" + "|".join(dropped or ["(?!)"]) +
                       r")\b")
    include = re.compile(suite["drop_includes"])
    tests, skipped = [], {}
    output = OUTPUT / "sliced" / f"{target}-{source.stem}.cpp"
    index = 0
    while index < len(lines):
        line = lines[index]
        end = index
        remove = include.match(line) is not None
        match = TEST.match(line)
        if match is not None or block.match(line):
            if not line.rstrip().endswith((";", "}")):
                while not lines[end].startswith("}"):
                    end += 1
        if match is not None:
            name = f"{relative}:{match[1]}.{match[2]}"
            body = "\n".join(lines[index:end + 1])
            reason = next((text for glob, text in skip.items()
                           if fnmatch.fnmatch(name, glob)), None)
            if reason is None and "__BIONIC__" in body and \
                    "GTEST_SKIP" in body:
                reason = "skips itself outside Android"
            if reason is None:
                test = {"suite": suite_name, "name": name,
                        "source": output, "id": f"{suite_name}:{name}",
                        "gtest": f"{match[1]}.{match[2]}"}
                adapted, reasons = apply_rules(suite, name, body)
                if reasons:
                    test["adapted"] = reasons
                    lines[index:end + 1] = adapted.split("\n")
                tests.append(test)
            else:
                skipped[name] = reason
                remove = True
        elif block.match(line):
            remove = True
        if remove:
            lines[index:end + 1] = [""] * (end + 1 - index)
        index = end + 1
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(f'#line 1 "{relative}"\n' + "\n".join(lines) + "\n")
    return tests, skipped


def apply_rules(suite: dict, name: str, text: str) -> tuple[str, str]:
    """The text after a suite's substitutions, and why they are needed."""
    reasons = []
    for rule in suite.get("adapt", []):
        if not fnmatch.fnmatch(name, rule["tests"]):
            continue
        before = text
        for pattern, replacement in rule["replace"]:
            text = re.sub(pattern, replacement, text)
        if text != before:
            reasons.append(rule["reason"])
    return text, "; ".join(reasons)


def adapt(test: dict, target: str) -> None:
    """Point a test at a copy with the substitutions that its suite lists.

    Each of them replaces something that the test takes from another library's
    internals, never an assertion about POSIX behavior.
    """
    text, reasons = apply_rules(CONFIG[test["suite"]], test["name"],
                                test["source"].read_text(errors="replace"))
    if not reasons:
        return
    copy = OUTPUT / "adapted" / target / test["suite"] / test["name"]
    copy.parent.mkdir(parents=True, exist_ok=True)
    copy.write_text(f'#line 1 "{test["source"]}"\n{text}')
    test.update(directory=test["source"].parent, source=copy,
                adapted=reasons)


def standard(source: Path) -> str:
    text = source.read_text(errors="replace")
    if "c++20" in text:
        return "-std=gnu++20"
    if "c++14_only" in text:
        return "-std=gnu++14"
    if "c++98_only" in text or "-std=gnu++98" in text:
        return "-std=gnu++98"
    return "-std=gnu++17"


def compile_command(test: dict, vita: bool) -> list[str]:
    suite = CONFIG[test["suite"]]
    root = ROOT / suite["checkout"]
    cxx = (suite.get("language") == "c++" or
           test["source"].suffix in (".cpp", ".cc"))
    if vita:
        command = ["arm-vita-eabi-g++" if cxx else "arm-vita-eabi-gcc"]
    else:
        command = ["c++" if cxx else "cc", "-DPTE_HOST_TEST=1",
                   "-D_DARWIN_C_SOURCE",
                   "-I", str(ROOT / "src")]
    command += [standard(test["source"]) if cxx else "-std=gnu11",
                "-O2", "-w", "-Werror=implicit-function-declaration"
                if not cxx else "-O2", "-D_GNU_SOURCE"]
    if vita:
        command += ["-I", str(ROOT / "include")]
    for directory in suite.get("include", []):
        command += ["-I", str(root / directory)]
    for directory in suite.get("shim_include", []):
        command += ["-I", str(TOOLS / directory)]
    if not vita and suite.get("language") != "c++":
        command += ["-include", str(TOOLS / "redirect.h")]
    if "gtest" in test:
        command += ["-I", str(TOOLS),
                    f'-DPTE_GTEST_ONLY="{test["gtest"]}"']
    for header in suite.get("force_include", []):
        command += ["-include", str(TOOLS / header)]
    command += suite.get("defines", [])
    if skipped := suite.get("skip_cases", {}).get(test["name"]):
        command.append('-DPTE_ZTEST_SKIP="' + " ".join(skipped) + '"')
    if "directory" in test:
        command += ["-I", str(test["directory"])]
    command.append(str(test["source"]))
    command += [str(root / extra) for extra in suite.get("sources", [])]
    command += [str(root / extra) for glob, more in
                suite.get("extra_sources", {}).items()
                if fnmatch.fnmatch(test["name"], glob) for extra in more]
    command += [str(TOOLS / extra) for extra in suite.get("shim_sources", [])]
    return command


def run_logged(command: list[str], log: Path, timeout: int) -> int | None:
    """Exit code, or None after a timeout."""
    with log.open("w") as stream:
        process = subprocess.Popen(command, cwd=ROOT, stdout=stream,
                                   stderr=subprocess.STDOUT,
                                   start_new_session=True)
        try:
            return process.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            process.wait()
            return None


def safe_name(test: dict) -> str:
    return re.sub(r"[^A-Za-z0-9]+", "_", test["id"])


def host(suites: list[str], jobs: int, only: str) -> int:
    build = OUTPUT / "host-library"
    for command in (
            ["cmake", "-S", str(ROOT), "-B", str(build),
             "-DPTE_BUILD_TESTS=OFF", "-DPTE_BUILD_CONFORMANCE_HOST=ON",
             "-DCMAKE_BUILD_TYPE=Debug"],
            ["cmake", "--build", str(build), "--parallel", str(jobs),
             "--target", "vita-pthread-conformance-host"]):
        subprocess.run(command, check=True, stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL)
    archive = build / "libvita-pthread-conformance-host.a"
    work = OUTPUT / "host"
    work.mkdir(parents=True, exist_ok=True)

    def one(test: dict) -> dict:
        name = safe_name(test)
        log = work / f"{name}.log"
        binary = work / name
        command = compile_command(test, vita=False)
        code = run_logged([*command, str(archive), "-lpthread", "-lm",
                           "-o", str(binary)], log, 120)
        if code != 0:
            return {"id": test["id"], "result": "does-not-build", "log": log}
        code = run_logged([str(binary)], log, 15 if CHECK_SKIPS else 60)
        result = {0: "pass", None: "timeout"}.get(code, "fail")
        return {"id": test["id"], "result": result, "code": code, "log": log}

    tests = [test for suite in suites
             if not CONFIG[suite].get("vita_only")
             for test in select(suite, "host")[0]
             if re.search(only, test["id"])]
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        results = list(pool.map(one, tests))
    record = "host-skipped-results" if CHECK_SKIPS else "host-results"
    (OUTPUT / f"{record}.json").write_text(json.dumps(
        [{**row, "log": str(row["log"].relative_to(ROOT))}
         for row in results], indent=2) + "\n")
    for row in results:
        if row["result"] != "pass":
            tail = row["log"].read_text(errors="replace").strip()
            interesting = [line for line in tail.splitlines()
                           if "error" in line or "ssert" in line
                           or "expected" in line] or tail.splitlines()[-1:]
            print(f"{row['result']:15s} {row['id']}")
            if interesting:
                print(f"    {interesting[0][:200]}")
    print(dict(Counter(row["result"] for row in results)))
    return 0 if all(row["result"] == "pass" for row in results) else 1


def vita(suites: list[str], jobs: int, only: str) -> int:
    archive = ROOT / "build/official-vitasdk/libpthread.a"
    if not archive.exists():
        raise SystemExit("run tools/verify-official-vitasdk.sh first")
    work = OUTPUT / "vita"
    work.mkdir(parents=True, exist_ok=True)
    tests = [test for suite in suites for test in select(suite)[0]
             if re.search(only, test["id"])]
    wraps = [f"-Wl,--wrap={name}" for name in ("main", "_exit", "abort")]
    libraries = ["-lSceAppMgr_stub", "-lSceKernelThreadMgr_stub",
                 "-lSceProcessmgr_stub", "-lSceDisplay_stub"]
    def one(item: tuple[int, dict]) -> str | None:
        index, test = item
        name = f"t{index:03d}"
        log = work / f"{name}.log"
        elf = work / name
        wrapper = work / f"{name}-chain.o"
        steps = [
            ["arm-vita-eabi-gcc", "-std=gnu11", "-O2", "-Wall", "-c",
             f"-DPTE_CHAIN_INDEX={index}", f'-DPTE_CHAIN_ID="{test["id"]}"',
             str(TOOLS / "vita_chain.c"), "-o", str(wrapper)],
            [*compile_command(test, vita=True), str(wrapper),
             # libstdc++ only refers to the library weakly.  This is how its
             # CMake package makes sure that a C++ program gets threads.
             "-Wl,-u,pthread_cancel", str(archive), *libraries,
             "-Wl,-q", "-Wl,-z,nocopyreloc",
             "-Wl,--section-start=.init_array=0x81400000", *wraps,
             "-lm", "-o", str(elf)],
            ["vita-elf-create", str(elf), f"{elf}.velf"],
            ["vita-make-fself", "-c", f"{elf}.velf", f"{elf}.self"],
        ]
        for step in steps:
            if run_logged(step, log, 300) != 0:
                return log.read_text(errors="replace")
        return None

    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        errors = list(pool.map(one, enumerate(tests)))
    broken = [(test["id"], text) for test, text in zip(tests, errors) if text]
    for identifier, text in broken:
        first = next((line for line in text.splitlines() if "error" in line
                      or "undefined" in line), text.strip()[-200:])
        print(f"does-not-build {identifier}\n    {first[:220]}")
    if broken:
        print(f"{len(broken)} of {len(tests)} tests do not build")
        return 1
    launcher = work / "launcher"
    for step in (
            ["arm-vita-eabi-gcc", "-std=gnu11", "-O2", "-Wall",
             "-DPTE_CHAIN_LAUNCHER=1", str(TOOLS / "vita_chain.c"),
             "-lSceAppMgr_stub", "-lSceDisplay_stub", "-Wl,-q", "-o",
             str(launcher)],
            ["vita-elf-create", str(launcher), f"{launcher}.velf"],
            ["vita-make-fself", "-c", f"{launcher}.velf", f"{launcher}.self"],
            ["vita-mksfoex", "-s", f"TITLE_ID={TITLE_ID}",
             "Vita pthread upstream tests", str(work / "param.sfo")]):
        subprocess.run(step, check=True)
    pack = ["vita-pack-vpk", "-s", str(work / "param.sfo"), "-b",
            f"{launcher}.self"]
    for index in range(len(tests)):
        pack += ["-a", f"{work}/t{index:03d}.self=t{index:03d}.self"]
    vpk = OUTPUT / "vita-pthread-upstream.vpk"
    subprocess.run([*pack, str(vpk)], check=True, stdout=subprocess.DEVNULL)
    (OUTPUT / "vita-tests.json").write_text(
        json.dumps([test["id"] for test in tests], indent=2) + "\n")
    print(f"{len(tests)} tests in {vpk.relative_to(ROOT)}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", choices=("host", "vita", "list"))
    parser.add_argument("--suite", action="append", choices=list(CONFIG))
    parser.add_argument("--only", default="", help="regular expression")
    parser.add_argument("--skipped", action="store_true",
                        help="run only the tests that are normally skipped")
    parser.add_argument("--jobs", type=int,
                        default=max(1, (os.cpu_count() or 2) - 2))
    args = parser.parse_args()
    global CHECK_SKIPS
    CHECK_SKIPS = args.skipped
    suites = args.suite or [name for name in CONFIG if not (
        args.skipped and CONFIG[name].get("gtest"))]
    if args.target == "list":
        for suite in suites:
            tests, skipped = select(suite)
            print(f"{suite}: {len(tests)} selected, {len(skipped)} skipped")
            for name, reason in skipped.items():
                print(f"  - {name}: {reason}")
        return 0
    return (host if args.target == "host" else vita)(
        suites, args.jobs, args.only)


if __name__ == "__main__":
    sys.exit(main())
