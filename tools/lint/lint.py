#!/usr/bin/env python3
"""Check the rules in AGENTS.md that a compiler cannot. See RULES at the end.

Usage: lint.py [--root DIR]
"""

import argparse
import json
import re
import subprocess
import sys
from collections.abc import Iterator
from pathlib import Path, PurePosixPath
from typing import NamedTuple

LAYERS = json.loads((Path(__file__).parent / "layers.json").read_text())

CODE = {".c", ".cc", ".cpp", ".h", ".hpp", ".m", ".mm"}
SCANNED = CODE | {".in", ".kt", ".py", ".qml", ".sh", ".cmake"}
C_HEADERS = {"assert", "ctype", "errno", "float", "inttypes", "limits", "math", "setjmp", "stdalign", "stdarg",
             "stdbool", "stddef", "stdint", "stdio", "stdlib", "string", "time", "wchar"}

ASSERT_HEADER = "libs/base/assert.hpp"
ENVIRONMENT = "libs/base/environment.cpp"


class Finding(NamedTuple):
    path: str
    line: int
    rule: str
    message: str


class Tree:
    def __init__(self, root: Path):
        self.root = root
        listing = subprocess.run(
            ["git", "-C", str(root), "ls-files", "--cached", "--others", "--exclude-standard", "-z"],
            capture_output=True, check=True, text=True).stdout
        self.files = sorted(f for f in listing.split("\0") if f and (root / f).is_file())
        self._lines: dict[str, list[str]] = {}

    def lines(self, path: str) -> list[str]:
        if path not in self._lines:
            self._lines[path] = (self.root / path).read_text(errors="replace").splitlines()
        return self._lines[path]

    def code(self) -> Iterator[str]:
        """Our own C and C++. The probes test the compiler, not us."""
        for path in self.files:
            if PurePosixPath(path).suffix in CODE and not path.startswith("tests/cxx26/probes/"):
                yield path


def folder_of(path: str) -> str:
    """libs/os/ipc/wire.hpp -> os/ipc; apps/run/main.cpp -> apps/run."""
    return str(PurePosixPath(path.removeprefix("libs/")).parent)


def is_test(path: str) -> bool:
    return path.startswith("tests/") or ".test." in path or ".fuzz." in path


def matches(folder: str, pattern: str) -> bool:
    if pattern.endswith("/*"):
        return folder == pattern[:-2] or folder.startswith(pattern[:-1])
    return folder == pattern


def layer_of(folder: str) -> str | None:
    while folder != ".":
        if folder in LAYERS["layers"]:
            return folder
        folder = str(PurePosixPath(folder).parent)
    return None


def may_use(folder: str, target: str) -> bool:
    if target in (folder, "base"):
        return True
    layer = layer_of(folder)
    return layer is not None and any(matches(target, p) for p in LAYERS["layers"][layer])


def includes(tree: Tree) -> Iterator[Finding]:
    folders = {folder_of(f) for f in tree.files if f.startswith(("libs/", "apps/"))}
    for path in tree.code():
        folder = folder_of(path)
        for number, line in enumerate(tree.lines(path), 1):
            found = re.match(r'\s*#\s*(?:include|import)\s*([<"])([^>"]+)[>"]', line)
            if not found:
                continue
            quoted, header = found[1] == '"', found[2]
            target = str(PurePosixPath(header).parent)

            if quoted and target in folders and target != ".":
                if not is_test(path) and not may_use(folder, target):
                    yield Finding(path, number, "layers", f"{folder} may not include {target}")
                continue
            if quoted and header.endswith((".moc", ".inc")):
                continue

            external = next((name for name, e in LAYERS["externals"].items() if re.search(e["headers"], header)), None)
            if external:
                allowed = LAYERS["externals"][external]["allowed"]
                if not any(matches(folder, p) for p in allowed) and not (is_test(path) and "tests" in allowed):
                    yield Finding(path, number, "layers", f"{folder} may not include {external} ({header})")
            elif quoted:
                yield Finding(path, number, "layers", f'"{header}" is not a path below libs/')
            elif "/" in header or ("." in header and header.removesuffix(".h") not in C_HEADERS):
                yield Finding(path, number, "layers", f"<{header}> belongs to nothing in tools/lint/layers.json")


