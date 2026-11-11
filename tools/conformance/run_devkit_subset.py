#!/usr/bin/env python3
from __future__ import annotations

import argparse
from collections import Counter
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import time


def run(
    command: list[str], timeout: float | None = None,
    check: bool = False,
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, timeout=timeout, check=check,
    )


def wait_for(predicate, timeout: float, interval: float = 0.1):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(interval)
    return None


def read_from(path: Path, offset: int) -> str:
    if not path.exists():
        return ""
    with path.open("rb") as stream:
        stream.seek(offset)
        return stream.read().decode("latin-1", errors="replace")


def usb_present() -> bool:
    return run(["lsusb", "-d", "054c:04cd"]).returncode == 0


class DevkitSession:
    def __init__(self, tools: Path, host0: Path, output: Path):
        self.tools = tools
        self.host0 = host0
        self.output = output
        self.socket = Path(f"/tmp/pte-conformance-{os.getpid()}.sock")
        self.console_process: subprocess.Popen[str] | None = None
        self.deci_process: subprocess.Popen[str] | None = None
        self.console_output = None
        self.deci_output = None

    @property
    def console_log(self) -> Path:
        return self.output / "cp-console.log"

    @property
    def deci_log(self) -> Path:
        return self.output / "deci4p.log"

    def console_command(self, *arguments: str, timeout: float = 30):
        return run(
            ["python3", str(self.tools / "devkit/devkit_console.py"),
             *arguments], timeout=timeout,
        )

    def start(self) -> None:
        self.output.mkdir(parents=True, exist_ok=True)
        self.socket.unlink(missing_ok=True)
        cycle = self.console_command("--power", "cycle", "--timeout", "5")
        if "accepted" not in cycle.stdout:
            time.sleep(3)
            power_on = self.console_command(
                "--power", "on", "--timeout", "5"
            )
            if "accepted" not in power_on.stdout:
                raise RuntimeError(
                    "devkit power-on failed:\n" + power_on.stdout
                )
        if wait_for(usb_present, 60) is None:
            raise RuntimeError("the Vita USB interface did not appear")

        self.console_output = (self.output / "cp-console.out").open("w")
        self.console_process = subprocess.Popen(
            [
                "python3", str(self.tools / "devkit/devkit_console.py"),
                "--log", str(self.console_log), "--follow",
                "--timeout", "86400",
            ],
            stdout=self.console_output, stderr=subprocess.STDOUT, text=True,
        )
        self.deci_output = (self.output / "deci4p.out").open("w")
        self.deci_process = subprocess.Popen(
            [
                "python3", str(self.tools / "devkit/deci4p_host.py"),
                "--usb", "--host0", str(self.host0),
                "--control", str(self.socket),
                "--log-dir", str(self.output),
                "--log-name", self.deci_log.name,
            ],
            stdout=self.deci_output, stderr=subprocess.STDOUT, text=True,
        )
        if wait_for(self.socket.exists, 30) is None:
            raise RuntimeError("the DECI4p control socket did not appear")
        if wait_for(
            lambda: "vshbridge : shell ready" in read_from(
                self.console_log, 0
            ),
            90,
        ) is None:
            raise RuntimeError("the Vita shell did not become ready")

    def input(self, *arguments: str) -> subprocess.CompletedProcess[str]:
        return run(
            ["python3", str(self.tools / "devkit/psp2_input.py"),
             str(self.socket), *arguments],
            timeout=10,
        )

    def stop_processes(self) -> None:
        for process in (self.deci_process, self.console_process):
            if process is not None and process.poll() is None:
                process.terminate()
        for process in (self.deci_process, self.console_process):
            if process is None:
                continue
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
        for stream in (self.deci_output, self.console_output):
            if stream is not None:
                stream.close()
        self.socket.unlink(missing_ok=True)

    def power_off(self) -> None:
        self.stop_processes()
        result = self.console_command(
            "--power", "off", "--wait", "off", "--timeout", "15",
            timeout=30,
        )
        if "power: off after" not in result.stdout:
            self.console_command(
                "--power", "force-off", "--wait", "off",
                "--timeout", "10", timeout=30,
            )


