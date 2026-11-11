#!/usr/bin/env python3
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess


ROOT = Path(__file__).resolve().parents[2]
SOURCES = json.loads((ROOT / "tools/conformance/sources.json").read_text())
SUBSET = json.loads((ROOT / "tools/conformance/vita-subset.json").read_text())
OUTPUT = ROOT / "build/conformance/vita-subset"
ARCHIVE = ROOT / "build/official-vitasdk/libpthread.a"


def run(command: list[str], log: Path | None = None) -> None:
    completed = subprocess.run(
        command, cwd=ROOT, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True
    )
    if log is not None:
        log.write_text(completed.stdout)
    if completed.returncode != 0:
        print(completed.stdout, end="")
        raise SystemExit(completed.returncode)


def source_path(test: dict) -> tuple[Path, dict]:
    metadata = SOURCES[test["suite"]]
    checkout = ROOT / metadata["checkout"]
    actual = subprocess.check_output(
        ["git", "-C", str(checkout), "rev-parse", "HEAD"], text=True
    ).strip()
    if actual != metadata["revision"]:
        raise SystemExit(f"{checkout} is at {actual}, expected {metadata['revision']}")
    return checkout / metadata["suite_root"] / test["source"], metadata


def feature_defines(source: Path, metadata: dict) -> list[str]:
    text = source.read_text(errors="replace")
    result = []
    if metadata["runner"] == "ltp":
        result.append("-D_GNU_SOURCE")
    else:
        for name in ("_XOPEN_SOURCE", "_POSIX_C_SOURCE"):
            match = re.search(
                rf"^\s*#\s*define\s+{name}\s+([^\s/]+)",
                text, re.MULTILINE,
            )
            if match is not None:
                result.append(f"-D{name}={match.group(1)}")
    return result


def main() -> int:
    if not ARCHIVE.exists():
        raise SystemExit("run tools/verify-official-vitasdk.sh first")
    if OUTPUT.exists():
        shutil.rmtree(OUTPUT)
    for directory in ("obj", "elf", "velf", "self", "logs", "stage/tests"):
        (OUTPUT / directory).mkdir(parents=True, exist_ok=True)

    output_object = OUTPUT / "obj/vita_output.o"
    run([
        "arm-vita-eabi-gcc", "-std=gnu11", "-O2", "-Wall", "-Wextra",
        "-Werror", "-I", str(ROOT / "include"),
        "-c", str(ROOT / "tools/conformance/vita_output.c"),
        "-o", str(output_object),
    ], OUTPUT / "logs/vita_output.compile.log")

    manifest = {
        "title_id": SUBSET["title_id"],
        "title": SUBSET["title"],
        "watchdog_seconds": SUBSET["watchdog_seconds"],
        "tests": [],
    }
    watchdog_steps = int(SUBSET["watchdog_seconds"]) * 10
    for index, test in enumerate(SUBSET["tests"]):
        source, metadata = source_path(test)
        identifier = f"{test['suite']}:{test['source'][:-2]}"
        short_name = f"t{index:02d}"
        source_object = OUTPUT / f"obj/{short_name}-source.o"
        wrapper_object = OUTPUT / f"obj/{short_name}-wrapper.o"
        elf = OUTPUT / f"elf/{short_name}"
        velf = OUTPUT / f"velf/{short_name}.velf"
        self_file = OUTPUT / f"self/{short_name}.self"
        compile_flags = [
            "arm-vita-eabi-gcc", "-std=gnu11", "-O2", "-Wall", "-Wextra",
            *feature_defines(source, metadata),
            *[f"-D{value}" for value in test.get("defines", [])],
            "-I", str(ROOT / "include"),
            "-I", str(source.parent),
            "-I", str(ROOT / metadata["checkout"] / metadata["suite_root"] / "include"),
            "-include", str(ROOT / "tools/conformance/vita_output.h"),
        ]
        if test["entry"] == "main":
            compile_flags.append("-Dmain=pte_conformance_external_main")
        run([
            *compile_flags, "-c", str(source), "-o", str(source_object),
        ], OUTPUT / f"logs/{short_name}.source.compile.log")
        wrapper_defines = [
            f'-DPTE_CONFORMANCE_TEST_ID="{identifier}"',
            f"-DPTE_CONFORMANCE_WATCHDOG_STEPS={watchdog_steps}",
            "-DPTE_CONFORMANCE_ENTRY_TEST_MAIN=1"
            if test["entry"] == "test_main"
            else "-DPTE_CONFORMANCE_ENTRY_MAIN=1",
        ]
        run([
            "arm-vita-eabi-gcc", "-std=gnu11", "-O2", "-Wall", "-Wextra",
            "-Werror", *wrapper_defines,
            "-c", str(ROOT / "tools/conformance/vita_wrapper.c"),
            "-o", str(wrapper_object),
        ], OUTPUT / f"logs/{short_name}.wrapper.compile.log")
        run([
            "arm-vita-eabi-gcc", "-Wl,-q", "-Wl,-z,nocopyreloc",
            str(source_object), str(wrapper_object), str(output_object),
            str(ARCHIVE), "-lSceKernelThreadMgr_stub",
            "-lSceProcessmgr_stub",
            "-o", str(elf),
        ], OUTPUT / f"logs/{short_name}.link.log")
        run(["vita-elf-create", str(elf), str(velf)])
        run(["vita-make-fself", "-c", "-s", str(velf), str(self_file)])
        digest = hashlib.sha256(self_file.read_bytes()).hexdigest()
        manifest["tests"].append({
            "index": index,
            "file": f"tests/{short_name}.self",
            "suite": test["suite"],
            "revision": metadata["revision"],
            "source": test["source"],
            "source_sha256": hashlib.sha256(source.read_bytes()).hexdigest(),
            "self_sha256": digest,
            "entry": test["entry"],
            "defines": test.get("defines", []),
        })
        shutil.copy2(self_file, OUTPUT / f"stage/tests/{short_name}.self")

    manifest_path = OUTPUT / "manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")
    shutil.copy2(manifest_path, OUTPUT / "stage/manifest.json")
    first = OUTPUT / "self/t00.self"
    shutil.copy2(first, OUTPUT / "stage/eboot.bin")
    sfo = OUTPUT / "stage/param.sfo"
    run([
        "vita-mksfoex", "-s", f"TITLE_ID={SUBSET['title_id']}",
        SUBSET["title"], str(sfo),
    ])
    vpk = OUTPUT / "vita-pthread-conformance.vpk"
    command = [
        "vita-pack-vpk", "-s", str(sfo),
        "-b", str(OUTPUT / "stage/eboot.bin"),
        "-a", f"{manifest_path}=manifest.json",
    ]
    for row in manifest["tests"]:
        source_self = OUTPUT / "stage" / row["file"]
        command.extend(["-a", f"{source_self}={row['file']}"])
    command.append(str(vpk))
    run(command)
    print(json.dumps({
        "tests": len(manifest["tests"]),
        "manifest": str(manifest_path.relative_to(ROOT)),
        "vpk": str(vpk.relative_to(ROOT)),
        "vpk_sha256": hashlib.sha256(vpk.read_bytes()).hexdigest(),
    }, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
