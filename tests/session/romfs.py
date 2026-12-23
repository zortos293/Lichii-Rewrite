import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from application import metadata, module


def image(payload):
    assert len(payload) == 8
    empty = 0xffffffff
    data = bytearray(0x200)
    struct.pack_into("<10Q", data, 0, 0x50, 0x208, 12, 0x214, 24, 0x22c, 12, 0x238, 36, 0x200)
    data += payload
    data += struct.pack("<3I", 0, empty, empty)
    data += struct.pack("<6I", 0, empty, empty, 0, empty, 0)
    data += struct.pack("<3I", empty, 0, empty)
    data += struct.pack("<IIQQII4s", 0, empty, 0, len(payload), empty, 4, b"item")
    return data


def expect(data):
    struct.pack_into("<I", code, 0x18000, len(data))
    code[0x18004:0x18004 + len(data)] = data
    (app / "main").write_bytes(module(code, 1))


def run(status, *args, error=None):
    command = [*sys.argv[1:], "--until-exit", *args]
    proc = subprocess.run(command, timeout=20, capture_output=True, text=True)
    assert proc.returncode == status, (command, proc)
    if status == 2:
        assert not proc.stdout, proc
        return
    result = json.loads(proc.stdout)
    assert result["exit_code"] == status and result["core"] == "real", result
    assert result["relaunches"] == result["child_code"] == 0, result
    if error:
        assert error in proc.stderr, proc
    if status == 0:
        assert result["title_id"] == f"{program:016X}", result
        assert result["build_ids"] == ["02" * 32, "01" * 32], result
    elif error != "Guest breakpoint":
        assert "build_ids" not in result, result


code = bytearray(Path("romfs.bin").read_bytes())
program = (1 << 32) + 0x1234
with tempfile.TemporaryDirectory(dir=".") as work:
    root = Path(work)
    app = root / "app"
    app.mkdir()
    (app / "main.npdm").write_bytes(metadata(program))
    (app / "rtld").write_bytes(module(code, 0))
    romfs = root / "plain data.romfs"
    args = ["--exefs", str(app)]
    mount = ["--romfs", str(romfs)]
    first = image(b"a\x00b\xff\x01\x02\x03!")
    second = image(b"a\x00b\xff\x01\x02\x03?")
    romfs.write_bytes(first)
    expect(first)
    report = root / "session.json"
    run(0, *args, *mount, "--result", str(report))
    assert json.loads(report.read_text())["exit_code"] == 0
    assert romfs.read_bytes() == first
    run(0, "--in-process", *mount, *args)
    romfs.write_bytes(second)
    run(1, *args, *mount, error="Guest breakpoint")
    expect(second)
    run(0, *args, *mount)
    expect(b"")
    run(0, *args)
    run(2, *args, *mount, *mount)
    run(2, *args, *mount, "--sdmc", str(root))
    run(2, *mount, str(app / "main"))
    run(2, *args, *mount, "--result", str(romfs))
    assert romfs.read_bytes() == second
    run(1, *args, "--romfs", str(root), error="regular")
    if sys.platform.startswith("linux") and len(sys.argv) == 2:
        alias = root / "alias"
        alias.symlink_to(romfs.absolute())
        run(1, *args, "--romfs", str(alias), error="regular")
        alias.unlink()
        alias.hardlink_to(romfs)
        run(1, *args, *mount, error="regular")
        alias.unlink()
    romfs.unlink()
    run(2, *args, *mount, "--result", str(romfs))
    assert not romfs.exists()
    run(1, *args, *mount, error="regular")
    romfs.write_bytes(b"")
    run(1, *args, *mount, error="128 MiB")
    with romfs.open("wb") as file:
        file.truncate((128 << 20) + 1)
    run(1, *args, *mount, error="128 MiB")
    romfs.write_bytes(first[:-1])
    run(1, *args, *mount, error="Invalid plain RomFS layout")
    for offset in (0, 8, 32, 0x238 + 16):
        malformed = first.copy()
        struct.pack_into("<Q", malformed, offset, (1 << 64) - 1)
        romfs.write_bytes(malformed)
        run(1, *args, *mount, error="Invalid plain RomFS layout")
