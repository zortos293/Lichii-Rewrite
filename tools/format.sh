#!/usr/bin/env bash
# Formats the C and C++ files. With --check, only reports what would change.
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."
root="${LICHII_TOOLCHAIN_DIR:-$HOME/.local/share/lichii-toolchain}"
case "$(uname -s)" in
Darwin) package=llvm-macos ;;
Linux) package=llvm ;;
*) package=llvm-mingw ;;
esac
version="$(python3 -c "import json; print(json.load(open('cmake/toolchain.json'))['packages']['$package']['version'])")"
arguments=(-i)
[ "${1:-}" != --check ] || arguments=(--dry-run --Werror)

git ls-files -z --cached --others --exclude-standard '*.c' '*.cpp' '*.h' '*.hpp' '*.hpp.in' |
    xargs -0 "$root/$package-$version/bin/clang-format" --style=file "${arguments[@]}"
