#!/usr/bin/env python3
"""Run the hardening cases in the emulator, each in a process of its own.

    emulate_hardening.py [name prefix]

This is a rehearsal for run_hardening.py, not a replacement: the emulator
models the kernel after its documented behavior, so it cannot show where the
real one differs.  Cases that measure time or rely on cores that run at the
same time may only work on a console.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import os
from pathlib import Path
import re
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/conformance"))
import vita_emulator

TITLE = ROOT / "build/official-vitasdk/vita-pthread-hardening"
LIMIT = 3_000_000_000


class Console(vita_emulator.Machine):
    """What this title needs beyond the upstream tests."""

    request = b""

    def do_nothing(self, *_):
        return 0

    do_sceDisplaySetFrameBuf = do_sceKernelPowerTick = do_nothing

    # A thread that deletes itself still stands on its stack.  With thousands of
    # them, their memory has to be freed later.
    gone: list = []

    def do_sceKernelExitDeleteThread(self, code, *_):
        self.gone.append(self.current)
        return super().do_sceKernelExitDeleteThread(code)

    def create_thread(self, *arguments):
        left = [thread for thread in self.gone if thread is self.current]
        for thread in self.gone:
            if thread not in left:
                self.release(thread.stack, thread.size)
                self.release(thread.tls, 0x1000)
        self.gone = left
        return super().create_thread(*arguments)

    def do_sceIoRead(self, _, out, size, *__):
        data, self.request = self.request[:size], b""
        self.uc.mem_write(out, data)
        return len(data)

    def do_sceClibSnprintf(self, out, size, form, first, stack):
        # The formatter expects its arguments in one piece.
        arguments = self.allocate(64)
        self.uc.mem_write(arguments, struct.pack("<I", first) +
                          bytes(self.uc.mem_read(stack, 40)))
        return self.do_sceClibVsnprintf(out, size, form, arguments)

    def do_sceKernelGetThreadInfo(self, uid, out, *_):
        result = super().do_sceKernelGetThreadInfo(uid, out)
        thread = self.objects.get(uid) if uid else self.current
        if result == 0:
            self.uc.mem_write(out + 8, thread.name.encode()[:31].ljust(32, b"\0"))
        return result


def run_here(case: str) -> int:
    sys.setrecursionlimit(10000)
    machine = Console(vita_emulator.Elf(TITLE), 1)
    machine.request = f"1 0 {case}".encode()
    try:
        ending = machine.run()
    except Exception as error:              # a gap in the kernel model
        ending = f"MODEL ERROR {error!r}"
    print("".join(machine.output) + f"\n== {ending}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("prefix", nargs="?", default="")
    parser.add_argument("--jobs", type=int,
                        default=max(1, (os.cpu_count() or 2) - 2))
    parser.add_argument("--timeout", type=int, default=600)
    parser.add_argument("--here", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.here:
        return run_here(args.here)
    names = []
    for source in sorted((ROOT / "tests/vita/hardening").glob("[bt]*.c*")):
        names += re.findall(r'^\s*\{"(\w+)",', source.read_text(),
                            re.MULTILINE)
    environment = {"PTE_EMULATOR_LIMIT": str(LIMIT), **os.environ}

    def one(name: str) -> tuple[str, str, str]:
        try:
            text = subprocess.run(
                [sys.executable, str(Path(__file__)), "--here", name],
                env=environment, capture_output=True, text=True,
                timeout=args.timeout).stdout
        except subprocess.TimeoutExpired:
            return name, "too long", ""
        # A name can be the beginning of another one.
        result = re.search(rf"^RESULT {name} (\w+)", text, re.MULTILINE)
        failed = re.search(r"^\s*FAIL.*", text, re.MULTILINE)
        ending = text.rpartition("== ")[2].strip()
        return (name, result[1] if result else "no result",
                failed[0].strip() if failed else
                "" if result and result[1] == "pass" else ending[:200])

    chosen = [name for name in names if name.startswith(args.prefix)]
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(one, chosen))
    for name, result, detail in results:
        print(f"{result:10s} {name}  {detail}")
    passed = sum(result == "pass" for _, result, _ in results)
    print(f"{passed} of {len(results)} pass in the emulator")
    return 0 if passed == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
