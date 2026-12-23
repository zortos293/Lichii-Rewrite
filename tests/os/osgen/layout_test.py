"""Compare osgen with the C emitted by ScarletNX at the commit in record_scarletnx.py."""

import difflib
import re
import subprocess
import sys
import tempfile
import unittest
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
TOOL = ROOT / "tools/osgen/osgen.py"
RECORDED = HERE / "scarletnx"


def layout(kind: str, root: Path, files: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run([sys.executable, "-B", TOOL, kind, "--root", root, "--layout", *files],
                          text=True, capture_output=True)


class LayoutTest(unittest.TestCase):
    def compare(self, kind: str, count: int, root: Path, files: list[str]):
        expected = (RECORDED / f"{kind}_layout.txt").read_text().splitlines()
        self.assertEqual(len(expected), count)
        result = layout(kind, root, files)
        self.assertEqual(result.returncode, 0, result.stderr)
        diff = list(difflib.unified_diff(expected, result.stdout.splitlines(), "ScarletNX", "osgen"))
        self.assertFalse(diff, "\n".join(diff[:80]))

    def test_970_ipc_commands(self):
        self.compare("ipc", 970, RECORDED, sorted(f.name for f in RECORDED.glob("*.swipc")))

    def test_import_keeps_the_recorded_layouts(self):
        root = ROOT / "libs"
        files = sorted(f.relative_to(root).as_posix() for f in root.glob("os/service/**/*.swipc"))
        result = layout("ipc", root, files)
        self.assertEqual(result.returncode, 0, result.stderr)
        def shapes(lines):
            return Counter(line.rsplit("|", 1)[0] for line in lines.splitlines())

        expected = shapes((RECORDED / "ipc_layout.txt").read_text())
        self.assertFalse(expected - shapes(result.stdout))

    def test_124_svcs_both_abis(self):
        self.compare("svc", 124, RECORDED, ["hos.svc"])
        self.compare("svc", 124, ROOT / "libs", ["os/svc/hos.svc"])

    def test_domain_reply_capacity(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            file = root / "capacity.swipc"
            for size in (200, 201, 208):
                file.write_text(f"interface test::I {{ [0] Get() -> bytes<{size}> raw; }}\n")
                result = layout("ipc", root, [file.name])
                if size == 200:
                    self.assertEqual(result.returncode, 0, result.stderr)
                else:
                    self.assertEqual(result.returncode, 1)
                    self.assertIn("the reply takes", result.stderr)

    def test_bad_definitions(self):
        root = HERE / "refused"
        files = sorted(root.glob("*.swipc"))
        self.assertEqual(len(files), 31)
        for file in files:
            with self.subTest(file=file.name):
                result = layout("ipc", root, [file.name])
                self.assertEqual(result.returncode, 1)
                match = re.fullmatch(rf"{re.escape(file.name)}:([1-9]\d*): error: (\S.+)\n", result.stderr)
                self.assertIsNotNone(match, result.stderr)
                self.assertLessEqual(int(match[1]), len(file.read_text().splitlines()))


if __name__ == "__main__":
    unittest.main(verbosity=2)
