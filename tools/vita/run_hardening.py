#!/usr/bin/env python3
"""Run the hardening suite on a console and survive crashing cases."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys
import time

from device import Device


ROOT = Path(__file__).resolve().parents[2]
TITLE_ID = "VPTST0002"
DATA = "ux0:/data/pte-hardening"
RESULT = re.compile(r"^RESULT (\S+) (pass|fail|hang)(?: ms=(\d+))?$")
START = re.compile(r"^START (\d+) (\S+)$")


def launch_once(device: Device, first: int, prefix: str,
                stall_seconds: int) -> tuple[list[str], str]:
    """Return the log and why it ended: done, stopped, or crash."""
    run = int(time.time())
    device.command(f"quit {TITLE_ID}")
    device.upload({f"{DATA}/request.txt":
                   f"{run} {first} {prefix}\n".encode()})
    device.command(f"launch {TITLE_ID}")
    seen = b""
    alive = None
    changed = time.monotonic() + 15.0  # launch animation
    while True:
        time.sleep(1.5)
        content = device.download(f"{DATA}/results.log") or b""
        if not content.startswith(b"RUN %d\n" % run):
            content = b""  # left over from the previous launch
        beat = device.download(f"{DATA}/alive.txt")
        if content != seen or beat != alive:
            seen, alive = content, beat
            changed = max(changed, time.monotonic())
        lines = seen.decode(errors="replace").splitlines()
        if any(line.startswith("DONE") for line in lines):
            return lines, "done"
        if any(match[2] != "pass" for line in lines
               if (match := RESULT.match(line))):
            return lines, "stopped"
        if time.monotonic() - changed > stall_seconds:
            print("-- last sign of life:",
                  (alive or b"none").decode(errors="replace"))
            return lines, "crash"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("host")
    parser.add_argument("--vpk", type=Path, default=ROOT /
                        "build/official-vitasdk/vita-pthread-hardening.vpk")
    parser.add_argument("--prefix", default="")
    parser.add_argument("--stall", type=int, default=10,
                        help="seconds without a heartbeat before the title "
                             "is considered dead")
    parser.add_argument("--no-install", action="store_true")
    parser.add_argument("--output", type=Path, default=ROOT /
                        "build/hardening/results.json")
    args = parser.parse_args()

    device = Device(args.host)
    device.save_shell_dumps(ROOT / "build/coredump")
    dumps = set(device.names("ux0:/data"))
    if not args.no_install:
        device.install(args.vpk, TITLE_ID)
    results: dict[str, dict] = {}
    first = 0
    while True:
        lines, ending = launch_once(device, first, args.prefix, args.stall)
        started: tuple[int, str] | None = None
        last = -1
        notes: list[str] = []
        for line in lines:
            print(line, flush=True)
            if line.startswith("RUN "):
                continue
            if match := START.match(line):
                started = int(match[1]), match[2]
                last = started[0]
                notes = []
            elif match := RESULT.match(line):
                results[match[1]] = {"result": match[2], "notes": notes,
                                     "ms": int(match[3] or 0)}
                started = None
            else:
                notes.append(line.strip())
        if ending == "done":
            break
        if last < 0:
            print(f"-- no case was running ({ending})", flush=True)
            break
        if started is not None:
            print(f"RESULT {started[1]} crash", flush=True)
            results[started[1]] = {"result": "crash", "notes": notes, "ms": 0}
        device.command(f"quit {TITLE_ID}")
        time.sleep(3.0)
        first = last + 1
    device.save_shell_dumps(ROOT / "build/coredump")
    # Fetch the core dumps this run caused and remove them from the console.
    # Older ones stay there.
    created = [name for name in set(device.names("ux0:/data")) - dumps
               if name.startswith("psp2core-")
               and name.endswith("-eboot.bin.psp2dmp")]
    for name in created:
        content = device.download(f"ux0:/data/{name}")
        if content:
            (ROOT / "build/coredump" / name).write_bytes(content)
            print(f"-- saved build/coredump/{name}")
            device.delete(f"ux0:/data/{name}")

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(results, indent=2) + "\n")
    bad = {name: row["result"] for name, row in results.items()
           if row["result"] != "pass"}
    print(f"\n{len(results) - len(bad)}/{len(results)} passed")
    for name, result in bad.items():
        print(f"  {result:5s} {name}")
    return 1 if bad or not results else 0


if __name__ == "__main__":
    sys.exit(main())