def targets(tree: Tree) -> Iterator[Finding]:
    owned = {str(PurePosixPath(f).parent) for f in tree.files if PurePosixPath(f).name == "CMakeLists.txt"}
    for path in tree.code():
        parent = str(PurePosixPath(path).parent)
        if parent not in owned:
            yield Finding(path, 1, "targets", f"{parent} has no CMakeLists.txt, so nothing builds this file")
        elif PurePosixPath(path).suffix not in {".h", ".hpp"}:
            listed = "\n".join(tree.lines(f"{parent}/CMakeLists.txt"))
            if not re.search(rf"(?<![\w./-]){re.escape(PurePosixPath(path).name)}(?![\w./-])", listed):
                yield Finding(path, 1, "targets", f"not listed in {parent}/CMakeLists.txt, so nothing builds it")

    for path in tree.files:
        if not re.fullmatch(r"libs/.+/CMakeLists\.txt", path):
            continue
        folder = folder_of(path)
        text = re.sub(r"#.*", "", "\n".join(tree.lines(path)))
        if "lichii_library(" not in text:
            yield Finding(path, 1, "targets", "has no lichii_library() call")
        for call in re.finditer(r"lichii_library\(([^)]*)\)", text):
            deps = re.search(r"\bDEPS\b((?:\s+(?!SOURCES\b|LINK\b|FRONTEND\b)\S+)*)", call[1])
            for dep in deps[1].split() if deps else []:
                if not may_use(folder, dep):
                    line = text[:call.start()].count("\n") + 1
                    yield Finding(path, line, "layers", f"{folder} may not depend on {dep}")


def macros(tree: Tree) -> Iterator[Finding]:
    for path in tree.code():
        lines = tree.lines(path)
        directives = [(n, m[1], m[2]) for n, line in enumerate(lines, 1)
                      if (m := re.match(r"\s*#\s*(define|undef|if|ifdef|ifndef|elif|elifdef|elifndef)\b\s*(.*)", line))]
        guard = None
        if path.endswith(".h") and len(directives) > 1 and directives[0][1] == "ifndef":
            name = directives[0][2].strip()
            if directives[1][1] == "define" and directives[1][2].strip() == name:
                guard = name
        platform = path.startswith("libs/host/")
        for number, directive, rest in directives:
            if guard and rest.strip() == guard:
                continue
            if directive in ("define", "undef"):
                if path != ASSERT_HEADER:
                    yield Finding(path, number, "macros", f"macros are allowed only in {ASSERT_HEADER}")
            elif rest.strip() != "__cplusplus" and not platform:
                yield Finding(path, number, "macros",
                              "platform checks belong in libs/host; elsewhere pick the source file in CMake")


def title_ids(tree: Tree) -> Iterator[Finding]:
    # 0100000000xxxxxx are the console's own programs, the same on every console.
    title = re.compile(r"(?<![0-9A-Fa-f])0[14]00(?!000000)[0-9A-Fa-f]{12}(?![0-9A-Fa-f])")
    for path in tree.files:
        if PurePosixPath(path).suffix in SCANNED and not path.startswith(("data/profiles/", "tools/lint/")):
            for number, line in enumerate(tree.lines(path), 1):
                if found := title.search(line.replace("'", "").replace("_", "")):
                    yield Finding(path, number, "title-ids", f"{found[0]}: per-game data belongs in data/profiles")


def environment(tree: Tree) -> Iterator[Finding]:
    call = re.compile(r"\b(_?w?(?:secure_)?getenv(?:_s)?|GetEnvironmentVariable[AW]?|qgetenv|qEnvironmentVariable\w*)\s*\(")
    for path in tree.code():
        if path != ENVIRONMENT:
            for number, line in enumerate(tree.lines(path), 1):
                if found := call.search(line):
                    yield Finding(path, number, "environment", f"{found[1]}: use a setting, or read it in {ENVIRONMENT}")


def comments(tree: Tree) -> Iterator[Finding]:
    unfinished = re.compile(r"(//|/\*|^\s*\*).*(\b(TODO|FIXME|XXX|HACK)\b|\b(stubbed|not implemented|unimplemented)\b)", re.I)
    for path in tree.code():
        start, text = 0, ""
        lines = tree.lines(path)
        block = False
        for number, line in enumerate([*lines, ""], 1):
            if unfinished.search(line):
                yield Finding(path, number, "unfinished",
                              "report missing behaviour with lichii::Unimplemented(name), not with a comment")
            comment = block or line.lstrip().startswith(("//", "/*"))
            if comment:
                start, text = start or number, text + line
                block = (block or "/*" in line) and "*/" not in line
                continue
            if start and number - start > 2 and not re.search("Copyright|SPDX-", text):
                yield Finding(path, start, "comments", "at most two lines: hardware facts and sources only")
            start, text = 0, ""


RULES = {
    "layers": includes,
    "targets": targets,
    "macros": macros,
    "title-ids": title_ids,
    "environment": environment,
    "comments": comments,
}


def check(root: Path) -> list[Finding]:
    tree = Tree(root)
    return sorted(finding for rule in RULES.values() for finding in rule(tree))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    findings = check(parser.parse_args().root)
    for finding in findings:
        print(f"{finding.path}:{finding.line}: [{finding.rule}] {finding.message}")
    print(f"{len(findings)} problems")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
