"""Writes the C++ of a .swipc file: a header with its types and interface classes, and a source with the tables."""

from swipc import (AUTO_SELECT, IN, MAX_VERSION, Argument, Command, Definitions, Disposition, File, Interface, Kind,
                   Protocol, Type)

IPC = "::lichii::os::ipc::"
HANDLE_CLASSES = {
    "event": "::lichii::os::Event",
    "process": "::lichii::os::Process",
    "session": IPC + "Session",
    "shared_memory": "::lichii::os::SharedMemory",
    "thread": "::lichii::os::Thread",
    "transfer_memory": "::lichii::os::TransferMemory",
}
LISTS = {"a": "Send", "b": "Receive", "x": "Pointer", "c": "ReceiveList"}
# What answers an undeclared command. Another name in @fallback(...) makes the class answer it itself.
FALLBACKS = {"": "Unimplemented", "stub_ok": "Unimplemented", "quiet_ok": "Succeed", "ipc_unknown": "Refuse"}


def split(name: str) -> tuple[str, str]:
    scope, _, last = name.rpartition("::")
    return "lichii" + ("::" + scope if scope else ""), last


def cpp_type(kind: Type) -> str:
    if kind.name:
        return "::lichii::" + kind.name
    match kind.kind:
        case Kind.INT:
            return f"{'i' if kind.signed else 'u'}{kind.size * 8}"
        case Kind.FLOAT:
            return f"f{kind.size * 8}"
        case Kind.BOOL:
            return IPC + "Bool8"
        case Kind.PID:
            return IPC + "ProcessId"
        case Kind.ARUID:
            return IPC + "AppletResourceUserId"
        case Kind.BYTES:
            return f"{IPC}Bytes<{kind.size:#x}{f', {kind.align}' if kind.align > 1 else ''}>"
        case Kind.ARRAY:
            return f"std::array<{cpp_type(kind.base)}, {kind.count:#x}>"
    raise AssertionError(kind.kind)


def argument_type(argument: Argument) -> str:
    """The type of a handler's parameter, without its reference."""
    kind = argument.type.resolved()
    match kind.kind:
        case Kind.BOOL:
            return "bool"
        case Kind.BUFFER:
            return f"{IPC}{'InBuffer' if kind.attributes & IN else 'OutBuffer'}<{cpp_type(kind.base)}>"
        case Kind.OBJECT:
            return f"std::shared_ptr<::lichii::{kind.interface}>"
        case Kind.HANDLE:
            return f"::lichii::os::Ref<{HANDLE_CLASSES.get(kind.handle_kind, '::lichii::os::KObject')}>"
    return cpp_type(argument.type)


def parameter(argument: Argument) -> str:
    text = argument_type(argument)
    if argument.out:
        return f"{text}& {argument.name}"
    by_reference = argument.type.resolved().kind in (Kind.BYTES, Kind.STRUCT, Kind.ARRAY)
    return f"const {text}& {argument.name}" if by_reference else f"{text} {argument.name}"


def emit_type(kind: Type) -> str:
    scope, name = split(kind.name)
    checks = [f"sizeof({name}) == {kind.size:#x}", f"alignof({name}) == {kind.align}"]
    equality = f"    bool operator==(const {name}&) const = default;\n"
    match kind.kind:
        case Kind.STRUCT:
            fields = "".join(f"    {cpp_type(f.type)} {f.name};\n" for f in kind.fields)
            text = f"struct {name} {{\n{fields}{equality}}};\n"
            checks += [f"offsetof({name}, {f.name}) == {f.offset:#x}" for f in kind.fields]
        case Kind.BYTES:
            alignment = f"alignas({kind.align}) " if kind.align > 1 else ""
            text = f"struct {alignment}{name} {{\n    std::array<u8, {kind.size:#x}> bytes;\n{equality}}};\n"
        case Kind.ARRAY:
            text = f"using {name} = std::array<{cpp_type(kind.base)}, {kind.count:#x}>;\n"
        case _:
            return f"namespace {scope} {{\nusing {name} = {cpp_type(kind.base)};\n}}\n"
    asserts = "".join(f"static_assert({check});\n" for check in checks)
    return f"namespace {scope} {{\n{text}{asserts}}}\n"


def fallback(interface: Interface) -> str:
    return FALLBACKS.get(interface.fallback, "Custom")


