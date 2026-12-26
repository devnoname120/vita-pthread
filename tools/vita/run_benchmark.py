#!/usr/bin/env python3
"""Run the benchmark title on a console and print the libraries side by side."""
from __future__ import annotations

import argparse
from pathlib import Path
import sys
import time

from device import Device


ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / "build/benchmark"
TITLE_ID = "VPTST0004"
DATA = "ux0:/data/pte-benchmark"


def parse(content: bytes) -> dict[str, int]:
    rows = (line.rsplit("|", 1) for line in content.decode().splitlines())
    return {row[0]: int(row[1]) for row in rows
            if len(row) == 2 and row[1].isdigit()}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host")
    parser.add_argument("--no-install", action="store_true")
    parser.add_argument("--timeout", type=int, default=300)
    args = parser.parse_args()

    programs = (WORK / "programs.txt").read_text().split()
    device = Device(args.host)
    device.save_shell_dumps(ROOT / "build/coredump")
    if not args.no_install:
        device.install(WORK / "vita-pthread-benchmark.vpk", TITLE_ID)
    device.command(f"quit {TITLE_ID}")
    device.delete(*(f"{DATA}/{name}.txt" for name in programs))
    device.command(f"launch {TITLE_ID}")
    results: dict[str, dict[str, int]] = {}
    limit = time.monotonic() + args.timeout
    for name in programs:
        while name not in results:
            time.sleep(3.0)
            content = device.download(f"{DATA}/{name}.txt") or b""
            if b"\ndone|" in content or time.monotonic() > limit:
                results[name] = parse(content)
                (WORK / f"{name}.txt").write_bytes(content)
    print(f"ARM clock: {results[programs[0]].pop('clock', 0)} MHz; "
          "nanoseconds per operation\n")
    print(f"{'':32s}" + "".join(f"{name:>12s}" for name in programs)
          + f"{'new vs stock':>14s}")
    labels = [label for label in results[programs[0]] if label != "done"]
    for label in labels:
        values = [results[name].get(label) for name in programs]
        ratio = ""
        if len(values) > 1 and values[0] and values[1]:
            ratio = f"{values[1] / values[0]:.2f}x"
        print(f"{label:32s}" + "".join(
            f"{'-' if value is None else value or 'stuck':>12}"
            for value in values)
            + f"{ratio:>14s}")
    missing = [name for name in programs if "done" not in results[name]]
    if missing:
        print("\nincomplete:", ", ".join(missing))
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
