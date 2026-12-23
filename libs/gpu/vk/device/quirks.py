"""Compile the pinned ScarletNX extension_bans.txt into a typed table."""

import json
from pathlib import Path
import sys


DRIVERS = {
    "amd-proprietary": "AMD_PROPRIETARY",
    "amdvlk": "AMD_OPEN_SOURCE",
    "anv": "INTEL_OPEN_SOURCE_MESA",
    "intel-windows": "INTEL_PROPRIETARY_WINDOWS",
    "lavapipe": "MESA_LLVMPIPE",
    "mali": "ARM_PROPRIETARY",
    "moltenvk": "MOLTENVK",
    "nvidia": "NVIDIA_PROPRIETARY",
    "nvk": "MESA_NVK",
    "panvk": "MESA_PANVK",
    "powervr": "IMAGINATION_PROPRIETARY",
    "qualcomm": "QUALCOMM_PROPRIETARY",
    "radv": "MESA_RADV",
    "samsung": "SAMSUNG_PROPRIETARY",
    "turnip": "MESA_TURNIP",
}


def version(driver, text):
    parts = list(map(int, text.split(".")))
    if driver == "intel-windows":
        return (parts[-2] << 14) | parts[-1]
    if driver == "nvidia":
        major, minor, patch = parts
        return (major << 22) | (minor << 14) | (patch << 6)
    major, minor, patch = parts
    return (major << 22) | (minor << 12) | patch


def bounds(driver, versions):
    low, high = 0, 0xffffffff
    if versions != "*":
        words = iter(versions.split())
        for op, value in zip(words, words, strict=True):
            if op == ">=":
                low = version(driver, value)
            elif op == "<":
                high = version(driver, value) - 1
            else:
                raise ValueError(versions)
    return f"{{{low}u, {high}u}}"


def gpu_ranges(devices):
    if devices == "*":
        return "{}"
    ranges = []
    for item in devices.split(","):
        first, _, last = item.partition("-")
        ranges.append(f"{{{int(first, 16)}, {int(last or first, 16)}}}")
    return "{" + ", ".join(ranges) + "}"


def generate(path, target):
    lines = path.read_text(encoding="utf-8").splitlines()
    for line in lines[:2]:
        yield "//" + line.removeprefix("#")
    yield f'constexpr std::string_view kSystem = "{target}";'
    yield "constexpr Quirk kTable[] = {"
    for number, line in enumerate(lines, 1):
        if not line or line.startswith(("#", "key |")):
            continue
        key, action, driver, versions, systems, devices, reason, source, retest, checked, _ = (
            field.strip() for field in line.split("|")
        )
        if not all((key, reason, source, retest, checked)):
            raise ValueError(f"Incomplete quirk on line {number}")
        fields = [str(number), json.dumps(key), f"Action::{action.title()}",
                  "VK_DRIVER_ID_" + DRIVERS[driver], bounds(driver, versions),
                  json.dumps(systems), gpu_ranges(devices)]
        fields.extend(map(json.dumps, (reason, source, retest, checked)))
        yield "    {" + ", ".join(fields) + "},"
    yield "};"


if __name__ == "__main__":
    spec, output, system = sys.argv[1:]
    target = "macos" if system == "Darwin" else system.lower()
    table = "\n".join(generate(Path(spec), target))
    Path(output).parent.mkdir(parents=True, exist_ok=True)
    Path(output).write_text(table + "\n", encoding="utf-8")
