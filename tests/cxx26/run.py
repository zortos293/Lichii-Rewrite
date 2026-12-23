#!/usr/bin/env python3
"""Compile and run every C++26 probe, and compare the results with expected.csv.

A difference in either direction fails: a compiler bump must show what it changed.
Use --update to write the measured results into the column instead.
"""

import argparse
import concurrent.futures
import csv
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
TABLE = HERE / "expected.csv"


def probe(source: Path, args: argparse.Namespace, scratch: Path) -> tuple[str, str]:
    program = scratch / (source.stem + args.suffix)
    build = subprocess.run(
        [args.compiler, "-std=c++26", "-w", *args.flags.split(), str(source), "-o", str(program), *args.libs.split()],
        capture_output=True, text=True)
    if build.returncode != 0:
        errors = [line for line in build.stderr.splitlines() if "error" in line or "undefined" in line]
        return "no", (errors or build.stderr.splitlines() or ["no output"])[0]
    if args.build_only:
        return "yes", ""
    try:
        run = subprocess.run([*args.emulator, str(program)], capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        return "no", "timed out"
    return ("yes", "") if run.returncode == 0 else ("no", f"exit code {run.returncode}: {run.stderr[:200]}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--column", required=True)
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--flags", default="")
    parser.add_argument("--libs", default="")
    parser.add_argument("--suffix", default="")
    parser.add_argument("--emulator", action="append", default=[])
    parser.add_argument("--build-only", action="store_true")
    parser.add_argument("--update", action="store_true")
    args = parser.parse_args()

    with TABLE.open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    sources = {path.stem: path for path in (HERE / "probes").glob("*.cpp")}
    if set(sources) != {row["feature"] for row in rows}:
        print("expected.csv and probes/ list different features:",
              sorted(set(sources) ^ {row["feature"] for row in rows}))
        return 1

    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as scratch, \
            concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
        results = dict(zip(sources, pool.map(lambda s: probe(s, args, Path(scratch)), sources.values())))

    changed = 0
    for row in rows:
        measured, reason = results[row["feature"]]
        if measured != row[args.column]:
            changed += 1
            print(f"{row['feature']}: expected {row[args.column] or '(nothing)'}, measured {measured} {reason}")
            row[args.column] = measured
    if args.update:
        with TABLE.open("w", newline="") as stream:
            writer = csv.DictWriter(stream, rows[0].keys(), lineterminator="\n")
            writer.writeheader()
            writer.writerows(rows)
        return 0
    print(f"{args.column}: {len(rows)} probes, {changed} differ from expected.csv")
    return 1 if changed else 0


if __name__ == "__main__":
    sys.exit(main())
