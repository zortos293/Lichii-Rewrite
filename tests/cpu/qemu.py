"""Print reference results for the symbols in the same A64 ELF the tests run."""

import argparse
from pathlib import Path
import resource
import signal
import subprocess
import sys


def run(qemu, model, elf, address):
    result = subprocess.run(
        [qemu, "-cpu", model, elf],
        input=address.to_bytes(8, "little"),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=60,
    )
    if result.returncode == -signal.SIGILL:
        return "undefined"
    if result.returncode or len(result.stdout) != 8:
        raise RuntimeError(f"{model} at {address:#x}: {result.returncode}, {result.stderr!r}")
    return f"{int.from_bytes(result.stdout, 'little'):016x}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="build/linux/tests/cpu")
    parser.add_argument("--qemu", default="qemu-aarch64")
    args = parser.parse_args()
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    subprocess.run([args.qemu, "--version"], stdout=sys.stderr, check=True)
    symbols = (args.directory / "kernels.sym").read_text().splitlines()
    for line in symbols:
        address, kind, name = line.split()
        if kind != "T" or not name.startswith(("probe_", "k_")):
            continue
        values = [
            run(args.qemu, model, args.directory / "kernels.elf", int(address, 16))
            for model in ("cortex-a57", "cortex-a78ae")
        ]
        print(name, *values, sep="\t", flush=True)


if __name__ == "__main__":
    main()
