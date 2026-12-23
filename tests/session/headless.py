import json
from pathlib import Path
import subprocess
import sys


def run(code, *options, result=True):
    path = Path("result file.json")
    path.unlink(missing_ok=True)
    command = [*sys.argv[1:], "--result", str(path), *options]
    completed = subprocess.run(command, timeout=15, stdout=subprocess.PIPE, text=True)
    assert completed.returncode == code, (command, completed)
    if result:
        data = json.loads(path.read_text())
        assert data == json.loads(completed.stdout), completed
        assert data["exit_code"] == code
        return data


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
    assert run(1, *mode, "no-such-file")["frames"] == 0
    assert run(4, *mode, "--timeout-ms", "1500", "--fake-hang", "fake input.bin")["frames"] >= 1

run(2, "--frames", "0", "fake input.bin", result=False)
run(2, "--set", "invalid", "fake input.bin", result=False)
run(86, "--in-process", "--fake-crash", "fake input.bin", result=False)
assert run(3, "--fake-crash", "fake input.bin")["child_code"] == 86

source = Path("sample λ.bin")
source.write_bytes(b"test")
run(0, str(source))
run(2, "--result", str(source), str(source), result=False)
assert source.read_bytes() == b"test"
