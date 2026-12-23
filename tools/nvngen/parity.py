#!/usr/bin/env python3
"""Compare both compiled header layouts with ScarletNX's generated C adapter reads."""

import re
import subprocess
import sys
import tempfile
from pathlib import Path


def reference_reads(line, bits):
    line = re.sub(r"\(\(u64\)arm->r\[(\d+)] \| \(u64\)arm->r\[\d+] << 32\)", r"Pair(\1)", line)
    line = re.sub(r"(?:arm->r|c->x)\[(\d+)]", r"core[\1]", line)
    line = re.sub(r"hook_(?:a32_s|f32)\(\w+, (\d+)\)", r"fp[\1]", line)
    line = re.sub(r"hook_a32_word\(arm, (\d+)\)", r"Load<u32>(\1)", line)
    line = re.sub(r"hook_a32_dword\(arm, (\d+)\)", r"Load<u64>(\1)", line)
    line = re.sub(r"hook_stack_(\w+)\(c, (\d+)\)", lambda m: f"Load<{m[1]}>({8 * int(m[2])})", line)
    line = line.replace("0xFF", "0xff").replace("(i64)(i32)", "(i32)")
    if bits == 32:
        line = re.sub(r"\(u64\)(?=core|Load<u32>)", "(u32)", line)
    else:
        line = re.sub(r"(^|, )core", r"\1(u64)core", line)
    return line


def result_register(line):
    if "hook_a32_set_r01" in line or "c->x[0] = (u64)" in line:
        return "64"
    if "hook_set_f32" in line or "hook_a32_set_s0" in line:
        return "f32"
    if "[0] = (u32)" in line:
        return "32"
    return "void"


def reference(table, bits):
    # hookgen emits adapters in symbol order, including aliases that share a C handler.
    names = re.findall(r"/\* nvn(\w+), any version \*/", table)
    stem = "fn" if bits == 64 else "a32"
    adapters = re.findall(rf"static void nvn_{stem}_(\d+)\(.*\n.*\n(.*);", table)
    layouts = {}
    for index, line in adapters:
        args = line.split("nvn_", 1)[1].split("(c, ", 1)[1]
        depth = 0
        for i, ch in enumerate(args):
            depth += (ch == "(") - (ch == ")")
            if depth < 0:
                layouts[names[int(index)]] = result_register(line), reference_reads(args[:i], bits)
                break
    # src/nx/gpu/nvn/nvn_loader.c:326,238 and :398,374 wrap these two routes by hand.
    layouts["BootstrapLoader"] = str(bits), f"(u{bits})core[0]"
    layouts["DeviceGetProcAddress"] = str(bits), f"(u{bits})core[0], (u{bits})core[1]"
    return layouts


def generated(header, bits):
    def scalar(t):
        if t.startswith("Ptr<"):
            return f"u{bits}"
        if t.startswith("NVN"):
            return "i32"
        return t

    def cast(match):
        t, value = match.groups()
        return value if t == "f32" else f"({scalar(t)}){value}"

    body = header.split(f"namespace a{bits} {{")[1].split("namespace ")[0]
    layouts = {}
    pattern = r"struct (\w+) \{[^}]+using Signature = ([^(]+)\([^}]+decoded = \{([^}]+)};"
    for name, result, args in re.findall(pattern, body):
        reads = re.sub(r"static_cast<([^()]+)>\((frame\.[^,]+?)\)(?=, |$)", cast, args)
        register = {"void": "void", "f32": "f32", "i64": "64", "u64": "64"}.get(scalar(result), "32")
        layouts[name] = register, reads.replace("frame.", "")
    return layouts


def main(executable, src, header):
    with tempfile.TemporaryDirectory() as tmp:
        output = Path(tmp) / "nvn.inc"
        subprocess.run([executable, "--prefix", "nvn", "--a32", "-I", src,
                        "--header", Path(tmp) / "nvn.h", "--out", output,
                        src / "nx/gpu/nvn/nvn.hook"], check=True)
        table = output.read_text()
    for bits in (64, 32):
        expected = reference(table, bits)
        actual = generated(header.read_text(), bits)
        if len(expected) != 677 or actual.keys() != expected.keys():
            raise ValueError(f"A{bits}: {len(expected)} reference bindings; "
                             f"symbol mismatch: {actual.keys() ^ expected.keys()}")
        for name, reads in expected.items():
            if actual[name] != reads:
                raise ValueError(f"A{bits} nvn{name}: {actual[name]} != {reads}")
        print(f"A{bits}: {len(actual)} argument layouts match ScarletNX")


if __name__ == "__main__":
    main(*map(Path, sys.argv[1:]))
