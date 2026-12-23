"""Launch the synthetic A64 VI and NVN guest through the real CLI."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def run(code, *options, display=True):
    env = dict(os.environ, WAYLAND_DISPLAY="/nonexistent")
    env.pop("WAYLAND_SOCKET", None)
    if not display:
        env.pop("DISPLAY", None)
    result = subprocess.run([sys.argv[1], "--until-exit", *options, guest],
                            env=env, capture_output=True, text=True, timeout=20)
    print(result.stderr, file=sys.stderr)
    assert result.returncode == code, result
    data = json.loads(result.stdout)
    assert data["core"] == "real" and data["exit_code"] == code, result
    assert data["settings"] == data["relaunches"] == 0, result
    return result.stderr


with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    guest = root / "guest.nro"
    image = bytearray(Path("window.nro").read_bytes())
    image[0x1fffc] = 3
    guest.write_bytes(image)
    assert "nvnWindowInitialize" in run(1)
    card = root / "sdmc" / "amberlith"
    card.mkdir(parents=True)
    (card / "mode").write_bytes(b"quick notime cpu nvn\n")
    assert "window unavailable" in run(1, "--windowed", "--sdmc", card.parent, display=False)
    assert not (card / "runs").exists()
    image[0x1fffc] = 0
    guest.write_bytes(image)
    run(0, "--windowed")
    run(0, "--in-process", "--windowed")
    image[0x1fffc] = 4
    guest.write_bytes(image)
    run(4, "--windowed", "--sdmc", card.parent, "--timeout-ms", "1500")
    assert not (card / "runs").exists()