def parse_launch(text: str):
    matches = list(re.finditer(
        r"LOADP reply .* result (0x[0-9a-fA-F]+)"
        r"(?: .* pid (0x[0-9a-fA-F]+))?",
        text,
    ))
    return matches[-1] if matches else None


def parse_exit(text: str, pid: str):
    matches = list(re.finditer(
        rf"LOADP process exited .*: {re.escape(pid)} "
        r"(0x[0-9a-fA-F]+)",
        text,
    ))
    return matches[-1] if matches else None


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--tools", type=Path, required=True)
    parser.add_argument("--host0", type=Path, required=True)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--timeout", type=int, default=60)
    args = parser.parse_args()

    manifest = json.loads(args.manifest.read_text())
    output = args.output.resolve()
    if output.exists():
        shutil.rmtree(output)
    (output / "tests").mkdir(parents=True)
    session = DevkitSession(
        args.tools.resolve(), args.host0.resolve(), output
    )
    results = []
    try:
        session.start()
        for row in manifest["tests"]:
            short_name = Path(row["file"]).stem
            identifier = f"{row['suite']}:{row['source'][:-2]}"
            path = f"host0:/apps/{short_name}/eboot.bin"
            console_offset = (
                session.console_log.stat().st_size
                if session.console_log.exists() else 0
            )
            deci_offset = (
                session.deci_log.stat().st_size
                if session.deci_log.exists() else 0
            )
            command_result = session.input("launch", path)
            launch = wait_for(
                lambda: parse_launch(read_from(session.deci_log, deci_offset)),
                15,
            )
            launch_code = int(launch.group(1), 16) if launch else None
            pid = launch.group(2) if launch else None
            marker = re.compile(
                rf"PTECONF RESULT {re.escape(identifier)} (-?[0-9]+)"
            )
            failure = re.compile(
                rf"PTECONF (?:WATCHDOG|HARNESS) {re.escape(identifier)}"
                r"|Test FAILED"
            )

            def test_result():
                text = read_from(session.console_log, console_offset)
                failure_match = failure.search(text)
                if failure_match:
                    return ("failure", failure_match, text)
                result_match = marker.search(text)
                if result_match:
                    return ("result", result_match, text)
                return None

            observed = (
                wait_for(test_result, args.timeout)
                if launch_code == 0 else None
            )
            result_code = None
            failed_marker = False
            console_text = read_from(session.console_log, console_offset)
            if observed is not None:
                failed_marker = observed[0] == "failure"
                if observed[0] == "result":
                    result_code = int(observed[1].group(1))
            exit_match = None
            if pid is not None:
                exit_match = wait_for(
                    lambda: parse_exit(
                        read_from(session.deci_log, deci_offset), pid
                    ),
                    15,
                )
            exit_code = int(exit_match.group(1), 16) if exit_match else None
            deci_text = read_from(session.deci_log, deci_offset)
            (output / "tests" / f"{short_name}.console.log").write_text(
                console_text, encoding="latin-1"
            )
            (output / "tests" / f"{short_name}.deci4p.log").write_text(
                deci_text, encoding="latin-1"
            )
            if launch_code != 0:
                status = "launch-failed"
            elif observed is None:
                status = "timeout"
            elif failed_marker:
                status = "fail"
            elif result_code == 0 and exit_code == 0:
                status = "pass"
            else:
                status = "unresolved"
            result = {
                **row,
                "path": path,
                "status": status,
                "launch_code": launch_code,
                "pid": pid,
                "result_code": result_code,
                "exit_code": exit_code,
                "command_output": command_result.stdout,
            }
            results.append(result)
            print(
                f"{status.upper():13s} {short_name} {identifier}",
                flush=True,
            )
            if status != "pass":
                break
    finally:
        session.power_off()

    (output / "results.json").write_text(
        json.dumps(results, indent=2) + "\n"
    )
    summary = {
        "tests_expected": len(manifest["tests"]),
        "tests_run": len(results),
        "statuses": dict(sorted(Counter(
            row["status"] for row in results
        ).items())),
    }
    (output / "summary.json").write_text(
        json.dumps(summary, indent=2) + "\n"
    )
    print(json.dumps(summary, indent=2))
    return 0 if (
        len(results) == len(manifest["tests"])
        and all(row["status"] == "pass" for row in results)
    ) else 1


if __name__ == "__main__":
    raise SystemExit(main())
