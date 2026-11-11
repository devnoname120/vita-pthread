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
import zipfile


ROOT = Path(__file__).resolve().parents[2]


def config_pref_path(config: Path) -> Path:
    for line in config.read_text().splitlines():
        if line.startswith("pref-path:"):
            value = line.split(":", 1)[1].strip().strip('"')
            return Path(value)
    raise SystemExit(f"{config} has no pref-path")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--vita3k", type=Path,
        default=Path("/Applications/Vita3K.app/Contents/MacOS/Vita3K"),
    )
    parser.add_argument("--config", type=Path, required=True)
    parser.add_argument(
        "--vita3k-log", type=Path,
        default=Path.home() / "Library/Application Support/Vita3K/Vita3K/vita3k.log",
    )
    parser.add_argument(
        "--artifact-dir", type=Path,
        default=ROOT / "build/conformance/vita-subset",
    )
    parser.add_argument(
        "--output", type=Path,
        default=ROOT / "build/conformance/vita3k-results",
    )
    parser.add_argument("--timeout", type=int, default=60)
    args = parser.parse_args()

    artifact_dir = args.artifact_dir.resolve()
    manifest = json.loads((artifact_dir / "manifest.json").read_text())
    install = config_pref_path(args.config.resolve()) / "ux0/app" / manifest["title_id"]
    if install.exists():
        shutil.rmtree(install)
    install.mkdir(parents=True)
    with zipfile.ZipFile(artifact_dir / "vita-pthread-conformance.vpk") as archive:
        archive.extractall(install)

    output = args.output.resolve()
    if output.exists():
        shutil.rmtree(output)
    (output / "logs").mkdir(parents=True)
    results = []
    for row in manifest["tests"]:
        short_name = Path(row["file"]).stem
        stdout_path = output / "logs" / f"{short_name}.stdout.log"
        log_path = output / "logs" / f"{short_name}.vita3k.log"
        args.vita3k_log.unlink(missing_ok=True)
        command = [
            str(args.vita3k), "--frontend", "sdl",
            "-c", str(args.config.resolve()), "-w",
            "-r", manifest["title_id"], "-S", row["file"],
        ]
        environment = dict(os.environ)
        try:
            completed = subprocess.run(
                command, cwd=ROOT, stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT, text=True,
                timeout=args.timeout, env=environment,
            )
            process_exit = completed.returncode
            timed_out = False
            stdout = completed.stdout
        except subprocess.TimeoutExpired as error:
            process_exit = None
            timed_out = True
            stdout = error.stdout or ""
            if isinstance(stdout, bytes):
                stdout = stdout.decode(errors="replace")
        stdout_path.write_text(stdout)
        if args.vita3k_log.exists():
            shutil.copy2(args.vita3k_log, log_path)
            log = log_path.read_text(errors="replace")
        else:
            log = stdout
            log_path.write_text(log)
        result_match = re.search(
            rf"PTECONF RESULT {re.escape(row['suite'] + ':' + row['source'][:-2])} (-?[0-9]+)",
            log,
        )
        app_exit_match = re.search(r"The app exited with code (-?[0-9]+)", log)
        watchdog = "PTECONF WATCHDOG" in log
        test_failed = "Test FAILED" in log or "PTECONF HARNESS" in log
        result_code = int(result_match.group(1)) if result_match else None
        app_exit = int(app_exit_match.group(1)) if app_exit_match else None
        if timed_out or watchdog:
            status = "timeout"
        elif test_failed:
            status = "fail"
        elif result_code == 0 and app_exit == 0 and process_exit == 0:
            status = "pass"
        elif result_code is None and "Test PASSED" in log and app_exit == 0:
            status = "pass"
        else:
            status = "unresolved"
        result = {
            **row,
            "status": status,
            "process_exit": process_exit,
            "app_exit": app_exit,
            "result_code": result_code,
            "watchdog": watchdog,
            "log": log_path.relative_to(ROOT).as_posix(),
        }
        results.append(result)
        print(f"{status.upper():10s} {short_name} {row['suite']}:{row['source'][:-2]}")

    (output / "results.json").write_text(json.dumps(results, indent=2) + "\n")
    summary = {
        "vita3k": subprocess.check_output(
            [str(args.vita3k), "--version"], text=True
        ).strip(),
        "title_id": manifest["title_id"],
        "tests": len(results),
        "statuses": dict(sorted(Counter(row["status"] for row in results).items())),
    }
    (output / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(json.dumps(summary, indent=2))
    return 0 if all(row["status"] == "pass" for row in results) else 1


if __name__ == "__main__":
    raise SystemExit(main())
