#!/bin/bash
# The macOS build and tests of this package. .github/workflows/macos.yml runs
# them on a hosted Mac too, and off macOS the portable half is what there is.
#
# Usage:
#   scripts/gate.sh            incremental build in build/
#   scripts/gate.sh --clean    wipe build/ first, like a fresh runner
#
# This package's gate. The monorepo's scripts/gate.sh runs it along with the
# other packages', and .githooks/pre-push runs that for the packages a push
# touches (scripts/gate-select.sh). Set SKIP_LOCAL_CI=1, or push with
# --no-verify, to skip it for one push.
#
# AES67_SKIP_TIMING=1 leaves the `timing` suites out of the analysis half's
# sanitizer run too: a hosted Mac misses their wall-clock limits.
set -uo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$repo_root"

build_dir="build"
sanitize=""
analyse=0
for arg in "$@"; do
  case "$arg" in
    --analyse|--analyze)
      analyse=1
      ;;
    --clean)
      echo "==> Removing $build_dir (clean run)"
      rm -rf "$build_dir"
      ;;
    --sanitize)
      # Its own build dir and its own flags: sanitizer builds are slower and
      # link differently, so sharing build/ would force a full rebuild every
      # time you switch back. Not part of the pre-push gate -- a push should
      # not wait for an instrumented rebuild -- run it deliberately before
      # anything that touches the ring buffer or the IO path.
      build_dir="build-san"
      sanitize="address,undefined"
      ;;
    --tsan)
      # ThreadSanitizer is the one that has a chance at the SPSC ring buffer
      # and the IO/network thread boundary. It cannot prove the lock-free code
      # correct, only catch a race it actually observes, so pair it with
      # `ctest -L timing`, which is where the concurrent cases live.
      build_dir="build-tsan"
      sanitize="thread"
      export TSAN_OPTIONS="suppressions=$repo_root/Tests/tsan.supp${TSAN_OPTIONS:+:$TSAN_OPTIONS}"
      ;;
  esac
done

if ! command -v cmake >/dev/null 2>&1; then
  echo "FAIL: cmake not found" >&2
  exit 1
fi

# libASPL: the submodule under external/ is the primary source and CMake
# prefers it over any system copy, so this is informational only. When neither
# is present CMake warns and skips the driver and examples rather than failing,
# which is a legitimate tests-only run.
if [ -f "external/libASPL/include/aspl/Device.hpp" ]; then
  echo "==> libASPL: submodule"
elif [ -f /usr/local/include/aspl/Plugin.hpp ] || [ -f /opt/homebrew/include/aspl/Plugin.hpp ]; then
  echo "==> libASPL: system"
else
  echo "==> libASPL: absent - driver and examples will be skipped"
fi

jobs="$(sysctl -n hw.logicalcpu 2>/dev/null || echo 4)"

echo "==> Configure (Release, everything)"
mkdir -p "$build_dir"
# The Manager app is packages/aes67-macos-manager and has a gate of its own;
# the tree gate runs it after this one, so it finds the bundle this builds.
# An instrumented build only ever runs here, so it needs this machine's
# architecture and not the two that ship.
arch_args=()
[ -n "$sanitize" ] && arch_args=(-DCMAKE_OSX_ARCHITECTURES="$(uname -m)")
cmake -S . -B "$build_dir" \
  ${arch_args[@]+"${arch_args[@]}"} \
  -DCMAKE_BUILD_TYPE=Release \
  -DAES67_SANITIZE="$sanitize" \
  -DBUILD_TESTS=ON \
  -DBUILD_EXAMPLES=ON \
  -DBUILD_TOOLS=ON \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON || { echo "FAIL: cmake configure" >&2; exit 1; }

echo "==> Build (-j$jobs)"
cmake --build "$build_dir" -j"$jobs" || { echo "FAIL: build" >&2; exit 1; }

