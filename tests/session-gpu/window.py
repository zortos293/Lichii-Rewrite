"""Launch the synthetic A64 VI and NVN guest through the real CLI."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def run(code, *options, frames, display=True):
    env = dict(os.environ, WAYLAND_DISPLAY="/nonexistent")
    env.pop("WAYLAND_SOCKET", None)
    if not display:
        env.pop("DISPLAY", None)
    output = root / "session.json"
    output.unlink(missing_ok=True)
    result = subprocess.run([sys.argv[1], "--until-exit", "--result", output, *options, guest],
                            env=env, capture_output=True, text=True, timeout=20)
    print(result.stderr, file=sys.stderr)
    assert result.returncode == code, result
    data = json.loads(result.stdout)
    assert data == json.loads(output.read_text()), result
    assert data["core"] == "real" and data["exit_code"] == code, result
    assert data["settings"] == data["relaunches"] == 0, result
    assert data["frames"] == frames, result
    return result.stderr


with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    guest = root / "guest.nro"
    image = bytearray(Path("window.nro").read_bytes())
    image[0x1fffc] = 3
    guest.write_bytes(image)
    assert "nvnWindowInitialize" in run(1, frames=0)
    card = root / "sdmc" / "amberlith"
    card.mkdir(parents=True)
    (card / "mode").write_bytes(b"quick notime cpu nvn\n")
    assert "window unavailable" in run(1, "--windowed", "--sdmc", card.parent, frames=0, display=False)
    assert not (card / "runs").exists()
    image[0x1fffc] = 0
    guest.write_bytes(image)
    run(0, "--windowed", frames=3)
    run(0, "--in-process", "--windowed", frames=3)
    image[0x1fffc] = 1
    guest.write_bytes(image)
    assert "nvnWindowAcquireTexture" in run(1, "--windowed", "--sdmc", card.parent, frames=2)
    assert not (card / "runs").exists()
    image[0x1fffc] = 4
    guest.write_bytes(image)
    run(4, "--windowed", "--sdmc", card.parent, "--timeout-ms", "1500", frames=3)
    assert not (card / "runs").exists()
