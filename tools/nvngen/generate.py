#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
"""Generate guest bindings from ScarletNX's unchanged nvn.hook, not its C headers.

Source: https://github.com/scarletnx/ScarletNX/tree/e1ceb819bd2b48d11322bafc7852584c6c0a5c84
ABI: tools/hookgen/hookgen.c. The two routes use src/nx/gpu/nvn/nvn_loader.c and nvn.h.
"""

import re
import sys
from pathlib import Path


ROUTES = {
    "nvnBootstrapLoader": "(const char* name) -> PFNNVNGENERICFUNCPTRPROC",
    "nvnDeviceGetProcAddress": "(const NVNdevice* d, const char* name) -> PFNNVNGENERICFUNCPTRPROC",
}


def parse(spec):
    hooks = {}
    for number, line in enumerate(spec.read_text().splitlines(), 1):
        line = line.partition("#")[0].strip()
        if not line or line.startswith(("include ", "family ")):
            continue
        if line.startswith("route "):
            name = line.removeprefix("route ")
            line = "hook " + name + ROUTES[name]
        match = re.fullmatch(r"hook nvn(\w+)\((.*)\)(?: -> ([\w* ]+?))?(?: = \w+)?", line)
        if not match or match[1] in hooks:
            raise ValueError(f"{spec}:{number}: invalid or repeated declaration: {line}")
        name, arguments, result = match.groups()
        hooks[name] = ([arg.rsplit(" ", 1) for arg in arguments.split(", ")], result or "void")
    return dict(sorted(hooks.items()))


def pointer_alias(t):
    return t.startswith("PFNNVN") or t == "NVNnativeWindow"


def cpp_type(t, bits):
    if t.endswith("*"):
        return f"Ptr<{cpp_type(t[:-1], bits)}>"
    if t.endswith(" const"):
        return "const " + cpp_type(t[:-6], bits)
    if pointer_alias(t):
        return f"Ptr<{t}>"
    return {"addr": "Ptr<void>", "usize": f"u{bits}", "isize": f"i{bits}"}.get(t, t)


def decode(args, bits):
    core = fp = stack = 0
    reads = []
    for t, _ in args:
        wide = t in ("i64", "u64")
        if t == "f32" and fp < (16 if bits == 32 else 8):
            reads.append(f"frame.fp[{fp}]")
            fp += 1
            continue
        pair = bits == 32 and wide
        if pair:
            core += core % 2
        if t != "f32" and core < (4 if bits == 32 else 8):
            source = f"frame.Pair({core})" if pair else f"frame.core[{core}]"
            core += 2 if pair else 1
        else:
            size = 8 if wide or bits == 64 else 4
            stack += -stack % size
            load = "f32" if t == "f32" else f"u{size * 8}"
            source = f"frame.Load<{load}>({stack})"
            stack += size
        ty = cpp_type(t, bits)
        if ty == "bool":
            reads.append(f"({source} & 0xff) != 0")
        else:
            reads.append(f"static_cast<{ty}>({source})")
    return reads, stack


def generate(hooks):
    yield """// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
#pragma once
#include "gpu/nvn/api/abi.hpp"
namespace lichii::gpu::nvn {
enum class Function : u16 {"""
    yield ",\n".join(hooks) + "\n};"
    yield f"inline constexpr std::array<std::string_view, {len(hooks)}> kNames = {{"
    yield ",\n".join(f'"nvn{name}"' for name in hooks) + "\n};"
    types = {t for args, ret in hooks.values() for t in [ret, *(t for t, _ in args)]}
    tags = set(re.findall(r"(?:NVN|PFNNVN)\w+", " ".join(types)))
    for tag in sorted(tags):
        if tag in types and not pointer_alias(tag):
            yield f"enum class {tag} : i32;"
        else:
            yield f"struct {tag};"
    for bits in (64, 32):
        yield f"namespace a{bits} {{"
        yield f"template<class T> using Ptr = GuestPointer<u{bits}, T>;"
        for name, (args, ret) in hooks.items():
            reads, stack = decode(args, bits)
            params = ", ".join(cpp_type(t, bits) for t, _ in args)
            yield f"struct {name} {{"
            yield f"    static constexpr auto kFunction = Function::{name};"
            yield f"    using Signature = {cpp_type(ret, bits)}({params});"
            for t, field in args:
                yield f"    {cpp_type(t, bits)} {field};"
            yield f"    [[nodiscard]] static bool Decode(const Frame<u{bits}>& frame, {name}& decoded) {{"
            if stack:
                yield f"        if (frame.stack.size() < {stack}) return false;"
            yield "        decoded = {" + ", ".join(reads) + "};"
            yield "        return true;\n    }\n};"
        yield "}"
    yield "}"


if __name__ == "__main__":
    spec, output = map(Path, sys.argv[1:])
    header = "\n".join(generate(parse(spec))) + "\n"
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(header)
