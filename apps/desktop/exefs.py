from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests/session"))
from application import metadata, module


def romfs():
    data = bytearray(0x200)
    struct.pack_into("<10Q", data, 0, 0x50, 0x208, 4, 0x20c, 24, 0x224, 4, 0x228, 36, 0x200)
    data += b"desktop!"
    empty = 0xffffffff
    data += struct.pack("<8I", 0, 0, empty, empty, 0, empty, 0, 0)
    data += struct.pack("<IIQQII4s", 0, empty, 0, 8, empty, 4, b"item")
    return data


def video_module(window):
    header = module(window, 0)[:0x100]
    header[0x40:0x60] = b"\x03" * 32
    struct.pack_into("<3I", header, 0x20, 0x10100, 0x10000, 0x10000)
    struct.pack_into("<3I", header, 0x30, 0x20100, 0x20000, 0x20000)
    tags = dict(struct.iter_unpack("<QQ", window[0x20000:0x20060]))
    struct.pack_into("<4I", header, 0x90, tags[5] - 0x10000, tags[10], tags[6] - 0x10000, 2 * tags[11])
    struct.pack_into("<I", window, 0x1fffc, 4)
    return header + window


code = bytearray(Path(sys.argv[1]).read_bytes())
Path("main.npdm").write_bytes(metadata((1 << 32) + 0x1234))
Path("rtld").write_bytes(module(code, 0))
Path("unmounted").write_bytes(module(code, 1))
image = romfs()
Path("plain data.romfs").write_bytes(image)
struct.pack_into("<I", code, 0x18000, len(image))
code[0x18004:0x18004 + len(image)] = image
Path("main").write_bytes(module(code, 1))

if len(sys.argv) == 3:
    exit_process = code.index(struct.pack("<II", 0xd40000e1, 0xd4200040))
    branch_to_video = 0x14000000 | ((len(code) - exit_process) // 4)
    struct.pack_into("<I", code, exit_process, branch_to_video)
    Path("present").write_bytes(module(code, 1))
    Path("subsdk3").write_bytes(video_module(bytearray(Path(sys.argv[2]).read_bytes())))