# -LE timing, not a name regex: the suites that depend on wall-clock behaviour
# or on real multicast sockets carry the `timing` label (Tests/CMakeLists.txt),
# so labelling a new one excludes it here automatically. Run them explicitly
# with `ctest -L timing` when you want them.
# Under a sanitizer the timing suites are the point, not noise to skip: the
# concurrent ring-buffer case is what TSan needs to see. Their wall-clock
# assertions do get slower under instrumentation, so a speed-ratio failure
# there means "instrumented", not "regressed".
# Seeded with --output-on-failure so the array is never empty: bash 3.2, which
# is what /bin/bash is on macOS, treats "${arr[@]}" on an empty array as an
# unbound variable under `set -u` and aborts.
ctest_args=(--output-on-failure)
if [ -n "$sanitize" ]; then
  # Timing and concurrency suites are the point under a sanitizer, but the
  # `network` ones need real multicast sockets and fail on a developer machine
  # for reasons that have nothing to do with the instrumentation.
  ctest_args+=(-LE network)
  echo "==> Tests (network excluded, sanitizer: $sanitize)"
else
  ctest_args+=(-LE timing)
  echo "==> Tests (label 'timing' excluded)"
fi
( cd "$build_dir" && ctest "${ctest_args[@]}" ) \
  || { echo "FAIL: tests" >&2; exit 1; }

# The core is the sibling package aes67-core, and it carries its own check.
# Running it from here rather than reimplementing it: this build is a consumer
# of that library, and a consumer that lets a platform header into it would find
# out at somebody else's build.
echo "==> Core stays platform-free"
if [ -x ../aes67-core/scripts/check-platform-free.sh ]; then
  ( cd ../aes67-core && scripts/check-platform-free.sh ) \
    || { echo "FAIL: core contract" >&2; exit 1; }
else
  echo "FAIL: packages/aes67-core missing" >&2
  exit 1
fi

# Static analysis, and only when asked for. It is the expensive part -- minutes
# against seconds for the tests -- and it is not where regressions appear:
# clang-tidy finds latent defects, the kind that have been there for months,
# not something that broke between two commits. Paying for it on every push
# taxes the wrong moment.
#
# AES67_ANALYSE=1 turns it on; scripts/gate.sh --analyse does the same.
# .githooks/pre-push sets it when the push is going to main, after asking.
if [ "${AES67_ANALYSE:-0}" = "1" ] || [ "$analyse" = "1" ]; then
  echo "==> Static analysis"
  scripts/check-tidy.sh "$build_dir" || { echo "FAIL: clang-tidy" >&2; exit 1; }
else
  echo "==> Static analysis skipped (AES67_ANALYSE=1 or --analyse to run it)"
fi

# Both checks below are informational: the workflow's lint job never failed on
# them either, it only printed what it found.
echo "==> Active TODOs"
grep -rn "TODO" --include="*.cpp" --include="*.h" --include="*.hpp" --include="*.swift" . \
  | grep -v vendor | grep -v "\.git" | grep -v "^\./external/" || echo "No TODOs found"

# The jitter-buffer and packet-pool implementations this used to look for
# moved to aes67-core with everything else platform-free, so the grep could no
# longer match anything here and reported "none found" whatever the state of
# the build files (2026-09-04 audit). What can still rot on this side is a
# source listed in CMake that no longer exists.
# A subdirectory's CMakeLists names its extra sources relative to itself, so a
# leading ../ is stripped and every path is read from the repository root.
echo "==> Sources listed in CMake that are not on disk"
missing=0
while read -r candidate; do
  [ -f "$candidate" ] || { echo "MISSING: $candidate"; missing=1; }
done < <(grep -ohE '^[[:space:]]+(\.\./)?(Driver|NetworkEngine|Shared|Tools|Daemon)/[A-Za-z0-9_/]+\.(cpp|mm)' \
           CMakeLists.txt Tests/CMakeLists.txt Tools/CMakeLists.txt \
         | tr -d ' ' | sed 's|^\.\./||' | sort -u)
