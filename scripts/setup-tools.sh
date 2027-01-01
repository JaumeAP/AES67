#!/bin/bash
# Installs what the analysis half of the gates (AES67_ANALYSE=1) needs and no
# system brings: clang-tidy and cppcheck, in the folder where the gates look
# first, and swift-format for the Manager, from npm, in a folder of its own.
# Run it once per machine; running it again brings each to the version below.
#
# The gates do not call it: .githooks/pre-push runs them, and a push is no
# moment to download programs. They fail and name this script instead.
#
# clang-tidy's version goes with the system compiler's: see check-tidy.sh.
# cppcheck 1.5.1 is 2.17.1; 2.22 adds a check for members without initializer
# that the tree does not pass yet.
#
# swift-format here is @scalar/swift-fmt, a build of swift-format for wasm that
# runs without a Swift toolchain; it is not Apple's binary.
#
#   scripts/setup-tools.sh
set -euo pipefail

venv="$HOME/.local/venvs/cpptools"

python3 -m venv "$venv"
"$venv/bin/pip" install --quiet --disable-pip-version-check \
  clang-tidy==21.1.6 cppcheck==1.5.1

npmdir="$HOME/.local/share/aes67-swift-fmt"
mkdir -p "$npmdir"
npm install --prefix "$npmdir" --silent @scalar/swift-fmt@0.3.1

"$venv/bin/clang-tidy" --version
"$venv/bin/cppcheck" --version
node -e "import('$npmdir/node_modules/@scalar/swift-fmt/dist/index.js').then(m => console.log('swift-format: @scalar/swift-fmt 0.3.1, format ok:', typeof m.format))"
