"""Check the current fake launcher without calling it guest execution."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile


with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    (root / "synthetic.bin").write_bytes(b"synthetic, not an NRO")
    subprocess.run([*sys.argv[1:], "--frames", "1", "--result", "session.json", "synthetic.bin"],
                   check=True, cwd=root, timeout=90)
    session = json.loads((root / "session.json").read_text(encoding="utf-8"))
    if session["core"] != "fake" or session["exit_code"] or session["frames"] < 1:
        sys.exit("expected one successful synthetic frame from the fake core")
    print("Fake launcher probe only. No guest executed.")
