"""Host-side CTest driver for the pinned Switch 1 Amberlith NRO."""

import argparse
from collections import Counter
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile


NRO_SHA256 = "ffc37a1fc0d219eafcfe3fc857f356e3364307360f660b2c55ad01c314687b52"
BUILD = "Amberlith 1.32.0 (v1.31.0-15-g21c75b5) starting"
REFERENCE = Path(__file__).with_name("reference.tsv")
FAMILIES = ("cpu", "fs", "kernel", "service", "nvn")
GROUPS = {"cpu": ("cpu",), "os": FAMILIES[:-1], "all": FAMILIES}
GROUPS.update({family: ("cpu", family) for family in FAMILIES[1:]})
COUNTS = {"pass": "passed", "fail": "failed", "skip": "skipped", "crashed": "crashed"}
INVENTORY = {"judge": 864, "cpu": 38, "kernel": 30, "fs": 15, "service": 125, "nvn": 102, "maxwell": 112}


@dataclass(frozen=True)
class Verdict:
    result: str
    tier: str
    reason: str = ""

    def __str__(self):
        return f"{self.result} ({self.reason or self.tier})"


def unique_fields(pairs):
    row = dict(pairs)
    if len(row) != len(pairs):
        raise ValueError("duplicate JSON field")
    return row


def field(row, key):
    value = row.get(key)
    if not isinstance(value, str) or not value or any(c in value for c in "\r\n\t"):
        raise ValueError(f"invalid {key}")
    return value


def read_report(path, group, *, recording=False):
    cases = {}
    modes = []
    counts = Counter()
    finished = False
    with path.open(encoding="utf-8") as stream:
        for number, line in enumerate(stream, 1):
            row = json.loads(line, object_pairs_hook=unique_fields)
            if finished or not isinstance(row, dict):
                raise ValueError(f"unexpected line {number}")
            kind = field(row, "type")
            if number == 1 and (kind != "note" or row.get("text") != BUILD):
                raise ValueError("expected the pinned Amberlith 1.32.0 build")
            if kind == "note":
                text = field(row, "text")
                if text.startswith("mode:"):
                    modes.append(text)
            elif kind == "case":
                key = field(row, "suite"), field(row, "name")
                if key in cases:
                    raise ValueError(f"duplicate case {key}")
                tier, result = field(row, "tier"), field(row, "result")
                if tier not in ("none", "exact", "ulp", "position", "level", "bound"):
                    raise ValueError(f"unknown tier at line {number}")
                if result not in ("pass", "fail", "skip"):
                    raise ValueError(f"unknown result at line {number}")
                reason = field(row, "reason") if result == "skip" else ""
                if reason == "crashed":
                    result = "crashed"
                counts[COUNTS[result]] += 1
                cases[key] = Verdict(result, tier, reason)
            elif kind == "summary":
                for key in COUNTS.values():
                    if type(row.get(key)) is not int or row[key] != counts[key]:
                        raise ValueError(f"summary disagrees with {key} case count")
                finished = True
            else:
                raise ValueError(f"unexpected record at line {number}")
    if not finished or not cases:
        raise ValueError("empty or incomplete report: expected cases and a final summary")
    expected = ("mode: quick, from the mode file; pictures of failures only; families "
                + " ".join(GROUPS[group]) + "; no timing passes")
    if recording:
        expected += ("; hooks: on the console, fs, time, pl, ngc, nsd, pctl, audio and codec "
                     "asked through the SDK's functions; machine scarletnx, version c205775")
    if modes != [expected]:
        raise ValueError(f"expected one mode note: {expected}")
    return cases


def record(cases):
    looked_up = False
    rows = []
    for (suite, name), verdict in cases.items():
        if suite in ("selfcheck", "support", "reference"):
            family = "judge"
        elif suite in ("svc", "sched"):
            family = "kernel"
        elif suite == "nvn":
            looked_up |= name == "the program's NVN functions resolve"
            family = "nvn" if looked_up else "maxwell"
        elif suite in ("cpu", "fs"):
            family = suite
        else:
            family = "service"
        rows.append((family, suite, name, verdict.tier, verdict.reason, verdict.result))
    if Counter(row[0] for row in rows) != INVENTORY:
        raise ValueError("case inventory or NVN route boundary changed")
    print("family\tsuite\tname\ttier\treason\tresult")
    for row in rows:
        print(*row, sep="\t")


