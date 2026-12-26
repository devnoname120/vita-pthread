#!/usr/bin/env python3
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def compact_host(path: Path) -> dict:
    rows = json.loads((path / "classified-results.json").read_text())
    summary = json.loads((path / "classification-summary.json").read_text())
    if summary["unclassified"]:
        raise SystemExit(f"unclassified host tests: {summary['unclassified']}")
    return {
        "summary": summary,
        "tests": [
            {
                "id": row["id"],
                "source": row["source"],
                "source_sha256": row["sha256"],
                "interface": row["interface"],
                "runnable": row["runnable"],
                "compile_status": row["compile_status"],
                "run_status": row["run_status"],
                "category": row["category"],
                "rationale": row["rationale"],
            }
            for row in rows
        ],
    }


def compact_runtime(path: Path) -> tuple[dict, dict[str, dict]]:
    summary = json.loads((path / "summary.json").read_text())
    rows = json.loads((path / "results.json").read_text())
    return summary, {row["file"]: row for row in rows}


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--output", type=Path,
        default=ROOT / "docs/conformance-results.json",
    )
    parser.add_argument(
        "--host-only", action="store_true",
        help="replace the host records only, without a new console run")
    args = parser.parse_args()

    sources = json.loads(
        (ROOT / "tools/conformance/sources.json").read_text()
    )
    host = {
        "ltp-open-posix": compact_host(
            ROOT / "build/conformance/ltp-classified"),
        "bytecode-open-posix": compact_host(
            ROOT / "build/conformance/bytecode-classified"),
    }
    executions = sum(suite["summary"]["tests"] for suite in host.values())
    if args.host_only:
        # The other records stay as they were made.
        report = json.loads(args.output.read_text())
        report["host"] = host
        report["interpretation"]["raw_host_test_executions"] = executions
        args.output.write_text(
            json.dumps(report, indent=2, sort_keys=True) + "\n")
        print(f"{executions} host tests written to {args.output}")
        return 0
    manifest_path = ROOT / "build/conformance/vita-subset/manifest.json"
    manifest = json.loads(manifest_path.read_text())
    vita3k_summary, vita3k = compact_runtime(
        ROOT / "build/conformance/vita3k-results"
    )
    devkit_summary, devkit = compact_runtime(
        ROOT / "build/conformance/devkit-results"
    )
    if vita3k_summary.get("statuses") != {"pass": 34}:
        raise SystemExit(f"Vita3K subset is not green: {vita3k_summary}")
    if devkit_summary.get("statuses") != {"pass": 34}:
        raise SystemExit(f"devkit subset is not green: {devkit_summary}")

    runtime_tests = []
    for row in manifest["tests"]:
        file = row["file"]
        if file not in vita3k or file not in devkit:
            raise SystemExit(f"missing runtime result for {file}")
        runtime_tests.append({
            **row,
            "vita3k_status": vita3k[file]["status"],
            "vita3k_result_code": vita3k[file]["result_code"],
            "vita3k_app_exit": vita3k[file]["app_exit"],
            "devkit_status": devkit[file]["status"],
            "devkit_launch_code": devkit[file]["launch_code"],
            "devkit_result_code": devkit[file]["result_code"],
            "devkit_exit_code": devkit[file]["exit_code"],
        })

    vpk = ROOT / "build/conformance/vita-subset/vita-pthread-conformance.vpk"
    report = {
        "schema_version": 1,
        "sources": sources,
        "host": host,
        "vita_subset": {
            "title_id": manifest["title_id"],
            "title": manifest["title"],
            "watchdog_seconds": manifest["watchdog_seconds"],
            "manifest_sha256": sha256(manifest_path),
            "vpk_sha256": sha256(vpk),
            "vita3k": vita3k_summary,
            "devkit": devkit_summary,
            "tests": runtime_tests,
        },
        "interpretation": {
            "full_posix_conformance_claimed": False,
            "inventories_overlap": True,
            "raw_host_test_executions": executions,
            "runtime_subset_tests": 34,
        },
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(
        json.dumps(report, indent=2, sort_keys=True) + "\n"
    )
    print(json.dumps({
        "output": args.output.relative_to(ROOT).as_posix(),
        "sha256": sha256(args.output),
        "host_tests": executions,
        "runtime_tests": 34,
    }, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
