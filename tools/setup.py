#!/usr/bin/env python3
"""Install the pinned toolchain from cmake/toolchain.json. Safe to run again.

Usage: setup.py COMPONENT...   (linux, windows-cross, windows, android, macos)

On Ubuntu use tools/setup.sh, which installs the system packages first.
"""

import hashlib
import json
import os
import platform
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
PINS = json.loads((REPO / "cmake" / "toolchain.json").read_text())


def host() -> str:
    system = {"Linux": "linux", "Windows": "windows", "Darwin": "macos"}[platform.system()]
    machine = {"amd64": "x86_64", "arm64": "aarch64"}.get(platform.machine().lower(), platform.machine())
    return f"{system}-{machine}"


def root() -> Path:
    override = os.environ.get("LICHII_TOOLCHAIN_DIR")
    return Path(override) if override else Path.home() / ".local" / "share" / "lichii-toolchain"


def libarchive_tar() -> str:
    """bsdtar reads 7z, zip and xz. Windows and macOS ship it as tar."""
    if platform.system() == "Windows":
        return str(Path(os.environ["SystemRoot"]) / "System32" / "tar.exe")
    return "bsdtar" if shutil.which("bsdtar") else "/usr/bin/tar"


def download(url: str, sha256: str, into: Path) -> Path:
    target = into / url.rsplit("/", 1)[1]
    subprocess.run(
        ["curl", "--fail", "--location", "--silent", "--show-error", "--retry", "5",
         "--retry-all-errors", "--output", str(target), url],
        check=True)
    with target.open("rb") as stream:
        actual = hashlib.file_digest(stream, "sha256").hexdigest()
    if actual != sha256:
        sys.exit(f"error: {url}\n  expected sha256 {sha256}\n  received sha256 {actual}")
    return target


def extract(archive: Path, into: Path, package: dict) -> None:
    into.mkdir(parents=True, exist_ok=True)
    command = [libarchive_tar(), "-x", "-C", str(into), "--strip-components", str(package.get("strip", 0))]
    for pattern in package.get("drop", []):
        command += ["--exclude", pattern]
    for pattern in package.get("keep", []):
        command += ["--include", "*/" + pattern]
        command += ["--include", "*/" + pattern + "/*"]
    if archive.suffix == ".zst":
        # LLVM's archives use a 1 GiB window, which libarchive refuses.
        with subprocess.Popen(["zstd", "-dcq", "--long=31", str(archive)], stdout=subprocess.PIPE) as source:
            subprocess.run(command + ["-f", "-"], stdin=source.stdout, check=True)
        if source.returncode != 0:
            sys.exit(f"error: could not decompress {archive.name}")
    else:
        subprocess.run(command + ["-f", str(archive)], check=True)


def install(name: str) -> None:
    package = PINS["packages"][name]
    archives = package["archives"].get(host())
    if archives is None:
        sys.exit(f"error: {name} has no pinned archive for {host()}")
    target = root() / f"{name}-{package['version']}"
    stamp = target / ".installed.json"
    wanted = json.dumps([package.get(key) for key in ("strip", "keep", "drop")] + [archives])
    if stamp.is_file() and stamp.read_text() == wanted:
        print(f"{target}: up to date")
        return

    print(f"{target}: installing", flush=True)
    root().mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=root(), prefix=f".{name}-") as scratch:
        staged = Path(scratch) / "tree"
        for entry in archives:
            archive = download(entry["url"], entry["sha256"], Path(scratch))
            extract(archive, staged / entry.get("into", ""), package)
            archive.unlink()
        (staged / ".installed.json").write_text(wanted)
        if target.exists():
            shutil.rmtree(target)
        staged.rename(target)


def main() -> None:
    components = sys.argv[1:]
    unknown = [c for c in components if c not in PINS["components"]]
    if unknown or not components:
        sys.exit(f"{__doc__}\nerror: unknown or missing component: {' '.join(unknown) or '(none)'}")
    for name in dict.fromkeys(p for c in components for p in PINS["components"][c]):
        install(name)
    print("done")


if __name__ == "__main__":
    main()