def emit_class(interface: Interface) -> str:
    scope, name = split(interface.name)
    served_as = f"// Served as {', '.join(interface.services)}.\n" if interface.services else ""
    lines = [f"namespace {scope} {{\n{served_as}class {name} : public {IPC}ServiceObject {{\npublic:",
             f"    static const {IPC}InterfaceInfo kInfo;",
             f"    const {IPC}InterfaceInfo& Info() const final {{ return kInfo; }}\n"]
    for command in interface.commands:
        if command.disposition is Disposition.SERVED:
            parameters = ", ".join(map(parameter, command.arguments))
            lines.append(f"    virtual Result {command.name}({parameters}) = 0; // {command.id}")
    if fallback(interface) == "Custom":
        lines.append(f"    Result AnswerUndeclared({IPC}Call& call) override = 0;")
    return "\n".join([*lines, "};\n}\n"])


def referenced(interfaces: list[Interface]) -> list[str]:
    return sorted({a.type.resolved().interface for i in interfaces for c in i.commands for a in c.arguments
                   if c.disposition is Disposition.SERVED and a.type.resolved().kind is Kind.OBJECT})


def emit_header(file: File) -> str:
    includes = "".join(f'#include "{used.path}.hpp"\n' for used in sorted(file.uses, key=lambda f: f.path))
    parts = [f"// Generated by tools/osgen from {file.path}. Edit that file instead.\n#pragma once\n\n"
             '#include <array>\n#include <cstddef>\n#include <memory>\n\n#include "os/ipc/service.hpp"\n'
             f"{includes}"]
    for scope in sorted({split(i.name)[0] for i in file.interfaces}):
        parts.append(f"namespace {scope} {{\nusing ::lichii::os::Result;\n}}\n")
    parts += [f"namespace {scope} {{\nclass {name};\n}}\n" for scope, name in map(split, referenced(file.interfaces))]
    parts += [emit_type(kind) for kind in file.types]
    parts += [emit_class(interface) for interface in file.interfaces]
    return "\n".join(parts)


def emit_invoker(interface: Interface, command: Command) -> str:
    name = split(interface.name)[1]
    lines = [f"Result {name}_{command.name}({IPC}ServiceObject& object, [[maybe_unused]] {IPC}Call& call) {{"]
    values = []
    for a in command.arguments:
        kind = a.type.resolved()
        text = argument_type(a)
        local = f"a_{a.name}"
        values.append(f"std::move({local})" if not a.out and kind.kind in (Kind.OBJECT, Kind.HANDLE) else local)
        if a.out:
            lines.append(f"    {text} {local}{{}};")
        elif kind.kind is Kind.PID:
            lines.append(f"    const {text} {local} = call.ClientId();")
        elif kind.kind is Kind.BUFFER:
            where = ", ".join(f"{IPC}BufferList::{LISTS[which]}, {index}" for which, index in a.lists)
            mapped = f"call.{'AutoSelectBuffer' if kind.attributes & AUTO_SELECT else 'Buffer'}({where})"
            lines.append(f"    const {text} {local}{{{mapped}{f', {kind.count:#x}' if kind.count else ''}}};")
        elif kind.kind is Kind.OBJECT:
            lines.append(f"    {text} {local};\n    if (!call.InObject({a.index}, {local})) {{\n"
                         "        return ::lichii::os::result::sf::kTargetObjectNotFound;\n    }")
        elif kind.kind is Kind.HANDLE:
            lines.append(f"    {text} {local};\n    if (!call.InHandle({a.index}, {local})) {{\n"
                         "        return ::lichii::os::result::svc::kInvalidHandle;\n    }")
        else:
            raw = cpp_type(a.type) if kind.kind is not Kind.BOOL else IPC + "Bool8"
            lines.append(f"    const {text} {local} = call.In<{raw}>({a.offset:#x}, {a.tipc_offset:#x});")
    called = f"static_cast<{name}&>(object).{command.name}({', '.join(values)})"
    outputs = [a for a in command.arguments if a.out]
    if not outputs:
        return "\n".join([*lines, f"    return {called};\n}}\n"])
    lines.append(f"    const Result result = {called};\n    if (!result.Ok()) {{\n        return result;\n    }}")
    for a in outputs:
        kind = a.type.resolved()
        if kind.kind is Kind.OBJECT:
            lines.append(f"    call.OutObject(std::move(a_{a.name}));")
        elif kind.kind is Kind.HANDLE:
            lines.append(f"    call.{'OutMove' if kind.move else 'OutCopy'}(std::move(a_{a.name}));")
        elif kind.kind is Kind.BOOL:
            lines.append(f"    call.Out({a.offset:#x}, {IPC}Bool8{{a_{a.name}}});")
        else:
            lines.append(f"    call.Out({a.offset:#x}, a_{a.name});")
    return "\n".join([*lines, "    return result;\n}\n"])


