import json
import os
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


def probes(size, ranges):
    data = bytearray(struct.pack("<Q", size))
    for offset, part in ranges:
        assert 0 < len(part) <= 1024
        data += struct.pack("<QQ", offset, len(part)) + part
    data += bytes(16)
    assert len(data) <= 0x7800
    code[0x18800:0x18800 + len(data)] = data
    (app / "main").write_bytes(module(code, 1))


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
    if status == 0 and "--exefs" in args:
        assert result["title_id"] == f"{program:016X}", result
        assert result["build_ids"] == ["02" * 32, "01" * 32], result
    elif error != "Guest breakpoint":
        assert "build_ids" not in result, result


def test_nro():
    path = root / "storage.nro"
    segment = 65536
    nro = bytearray(5 * segment)
    struct.pack_into("<I", nro, 0, 0x14000020)
    struct.pack_into("<4sII", nro, 0x10, b"NRO0", 0, len(nro))
    struct.pack_into("<6I", nro, 0x20, 0, 3 * segment, 3 * segment, segment, 4 * segment, segment)
    by_program = struct.pack("<Q", program)
    assert code.count(by_program) == 1
    nro[0x80:0x80 + len(code)] = code.replace(by_program, bytes(8))
    payload = image(b"embedded")
    icon = b"icon!"
    offset = 0x38 + len(icon)

    def aset(data, start=offset):
        return struct.pack("<4sI6Q", b"ASET", 0, 0x38, len(icon), 0, 0, start, len(data)) + icon + data

    def check(assets, status=0, error=None):
        path.write_bytes(nro + assets)
        run(status, str(path), error=error)
        assert path.read_bytes() == nro + assets

    check(b"")
    check(aset(b""))
    struct.pack_into("<I", nro, 0x18080, len(payload))
    nro[0x18084:0x18084 + len(payload)] = payload
    check(aset(payload))
    check(aset(image(b"changed!")), 1, "Guest breakpoint")
    check(aset(payload)[:-1], 1, "Invalid NRO layout")
    check(aset(payload, offset - 1), 1, "Invalid NRO layout")
    check(aset(payload, (1 << 64) - 1), 1, "Invalid NRO layout")
    check(aset(payload[:-1]), 1, "Invalid plain RomFS layout")
    check(aset(payload))


def test_metadata():
    unsupported = root / "unsupported"
    unsupported.mkdir()
    npdm = metadata(program)
    npdm[0x100] = 1
    (unsupported / "main.npdm").write_bytes(npdm)
    (unsupported / "rtld").write_bytes(module(code, 0))
    (unsupported / "main").write_bytes(module(code, 1))
    for option in ("--romfs-dir", "--romfs"):
        run(1, "--exefs", str(unsupported), option, str(root / "missing"),
            error="ExeFS requires unsigned main.npdm metadata")


def test_directory():
    folder = root / "plain tree"
    folder.mkdir()
    directory = ["--romfs-dir", str(folder)]
    (folder / "item").write_bytes(b"hello")
    run(2, *args, *directory, *mount)
    run(2, *args, *mount, *directory)
    run(2, *args, *directory, *directory)
    run(2, *args, *directory, "--sdmc", str(root))
    run(2, *directory, str(app / "main"))
    run(2, *args, *directory, "--result", str(folder / "output"))
    assert not (folder / "output").exists()
    expect(b"")
    run(1, *args, "--romfs-dir", str(romfs), error="RomFS directory")
    sub = folder / "zzz tree"
    sub.mkdir()
    (sub / "café.bin").write_bytes(b"done!")
    name = next(sub.iterdir()).name.encode()
    wide = folder / "wide"
    length = (4 << 30) + 3 if sys.platform.startswith("linux") and len(sys.argv) == 2 else (1 << 20) + 3
    with wide.open("wb") as file:
        file.write(b"start")
        file.seek(length - 4)
        file.write(b"tail")
        file.flush()
        os.fsync(file.fileno())
    end = 0x210 + length
    nested = (end + 15) & ~15
    tables = nested + 8
    buckets = 257 * 4
    dirs = tables + buckets
    files = dirs + 56 + buckets
    size = files + 36 + 36 + 44
    header = struct.pack("<10Q", 0x50, tables, buckets, dirs, 56, dirs + 56, buckets, files, 116, 0x200)
    name_hash = 24 ^ 123456789
    for byte in name:
        name_hash = ((name_hash >> 5) | (name_hash << 27) & 0xffffffff) ^ byte
    probes(size, [
        (0, header),
        (0x1ff, b"\0hello" + bytes(11) + b"start"),
        (0x210 + length // 2, bytes(32)),
        (end - 6, b"\0\0tail" + bytes(nested - end) + b"done!\0\0\0"),
        (dirs + 8, struct.pack("<II", 24, 0)),
        (dirs + 36, struct.pack("<I", 72)),
        (dirs + 48, b"zzz tree"),
        (dirs + 56 + 4 * (name_hash % 257), struct.pack("<I", 72)),
        (files, struct.pack("<IIQQ", 0, 36, 0, 5)),
        (files + 32, b"item" + struct.pack("<IIQQ", 0, 0xffffffff, 16, length)),
        (files + 68, b"wide" + struct.pack("<IIQQ", 24, 0xffffffff, nested - 0x200, 5)),
        (files + 100, struct.pack("<I", len(name)) + name.ljust(12, b"\0")),
    ])
    report = root / "directory.json"
    run(0, *args, *directory, "--timeout-ms", "45000", "--result", str(report))
    assert json.loads(report.read_text())["exit_code"] == 0
    assert wide.stat().st_size == length
    (sub / "café.bin").write_bytes(b"oops!")
    run(1, *args, *directory, "--timeout-ms", "45000", error="Guest breakpoint")
    wide.unlink()
    alias = root / "alias"
    alias.hardlink_to(folder / "item")
    run(1, *args, *directory, error="RomFS directory")
    alias.unlink()
    if sys.platform == "win32":
        subprocess.run(["cmd", "/c", "mklink", "/J", str(alias), str(folder.absolute())], check=True)
        run(1, *args, "--romfs-dir", str(alias / sub.name), error="RomFS directory")
        alias.rmdir()
        junction = sub / "linked"
        subprocess.run(["cmd", "/c", "mklink", "/J", str(junction), str(app.absolute())], check=True)
        run(1, *args, *directory, error="RomFS directory")
        junction.rmdir()
    if sys.platform.startswith("linux") and len(sys.argv) == 2:
        with wide.open("wb") as file:
            file.truncate(64 << 30)
        run(1, *args, *directory, error="64 GiB")
        wide.unlink()
        (sub / "bad:name").touch()
        run(1, *args, *directory, error="RomFS directory")
        (sub / "bad:name").unlink()
        alias.symlink_to(folder.absolute())
        run(1, *args, "--romfs-dir", str(alias) + "/", error="RomFS directory")
        run(1, *args, "--romfs-dir", str(alias / sub.name), error="RomFS directory")
        (sub / "bad").symlink_to(app.absolute())
        run(1, *args, *directory, error="RomFS directory")
        (sub / "bad").unlink()
        os.mkfifo(sub / "pipe")
        run(1, *args, *directory, error="RomFS directory")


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
    if sys.argv[1] == "--directory":
        sys.argv.pop(1)
        romfs.write_bytes(image(b"existing"))
        test_metadata()
        test_directory()
        sys.exit(0)
    test_nro()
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
