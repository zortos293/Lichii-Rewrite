#!/usr/bin/env python3
"""Record ScarletNX's own layout of its definitions, for layout_test.py.

Builds ScarletNX's swipc and svcgen from a checkout, runs them on its definitions and reads the layout back out of
the C they write. Usage: record_scarletnx.py SCARLETNX_CHECKOUT
"""

import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
COMMIT = "e1ceb819bd2b48d11322bafc7852584c6c0a5c84"


def run(*arguments: object) -> str:
    return subprocess.run([str(a) for a in arguments], check=True, capture_output=True, text=True).stdout


def unpacked(function: str, body: str) -> tuple[int, list[str]]:
    """The raw size out, and where the unpacker of one command finds and puts each argument."""
    out = int(re.search(r"c->out_size = (0x[0-9a-f]+);", body)[1], 16) if "c->out_size" in body else 0
    found = [f"<{name}=pid" for name in re.findall(r"a_(\w+) = c->has_pid \? c->pid : 0;", body)]
    for tipc, cmif, name in re.findall(r"ipc_in\(c, (?:c->tipc \? (0x[0-9a-f]+) : )?(0x[0-9a-f]+), &?a_(\w+),", body):
        found.append(f"<{name}@{int(cmif, 16):#x}/{int(tipc or cmif, 16):#x}")
    for offset, name in re.findall(r"ipc_out\(c, (0x[0-9a-f]+), &?a_(\w+),", body):
        found.append(f">{name}@{int(offset, 16):#x}")
    sizes = dict(re.findall(r"if \(a_(\w+)\.size > (0x[0-9a-f]+)\)", body))
    for name, first, i, second, j in re.findall(
            r"a_(\w+) = ipc_buf_auto\(c->(\w), c->n\w, (\d+), c->(\w), c->n\w, (\d+)\);", body):
        found.append(f"<{name}={first}{i}/{second}{j}" + (f"+{sizes[name]}" if name in sizes else ""))
    for name, which, i in re.findall(r"a_(\w+) = ipc_buf\(c->(\w), c->n\w, (\d+)\);", body):
        found.append(f"<{name}={which}{i}" + (f"+{sizes[name]}" if name in sizes else ""))
    found += [f"<{name}=object{i}" for name, i in re.findall(r"a_(\w+) = ipc_in_obj\(c, (\d+)\);", body)]
    found += [f"<{name}=handle{i}" for name, i in re.findall(r"a_(\w+) = (\d+) < c->ncopy", body)]
    found += [f">{name}=object" for name in re.findall(r"out_obj\(c, a_(\w+)\);", body)]
    found += [f">{name}={what}" for what, name in re.findall(r"out_(copy|move)_h\(c, a_(\w+)\);", body)]
    declared = len(re.findall(r"^    [\w*]+ a_\w+(?:\[\d+\])?(?: = \w+)?;$", body, re.M))
    if declared != len(found):
        sys.exit(f"{function}: {declared} arguments declared, {len(found)} understood")
    return out, found


def commands(code: str) -> list[str]:
    interfaces = re.findall(r"/\* =+ (\S+) \*/\n(.*?)(?=\n/\* =====|\Z)", code, re.S)
    lines = []
    for name, text in interfaces:
        unpackers = dict(re.findall(r"\nstatic int \w+__(\d+)\(SvcObj\* self, IpcCtx\* c\) \{\n(.*?)\n\}\n", text, re.S))
        for case in re.split(r"\n        case ", text)[1:]:
            number = case[:case.index(":")]
            objects = re.search(r"ipc_objects\(c, (\d+)\)", case)[1]
            pid, a, b, x, copies, raw, tipc = re.search(
                r"ipc_counts\(c, (\d+), (\d+), (\d+), (\d+), (\d+), (0x[0-9a-f]+), (0x[0-9a-f]+)\)", case).groups()
            out, arguments = 0, []
            if number in unpackers:
                out, arguments = unpacked(f"{name} {number}", unpackers[number])
            elif stub := re.search(r"c->out_size = (0x[0-9a-f]+);", case):
                out = int(stub[1], 16)
            lines.append(f"{name}|{number}|{pid} {a} {b} {x} {copies} {objects}|{raw} {tipc} {out:#x}|"
                         + " ".join(sorted(arguments)) + "\n")
    return lines


def main() -> None:
    root = Path(sys.argv[1])
    if (head := run("git", "-C", root, "rev-parse", "HEAD").strip()) != COMMIT:
        sys.exit(f"{root} is at {head}, expected {COMMIT}")
    listed = re.findall(r"hle/services/[a-z_/]+\.swipc", (root / "src/nx/CMakeLists.txt").read_text())
    files = list(dict.fromkeys(listed))
    with tempfile.TemporaryDirectory() as temporary:
        out = Path(temporary)
        for tool in ("swipc", "svcgen"):
            run("cc", "-std=c2x", "-O1", "-w", root / f"tools/{tool}/{tool}.c", "-o", out / tool)
        for file in files:
            (out / file).parent.mkdir(parents=True, exist_ok=True)
        run(out / "swipc", "--root", root / "src/nx", "--out", out, *files)
        lines = [line for file in files for line in commands((out / f"{file}.inc").read_text())]
        svcs = run(out / "svcgen", "--layout", root / "src/nx/hle/svc/hos.svc")
    (HERE / "scarletnx/ipc_layout.txt").write_text("".join(sorted(lines)))
    (HERE / "scarletnx/svc_layout.txt").write_text(svcs)
    for file in files:
        (HERE / "scarletnx" / Path(file).name).write_text((root / "src/nx" / file).read_text())
    (HERE / "scarletnx/hos.svc").write_text((root / "src/nx/hle/svc/hos.svc").read_text())
    print(f"{len(lines)} commands, {len(svcs.splitlines())} SVCs")


if __name__ == "__main__":
    main()