def emit_row(interface: Interface, command: Command) -> str:
    c, counts = command, command.counts
    fields = [f".id = {c.id}", f'.name = "{interface.name}::{c.name}"']
    if c.disposition is not Disposition.SERVED:
        fields.append(f".disposition = {IPC}Disposition::{c.disposition.value}")
    if c.protocol is not Protocol.ANY:
        fields.append(f".protocol = {IPC}ProtocolSet::{c.protocol.value}")
    if c.since:
        fields.append(f".since = {{{c.since >> 16}, {c.since >> 8 & 0xFF}, {c.since & 0xFF}}}")
    if c.until != MAX_VERSION:
        fields.append(f".until = {{{c.until >> 16}, {c.until >> 8 & 0xFF}, {c.until & 0xFF}}}")
    if c.ounce:
        fields.append(".switch2_only = true")
    if c.by_size:
        fields.append(".by_size = true")
    shape = {"process_id": c.pid, "send": counts["a"], "receive": counts["b"], "pointer": counts["x"],
             "copy_handles": c.copies_in, "objects": c.objects_in, "raw": c.raw_in, "raw_tipc": c.raw_in_tipc}
    reply = {"raw": c.raw_out, "copy_handles": c.copies_out, "move_handles": c.moves_out, "objects": c.objects_out}
    for name, values in (("in", shape), ("out", reply)):
        if any(values.values()):
            fields.append(f".{name} = {{{', '.join(f'.{key} = {value:#x}' for key, value in values.items() if value)}}}")
    if c.disposition is Disposition.SERVED:
        fields.append(f".invoke = &{split(interface.name)[1]}_{c.name}")
    return f"    {{{', '.join(fields)}}},\n"


def emit_table(interface: Interface) -> str:
    scope, name = split(interface.name)
    parts = [f"namespace {scope} {{\n"]
    served = [c for c in interface.commands if c.disposition is Disposition.SERVED]
    if interface.commands or interface.services:
        parts.append("namespace {\n")
        parts += [emit_invoker(interface, command) for command in served]
        if interface.commands:
            rows = "".join(emit_row(interface, command) for command in interface.commands)
            parts.append(f"constexpr {IPC}Command k{name}Commands[] = {{\n{rows}}};\n")
        if interface.services:
            names = ", ".join(f'"{service}"' for service in interface.services)
            parts.append(f"constexpr std::string_view k{name}Services[] = {{{names}}};\n")
        parts.append("} // namespace\n")
    parts.append(f"constinit const {IPC}InterfaceInfo {name}::kInfo{{\n    \"{interface.name}\", "
                 f"{f'k{name}Services' if interface.services else '{}'}, "
                 f"{f'k{name}Commands' if interface.commands else '{}'}, {IPC}Fallback::{fallback(interface)}}};\n}}\n")
    return "\n".join(parts)


def emit_source(file: File, definitions: Definitions) -> str:
    homes = {interface.name: interface.file for interface in definitions.interfaces}
    needed = {homes[name] for name in referenced(file.interfaces)} | {file}
    includes = "".join(f'#include "{used.path}.hpp"\n' for used in sorted(needed, key=lambda f: f.path))
    return "\n".join([f"// Generated by tools/osgen from {file.path}. Edit that file instead.\n#include <utility>\n\n"
                      f'{includes}#include "os/kernel/kernel.results.hpp"\n', *map(emit_table, file.interfaces)])


def emit_declared(definitions: Definitions) -> str:
    """Every interface that has a service name, so a service that nobody implements yet still has its commands' names."""
    served = [interface for interface in definitions.interfaces if interface.services]
    includes = "".join(f'#include "{path}.hpp"\n' for path in sorted({i.file.path for i in served}))
    rows = "".join(f"        &::lichii::{interface.name}::kInfo,\n" for interface in served)
    return ("// Generated by tools/osgen from every .swipc file.\n"
            f'#include "os/service/family.hpp"\n{includes}\nnamespace lichii::os::service {{\n\n'
            "std::span<const ipc::InterfaceInfo* const> DeclaredServices() {\n"
            f"    static constexpr const ipc::InterfaceInfo* kDeclared[] = {{\n{rows}    }};\n"
            "    return kDeclared;\n}\n\n} // namespace lichii::os::service\n")
