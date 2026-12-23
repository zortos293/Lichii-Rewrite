import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def run(code, *options, result=True, core="fake"):
    path = Path("result file.json")
    path.unlink(missing_ok=True)
    command = [*sys.argv[1:], "--result", str(path), *options]
    completed = subprocess.run(command, timeout=15, stdout=subprocess.PIPE, text=True)
    assert completed.returncode == code, (command, completed)
    if result:
        data = json.loads(path.read_text())
        assert data == json.loads(completed.stdout), completed
        assert data["exit_code"] == code
        assert data["core"] == core, data
        assert data["relaunches"] == 0, data
        return data


def homebrew(path, instruction):
    segment = 65536
    image = bytearray(3 * segment)
    struct.pack_into("<I", image, 0, 0x14000020)
    struct.pack_into("<4sII", image, 0x10, b"NRO0", 0, len(image))
    for i in range(3):
        struct.pack_into("<II", image, 0x20 + i * 8, i * segment, segment)
    struct.pack_into("<I", image, 0x38, segment)
    struct.pack_into("<I", image, 0x80, instruction)
    path.write_bytes(image)


for mode in ([], ["--in-process"]):
    report = run(0, *mode, "--frames", "3", "--set", "audio.volume=85", "fake input.bin")
    assert report["frames"] >= 3
    assert report["settings"] == 1
    assert report["cancelled_applets"] == 1
    assert report["core"] == "fake"
    failed_write = subprocess.run([*sys.argv[1:], *mode, "--result", ".", "fake input.bin"],
                                  timeout=15, stdout=subprocess.PIPE, text=True)
    assert failed_write.returncode == 1, failed_write
    assert json.loads(failed_write.stdout)["exit_code"] == failed_write.returncode, failed_write
    assert json.loads(failed_write.stdout)["core"] == "fake"
    assert run(1, *mode, "no-such-file")["frames"] == 0
    assert run(4, *mode, "--timeout-ms", "1500", "--fake-hang", "fake input.bin")["frames"] >= 1
    assert run(1, *mode, "--until-exit", "fake input.bin", core="real")["frames"] == 0
    exited = run(0, *mode, "--until-exit", "--fake-exit", "fake input.bin")
    assert exited["frames"] == 0 and exited["cancelled_applets"] == 1
    run(1, *mode, "--until-exit", "--fake-exit", "no-such-file")
    run(4, *mode, "--until-exit", "--timeout-ms", "1500", "--fake-hang", "fake input.bin")
    with tempfile.TemporaryDirectory(dir=".") as root:
        sd = Path(root) / "test sd"
        directory = sd / "amberlith"
        directory.mkdir(parents=True)
        args = [*mode, "--until-exit", "--sdmc", str(sd)]
        fixture = [*args, "--fake-exit", "fake input.bin"]
        run(1, *fixture)
        selection = directory / "mode"
        selection.write_bytes(b"x" * 1025)
        run(1, *fixture)
        if sys.platform.startswith("linux") and len(sys.argv) == 2:
            other = Path(root) / "outside"
            other.write_bytes(b"not shared")
            selection.unlink()
            selection.symlink_to(other.absolute())
            run(1, *fixture)
            selection.unlink()
            selection.hardlink_to(other)
            run(1, *fixture)
            selection.unlink()
            assert other.read_bytes() == b"not shared"
        selection.write_bytes(b"quick notime cpu fs kernel service\n")
        run(1, *args, "fake input.bin", core="real")
        nro = Path(root) / "synthetic.nro"
        homebrew(nro, 0xd40000e1)
        guest = run(0, *mode, "--until-exit", str(nro), core="real")
        assert guest["frames"] == 0 and guest["cancelled_applets"] == 0
        run(1, *mode, "--until-exit", "--windowed", str(nro), core="real")
        run(1, *mode, "--until-exit", "--set", "audio.volume=85", str(nro), core="real")
        run(1, *args, str(nro), core="real")
        homebrew(nro, 0xd4200000)
        run(1, *mode, "--until-exit", str(nro), core="real")
        run(1, *args, str(nro), core="real")
        homebrew(nro, 0x14000000)
        run(4, *mode, "--until-exit", "--timeout-ms", "1500", str(nro), core="real")
        assert run(0, *fixture)["frames"] == 0
        assert not (directory / "runs").exists()
        run(2, "--result", str(selection), *fixture, result=False)
        assert selection.read_bytes() == b"quick notime cpu fs kernel service\n"
        stale = directory / "runs" / "21c75b5" / "report.jsonl"
        stale.parent.mkdir(parents=True)
        stale.write_bytes(b"stale")
        run(1, *fixture)
        assert stale.read_bytes() == b"stale"

run(2, "--frames", "0", "fake input.bin", result=False)
run(2, "--frames", "1", "--until-exit", "fake input.bin", result=False)
run(2, "--until-exit", "--frames", "1", "fake input.bin", result=False)
for incompatible in ([], ["--frames", "1"], ["--until-exit", "--windowed"],
                     ["--until-exit", "--fake-exit"], ["--until-exit", "--fake-crash"],
                     ["--until-exit", "--fake-hang"]):
    run(2, "--windowed", *incompatible, "fake input.bin", result=False)
run(2, "--fake-exit", "fake input.bin", result=False)
run(2, "--sdmc", ".", "fake input.bin", result=False)
run(2, "--set", "invalid", "fake input.bin", result=False)
run(86, "--in-process", "--fake-crash", "fake input.bin", result=False)
assert run(3, "--fake-crash", "fake input.bin")["child_code"] == 86
assert run(3, "--until-exit", "--fake-crash", "fake input.bin")["child_code"] == 86

source = Path("sample λ.bin")
source.write_bytes(b"test")
run(0, str(source))
run(2, "--result", str(source), str(source), result=False)
assert source.read_bytes() == b"test"
