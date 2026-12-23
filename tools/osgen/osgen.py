#!/usr/bin/env python3
"""Generate C++ from the console's interface definitions. CMake runs it (tools/osgen/osgen.cmake).

osgen.py ipc     --root libs --out build/generated FILE.swipc...
osgen.py svc     --root libs --out build/generated FILE.svc
osgen.py results --root libs --out build/generated FILE.results...

FILEs are relative to --root. An output is only written when it changes. With --layout in place of --out, print where
every argument goes instead.
"""

import argparse
from pathlib import Path

import results
import svc
import swipc
import swipc_cpp
from common import DefinitionError, fail, write_if_changed


def generate_ipc(root: Path, files: list[str]) -> dict[str, str]:
    definitions = swipc.parse(root, files)
    outputs = {"os/service/declared.cpp": swipc_cpp.emit_declared(definitions)}
    for file in definitions.files:
        outputs[f"{file.path}.hpp"] = swipc_cpp.emit_header(file)
        outputs[f"{file.path}.cpp"] = swipc_cpp.emit_source(file, definitions)
    return outputs


def generate_svc(root: Path, files: list[str]) -> dict[str, str]:
    if len(files) != 1:
        fail("svc takes one file")
    header, source = svc.emit(svc.parse(root, files[0]), files[0], f"{files[0]}.hpp")
    return {f"{files[0]}.hpp": header, f"{files[0]}.cpp": source}


def generate_results(root: Path, files: list[str]) -> dict[str, str]:
    parsed = results.parse(root, files)
    outputs = {f"{path}.hpp": results.emit_header(path, modules) for path, modules in parsed.items()}
    return outputs | {"os/kernel/result_names.cpp": results.emit_names(parsed)}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("kind", choices=("ipc", "svc", "results"))
    parser.add_argument("--root", type=Path, required=True)
    where = parser.add_mutually_exclusive_group(required=True)
    where.add_argument("--out", type=Path)
    where.add_argument("--layout", action="store_true")
    parser.add_argument("files", nargs="+")
    arguments = parser.parse_args()

    try:
        if arguments.layout:
            match arguments.kind:
                case "ipc":
                    print(swipc.layout(swipc.parse(arguments.root, arguments.files)), end="")
                case "svc":
                    print(svc.layout(svc.parse(arguments.root, arguments.files[0])), end="")
                case "results":
                    parser.error("results have no layout")
            return
        generate = {"ipc": generate_ipc, "svc": generate_svc, "results": generate_results}[arguments.kind]
        for path, text in generate(arguments.root, arguments.files).items():
            write_if_changed(arguments.out / path, text)
    except DefinitionError as error:
        fail(str(error))


if __name__ == "__main__":
    main()
