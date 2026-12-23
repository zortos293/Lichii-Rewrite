# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
# Ported from ScarletNX tools/swipc/swipc.c at e1ceb819bd2b48d11322bafc7852584c6c0a5c84.
"""Reads .swipc definitions and lays out every command. tools/osgen/README.md describes the language."""

import enum
import re
from dataclasses import dataclass, field
from graphlib import CycleError, TopologicalSorter
from pathlib import Path

from common import KEYWORDS, DefinitionError, read

MESSAGE_SIZE = 0x100
MAX_NAME = 127
MAX_VERSION = 0xFFFFFFFF


class Kind(enum.Enum):
    INT = enum.auto()
    BOOL = enum.auto()
    FLOAT = enum.auto()
    PID = enum.auto()
    ARUID = enum.auto()
    BYTES = enum.auto()
    ARRAY = enum.auto()
    STRUCT = enum.auto()
    ALIAS = enum.auto()
    BUFFER = enum.auto()
    OBJECT = enum.auto()
    HANDLE = enum.auto()


# nn::sf::cmif BufferAttribute
IN, OUT, MAP_ALIAS, POINTER, FIXED_SIZE, AUTO_SELECT = 0x01, 0x02, 0x04, 0x08, 0x10, 0x20
KNOWN_ATTRIBUTES = 0xFF

HANDLE_KINDS = ("code_memory", "event", "port", "process", "session", "shared_memory", "thread", "transfer_memory")


@dataclass(eq=False)
class Type:
    kind: Kind
    size: int = 0
    align: int = 1
    name: str = ""  # empty for a type written in place
    base: "Type | None" = None
    count: int = 0  # ARRAY: elements. BUFFER: the size of a FixedSize one, else 0
    attributes: int = 0
    signed: bool = False
    fields: "list[Field]" = field(default_factory=list)
    interface: str = ""
    move: bool = False
    handle_kind: str = ""
    file: "File | None" = None  # None for a built-in type
    line: int = 0

    def resolved(self) -> "Type":
        found = self
        while found.kind is Kind.ALIAS:
            found = found.base
        return found

    @property
    def is_raw(self) -> bool:
        return self.resolved().kind not in (Kind.BUFFER, Kind.OBJECT, Kind.HANDLE)

    @property
    def is_pid(self) -> bool:
        return self.resolved().kind in (Kind.PID, Kind.ARUID)


@dataclass(eq=False)
class Field:
    type: Type
    name: str
    offset: int


@dataclass(eq=False)
class Argument:
    type: Type
    name: str
    out: bool
    offset: int = 0
    tipc_offset: int = 0
    lists: tuple[tuple[str, int], ...] = ()  # BUFFER: (descriptor list, index); two for an AutoSelect one
    index: int = 0  # OBJECT or HANDLE that goes in


class Disposition(enum.Enum):
    SERVED = "Served"
    STUB = "Stub"
    TODO = "Todo"


class Protocol(enum.Enum):
    ANY = "Any"
    CMIF = "Cmif"
    TIPC = "Tipc"


@dataclass(eq=False)
class Command:
    line: int
    id: int = 0
    name: str = ""
    disposition: Disposition = Disposition.SERVED
    unsorted: bool = False
    ounce: bool = False
    protocol: Protocol = Protocol.ANY
    since: int = 0
    until: int = MAX_VERSION
    by_size: bool = False  # shares its id with another command over TIPC, and only the size tells them apart
    arguments: list[Argument] = field(default_factory=list)
    pid: int = 0
    counts: dict[str, int] = field(default_factory=lambda: dict.fromkeys("abxc", 0))
    copies_in: int = 0
    objects_in: int = 0
    copies_out: int = 0
    moves_out: int = 0
    objects_out: int = 0
    raw_in: int = 0
    raw_in_tipc: int = 0
    raw_out: int = 0


@dataclass(eq=False)
class Interface:
    name: str
    file: "File"
    line: int
    fallback: str = ""
    services: list[str] = field(default_factory=list)
    commands: list[Command] = field(default_factory=list)


