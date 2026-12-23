#!/usr/bin/env python3
"""Plant one violation at a time and check that exactly the expected rule reports it."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import contract_change  # noqa: E402
import lint  # noqa: E402

CLEAN = {
    "libs/base/CMakeLists.txt": "lichii_library()\n",
    "libs/base/types.hpp": "#pragma once\n#include <cstdint>\n",
    "libs/base/assert.hpp": "#pragma once\n#define LICHII_ASSERT(x) ((x) ? 0 : 1)\n",
    "libs/session/CMakeLists.txt": "lichii_library()\n",
    "libs/session/lichii.h": "#ifndef LICHII_H\n#define LICHII_H\n#include <stdint.h>\n"
                             "#ifdef __cplusplus\nextern \"C\" {\n#endif\n#endif\n",
    "libs/os/CMakeLists.txt": "lichii_library(DEPS base)\n",
    "libs/os/ipc/CMakeLists.txt": "lichii_library(SOURCES ipc.cpp DEPS base)\n",
    "libs/os/ipc/wire.hpp": "#pragma once\n",
    "libs/os/ipc/ipc.cpp": '#include "os/ipc/wire.hpp"\n#include <vector>\n#include "base/types.hpp"\n',
    "libs/gpu/CMakeLists.txt": "lichii_library()\n",
    "libs/gpu/renderer.hpp": "#pragma once\n",
    "libs/gpu/nvn/CMakeLists.txt": "lichii_library()\n",
    "libs/gpu/nvn/nvn.hpp": "#pragma once\n",
    "libs/gpu/vk/CMakeLists.txt": "lichii_library(SOURCES vk.cpp DEPS gpu)\n",
    "libs/gpu/vk/vk.cpp": '#include "gpu/renderer.hpp"\n#include <vulkan/vulkan.h>\n',
    "libs/gpu/shader/snx/CMakeLists.txt": "lichii_library(SOURCES translate.cpp)\n",
    "libs/gpu/shader/snx/translate.cpp": "#include <nx/gpu/shader/shader.h>\n",
    "tests/gpu/CMakeLists.txt": "lichii_test(shader SOURCES shader.test.cpp)\n",
    "tests/gpu/shader.test.cpp": "#include <spirv-tools/libspirv.hpp>\n",
    "libs/cpu/CMakeLists.txt": "lichii_library()\n",
    "libs/cpu/cpu.hpp": "#pragma once\n",
    "libs/cpu/snx/CMakeLists.txt": "lichii_library(SOURCES bridge.c)\n",
    "libs/cpu/snx/bridge.c": "#include <recompiler/snx_recompiler.h>\n",
    "libs/host/CMakeLists.txt": "lichii_library(SOURCES window.cpp)\n",
    "libs/host/window.cpp": "#ifdef _WIN32\n#include <windows.h>\n#endif\n#include <SDL3/SDL.h>\n",
    "data/profiles/example.toml": 'title = "0100ABCDEF012000"\n',
}

IPC = "libs/os/ipc/ipc.cpp"
VK = "libs/gpu/vk/vk.cpp"

# name: (rule, file, text added to its end)
PLANTED = {
    "os includes Vulkan": ("layers", IPC, "#include <vulkan/vulkan.h>\n"),
    "os includes Qt": ("layers", IPC, "#include <QString>\n"),
    "os includes a Qt module": ("layers", IPC, "#include <QtCore/qglobal.h>\n"),
    "os includes SDL": ("layers", IPC, "#include <SDL3/SDL.h>\n"),
    "os includes gpu/vk": ("layers", IPC, '#include "gpu/vk/device.hpp"\n'),
    "gpu/vk includes NVN": ("layers", VK, '#include "gpu/nvn/nvn.hpp"\n'),
    "gpu/vk includes ScarletNX": ("layers", VK, "#include <scarletnx/shader.h>\n"),
    "gpu/vk includes the shader backend": ("layers", VK, "#include <nx/gpu/shader/sm86.h>\n"),
    "gpu/vk includes the test validator": ("layers", VK, "#include <spirv-tools/libspirv.hpp>\n"),
    "cpu contract includes ScarletNX": ("layers", "libs/cpu/cpu.hpp", '#include "snx_recompiler.h"\n'),
    "os includes ScarletNX": ("layers", IPC, '#include "recompiler/snx_recompiler.h"\n'),
    "base includes os": ("layers", "libs/base/types.hpp", '#include "os/ipc/wire.hpp"\n'),
    "session includes os": ("layers", "libs/session/lichii.h", '#include "os/ipc/wire.hpp"\n'),
    "os includes a system header": ("layers", IPC, "#include <windows.h>\n"),
    "undeclared third-party header": ("layers", IPC, "#include <boost/asio.hpp>\n"),
    "header found by a relative path": ("layers", IPC, '#include "wire.hpp"\n'),
    "forbidden CMake dependency": ("layers", "libs/os/CMakeLists.txt", "lichii_library(DEPS base gpu/vk)\n"),
    "macro": ("macros", IPC, "#define TWICE(x) ((x) * 2)\n"),
    "macro in a C header": ("macros", "libs/session/lichii.h", "#define LX_API_VERSION 1\n"),
    "platform check outside host": ("macros", IPC, "#ifdef _WIN32\n#endif\n"),
    "platform check with defined": ("macros", IPC, "#if defined(__linux__)\n#endif\n"),
    "title id": ("title-ids", IPC, "constexpr auto kGame = 0x0100ABCDEF012000;\n"),
    "Switch 2 title id": ("title-ids", IPC, "constexpr auto kGame = 0x0400abcdef012000;\n"),
    "title id with separators": ("title-ids", IPC, "constexpr auto kGame = 0x0100'ABCD'EF01'2000;\n"),
    "title id in a string": ("title-ids", IPC, 'constexpr auto kGame = "0100ABCDEF012000";\n'),
    "getenv": ("environment", IPC, 'const char* debug = std::getenv("LICHII_DEBUG");\n'),
    "comment that marks a gap": ("comments", IPC, "// TODO: return the real value\n"),
    "comment that admits a stub": ("comments", IPC, "return 0; // stubbed\n"),
    "long comment": ("comments", IPC, "// one\n// two\n// three\n"),
    "long block comment": ("comments", IPC, "/* one\n   two\n   three */\n"),
}

ALLOWED = {
    "two lines of comment": (IPC, "// one\n// two\n"),
    "copyright of ported code": (IPC, "// SPDX-FileCopyrightText: 2018 someone\n// one\n// two\n// three\n"),
    "the console's own program ids": (IPC, "constexpr auto kQlaunch = 0x0100000000001000;\n"),
    "a byte mask": (IPC, "constexpr auto kOnes = 0x0101010101010101;\n"),
}


class LintTest(unittest.TestCase):
    def lint(self, changes: dict[str, str]) -> list[lint.Finding]:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for path, text in (CLEAN | changes).items():
                (root / path).parent.mkdir(parents=True, exist_ok=True)
                (root / path).write_text(text)
            subprocess.run(["git", "init", "-q", directory], check=True)
            return lint.check(root)

    def test_clean_tree_has_no_findings(self):
        self.assertEqual(self.lint({}), [])

    def test_each_planted_violation_is_reported(self):
        for name, (rule, path, text) in PLANTED.items():
            with self.subTest(name):
                findings = self.lint({path: CLEAN[path] + text})
                self.assertEqual({(f.rule, f.path) for f in findings},
                                 {("unfinished" if name.startswith("comment that") else rule, path)}, findings)

    def test_allowed_text_is_not_reported(self):
        for name, (path, text) in ALLOWED.items():
            with self.subTest(name):
                self.assertEqual(self.lint({path: CLEAN[path] + text}), [])

    def test_source_missing_from_its_target(self):
        findings = self.lint({"libs/os/ipc/lost.cpp": "\n"})
        self.assertEqual([(f.rule, f.path) for f in findings], [("targets", "libs/os/ipc/lost.cpp")])

    def test_folder_without_a_target(self):
        findings = self.lint({"libs/os/new/new.cpp": "\n"})
        self.assertEqual([(f.rule, f.path) for f in findings], [("targets", "libs/os/new/new.cpp")])


class ContractChangeTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.git("init", "-q", "-b", "main")
        self.commit("libs/cpu/cpu.hpp", "#pragma once\n")
        self.git("checkout", "-q", "-b", "topic")

    def git(self, *command: str):
        identity = ["-c", "user.name=test", "-c", "user.email=test@example.com", "-c", "commit.gpgsign=false"]
        subprocess.run(["git", "-C", str(self.root), *identity, *command], check=True, stdout=subprocess.DEVNULL)

    def commit(self, path: str, text: str):
        (self.root / path).parent.mkdir(parents=True, exist_ok=True)
        (self.root / path).write_text(text)
        self.git("add", "-A")
        self.git("-c", "core.hooksPath=/dev/null", "commit", "-q", "-m", "change")

    def run_check(self, title: str) -> int:
        script = Path(contract_change.__file__)
        return subprocess.run([sys.executable, str(script), "--root", str(self.root), "--base", "main",
                               "--title", title], stdout=subprocess.DEVNULL).returncode

    def test_changed_contract_needs_its_own_pull_request(self):
        self.commit("libs/cpu/cpu.hpp", "#pragma once\nstruct Thread;\n")
        self.assertEqual(self.run_check("Dispatch table"), 1)
        self.assertEqual(self.run_check("Contract: name the guest thread"), 0)

    def test_new_contract_is_free(self):
        self.commit("libs/gpu/renderer.hpp", "#pragma once\n")
        self.assertEqual(self.run_check("GPU contracts"), 0)


if __name__ == "__main__":
    unittest.main()
