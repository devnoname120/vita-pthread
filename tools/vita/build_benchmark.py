#!/usr/bin/env python3
"""Build the benchmark title (inside the VitaSDK image).

It contains one program per library: this one, the pthread that VitaSDK ships,
and any older build given as NAME=path/to/libpthread.a.
"""
from __future__ import annotations

import os
from pathlib import Path
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / "build/benchmark"
TITLE_ID = "VPTST0004"


def main() -> int:
    WORK.mkdir(parents=True, exist_ok=True)
    stock = Path(os.environ["VITASDK"]) / "arm-vita-eabi/lib/libpthread.a"
    libraries = [("new", ROOT / "build/official-vitasdk/libpthread.a", True),
                 ("stock", stock, False)]
    for extra in sys.argv[1:]:
        name, _, archive = extra.partition("=")
        libraries.append((name, ROOT / archive, True))
    programs = []
    for index, (name, archive, ours) in enumerate(libraries):
        elf = WORK / name
        command = ["arm-vita-eabi-gcc", "-std=gnu11", "-O2", "-Wall",
                   f'-DPTE_BENCHMARK_NAME="{name}"',
                   "-DPTE_BENCHMARK_SELF="
                   f'"app0:{"eboot.bin" if index == 0 else name + ".self"}"']
        if ours:
            command += ["-I", str(ROOT / "include")]
        if index == 0:
            command.append("-DPTE_BENCHMARK_KERNEL=1")
        if index + 1 < len(libraries):
            following = libraries[index + 1][0]
            command.append(f'-DPTE_BENCHMARK_NEXT="app0:{following}.self"')
        command += [str(ROOT / "tests/vita/benchmark/benchmark.c"),
                    "-Wl,--whole-archive", str(archive),
                    "-Wl,--no-whole-archive", "-lSceAppMgr_stub",
                    "-lScePower_stub", "-lSceDisplay_stub", "-lSceKernelThreadMgr_stub",
                    "-lSceProcessmgr_stub", "-lSceLibKernel_stub", "-lSceRtc_stub",
                    "-Wl,-q", "-Wl,--section-start=.init_array=0x81200000",
                    "-o", str(elf)]
        subprocess.run(command, check=True)
        subprocess.run(["vita-elf-create", str(elf), f"{elf}.velf"],
                       check=True)
        subprocess.run(["vita-make-fself", "-c", f"{elf}.velf",
                        f"{elf}.self"], check=True)
        programs.append(name)
    subprocess.run(["vita-mksfoex", "-s", f"TITLE_ID={TITLE_ID}",
                    "Vita pthread benchmark", str(WORK / "param.sfo")],
                   check=True)
    pack = ["vita-pack-vpk", "-s", str(WORK / "param.sfo"),
            "-b", f"{WORK / programs[0]}.self"]
    for name in programs[1:]:
        pack += ["-a", f"{WORK / name}.self={name}.self"]
    subprocess.run([*pack, str(WORK / "vita-pthread-benchmark.vpk")],
                   check=True, stdout=subprocess.DEVNULL)
    (WORK / "programs.txt").write_text("\n".join(programs) + "\n")
    print("built", ", ".join(programs))
    return 0


if __name__ == "__main__":
    sys.exit(main())
