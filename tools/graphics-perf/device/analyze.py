#!/usr/bin/env python3
"""Execute the validation SQL through a local Perfetto Trace Processor."""

import argparse
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parent
REPORTS = ("frames", "cpu", "gpu", "power-tracks", "energy", "trace-stats", "blur-slices",
           "expensive-rendering", "client-composition-cache")


def sql_string(value: str) -> str:
    if "\0" in value:
        raise ValueError("SQL strings cannot contain a NUL")
    return "'" + value.replace("'", "''") + "'"


def statement(name: str, start_ms: int, end_ms: int, apps: list[str], rails: list[str]) -> str:
    definitions = (ROOT / "sql" / "window.sql").read_text()
    values = {
        "trim_start": str(start_ms * 1_000_000),
        "trim_end": str(end_ms * 1_000_000),
        "apps": ", ".join(map(sql_string, apps)) or "NULL",
        "rails": ", ".join(map(sql_string, rails)) or "NULL",
        "rail_values": "VALUES " + (", ".join(f"({sql_string(rail)})" for rail in rails) or "(NULL)"),
    }
    query = (ROOT / "sql" / f"{name}.sql").read_text()
    return re.sub(r"@([a-z_]+)@", lambda match: values[match[1]], definitions + "\n" + query)


def analyze(args: argparse.Namespace) -> int:
    args.out.mkdir(parents=True, exist_ok=False)
    executable = args.trace_processor or ("trace_processor_shell" if args.legacy_cli else "trace_processor")
    failed = []
    for name in REPORTS:
        sql_file = args.out / f"{name}.sql"
        sql_file.write_text(statement(name, args.trim_start_ms, args.trim_end_ms, args.app, args.rail_uj))
        flags = ["-q", str(sql_file)] if args.legacy_cli else ["query", "--format", "csv", "-f", str(sql_file)]
        result = subprocess.run(
            [executable, *flags, str(args.trace)],
            capture_output=True, text=True,
        )
        if result.returncode:
            failed.append(name)
            (args.out / f"{name}.err.txt").write_text(result.stderr or result.stdout)
        else:
            (args.out / f"{name}.csv").write_text(result.stdout)
    if failed:
        print("Report queries unavailable or failed: " + ", ".join(failed))
        return 1
    return 0


def main() -> None:
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("trace", type=Path)
    cli.add_argument("--out", type=Path, required=True)
    cli.add_argument("--trace-processor", help="trace processor command or path")
    cli.add_argument("--legacy-cli", action="store_true", help="use trace_processor_shell -q syntax")
    cli.add_argument("--trim-start-ms", type=int, default=1000)
    cli.add_argument("--trim-end-ms", type=int, default=1000)
    cli.add_argument("--app", action="append", default=[], help="exact app process name; repeatable")
    cli.add_argument("--rail-uj", action="append", default=[],
                     help="exact track name verified to be cumulative microjoules; repeatable")
    args = cli.parse_args()
    if not args.trace.is_file() or args.trace.stat().st_size == 0:
        cli.error("trace must exist and contain data")
    if min(args.trim_start_ms, args.trim_end_ms) < 0:
        cli.error("trim durations must be nonnegative")
    args.rail_uj = list(dict.fromkeys(args.rail_uj))
    raise SystemExit(analyze(args))


if __name__ == "__main__":
    main()
