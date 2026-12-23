# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project
# Ported from ScarletNX tools/svcgen/svcgen.c at e1ceb819bd2b48d11322bafc7852584c6c0a5c84, which ports the register
# allocation of Eden's tools/svc_generator.py.
"""Reads hos.svc and works out each SVC's registers in both ABIs."""

import re
from dataclasses import dataclass, field
from pathlib import Path

from common import KEYWORDS, DefinitionError, read

COUNT = 0x100
REGISTERS = 8
ABIS = (64, 32)
FLAGS = ("stub", "quiet", "nowarn")
UNSUPPORTED = "-"


@dataclass(eq=False)
class SvcType:
    name: str
    sizes: dict[int, int]
    cpp: str  # UNSUPPORTED for a structure that no handler takes


@dataclass(eq=False)
class SvcArgument:
    type: SvcType
    name: str
    out: bool  # leaves in a register. An output named out_* without a * is an address, so it goes in
    registers: dict[int, list[int]] = field(default_factory=dict)


@dataclass(eq=False)
class Svc:
    line: int
    number: int
    flags: set[str]
    returns: SvcType
    name: str
    arguments: list[SvcArgument]
    return_registers: dict[int, list[int]] = field(default_factory=dict)


class Allocator:
    """AAPCS64: eight 8-byte registers, all parameters. AAPCS32: eight 4-byte ones, four of them parameters, and
    after those the first free one."""

    def __init__(self, abi: int):
        self.width = abi // 8
        self.parameters = 8 if abi == 64 else 4
        self.used: set[int] = set()
        self.next = 0

    def one(self) -> int:
        if self.next < self.parameters:
            register = self.next
            self.next += 1
        else:
            free = [i for i in range(REGISTERS) if i not in self.used]
            if not free:
                raise ValueError("no registers left")
            register = free[0]
        if register in self.used:
            raise ValueError(f"register {register} is used twice")
        self.used.add(register)
        return register

    def take(self, size: int, aligned: bool) -> list[int]:
        if size > self.width and aligned:
            self.next += self.next % 2
        return [self.one() for _ in range(max(1, -(-size // self.width)))]


def lay_out(svc: Svc, abi: int) -> None:
    goes_in = Allocator(abi)
    for argument in svc.arguments:
        if argument.out:
            goes_in.next += 1
        else:
            argument.registers[abi] = goes_in.take(argument.type.sizes[abi], aligned=True)
    goes_out = Allocator(abi)
    size = svc.returns.sizes[abi]
    svc.return_registers[abi] = goes_out.take(size, aligned=False) if size else []
    for argument in svc.arguments:
        if argument.out:
            argument.registers[abi] = goes_out.take(argument.type.sizes[abi], aligned=False)


class SvcParser:
    TYPE = re.compile(r"type\s+(\w+)\s+(\d+)\s+(\d+)\s+(-|[\w:]+)")
    SVC = re.compile(r"(0x[0-9A-Fa-f]+)\s+((?:\w+\s+)*)(\w+)\s+(\w+)\s*\(([^)]*)\)\s*;")
    ARGUMENT = re.compile(r"\s*(\w+)\s*(\*?)\s*(\w+)\s*")

    def __init__(self, path: str):
        self.path = path
        self.types: dict[str, SvcType] = {}
        self.svcs: dict[int, Svc] = {}
        self.line = 0

    def fail(self, reason: str):
        raise DefinitionError(self.path, self.line, reason)

    def type(self, name: str) -> SvcType:
        if name not in self.types:
            self.fail(f"unknown type {name}")
        return self.types[name]

    def parse_type(self, text: str) -> None:
        found = self.TYPE.fullmatch(text)
        if not found:
            self.fail("expected: type NAME SIZE32 SIZE64 CPP_TYPE")
        name, sizes = found[1], {32: int(found[2]), 64: int(found[3])}
        if name in self.types:
            self.fail(f"type {name} is defined twice")
        if any(size > REGISTERS * abi // 8 for abi, size in sizes.items()):
            self.fail(f"type {name} is larger than the eight registers")
        self.types[name] = SvcType(name, sizes, found[4])

    def parse_argument(self, text: str) -> SvcArgument:
        found = self.ARGUMENT.fullmatch(text)
        if not found:
            self.fail(f"expected TYPE NAME, found '{text.strip()}'")
        kind, pointer, name = self.type(found[1]), bool(found[2]), found[3]
        if name in KEYWORDS:
            self.fail(f"argument {name}: a C or C++ keyword")
        named_out = name == "out" or name.startswith("out_")
        if pointer and not named_out:
            self.fail(f"{name} is passed by pointer, but isn't named as an output")
        return SvcArgument(kind, name, pointer)

    def parse_svc(self, text: str) -> None:
        found = self.SVC.fullmatch(text)
        if not found:
            self.fail("expected: NUMBER [FLAGS] RETURN_TYPE NAME(TYPE NAME, ...);")
        number, flags = int(found[1], 16), found[2].split()
        if number >= COUNT:
            self.fail(f"SVC {number:#x} is past the table's {COUNT:#x}")
        if number in self.svcs:
            self.fail(f"SVC {number:#04x} is declared on line {self.svcs[number].line} already")
        if unknown := [flag for flag in flags if flag not in FLAGS]:
            self.fail(f"unknown flag {unknown[0]}: it is one of {', '.join(FLAGS)}")
        name = found[4]
        if any(other.name == name for other in self.svcs.values()):
            self.fail(f"SVC {name} is declared twice")
        arguments = [self.parse_argument(part) for part in found[5].split(",")] if found[5].strip() else []
        names = [argument.name for argument in arguments]
        if len(set(names)) != len(names):
            self.fail(f"{name}: two arguments have one name")
        svc = Svc(self.line, number, set(flags), self.type(found[3]), name, arguments)
        if "stub" not in svc.flags:
            for kind in [svc.returns, *(argument.type for argument in arguments)]:
                if kind.cpp == UNSUPPORTED:
                    self.fail(f"{name}: {kind.name} is a structure that no handler takes yet")
        for abi in ABIS:
            try:
                lay_out(svc, abi)
            except ValueError as error:
                self.fail(f"{name}: {error} in the {abi}-bit ABI")
        self.svcs[number] = svc

    def parse(self, text: str) -> list[Svc]:
        for self.line, raw in enumerate(text.splitlines(), 1):
            line = raw.split("#", 1)[0].strip()
            if line.startswith("type "):
                self.parse_type(line)
            elif line[:1].isdigit():
                self.parse_svc(line)
            elif line:
                self.fail("expected a type, an SVC or a comment")
        return [self.svcs[number] for number in sorted(self.svcs)]


def parse(root: Path, path: str) -> list[Svc]:
    return SvcParser(path).parse(read(root / path))


def layout(svcs: list[Svc]) -> str:
    """ScarletNX's svcgen --layout: NUMBER INPUTS>OUTPUTS NAME, each value's 64-bit register, a colon, its 32-bit."""
    def registers(of: dict[int, list[int]]) -> str:
        return ":".join("+".join(map(str, of[abi])) for abi in ABIS)

    lines = []
    for svc in svcs:
        inputs = [registers(a.registers) for a in svc.arguments if not a.out]
        outputs = [registers(svc.return_registers)] if svc.returns.sizes[64] else []
        outputs += [registers(a.registers) for a in svc.arguments if a.out]
        stub = " (stub)" if "stub" in svc.flags else ""
        lines.append(f"{svc.number:02x} {' '.join(inputs)}>{' '.join(outputs)} {svc.name}{stub}\n")
    return "".join(lines)


# ---------------------------------------------------------------------- C++

HEADER = """\
// Generated by tools/osgen from {source}. Edit that file instead.
#pragma once

#include <string_view>

#include "os/svc/svc.hpp"

namespace lichii::os::svc {{

// The kernel's side of every SVC. A class overrides the ones it answers. The rest report themselves by name and
// answer svc::kNotImplemented. Outputs arrive zeroed and always reach the guest, also when the call fails.
class SvcHandlers {{
public:
    virtual ~SvcHandlers() = default;

{methods}
}};

extern const SvcTable kTable64;
extern const SvcTable kTable32;

// Empty for a number that is no SVC.
extern const std::array<SvcInfo, kSvcCount> kSvcInfo;

}} // namespace lichii::os::svc
"""

SOURCE = """\
// Generated by tools/osgen from {source}. Edit that file instead.
#include "{header}"

#include "os/svc/registers.hpp"

namespace lichii::os::svc {{

{defaults}
namespace {{

{wrappers}
constexpr SvcTable MakeTable64() {{
    SvcTable table;
    table.fill(&AnswerNotImplemented);
{table64}    return table;
}}

constexpr SvcTable MakeTable32() {{
    SvcTable table;
    table.fill(&AnswerNotImplemented);
{table32}    return table;
}}

constexpr std::array<SvcInfo, kSvcCount> MakeInfo() {{
    std::array<SvcInfo, kSvcCount> info{{}};
{info}    return info;
}}

}} // namespace

constinit const SvcTable kTable64 = MakeTable64();
constinit const SvcTable kTable32 = MakeTable32();
constinit const std::array<SvcInfo, kSvcCount> kSvcInfo = MakeInfo();

}} // namespace lichii::os::svc
"""


def signature(svc: Svc, owner: str = "", named: bool = True) -> str:
    parameters = ["Thread& thread" if named else "Thread&"]
    for argument in svc.arguments:
        parameters.append(f"{argument.type.cpp}{'&' if argument.out else ''}" + (f" {argument.name}" if named else ""))
    return f"{svc.returns.cpp} {owner}{svc.name}({', '.join(parameters)})"


def wrapper(svc: Svc, abi: int) -> str:
    lines = [f"void {svc.name}{abi}(SvcHandlers& handlers, Thread& thread, u32, [[maybe_unused]] SvcRegisters r) {{"]
    lines += [f"    {a.type.cpp} {a.name}{{}};" for a in svc.arguments if a.out]
    values = ["thread"]
    for argument in svc.arguments:
        registers = "".join(f", static_cast<u32>(r[{i}])" if abi == 32 else f", r[{i}]"
                            for i in argument.registers[abi])
        values.append(argument.name if argument.out else f"FromRegisters<{argument.type.cpp}>({registers[2:]})")
    call = f"handlers.{svc.name}({', '.join(values)});"
    width = "u64" if abi == 64 else "u32"

    def store(value: str, registers: list[int]) -> list[str]:
        shifts = [f", {i * abi}" if i else "" for i in range(len(registers))]
        return [f"    r[{register}] = ToRegister<{width}>({value}{shift});"
                for register, shift in zip(registers, shifts, strict=True)]

    if svc.return_registers[abi]:
        lines.append(f"    const {svc.returns.cpp} returned = {call}")
        lines += store("returned", svc.return_registers[abi])
    else:
        lines.append(f"    {call}")
    for argument in svc.arguments:
        if argument.out:
            lines += store(argument.name, argument.registers[abi])
    return "\n".join([*lines, "}\n"])


def emit(svcs: list[Svc], source: str, header: str) -> tuple[str, str]:
    served = [svc for svc in svcs if "stub" not in svc.flags]
    methods = "\n".join(f"    virtual {signature(svc)}; // {svc.number:#04x}" for svc in served)
    defaults = []
    for svc in served:
        body = f'    Unimplemented("svc::{svc.name}");\n'
        if svc.returns.cpp != "void":
            body += f"    return {'result::svc::kNotImplemented' if svc.returns.cpp == 'Result' else '{}'};\n"
        defaults.append(f"{signature(svc, 'SvcHandlers::', named=False)} {{\n{body}}}\n")
    tables = {abi: "".join(f"    table[{svc.number:#04x}] = &{svc.name}{abi};\n" for svc in served) for abi in ABIS}
    info = "".join(f'    info[{svc.number:#04x}] = {{"svc::{svc.name}", {str("quiet" in svc.flags).lower()}, '
                   f'{str("nowarn" in svc.flags or svc.returns.cpp != "Result").lower()}}};\n' for svc in svcs)
    return HEADER.format(source=source, methods=methods), SOURCE.format(
        source=source, header=header, defaults="\n".join(defaults),
        wrappers="\n".join(wrapper(svc, abi) for abi in ABIS for svc in served),
        table64=tables[64], table32=tables[32], info=info)
