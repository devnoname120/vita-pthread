#!/usr/bin/env python3
"""Run the title built by `upstream.py vita` on a console.

Results are saved as they arrive.  If the console goes down, the runner waits
for it to come back, saves its crash dump, and continues with the next test.
"""
from __future__ import annotations

import argparse
from collections import Counter
import json
from pathlib import Path
import re
import socket
import sys
import time

from device import Device


ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build/conformance/upstream"
TITLE_ID = "VPTST0003"
DATA = "ux0:/data/pte-upstream"
RESULT = re.compile(r"^RESULT (\d+) (pass|fail|timeout) (-?\d+) (.*)$")
START = re.compile(r"^START (\d+) ")
# The on-device watchdog ends any living test after 120 seconds.
SILENCE_SECONDS = 135.0


def reachable(device: Device) -> bool:
    try:
        socket.create_connection((device.host, device.ftp_port), 5).close()
        return True
    except OSError:
        return False


def wait_for_console(device: Device) -> bool:
    """Return whether the console had gone away."""
    if reachable(device):
        return False
    print("-- the console is unreachable; waiting for it", flush=True)
    while not reachable(device):
        time.sleep(5.0)
    print("-- the console is back", flush=True)
    device.save_shell_dumps(ROOT / "build/coredump")
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host")
    parser.add_argument("--first", type=int, default=0)
    parser.add_argument("--last", type=int)
    parser.add_argument("--no-install", action="store_true")
    args = parser.parse_args()

    names = json.loads((BUILD / "vita-tests.json").read_text())
    last = len(names) - 1 if args.last is None else args.last
    store = BUILD / "vita-results.json"
    results: dict[str, dict] = {}
    if args.first > 0 and store.exists():
        results = {row["id"]: row for row in json.loads(store.read_text())}
    device = Device(args.host)
    wait_for_console(device)
    device.save_shell_dumps(ROOT / "build/coredump")
    if not args.no_install:
        device.install(BUILD / "vita-pthread-upstream.vpk", TITLE_ID)
    if args.first == 0:
        device.delete(f"{DATA}/output.log")

    def record(content: bytes) -> int:
        """Store the results in a log; return the last test it started."""
        started = -1
        for line in content.decode(errors="replace").splitlines():
            if match := START.match(line):
                started = int(match[1])
            elif match := RESULT.match(line):
                results[match[4]] = {"id": match[4], "result": match[2],
                                     "code": int(match[3])}
        store.write_text(json.dumps(
            [results[name] for name in names if name in results],
            indent=2) + "\n")
        return started

    first = args.first
    while first <= last:
        run = int(time.time())
        device.command(f"quit {TITLE_ID}")
        device.upload({f"{DATA}/request.txt":
                       f"{run} {first} {last}\n".encode()})
        device.command(f"launch {TITLE_ID}")
        seen, changed = b"", time.monotonic() + 15.0
        while True:
            time.sleep(3.0)
            content = device.download(f"{DATA}/results.log") or b""
            if not content.startswith(b"RUN %d\n" % run):
                content = b""
            if len(content) > len(seen):
                seen, changed = content, max(changed, time.monotonic())
                record(seen)
            done = b"\nDONE " in content or b"\nFATAL " in content
            if done or time.monotonic() - changed > SILENCE_SECONDS:
                break
        crashed = wait_for_console(device)
        if crashed:
            content = device.download(f"{DATA}/results.log") or b""
            if content.startswith(b"RUN %d\n" % run):
                seen = content
        started = record(seen)
        if started < 0:
            raise SystemExit("the title did not start any test")
        if names[started] not in results:
            result = "console-crash" if crashed else "crash"
            results[names[started]] = {"id": names[started],
                                       "result": result, "code": None}
        record(b"")
        first = started + 1

    output = device.download(f"{DATA}/output.log") or b""
    (BUILD / "vita-output.log").write_bytes(output)
    for row in results.values():
        if row["result"] != "pass":
            print(f"{row['result']:8s} {row['id']} ({row['code']})")
    print(dict(Counter(row["result"] for row in results.values())))
    return 0 if all(row["result"] == "pass" for row in results.values()) \
        else 1


if __name__ == "__main__":
    sys.exit(main())
