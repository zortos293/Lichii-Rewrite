"""Generate a private copy of Zstd's single-file decoder for ZBIC."""

import re
import subprocess
import sys
from pathlib import Path


def generate(root: Path, output: Path) -> None:
    directory = root / "build/single_file_libs"
    source = subprocess.check_output(
        [sys.executable, "-X", "utf8", "combine.py", "-r", "../../lib",
         "-x", "legacy/zstd_legacy.h", "zstddeclib-in.c"],
        cwd=directory, encoding="utf-8",
    )
    dispatch = "return FSE_readNCount_body("
    if source.count(dispatch) != 2 or source.count("0xFD2FB528") != 1:
        raise ValueError("check the Zstd pin's FSE dispatch and frame magic")
    source = source.replace(dispatch, "return LichiiReadCounts(")
    source = source.replace("0xFD2FB528", "0x4349425A")
    source = re.sub(r"\b(ZSTD(?:ERROR)?_|FSE_|HUF_|ERR_|g_debuglevel\b)", r"LxBic_\1", source)
    output.write_text(
        "#include <stddef.h>\n"
        "size_t LichiiReadCounts(short*, unsigned*, unsigned*, const void*, size_t);\n"
        + source, encoding="utf-8",
    )


if __name__ == "__main__":
    generate(Path(sys.argv[1]), Path(sys.argv[2]))