[ "$missing" = "0" ] && echo "Every listed source exists"

# ---------------------------------------------------------------------------
# The rest of the analysis half, under AES67_ANALYSE=1 (or --analyse): the
# suites under ASan and UBSan in build-san, the parsers fuzzed in that build,
# and line coverage through scripts/coverage.sh. Each is a full build of the
# driver, which is why none of it runs on an ordinary push. A run started
# with --sanitize already IS the sanitizer build and skips that step.
# ---------------------------------------------------------------------------
if [ "${AES67_ANALYSE:-0}" = "1" ] || [ "$analyse" = "1" ]; then
  # Found the way check-tidy.sh finds clang-tidy: neither ships with the
  # Command Line Tools, and both live in ~/.local/venvs/cpptools on this
  # machine. CPPCHECK=/path/to/cppcheck overrides.
  cppcheck_bin="${CPPCHECK:-}"
  if [ -z "$cppcheck_bin" ]; then
    for candidate in "$HOME/.local/venvs/cpptools/bin/cppcheck" "$(command -v cppcheck || true)"; do
      [ -x "$candidate" ] && { cppcheck_bin="$candidate"; break; }
    done
  fi

  echo "==> cppcheck"
  if [ -n "$cppcheck_bin" ]; then
    # -U rather than a suppression: cppcheck analyses every branch of an #if,
    # and Profiles/ProfileLog.h's is `#include AES67_PROFILES_LOG_HEADER`,
    # which is not a header when the macro is undefined. Nothing in this tree
    # defines it, so saying so is the truth rather than a silenced check.
    "$cppcheck_bin" --quiet --error-exitcode=1 --enable=warning,performance,portability \
      --inline-suppr --std=c++20 --language=c++ -U AES67_PROFILES_LOG_HEADER \
      --suppress=missingInclude --suppress=missingIncludeSystem \
      --suppress=normalCheckLevelMaxBranches \
      -I . -I ../aes67-core -I ../aes67-profiles -I ../aes67-ravenna \
      Driver/ NetworkEngine/ Shared/ Daemon/ || { echo "FAIL: cppcheck" >&2; exit 1; }
  else
    echo "FAIL: no cppcheck found; scripts/setup-tools.sh at the root installs it" >&2; exit 1
  fi

  if [ -z "$sanitize" ]; then
    san_skip="network"
    [ "${AES67_SKIP_TIMING:-0}" = "1" ] && san_skip="network|timing"
    echo "==> Sanitizers (address, undefined; labels excluded: $san_skip)"
    cmake -S . -B build-san -DCMAKE_BUILD_TYPE=Debug -DAES67_SANITIZE=address,undefined \
      -DCMAKE_OSX_ARCHITECTURES="$(uname -m)" \
      -DBUILD_TESTS=ON -DBUILD_EXAMPLES=OFF -DBUILD_TOOLS=OFF > /dev/null \
      || { echo "FAIL: sanitizer configure" >&2; exit 1; }
    cmake --build build-san -j"$jobs" > /dev/null || { echo "FAIL: sanitizer build" >&2; exit 1; }
    ( cd build-san && UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1" ctest --output-on-failure -LE "$san_skip" ) \
      || { echo "FAIL: tests under sanitizers" >&2; exit 1; }
    fuzz_dir="build-san"
  else
    fuzz_dir="$build_dir"
  fi

  echo "==> Fuzzing the parsers"
  "$fuzz_dir/Tests/FuzzDriverParsers" "${AES67_FUZZ_ITER:-200000}" || { echo "FAIL: fuzzing" >&2; exit 1; }

  echo "==> Coverage"
  scripts/coverage.sh 2>&1 | grep -E "^TOTAL|FAIL" || echo "coverage: no report"
else
  echo "==> Analysis skipped: cppcheck, sanitizers, fuzzing and coverage (AES67_ANALYSE=1 or --analyse to run them)"
fi

echo "==> PASS"
