#!/bin/bash
# The gate for this package.
#
# On Linux it builds everything, the card and the program included. On
# anything else it builds the rest, which is all but src/AlsaCard.cpp and
# src/main.cpp, and says what it skipped.
#
# Left out here, and run by .github/workflows/linux-audio.yml:
#
#   network   suites that need multicast on the loopback, which Linux only has
#             after `ip link set lo multicast on`
#   alsa      the live test, which needs the snd-aloop module and nine minutes
set -uo pipefail

cd "$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

skipped="alsa"
[[ "$(uname -s)" == "Linux" ]] && skipped="network|alsa"

echo "==> Configure"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release > /dev/null || {
    echo "FAIL: configure" >&2; exit 1; }

# A bare -j puts no limit on make, and it starts a compiler for every file.
jobs="$(sysctl -n hw.logicalcpu 2>/dev/null || nproc 2>/dev/null || echo 4)"
echo "==> Build"
cmake --build build -j"$jobs" > /dev/null || { echo "FAIL: build" >&2; exit 1; }

echo "==> The resampler on its own, as other programs take it"
cmake -S src/resampler -B build/resampler-alone -DCMAKE_BUILD_TYPE=Release > /dev/null \
    && cmake --build build/resampler-alone -j"$jobs" > /dev/null || {
    echo "FAIL: the resampler does not build alone" >&2; exit 1; }

echo "==> Tests"
ctest --test-dir build --output-on-failure -R '^Audiod\.' -LE "$skipped" || {
    echo "FAIL: tests" >&2; exit 1; }

if [[ "$(uname -s)" == "Linux" ]]; then
    echo "==> The program reads its own example"
    build/aes67-audiod --check --config examples/aes67-audiod.json || {
        echo "FAIL: the example is refused" >&2; exit 1; }
else
    echo "==> Not Linux: the card and the program were not built"
fi

# ---------------------------------------------------------------------------
# The analysis half, under AES67_ANALYSE=1, in the same steps as
# aes67-linux-ptpd's: clang-tidy, cppcheck, the suites under ASan and UBSan.
# ---------------------------------------------------------------------------
if [ "${AES67_ANALYSE:-0}" = "1" ]; then
  echo "==> Static analysis"
  # This package's sources, and of the shared ones those it is built from: the
  # database has all of the macOS driver's.
  ../../scripts/check-tidy.sh build --built aes67-linux-audio aes67-macos-driver \
      aes67-ravenna aes67-core aes67-profiles || { echo "FAIL: clang-tidy" >&2; exit 1; }

  cppcheck_bin="${CPPCHECK:-}"
  if [ -z "$cppcheck_bin" ]; then
    for candidate in "$HOME/.local/venvs/cpptools/bin/cppcheck" "$(command -v cppcheck || true)"; do
      [ -x "$candidate" ] && { cppcheck_bin="$candidate"; break; }
    done
  fi

  echo "==> cppcheck"
  if [ -n "$cppcheck_bin" ]; then
    "$cppcheck_bin" --quiet --error-exitcode=1 --enable=warning,performance,portability \
      --inline-suppr --std=c++20 --language=c++ -U AES67_PROFILES_LOG_HEADER \
      --suppress=missingInclude --suppress=missingIncludeSystem \
      --suppress=normalCheckLevelMaxBranches \
      -I src -I src/resampler src/ || { echo "FAIL: cppcheck" >&2; exit 1; }
  else
    echo "FAIL: no cppcheck found; scripts/setup-tools.sh at the root installs it" >&2; exit 1
  fi

  echo "==> Sanitizers (address, undefined)"
  cmake --fresh -S . -B build-san -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DAES67_SANITIZE=address,undefined > /dev/null \
    || { echo "FAIL: sanitizer configure" >&2; exit 1; }
  cmake --build build-san -j"$jobs" > /dev/null || { echo "FAIL: sanitizer build" >&2; exit 1; }
  UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1" \
      ctest --test-dir build-san --output-on-failure -R '^Audiod\.' -LE "$skipped" \
    || { echo "FAIL: tests under sanitizers" >&2; exit 1; }
else
  echo "==> Analysis skipped: clang-tidy, cppcheck and sanitizers (AES67_ANALYSE=1 to run them)"
fi

echo "==> PASS"
