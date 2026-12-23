"""What the three generators share."""

import sys
from pathlib import Path
from typing import NoReturn


class DefinitionError(Exception):
    """A definition file that the generator refuses: where, and why."""

    def __init__(self, file: str, line: int, reason: str):
        super().__init__(f"{file}:{line}: error: {reason}")


def read(path: Path) -> str:
    try:
        return path.read_text(encoding="utf-8")
    except OSError as error:
        fail(f"cannot open {path}: {error.strerror}")


def fail(message: str) -> NoReturn:
    print(message if ": error: " in message else f"osgen: {message}", file=sys.stderr)
    sys.exit(1)


def write_if_changed(path: Path, text: str) -> None:
    """An unchanged output keeps its time, so nothing that includes it is compiled again."""
    if path.is_file() and path.read_text(encoding="utf-8") == text:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")


# Names that a generated C++ file cannot use as they are, C's among them.
KEYWORDS = frozenset("""
    alignas alignof and and_eq asm auto bitand bitor bool break case catch char char16_t char32_t char8_t class
    co_await co_return co_yield compl concept const const_cast consteval constexpr constinit continue contract_assert
    decltype default delete do double dynamic_cast else enum explicit export extern false float for friend goto if
    inline int long mutable namespace new noexcept not not_eq nullptr operator or or_eq private protected public
    register reinterpret_cast requires restrict return short signed sizeof static static_assert static_cast struct
    switch template this thread_local throw true try typedef typeid typename union unsigned using virtual void
    volatile wchar_t while xor xor_eq
    NULL _Alignas _Alignof _Atomic _BitInt _Bool _Complex _Decimal128 _Decimal32 _Decimal64 _Generic _Imaginary
    _Noreturn _Static_assert _Thread_local typeof typeof_unqual
""".split())
