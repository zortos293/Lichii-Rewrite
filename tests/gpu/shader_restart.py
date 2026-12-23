import hashlib
import subprocess
import sys
import tempfile
from pathlib import Path


def run(directory, expected, tag="[.restart]", *options):
    result = subprocess.run([*sys.argv[1:], tag, *options], cwd=directory, capture_output=True, text=True)
    print(result.stdout, result.stderr, flush=True)
    result.check_returncode()
    if f"guest translations: {expected}" not in result.stdout.splitlines():
        raise AssertionError(f"expected {expected} guest translations")


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    cache = root / "cache"
    state = root / "state"
    cache.mkdir(mode=0o700)
    state.mkdir(mode=0o700)
    data = cache / "shaders.cache"
    receipt = state / "shaders.sha256"
    run(root, 2)
    run(root, 0)
    original = data.read_bytes()
    trusted = receipt.read_bytes()
    if len(original) > 16 * 1024 * 1024 or hashlib.sha256(original).digest() != trusted:
        raise AssertionError("missing or invalid private snapshot")

    (cache / "shaders.cache.next").write_bytes(b"unfinished")
    run(root, 0)
    if (cache / "shaders.cache.next").exists():
        raise AssertionError("abandoned stage not cleaned up")

    data.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
    run(root, 2)
    receipt.unlink()
    run(root, 2)
    with data.open("wb") as stream:
        stream.truncate(16 * 1024 * 1024 + 1)
    run(root, 2)

    for incompatible in (b"old-version" + original, original[:-1]):
        data.write_bytes(incompatible)
        receipt.write_bytes(hashlib.sha256(incompatible).digest())
        run(root, 2)
    run(root, 0)

    run(root, 4, "[.inputs]", "-c", "seed")
    run(root, 0, "[.inputs]", "-c", "change")
    receipt.write_bytes(trusted)
    run(root, 2)
    run(root, 0)

    run(root, 4, "[.feedback]")
    run(root, 0, "[.feedback]")
    run(root, 6, "[.swizzle]")
    run(root, 0, "[.swizzle]")
    run(root, 8, "[.patch]")
    run(root, 0, "[.patch]")
