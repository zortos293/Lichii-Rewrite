import argparse
import base64
import json
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib


def check_png(data, width, height):
    assert data.startswith(b"\x89PNG\r\n\x1a\n")
    assert struct.unpack_from(">II", data, 16) == (width, height)
    offset = 8
    pixels = bytearray()
    while offset < len(data):
        size, kind = struct.unpack_from(">I4s", data, offset)
        chunk = data[offset + 8:offset + 8 + size]
        assert zlib.crc32(kind + chunk) == struct.unpack_from(">I", data, offset + 8 + size)[0]
        if kind == b"IDAT":
            pixels.extend(chunk)
        offset += 12 + size
    assert kind == b"IEND" and offset == len(data)
    rows = zlib.decompress(pixels)
    stride = width * 3 + 1
    assert len(rows) == height * stride
    assert rows[:4] == bytes(4) and rows[stride - 3:stride] == bytes([210] * 3)
    scale = height // 16
    first_t = (height - 5 * scale) // 2 * stride + 1 + (width - 15 * scale) // 2 * 3
    assert rows[first_t:first_t + 3] == b"\xff\xff\xff"


def check_server(address):
    with socket.create_connection(address, timeout=10) as connection, connection.makefile("rb") as replies:
        def call(method, **params):
            request = json.dumps({"id": 7, "method": method, "params": params})
            connection.sendall(request.encode() + b"\n")
            reply = json.loads(replies.readline())
            assert reply["id"] == 7, reply
            return reply

        connection.sendall(b"not-json\n{\"id\":4,\"method\":\"sta")
        assert "error" in json.loads(replies.readline())
        connection.sendall(b'tus\"}\n{"id":5,"method":"status"}\n')
        assert [json.loads(replies.readline())["id"] for _ in range(2)] == [4, 5]
        status = call("status", fps_window_ms=0)["result"]
        assert status["synthetic"] and status["state"] == "running" and status["presents"] > 0
        assert "error" in call("status", fps_window_ms=-1)
        tail = call("log_tail", limit=1)["result"]
        assert tail["more"] and "first frame" in tail["lines"][0]
        assert call("log_tail", after=tail["next"])["result"]["lines"] == []
        page = call("log_tail", after=1, limit=1)["result"]
        assert page["more"] and page["next"] == 2 and "running" in page["lines"][0]
        assert len(call("log_tail", contains="loading")["result"]["lines"]) == 1
        assert "error" in call("log_tail", limit=0)
        assert "error" in call("log_tail", after="1")
        for method in ("read_memory", "input", "fake.crash", "pause", "capture_bundle"):
            assert "error" in call(method)
        assert "error" in call("screenshot", save=True)
        assert "error" in call("screenshot", height=2161)
        small = call("screenshot", height=144)["result"]
        assert small["synthetic"] and small["frame"] > status["presents"]
        check_png(base64.b64decode(small["png_base64"], validate=True), 256, 144)
        shot = call("screenshot")["result"]
        png = base64.b64decode(shot["png_base64"], validate=True)
        check_png(png, 1280, 720)
        connection.sendall(b" " * 4096)
        assert not replies.readline()
        return png


def check_client(tools, address, root, png):
    def call(method, *options):
        command = [sys.executable, "-I", tools / "debug_mcp.py", "--server", "%s:%d" % address,
                   "--call", json.dumps({"method": method}), *options]
        return json.loads(subprocess.check_output(command, timeout=20))

    status = call("status")
    log = call("log_tail")
    shot = call("screenshot", "--out", root / "test.png")
    assert status["synthetic"] and status["presents"] > 0
    assert log["synthetic"] and any("first frame" in line for line in log["lines"])
    assert shot["synthetic"] and Path(shot["png"]).read_bytes() == png
    print(f"debug_mcp.py: {status['title']}, {status['presents']} presents, "
          f"{len(log['lines'])} lines, {shot['width']}x{shot['height']} PNG")


def check_bundle(path, tools, png):
    with zipfile.ZipFile(path) as archive:
        assert archive.testzip() is None
        manifest = json.loads(archive.read("bundle.json"))
        assert manifest["format"] == "lichii-bug-bundle" and manifest["version"] == 1
        assert manifest["synthetic"] and not manifest["frame"]["captured"]
        assert manifest["bytes"] == path.stat().st_size <= manifest["size_limit"]
        assert manifest["played_ms"] >= 0 and manifest["presents"] > 0
        assert manifest["module_keys"] == ["0000000000000011"]
        assert manifest["shader_keys"] == ["000000000000002A"]
        assert manifest["frame_times"]["frames"] == min(manifest["presents"], 600)
        assert abs(manifest["frame_times"]["fps"] - 60) < 0.01
        for part in manifest["parts"]:
            assert archive.getinfo(part["path"]).compress_size == part["bytes"]
        assert b"ended" in archive.read("logs/eden_log.txt")
        assert all(b"omit-raw-override" not in archive.read(name) for name in archive.namelist())
        if png:
            assert archive.read("screenshot.png") == png
    if tools:
        subprocess.run([sys.executable, "-I", tools / "bundle_index.py", path], check=True, timeout=20)
        page = (path.with_suffix("") / "index.html").read_text(encoding="utf-8")
        assert all(item in page for item in ("Synthetic P3 fixture", "screenshot.png", "logs/eden_log.txt"))
        print(f"bundle_index.py: {len(manifest['parts'])} parts and manifest, {manifest['bytes']} bytes")


def run(command, root, listen, tools):
    (root / "synthetic.bin").write_bytes(b"original P3 test")
    with subprocess.Popen([*command, *(["--listen"] if listen else [])], cwd=root,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as fixture:
        try:
            ready = fixture.stdout.readline().strip()
            png = None
            if listen:
                address = ("127.0.0.1", int(ready))
                png = check_server(address)
                if tools:
                    check_client(tools, address, root, png)
            else:
                assert ready == "off"
        finally:
            fixture.communicate("\n", timeout=15)
        assert fixture.returncode == 0
    check_bundle(root / "lichii-bug-fixture.zip", tools if listen else None, png)


parser = argparse.ArgumentParser()
parser.add_argument("--legacy", type=Path, help="unchanged Lichii tools/nx2 directory")
parser.add_argument("command", nargs=argparse.REMAINDER)
args = parser.parse_args()
args.command[-1] = str(Path(args.command[-1]).resolve())
for enabled in (False, True):
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(args.command, Path(directory), enabled, args.legacy)
