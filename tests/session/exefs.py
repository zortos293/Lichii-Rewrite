import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def metadata(program):
    data = bytearray(0x340)
    struct.pack_into("<4s8xBxBB", data, 0, b"META", 7, 33, 2)
    struct.pack_into("<I16s", data, 0x1c, 0x20000, b"Synthetic")
    struct.pack_into("<4I", data, 0x70, 0x80, 0x40, 0x100, 0x240)
    struct.pack_into("<4s12xQ", data, 0x80, b"ACI0", program)
    struct.pack_into("<4s", data, 0x300, b"ACID")
    return data


def module(index):
    size = 0x10000
    data = bytearray(0x100)
    struct.pack_into("<4s12xIII", data, 0, b"NSO0", len(data), 0, size)
    data[0x40:0x60] = bytes([index + 1]) * 32
    return data + code[index * size:(index + 1) * size]


def run(status, *args, error=None, result=None):
    output = result or root / "result.json"
    command = [*sys.argv[1:], "--result", str(output), *args]
    proc = subprocess.run(command, timeout=20, capture_output=True, text=True)
    assert proc.returncode == status, (command, proc)
    if status == 2:
        assert not proc.stdout, proc
        return
    data = json.loads(proc.stdout)
    assert data == json.loads(output.read_text()), proc
    output.unlink()
    assert data["exit_code"] == status and data["child_code"] == 0, data
    assert data["core"] == "real" and data["frames"] == data["relaunches"] == 0, data
    if error:
        assert error in proc.stderr, proc
    return data


code = Path("exefs.bin").read_bytes()
program = (1 << 32) + 0x1234
with tempfile.TemporaryDirectory(dir=".") as work:
    root = Path(work)
    app = root / "plain app"
    app.mkdir()
    npdm = app / "main.npdm"
    npdm.write_bytes(metadata(program))
    for index, name in enumerate(("rtld", "main", "subsdk3", "sdk")):
        (app / name).write_bytes(module(index))
    args = ["--until-exit", "--exefs", str(app)]
    configured = [*args, "--set", 'core.memory="gib6"']
    for mode in ([], ["--in-process"]):
        result = run(0, *mode, *configured)
        assert result["title_id"] == f"{program:016X}", result
        assert result["build_ids"] == [f"{n:02X}" * 32 for n in (2, 1, 3, 4)], result
        assert result["settings"] == 1, result
    run(1, *args, error="Guest breakpoint")
    npdm.write_bytes(metadata(program + 1))
    other = run(1, *configured, error="Guest breakpoint")
    assert other["title_id"] == f"{program + 1:016X}"
    npdm.write_bytes(metadata(program))
    run(1, *args, "--set", 'core.memory="invalid"')
    run(1, *args, "--set", "audio.volume=85")
    run(1, "--until-exit", str(app))
    run(1, "--until-exit", "--exefs", str(app / "main"))
    run(2, "--exefs", str(app))
    run(2, *args, "--sdmc", str(root))
    run(2, *args, "--fake-exit")
    run(2, *args, "--frames", "1")
    run(2, *args, str(app))
    run(2, *args, "--exefs", str(app))
    run(2, *args, result=app / "main")
    run(2, *args, result=app / "output.json")
    assert not (app / "output.json").exists()
    assert (app / "main").read_bytes() == module(1)
    npdm.unlink()
    run(1, *configured, error="Invalid ExeFS layout")
    unsupported = metadata(program)
    unsupported[0xc] = 0
    npdm.write_bytes(unsupported)
    run(1, *configured, error="Unsupported ExeFS format")
    npdm.write_bytes(metadata(program))
    (app / "sdk").write_bytes(b"NSO0")
    run(1, *configured, error="Invalid ExeFS layout")
    (app / "sdk").write_bytes(module(3))
    if sys.platform.startswith("linux") and len(sys.argv) == 2:
        alias = root / "alias"
        alias.symlink_to(app.absolute(), target_is_directory=True)
        run(1, "--until-exit", "--exefs", f"{alias}/", error="Invalid ExeFS layout")
    (app / "other").write_bytes(b"unexpected")
    run(1, *configured, error="Invalid ExeFS layout")
    (app / "other").unlink()
    main = app / "main"
    main.unlink()
    run(1, *configured, error="Invalid ExeFS layout")
    if sys.platform.startswith("linux") and len(sys.argv) == 2:
        outside = root / "outside"
        outside.write_bytes(module(1))
        main.symlink_to(outside.absolute())
        run(1, *configured, error="Invalid ExeFS layout")
        main.unlink()
        main.hardlink_to(outside)
        run(1, *configured, error="Invalid ExeFS layout")
        main.unlink()
    with main.open("wb") as file:
        file.truncate((256 << 20) + 1)
    run(1, *configured, error="ExeFS exceeds loader limits")
