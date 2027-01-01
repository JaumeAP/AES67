#!/bin/bash
# Installs what the analysis half of the gates (AES67_ANALYSE=1) needs and no
# system brings: clang-tidy and cppcheck, in the folder where the gates look
# first. Run it once per machine; running it again brings both to the versions
# below.
#
# The gates do not call it: .githooks/pre-push runs them, and a push is no
# moment to download programs. They fail and name this script instead.
#
# clang-tidy's version goes with the system compiler's: see check-tidy.sh.
# cppcheck 1.5.1 is 2.17.1; 2.22 adds a check for members without initializer
# that the tree does not pass yet.
#
#   scripts/setup-tools.sh
set -euo pipefail

venv="$HOME/.local/venvs/cpptools"

python3 -m venv "$venv"
"$venv/bin/pip" install --quiet --disable-pip-version-check \
  clang-tidy==21.1.6 cppcheck==1.5.1

"$venv/bin/clang-tidy" --version
"$venv/bin/cppcheck" --version
