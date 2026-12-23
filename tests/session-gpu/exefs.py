import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def metadata():
    data = bytearray(0x340)
    struct.pack_into("<4s8xBxBB", data, 0, b"META", 7, 33, 2)
    struct.pack_into("<I16s", data, 0x1c, 0x20000, b"NVN fixture")
    struct.pack_into("<4I", data, 0x70, 0x80, 0x40, 0x100, 0x240)
    struct.pack_into("<4s12xQ", data, 0x80, b"ACI0", 1234)
    struct.pack_into("<4s", data, 0x300, b"ACID")
    return data


def module(index, image, sizes, section=None):
    header = bytearray(0x100)
    header[:4] = b"NSO0"
    header[0x40:0x60] = bytes([index]) * 32
    start = 0
    for i, size in enumerate(sizes):
        struct.pack_into("<III", header, 0x10 + 16 * i, 0x100 + start, start, size)
        start += size
    body = bytearray(image.ljust(start, b"\0"))
    if section is not None:
        strings = b"\0nvnBootstrapLoader\0"
        struct.pack_into("<4I", header, 0x90, 0xfe00, len(strings), 0xff00, 48)
        body[0x1fe00:0x1fe00 + len(strings)] = strings
        struct.pack_into("<IBBHQQ", body, 0x1ff00 + 24, 1, 0x12, 0, section, 4, 4)
    return header + body


def run(status, expected=0x6543abcd, main_section=0, provider_section=1):
    main = module(2, code[unit:5 * unit], [unit, unit, 2 * unit], main_section)
    struct.pack_into("<I", main, 0x100 + 2 * unit + 8, expected)
    (app / "main").write_bytes(main)
    (app / "subsdk3").write_bytes(module(3, code[5 * unit:], [unit, unit], provider_section))
    result = subprocess.run([sys.argv[1], "--until-exit", "--exefs", app], capture_output=True,
                            timeout=20, text=True)
    assert result.returncode == status, result
    data = json.loads(result.stdout)
    assert data["exit_code"] == status and data["child_code"] == 0, result
    assert data["core"] == "real" and data["frames"] == data["relaunches"] == 0, result
    assert data["build_ids"] == [f"{n:02X}" * 32 for n in (2, 1, 3)], result
    if status:
        assert "Guest breakpoint" in result.stderr, result
    print(f"expected={expected:#x} main={main_section} provider={provider_section}")
    print(result.stdout, result.stderr)


code = Path("exefs.bin").read_bytes()
unit = 65536
with tempfile.TemporaryDirectory(dir=".") as work:
    app = Path(work)
    (app / "main.npdm").write_bytes(metadata())
    (app / "rtld").write_bytes(module(1, code[:unit], [unit]))
    run(0)
    run(1, expected=0x6543abcc)
    run(1, provider_section=0)
    run(1, main_section=1)
