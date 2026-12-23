"""Synthetic report fixtures. No NRO or guest code runs here."""

from collections import Counter
from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import amberlith as driver


def simulated(group):
    return [{"type": "case", "suite": suite, "name": name, "tier": verdict.tier,
             "result": verdict.result, "reason": verdict.reason, "detail": ""}
            for (suite, name), (_, verdict) in driver.reference(group).items()]


def report(group, cases):
    counts = Counter(row["result"] for row in cases)
    return [
        {"type": "note", "text": driver.BUILD},
        {"type": "note", "text": "mode: quick, from the mode file; pictures of failures only; families "
         + " ".join(driver.GROUPS[group]) + "; no timing passes"},
        *cases,
        {"type": "summary", "passed": counts["pass"], "failed": counts["fail"],
         "skipped": counts["skip"], "crashed": 0},
    ]


def write(path, rows):
    path.write_text("".join(json.dumps(row) + "\n" for row in rows), encoding="utf-8")


class Comparator(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.cases = simulated("all")
        self.cpu = next(row for row in self.cases if row["suite"] == "cpu" and row["result"] == "pass")

    def check(self, rows, status, message, group="all"):
        path = self.root / "report.jsonl"
        write(path, rows)
        result = subprocess.run([sys.executable, driver.__file__, "compare", "--group", group, path],
                                capture_output=True, text=True, timeout=15)
        self.assertEqual(result.returncode, status, result.stderr or result.stdout[:500])
        self.assertIn(message, result.stdout + result.stderr)

    def test_groups(self):
        for group in driver.GROUPS:
            self.check(report(group, simulated(group)[::-1]), 0, "differences requiring review: 0", group)

    def test_recording_round_trip(self):
        rows = report("all", self.cases)
        rows[1]["text"] += ("; hooks: on the console, fs, time, pl, ngc, nsd, pctl, audio and codec "
                            "asked through the SDK's functions; machine scarletnx, version c205775")
        path = self.root / "recording.jsonl"
        write(path, rows)
        output = io.StringIO()
        with redirect_stdout(output):
            driver.record(driver.read_report(path, "all", recording=True))
        self.assertEqual(output.getvalue(), driver.REFERENCE.read_text(encoding="utf-8"))
        expected = driver.reference("all")
        self.assertEqual(expected["nvn", "the device answers the layer's API version"][0], "nvn")
        self.assertEqual(Counter(v.result for f, v in expected.values() if f == "nvn"), {"pass": 98, "fail": 4})

    def test_same_pass_total_cannot_hide_a_regression(self):
        expected = driver.reference("all")
        for suite in ("cpu", "sched", "svc", "fs", "ipc", "nvn"):
            cases = simulated("all")
            rows = [row for row in cases if expected[row["suite"], row["name"]][0] != "maxwell"]
            previous = next(row for row in rows if row["result"] == "fail")
            current = next(row for row in rows if row["suite"] == suite and row["result"] == "pass")
            previous["result"], current["result"] = "pass", "fail"
            self.check(report("all", cases), 1, f"regression {suite}: {current['name']}")

    def test_missing_skip_and_unknown_cases(self):
        self.cases.remove(self.cpu)
        self.check(report("all", self.cases), 1, f"regression cpu: {self.cpu['name']}")
        self.cases.append(dict(self.cpu, name="new case"))
        self.check(report("all", self.cases), 1, "unrecorded cpu: new case")
        self.cases[-1] = dict(self.cpu, result="skip", tier="none", reason="unavailable")
        self.check(report("all", self.cases), 1, "unavailable")
        self.cases[-1]["reason"] = "crashed"
        rows = report("all", self.cases)
        rows[-1]["skipped"] -= 1
        rows[-1]["crashed"] = 1
        self.check(rows, 1, "crashed")
        self.cases[-1] = dict(self.cpu, tier="none")
        self.check(report("all", self.cases), 1, "regression cpu:")

    def test_unsupported_route_is_not_nvn(self):
        expected = driver.reference("all")
        rows = [row for row in self.cases if expected[row["suite"], row["name"]][0] != "maxwell"]
        self.check(report("all", rows), 0, "maxwell unsupported")
        rows.remove(next(row for row in rows if row["suite"] == "nvn"))
        self.check(report("all", rows), 1, "regression nvn:")

    def test_report_integrity(self):
        rows = report("all", self.cases)
        self.check(rows[:-1], 2, "incomplete")
        self.check([*rows, rows[-1]], 2, "unexpected line")
        self.check([*rows[:-1], self.cpu, rows[-1]], 2, "duplicate case")
        self.check([*rows[:-1], dict(rows[-1], passed=0)], 2, "summary disagrees")
        self.check([dict(rows[0], text="wrong build"), *rows[1:]], 2, "pinned")
        self.check([rows[0], dict(rows[1], text=rows[1]["text"] + "; hooks: on"), *rows[2:]],
                   2, "mode note")

    def test_simulated_launcher(self):
        for core in ("fake", "missing", "real"):
            root = self.root / core
            root.mkdir()
            command = [sys.executable, Path(__file__).resolve(), core]
            if core != "real":
                with self.assertRaisesRegex(ValueError, "fake session"):
                    driver.launch(command, root, "os")
            else:
                self.assertEqual(len(driver.launch(command, root, "os")), len(simulated("os")))

    def test_windowed_launcher(self):
        command = [sys.executable, Path(__file__).resolve(), "windowed"]
        self.assertEqual(len(driver.launch(command, self.root, "nvn", windowed=True)),
                         len(simulated("nvn")))

    def test_relaunches_must_match_guest_crash_records(self):
        for problem in ("unrecorded", "excessive", "invalid", "missing-count"):
            root = self.root / problem
            root.mkdir()
            command = [sys.executable, Path(__file__).resolve(), problem]
            with self.assertRaisesRegex(ValueError, "guest crash records"):
                driver.launch(command, root, "os")


def simulate_launcher():
    windowed = sys.argv[1] == "windowed"
    group = "nvn" if windowed else "os"
    flags = ["--windowed"] if windowed else []
    if sys.argv[2:] != ["--until-exit", *flags, "--sdmc", "sdmc", "--timeout-ms", "900000",
                        "--result", "session.json", "amberlith.nro"]:
        sys.exit("unexpected launcher arguments")
    card = Path("sdmc/amberlith")
    mode = b"quick notime cpu nvn\n" if windowed else b"quick notime cpu fs kernel service\n"
    if (card / "mode").read_bytes() != mode:
        sys.exit("expected plain IPC mode without hooks")
    session = {"exit_code": 0, "relaunches": 0}
    if sys.argv[1] != "missing":
        session["core"] = "real" if windowed else sys.argv[1]
    if sys.argv[1] in ("unrecorded", "excessive", "invalid", "missing-count"):
        session["core"] = "real"
        if sys.argv[1] == "missing-count":
            del session["relaunches"]
        else:
            session["relaunches"] = {"unrecorded": 1, "excessive": 17, "invalid": False}[sys.argv[1]]
    Path("session.json").write_text(json.dumps(session))
    run = card / "runs/21c75b5"
    run.mkdir(parents=True)
    write(run / "report.jsonl", report(group, simulated(group)))


if __name__ == "__main__":
    if len(sys.argv) > 2 and sys.argv[2] == "--until-exit":
        simulate_launcher()
    else:
        unittest.main()
