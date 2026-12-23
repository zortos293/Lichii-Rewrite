import pathlib
import signal
import subprocess
import sys
import tempfile


steps = ("prepared", "created", "partial", "written", "flushed", "closed", "published", "synced")
for index, step in enumerate(steps):
    with tempfile.TemporaryDirectory() as root:
        command = [sys.argv[1], root]
        subprocess.run([*command, "seed", "A"], check=True)
        with subprocess.Popen(
            [*command, "pause", "B"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True
        ) as child:
            try:
                for expected in steps[: index + 1]:
                    actual = child.stdout.readline().strip()
                    if actual != expected:
                        raise RuntimeError(f"expected {expected}, got {actual}")
                    if actual != step:
                        child.stdin.write("\n")
                        child.stdin.flush()
            finally:
                child.kill()
                if child.wait() != -signal.SIGKILL:
                    raise RuntimeError("save writer was not killed")
        recovered = "B" if step in ("published", "synced") else "A"
        subprocess.run([*command, "read", recovered], check=True)
        if list(pathlib.Path(root).glob("*.next")):
            raise RuntimeError("abandoned stage")
        subprocess.run([*command, "write", "C"], check=True)
        subprocess.run([*command, "read", "C"], check=True)
        print(f"{step}: recovered {recovered}, recommitted C")