def reference(group):
    wanted = {"judge", *GROUPS[group]}
    if "nvn" in wanted:
        wanted.add("maxwell")
    cases = {}
    with REFERENCE.open(encoding="utf-8") as stream:
        if stream.readline() != "family\tsuite\tname\ttier\treason\tresult\n":
            raise ValueError("invalid reference header")
        for line in stream:
            family, suite, name, tier, reason, result = line.rstrip("\n").split("\t")
            if family in wanted:
                cases[suite, name] = family, Verdict(result, tier, reason)
    if Counter(family for family, _ in cases.values()) != {key: INVENTORY[key] for key in wanted}:
        raise ValueError("incomplete case inventory")
    return cases


def compare(actual, group):
    expected = reference(group)
    totals = {}
    failures = 0
    for key, (family, baseline) in expected.items():
        verdict = actual.get(key)
        counts = totals.setdefault(family, Counter())
        counts[verdict.result if verdict else "missing"] += 1
        if family == "maxwell":
            continue
        if verdict == baseline:
            if verdict.result == "pass":
                continue
            status = "known"
        elif (verdict and verdict.result == "pass" and baseline.result != "pass"
              and (baseline.tier == "none" or baseline.tier == verdict.tier)):
            status = "improved"
        else:
            failures += 1
            status = "regression"
        outcome = str(baseline) if status == "known" else f"{baseline} -> {verdict or 'missing'}"
        print(f"{status} {key[0]}: {key[1]}: {outcome}")
    for suite, name in sorted(actual.keys() - expected.keys()):
        failures += 1
        print(f"unrecorded {suite}: {name}")
    for family, counts in totals.items():
        label = "unsupported (deko3d / own layer)" if family == "maxwell" else "compared"
        print(f"{family} {label}: " + ", ".join(f"{counts[k]} {k}" for k in (*COUNTS, "missing")))
    print(f"differences requiring review: {failures}")
    return int(failures != 0)


def launch(command, out, group, *, windowed=False):
    card = out / "sdmc" / "amberlith"
    card.mkdir(parents=True)
    mode = "quick notime " + " ".join(GROUPS[group])
    (card / "mode").write_bytes((mode + "\n").encode("ascii"))
    flags = ["--windowed"] if windowed else []
    completed = subprocess.run(
        [*command, "--until-exit", *flags, "--sdmc", "sdmc", "--timeout-ms", "900000",
         "--result", "session.json", "amberlith.nro"],
        cwd=out, timeout=930)
    if completed.returncode:
        raise ValueError(f"lichii-run exited {completed.returncode}; no guest result")
    session = json.loads((out / "session.json").read_text(encoding="utf-8"),
                         object_pairs_hook=unique_fields)
    if (not isinstance(session, dict) or session.get("core") != "real"
            or type(session.get("exit_code")) is not int or session["exit_code"] != 0):
        raise ValueError("expected successful real core; a fake session is not a guest run")
    cases = read_report(card / "runs" / "21c75b5" / "report.jsonl", group)
    relaunches = session.get("relaunches")
    if (type(relaunches) is not int or not 0 <= relaunches <= 16
            or relaunches != sum(case.result == "crashed" for case in cases.values())):
        raise ValueError("guest crash records do not match bounded journal relaunches")
    print(f"guest launches: {relaunches + 1}, journal relaunches: {relaunches}")
    return cases


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    record_parser = commands.add_parser("record", help="print the pinned ScarletNX hooks reference as TSV")
    record_parser.add_argument("report", type=Path)
    check = commands.add_parser("compare", help="compare a plain IPC report")
    check.add_argument("report", type=Path)
    run = commands.add_parser("run", help="launch the pinned NRO and compare its plain IPC report")
    run.add_argument("--nro", type=Path, required=True)
    run.add_argument("--out", type=Path, help="retain the run in a new directory")
    run.add_argument("--windowed", action="store_true", help="ask lichii-run to open a presentation window")
    run.add_argument("launcher", nargs="+", type=Path, help="lichii-run, optionally preceded by Wine")
    for command in (run, check):
        command.add_argument("--group", choices=GROUPS, default="os")
    args = parser.parse_args()
    try:
        if args.action == "record":
            record(read_report(args.report, "all", recording=True))
            return 0
        if args.action == "compare":
            return compare(read_report(args.report, args.group), args.group)
        nro = args.nro.read_bytes()
        if hashlib.sha256(nro).hexdigest() != NRO_SHA256:
            raise ValueError("not the pinned Amberlith NRO")
        with tempfile.TemporaryDirectory() as directory:
            out = args.out or Path(directory) / "run"
            out.mkdir(parents=True)
            (out / "amberlith.nro").write_bytes(nro)
            cases = launch([path.resolve() for path in args.launcher], out, args.group, windowed=args.windowed)
            return compare(cases, args.group)
    except (ValueError, OSError, subprocess.TimeoutExpired) as error:
        print(f"amberlith: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
