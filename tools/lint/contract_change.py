#!/usr/bin/env python3
"""A shared contract header changes only in its own pull request, titled "Contract: ...".

Adding a new contract header is free. Usage: contract_change.py --base REF --title TITLE
"""

import argparse
import json
import subprocess
import sys
from fnmatch import fnmatch
from pathlib import Path

CONTRACTS = json.loads((Path(__file__).parent / "layers.json").read_text())["contracts"]


def changed_contracts(root: Path, base: str) -> list[str]:
    diff = subprocess.run(
        ["git", "-C", str(root), "diff", "--name-status", "--no-renames", "--diff-filter=MD", f"{base}...HEAD"],
        capture_output=True, check=True, text=True).stdout
    paths = [line.split("\t", 1)[1] for line in diff.splitlines()]
    return [path for path in paths if any(fnmatch(path, pattern) for pattern in CONTRACTS)]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument("--base", required=True)
    parser.add_argument("--title", required=True)
    args = parser.parse_args()

    changed = changed_contracts(args.root, args.base)
    if not changed or args.title.startswith("Contract: "):
        return 0
    print("These contract headers are shared by other units:")
    print("\n".join(f"  {path}" for path in changed))
    print('Move the change to its own pull request with a title that starts with "Contract: ".')
    return 1


if __name__ == "__main__":
    sys.exit(main())
