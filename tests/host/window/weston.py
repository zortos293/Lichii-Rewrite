"""Run one display test on its own headless Weston, then disconnect the client."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


def run(directory: Path) -> int:
    env = dict(os.environ, XDG_RUNTIME_DIR=str(directory), WAYLAND_DISPLAY="window-test")
    (directory / "weston.ini").write_text(
        "[shell]\npanel-position=none\nanimation=none\nstartup-animation=none\nlocking=false\n"
    )
    with subprocess.Popen(
        ["weston", "--backend=headless", "--renderer=pixman", "--debug", "--socket=window-test",
         "--width=320", "--height=240", "--scale=2", f"--config={directory}/weston.ini", "--idle-time=0"],
        env=env, cwd=directory,
    ) as server:
        try:
            deadline = time.monotonic() + 10
            while not (directory / "window-test").is_socket():
                if server.poll() is not None or time.monotonic() > deadline:
                    raise RuntimeError("Weston failed to start")
                time.sleep(0.01)
            with subprocess.Popen([sys.argv[1]], cwd=directory, env=env) as test:
                try:
                    deadline = time.monotonic() + 20
                    while not (directory / "disconnect").exists():
                        if test.poll() is not None:
                            return test.returncode
                        if time.monotonic() > deadline:
                            raise RuntimeError("No disconnect request")
                        time.sleep(0.01)
                    server.terminate()
                    return test.wait(timeout=10)
                finally:
                    if test.poll() is None:
                        test.kill()
        finally:
            if server.poll() is None:
                server.terminate()


with tempfile.TemporaryDirectory() as runtime:
    sys.exit(run(Path(runtime)))