@dataclass(eq=False)
class File:
    path: str
    types: list[Type] = field(default_factory=list)
    interfaces: list[Interface] = field(default_factory=list)
    objects: list[Type] = field(default_factory=list)
    uses: "set[File]" = field(default_factory=set)


@dataclass
class Definitions:
    files: list[File]

    @property
    def interfaces(self) -> list[Interface]:
        return [interface for file in self.files for interface in file.interfaces]


def align_up(value: int, alignment: int) -> int:
    return (value + alignment - 1) // alignment * alignment


BUILT_IN = {
    **{f"u{bits}": Type(Kind.INT, bits // 8, bits // 8) for bits in (8, 16, 32, 64)},
    **{f"{sign}{bits}": Type(Kind.INT, bits // 8, bits // 8, signed=True) for sign in "is" for bits in (8, 16, 32, 64)},
    "b8": Type(Kind.BOOL, 1, 1),
    "bool": Type(Kind.BOOL, 1, 1),
    "f32": Type(Kind.FLOAT, 4, 4),
    "f64": Type(Kind.FLOAT, 8, 8),
    "pid": Type(Kind.PID, 8, 8),
    "aruid": Type(Kind.ARUID, 8, 8),
}

# Members that a generated interface class already has, and names other generators give a function.
RESERVED_COMMANDS = {"dispatch", "new", "register", "Info", "AnswerUndeclared", "PointerBufferSize"}


class Parser:
    TOKEN = re.compile(r"(?P<name>[A-Za-z_]\w*(?:::\w+)*)|(?P<number>\d\w*)|(?P<punct>->|.)", re.ASCII | re.DOTALL)
    SPACE = re.compile(r"(?:\s+|#[^\n]*|//[^\n]*|/\*.*?\*/)*", re.DOTALL)
    SPACE_OR_WORD = re.compile(r"#[^\n]*|//[^\n]*|/\*.*?\*/|([A-Za-z_]\w*(?:::\w+)*)", re.DOTALL)
    SERVICE = re.compile(r"[\w:-]*", re.ASCII)

    def __init__(self) -> None:
        self.files: list[File] = []
        self.types: dict[str, Type] = dict(BUILT_IN)
        self.interfaces: dict[str, Interface] = {}
        self.services: set[str] = set()

    # ------------------------------------------------------------------ tokens

    def fail(self, reason: str, line: int | None = None):
        raise DefinitionError(self.file.path, line or self.line, reason)

    def skip_space(self) -> None:
        end = self.SPACE.match(self.text, self.position).end()
        self.line += self.text.count("\n", self.position, end)
        self.position = end
        if self.text.startswith("/*", end):
            self.fail("unterminated comment")

    def next(self) -> None:
        self.skip_space()
        found = self.TOKEN.match(self.text, self.position)
        if not found:
            self.kind, self.token = "end", "the end of the file"
            return
        self.kind, self.token, self.position = found.lastgroup, found[0], found.end()
        if self.kind == "name" and len(self.token) > MAX_NAME:
            self.fail("identifier too long")
        if self.kind == "number":
            if not re.fullmatch(r"0[xX][0-9a-fA-F]+|\d+", self.token):
                self.fail(f"bad number {self.token[:40]}")
            self.number = int(self.token, 16 if self.token[:2] in ("0x", "0X") else 10)
            if self.number > 0xFFFFFFFF:
                self.fail("number too large")

    def at(self, token: str) -> bool:
        return self.token == token and self.kind != "end"

    def accept(self, token: str) -> bool:
        if not self.at(token):
            return False
        self.next()
        return True

    def expect(self, token: str) -> None:
        if not self.accept(token):
            self.fail(f"expected '{token}', found '{self.token}'")

    def expect_name(self) -> str:
        if self.kind != "name":
            self.fail(f"expected a name, found '{self.token}'")
        name = self.token
        self.next()
        return name

    def expect_number(self) -> int:
        if self.kind != "number":
            self.fail(f"expected a number, found '{self.token}'")
        number = self.number
        self.next()
        return number

    def service_name(self) -> str:
        """sm:, ldr:ro, fsp-srv: not a token, as the name may end in a colon."""
        self.skip_space()
        name = self.SERVICE.match(self.text, self.position)[0]
        if len(name) > 8:
            self.fail(f"service name {name[:40]} has more than 8 characters")
        if not name:
            self.fail("expected a service name")
        self.position += len(name)
        self.next()
        return name

    def check_cpp_name(self, name: str, what: str) -> None:
        if "::" in name:
            self.fail(f"{what} {name}: a scoped name is not a C++ name")
        if name in KEYWORDS:
            self.fail(f"{what} {name}: a C or C++ keyword")

    # ------------------------------------------------------------------ types

    def new_type(self, kind: Kind, size: int = 0, align: int = 1, **rest) -> Type:
        return Type(kind, size, align, file=self.file, line=self.line, **rest)

    def parse_struct(self) -> Type:
        made = self.new_type(Kind.STRUCT)
        self.expect("{")
        offset = 0
        while not self.at("}"):
            kind = self.parse_type()
            if not kind.is_raw:
                self.fail("a struct holds raw data only")
            if kind.is_pid:
                self.fail("pid and aruid are arguments, not struct fields")
            line, name = self.line, self.expect_name()
            self.check_cpp_name(name, "field")
            if re.fullmatch(r"pad.*_", name):
                self.fail(f"field {name}: padN_ names are the generator's padding", line)
            if any(other.name == name for other in made.fields):
                self.fail(f"two fields named {name}", line)
            self.expect(";")
            offset = align_up(offset, kind.align)
            made.fields.append(Field(kind, name, offset))
            offset += kind.size
            made.align = max(made.align, kind.align)
        self.next()
        if not made.fields:
            self.fail("empty struct")
        made.size = align_up(offset, made.align)
        return made

    def parse_bytes(self) -> Type:
        if not self.accept("<"):
            self.fail("bytes needs a size")
        size, align = self.expect_number(), 1
        if self.accept(","):
            align = self.expect_number()
        self.expect(">")
        if not size:
            self.fail("bytes needs a size here")
        if align not in (1, 2, 4, 8, 16):
            self.fail(f"bad alignment {align}")
        if size % align:
            self.fail(f"size {size} is not a multiple of the alignment {align}")
        return self.new_type(Kind.BYTES, size, align)

    def parse_buffer(self, is_array: bool) -> Type:
        self.expect("<")
        element = self.parse_type()
        if not element.is_raw or element.is_pid:
            self.fail("a buffer holds raw data")
        self.expect(",")
        attributes, size = self.expect_number(), 0
        if not is_array and self.accept(","):
            if self.at("variable") or self.at("unknown"):
                self.next()
            else:
                size = self.expect_number()
        self.expect(">")
        if attributes & ~KNOWN_ATTRIBUTES:
            self.fail(f"unknown buffer attribute bits {attributes & ~KNOWN_ATTRIBUTES:x}")
        if not attributes & (IN | OUT):
            self.fail(f"buffer attribute {attributes:x} is neither in nor out")
        if attributes & IN and attributes & OUT:
            self.fail(f"buffer attribute {attributes:x}: exchange (W) buffers are not served")
        if (attributes & (MAP_ALIAS | POINTER | AUTO_SELECT)).bit_count() != 1:
            self.fail(f"buffer attribute {attributes:x} needs exactly one of MapAlias, Pointer, AutoSelect")
        if is_array and attributes & FIXED_SIZE:
            self.fail("an array's size is the client's: it is not FixedSize")
        count = (size or element.size) if attributes & FIXED_SIZE else 0
        return self.new_type(Kind.BUFFER, base=element, attributes=attributes, count=count)

    def parse_handle(self) -> Type:
        self.expect("<")
        if self.token not in ("copy", "move"):
            self.fail("a handle is copy or move")
        move, kind = self.token == "move", ""
        self.next()
        if self.accept(","):
            kind = self.expect_name()
            if kind not in HANDLE_KINDS:
                self.fail(f"unknown handle kind {kind}: it is one of {', '.join(HANDLE_KINDS)}")
        self.expect(">")
        return self.new_type(Kind.HANDLE, move=move, handle_kind=kind)

    def parse_type(self, struct_allowed: bool = False) -> Type:
        if self.kind != "name":
            self.fail(f"expected a type, found '{self.token}'")
        name = self.expect_name()
        match name:
            case "struct":
                if not struct_allowed:
                    self.fail("a struct is written in a type definition: give it a name with type")
                found = self.parse_struct()
            case "bytes":
                found = self.parse_bytes()
            case "buffer" | "array":
                found = self.parse_buffer(name == "array")
            case "object":
                self.expect("<")
                found = self.new_type(Kind.OBJECT)
                found.interface = self.expect_name()
                self.file.objects.append(found)
                self.expect(">")
            case "handle":
                found = self.parse_handle()
            case _:
                if name not in self.types:
                    self.fail(f"unknown type {name}: a type is defined before it is used")
                found = self.types[name]
                if found.file and found.file is not self.file:
                    self.file.uses.add(found.file)
        while self.at("["):
            if not found.is_raw or found.is_pid:
                self.fail("an array holds raw data")
            if not found.name and found.kind in (Kind.BYTES, Kind.ARRAY, Kind.STRUCT):
                self.fail("an array of bytes, arrays or a struct written in place: give the element a name with type")
            self.next()
            count = self.expect_number()
            self.expect("]")
            if not count:
                self.fail("empty array")
            found = self.new_type(Kind.ARRAY, found.size * count, found.align, base=found, count=count)
        return found

    def parse_type_definition(self) -> None:
        line = self.line
        self.next()
        name = self.expect_name()
        if name in self.types or name in self.interfaces:
            self.fail(f"{name} is defined twice")
        if any(part in KEYWORDS for part in name.split("::")):
            self.fail(f"type {name}: a C or C++ keyword")
        self.expect("=")
        made = self.parse_type(struct_allowed=True)
        self.expect(";")
        if made.name or made.file is None:
            made = self.new_type(Kind.ALIAS, made.size, made.align, base=made)
        made.name, made.line = name, line
        if not made.is_raw:
            self.fail(f"type {name}: only raw data has a type name", line)
        if made.is_pid:
            self.fail(f"type {name}: pid and aruid are arguments, not types", line)
        self.types[name] = made
        self.file.types.append(made)

    # ------------------------------------------------------------------ interfaces

    def parse_version(self) -> tuple[int, int]:
        """@version(3.0.0), @version(3.0.0+) or @version(3.0.0-4.1.0), both ends included."""
        if not self.at("("):
            self.fail("@version needs a range, for example @version(3.0.0+)")
        end = self.text.find(")", self.position)
        text = self.text[self.position:end] if end >= 0 else ""
        self.position = end + 1 if end >= 0 else self.position
        found = re.fullmatch(r"\s*(\d+)\.(\d+)\.(\d+)\s*(?:(\+)|-\s*(\d+)\.(\d+)\.(\d+)\s*)?", text)
        if not found or any(int(part) > 255 for part in found.groups() if part and part != "+"):
            self.fail(f"bad version range ({text})")

        def packed(first: int) -> int:
            major, minor, micro = (int(found[first + i]) for i in range(3))
            return major << 16 | minor << 8 | micro

        since = packed(1)
        until = MAX_VERSION if found[4] else packed(5) if found[5] else since
        if until < since:
            self.fail(f"version range ({text}) ends before it starts")
        self.next()
        return since, until

    def parse_command_decorators(self, command: Command) -> None:
        while self.accept("@"):
            name = self.token
            if name == "version":
                self.next()
                command.since, command.until = self.parse_version()
                continue
            self.expect_name()
            match name:
                case "stub" | "todo":
                    if command.disposition is not Disposition.SERVED:
                        self.fail("a command is @stub or @todo, once")
                    command.disposition = Disposition(name.capitalize())
                case "tipc" | "cmif":
                    if command.protocol is not Protocol.ANY:
                        self.fail("a command is @tipc or @cmif, or neither for both")
                    command.protocol = Protocol(name.capitalize())
                case "unsorted":
                    command.unsorted = True
                case "ounce":
                    command.ounce = True
                case "undocumented":
                    pass
                case _:
                    self.fail(f"unknown decorator @{name} here")

    def parse_argument(self, command: Command, out: bool) -> None:
        kind = self.parse_type()
        if self.kind == "name":
            name = self.expect_name()
        elif kind.is_pid:
            name = "pid" if kind.kind is Kind.PID else "aruid"
        else:
            self.fail("every argument and output has a name (pid and aruid may go without)")
        self.check_cpp_name(name, "argument")
        command.arguments.append(Argument(kind, name, out))

    def parse_arguments(self, command: Command, out: bool) -> None:
        self.expect("(")
        while not self.at(")"):
            self.parse_argument(command, out)
            if not self.accept(","):
                break
        self.expect(")")

    def parse_command(self, interface: Interface) -> None:
        command = Command(self.line)
        self.parse_command_decorators(command)
        command.line = self.line
        self.expect("[")
        command.id = self.expect_number()
        self.expect("]")
        command.name = self.expect_name()
        self.check_cpp_name(command.name, "command")
        if command.name in RESERVED_COMMANDS or command.name == interface.name.split("::")[-1]:
            self.fail(f"command {command.name}: the name of a generated function")
        self.parse_arguments(command, out=False)
        if self.accept("->"):
            if self.at("("):
                self.parse_arguments(command, out=True)
            else:
                self.parse_argument(command, out=True)
        self.expect(";")
        self.lay_out(command)
        for other in interface.commands:
            if other.name == command.name:
                self.fail(f"{command.name} is defined twice", command.line)
            if other.id == command.id:
                self.check_overload(other, command)
        interface.commands.append(command)

    def check_overload(self, first: Command, second: Command) -> None:
        """Two commands share an id only when no request could mean both."""
        if first.until < second.since or second.until < first.since:
            return
        protocols = {first.protocol, second.protocol}
        if protocols == {Protocol.CMIF, Protocol.TIPC}:
            return
        # Where only TIPC reaches both, the size of the request tells them apart.
        if Protocol.TIPC in protocols and align_up(first.raw_in_tipc, 4) != align_up(second.raw_in_tipc, 4):
            first.by_size = second.by_size = True
            return
        self.fail(f"command {second.id} is defined twice for one firmware and protocol", second.line)

    def parse_interface(self, fallback: str) -> None:
        line = self.line
        self.next()
        interface = Interface(self.expect_name(), self.file, line, fallback)
        if interface.name in self.interfaces or interface.name in self.types:
            self.fail(f"interface {interface.name} is defined twice")
        if "::" not in interface.name:
            self.fail(f"interface {interface.name} needs a namespace")
        if self.at("is"):
            while True:
                name = self.service_name()
                if name in self.services:
                    self.fail(f"service {name} is served twice")
                self.services.add(name)
                interface.services.append(name)
                if not self.at(","):
                    break
        self.expect("{")
        while not self.at("}"):
            self.parse_command(interface)
        self.next()
        self.accept(";")
        interface.commands.sort(key=lambda command: command.id)
        self.interfaces[interface.name] = interface
        self.file.interfaces.append(interface)

    # ------------------------------------------------------------------ layout

    @staticmethod
    def place(command: Command, out: bool, tipc: bool) -> int:
        """Raw values are stable-sorted by alignment, each at the next multiple of its own. TIPC has no pid slot."""
        values = [a for a in command.arguments
                  if a.out == out and a.type.is_raw and not (tipc and a.type.resolved().kind is Kind.PID)]
        if not command.unsorted:
            values.sort(key=lambda a: a.type.align)
        offset = 0
        for argument in values:
            offset = align_up(offset, argument.type.align)
            if tipc:
                argument.tipc_offset = offset
            else:
                argument.offset = offset
            offset += argument.type.size
        return offset

    def number_argument(self, command: Command, argument: Argument) -> None:
        fail = lambda reason: self.fail(f"{command.name}: {reason}", command.line)
        kind = argument.type.resolved()
        match kind.kind:
            case Kind.PID | Kind.ARUID:
                if argument.out:
                    fail(f"{'pid' if kind.kind is Kind.PID else 'aruid'} is an input")
                if command.pid:
                    fail("one pid or aruid at most")
                command.pid = 1
            case Kind.BUFFER:
                if argument.out:
                    fail("buffers go with the inputs, their attributes give the direction")
                goes_in = kind.attributes & IN
                if kind.attributes & AUTO_SELECT:
                    lists = "ax" if goes_in else "bc"
                elif kind.attributes & MAP_ALIAS:
                    lists = "a" if goes_in else "b"
                else:
                    lists = "x" if goes_in else "c"
                argument.lists = tuple((name, command.counts[name]) for name in lists)
                for name in lists:
                    command.counts[name] += 1
            case Kind.OBJECT:
                if argument.out:
                    command.objects_out += 1
                else:
                    argument.index = command.objects_in
                    command.objects_in += 1
            case Kind.HANDLE:
                if argument.out and kind.move:
                    command.moves_out += 1
                elif argument.out:
                    command.copies_out += 1
                elif kind.move:
                    # Mesosphere refuses a request with a move handle before the server sees it.
                    fail("a client can't send a move handle")
                else:
                    argument.index = command.copies_in
                    command.copies_in += 1

    def lay_out(self, command: Command) -> None:
        fail = lambda reason: self.fail(f"{command.name}: {reason}", command.line)
        seen: set[str] = set()
        for argument in command.arguments:
            if argument.name in seen:
                fail(f"two arguments named {argument.name}")
            if argument.name == "self":
                fail("self is a name the generated code uses")
            seen.add(argument.name)
            self.number_argument(command, argument)

        if max(command.counts.values()) > 8:
            fail("more than 8 buffers of one kind")
        if max(command.copies_in, command.objects_in, command.copies_out, command.moves_out, command.objects_out) > 8:
            fail("more than 8 handles or objects of one kind")
        # On a plain session an object goes out as a move handle, and the header counts those in 4 bits.
        if command.moves_out + command.objects_out > 15:
            fail("more than 15 move handles and objects out")

        command.raw_in = self.place(command, out=False, tipc=False)
        command.raw_in_tipc = self.place(command, out=False, tipc=True)
        command.raw_out = align_up(self.place(command, out=True, tipc=False), 4)

        request = self.request_size(command)
        if request > MESSAGE_SIZE:
            fail(f"the request takes {request} bytes, the message holds {MESSAGE_SIZE}")
        reply = self.reply_size(command)
        if reply > MESSAGE_SIZE:
            fail(f"the reply takes {reply} bytes, the message holds {MESSAGE_SIZE}")

        if command.disposition is Disposition.STUB and (
                command.objects_out or command.copies_out or command.moves_out):
            fail("a @stub answers zeros, and cannot give an object or a handle")

    @staticmethod
    def request_size(command: Command) -> int:
        """The largest form: a CMIF request to a domain, as libnx's cmifMakeRequest writes it."""
        counts = command.counts
        unsized = sum(1 for a in command.arguments
                      if a.type.resolved().kind is Kind.BUFFER and a.lists[-1][0] == "c"
                      and not a.type.resolved().attributes & FIXED_SIZE)
        special = 4 + 8 * command.pid + 4 * command.copies_in if command.pid or command.copies_in else 0
        descriptors = 8 * counts["x"] + 12 * (counts["a"] + counts["b"])
        data = align_up(16 + 16 + 4 * command.objects_in + 16 + command.raw_in, 2) + 2 * unsized
        return 8 + special + descriptors + align_up(data, 4) + 8 * counts["c"]

    @staticmethod
    def reply_size(command: Command) -> int:
        """Out objects are move handles on a plain session, and ids behind a second header in a domain."""
        handles = command.copies_out + command.moves_out

        def headers(count: int) -> int:
            return align_up(8 + (4 + 4 * count if count else 0), 16) + 16

        plain = headers(handles + command.objects_out) + command.raw_out
        domain = headers(handles) + 16 + command.raw_out + 4 * command.objects_out
        return max(plain, domain)

    # ------------------------------------------------------------------ files

    def parse_file(self, path: str, text: str) -> None:
        self.file = File(path)
        self.files.append(self.file)
        self.text, self.position, self.line = text, 0, 1
        self.next()
        while self.kind != "end":
            fallback = ""
            while self.accept("@"):
                if self.expect_name() != "fallback":
                    self.fail("unknown decorator here: only @fallback goes before an interface")
                self.expect("(")
                fallback = self.expect_name()
                self.check_cpp_name(fallback, "fallback")
                self.expect(")")
            if self.at("interface"):
                self.parse_interface(fallback)
            elif self.at("type"):
                if fallback:
                    self.fail("@fallback goes with an interface")
                self.parse_type_definition()
            else:
                self.fail(f"expected interface or type, found '{self.token}'")

    def check_objects(self) -> None:
        for self.file in self.files:
            for kind in self.file.objects:
                if kind.interface not in self.interfaces:
                    self.fail(f"object<{kind.interface}>: no such interface", kind.line)


def by_dependency(texts: dict[str, str]) -> list[str]:
    """The files, each after the ones whose types it uses."""
    bare = {path: Parser.SPACE_OR_WORD.sub(lambda m: m[1] or " ", text) for path, text in texts.items()}
    defined_in = {name: path for path, text in bare.items() for name in re.findall(r"\btype\s+([\w:]+)\s*=", text)}
    needs = {path: {defined_in[name] for name in re.findall(r"[A-Za-z_][\w:]*", text) if name in defined_in} - {path}
             for path, text in bare.items()}
    try:
        return list(TopologicalSorter(needs).static_order())
    except CycleError as error:
        first, second = error.args[1][:2]
        raise DefinitionError(second, 1, f"this file and {first} use each other's types: move one to types.swipc")


def parse(root: Path, paths: list[str]) -> Definitions:
    texts = {path: read(root / path) for path in sorted(paths)}
    parser = Parser()
    for path in by_dependency(texts):
        parser.parse_file(path, texts[path])
    parser.check_objects()
    parser.files.sort(key=lambda file: file.path)
    return Definitions(parser.files)


def layout(definitions: Definitions) -> str:
    """One line per command, for the comparison with ScarletNX (tests/os/osgen)."""
    lines = []
    for interface in definitions.interfaces:
        for c in interface.commands:
            counts = c.counts
            parts = [f"{interface.name}|{c.id}",
                     f"{c.pid} {counts['a']} {counts['b']} {counts['x']} {c.copies_in} {c.objects_in}",
                     f"{c.raw_in:#x} {c.raw_in_tipc:#x} {c.raw_out:#x}"]
            arguments = []
            if c.disposition is Disposition.SERVED:
                for a in c.arguments:
                    kind = a.type.resolved()
                    if a.out and a.type.is_raw:
                        arguments.append(f">{a.name}@{a.offset:#x}")
                    elif a.out:
                        what = "object" if kind.kind is Kind.OBJECT else "move" if kind.move else "copy"
                        arguments.append(f">{a.name}={what}")
                    elif kind.kind is Kind.PID:
                        arguments.append(f"<{a.name}=pid")
                    elif a.type.is_raw:
                        arguments.append(f"<{a.name}@{a.offset:#x}/{a.tipc_offset:#x}")
                    elif kind.kind is Kind.BUFFER:
                        where = "/".join(f"{name}{index}" for name, index in a.lists)
                        arguments.append(f"<{a.name}={where}" + (f"+{kind.count:#x}" if kind.count else ""))
                    else:
                        what = "object" if kind.kind is Kind.OBJECT else "handle"
                        arguments.append(f"<{a.name}={what}{a.index}")
            lines.append("|".join([*parts, " ".join(sorted(arguments))]) + "\n")
    return "".join(sorted(lines))
