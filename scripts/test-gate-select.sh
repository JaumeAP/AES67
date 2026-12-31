#!/bin/bash
# Checks scripts/gate-select.sh, and how .githooks/pre-push and scripts/gate.sh
# take its answer, in a throwaway repository with curl and uname replaced, so it
# builds nothing and asks the network nothing. It reads the real tree only for
# the dependencies between packages. .githooks/pre-push runs it.
set -uo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
select_sh="$root/scripts/gate-select.sh"
# A hook hands down variables that would point git at the real repository.
# shellcheck disable=SC2046
unset $(git rev-parse --local-env-vars)

# "X Y" for each package X whose build files name package Y.
read_edges() {
  # The flags undo what the user's configuration would add to each line.
  git -C "$root" grep --no-color --no-line-number --no-column -oE '\.\./(aes67-[a-z0-9-]+|t41-ptp)' -- \
    'packages/*CMakeLists.txt' 'packages/*.sh' 'packages/*.py' ':!packages/*/external/*' |
    sed -E 's#^packages/([^/]+)/[^:]*:\.\./(.+)$#\1 \2#' | awk '$1 != $2' | sort -u
}
edges="$(read_edges)" || exit 1
configured="$(GIT_CONFIG_COUNT=3 \
  GIT_CONFIG_KEY_0=color.ui GIT_CONFIG_VALUE_0=always \
  GIT_CONFIG_KEY_1=grep.lineNumber GIT_CONFIG_VALUE_1=true \
  GIT_CONFIG_KEY_2=grep.column GIT_CONFIG_VALUE_2=true read_edges)" || exit 1

tmp="$(mktemp -d)" || exit 1
trap 'rm -rf "$tmp"' EXIT

mkdir "$tmp/bin" "$tmp/repo"
printf '#!/bin/sh\necho "$FAKE_OS"\n' > "$tmp/bin/uname"
printf '#!/bin/sh\n[ -n "$FAKE_REPLY" ] && printf "%%s\\n" "$FAKE_REPLY"\n' > "$tmp/bin/curl"
chmod +x "$tmp/bin/uname" "$tmp/bin/curl"
export PATH="$tmp/bin:$PATH" FAKE_OS=Darwin FAKE_REPLY='  "private": false,'

cd "$tmp/repo" || exit 1
git init -q || exit 1
commit() {
  git add -A && git -c user.name=t -c user.email=t@example.invalid \
    -c core.hooksPath=/dev/null -c commit.gpgsign=false commit -qm c --allow-empty
}
commit
base="$(git rev-parse HEAD)"
git update-ref refs/remotes/origin/main "$base"
zero=0000000000000000000000000000000000000000
url=https://github.com/owner/repo.git
failed=0

check() { # name, expected, got
  [ "$2" = "$3" ] && return
  echo "FAIL: $1: expected '$2', got '$3'"
  failed=1
}

ask() { # local sha, remote sha
  echo "refs/heads/x $1 refs/heads/x $2" | "$select_sh" origin "$url" main 2>/dev/null
}

# What a push of one commit that writes these files selects.
pushes() {
  local file
  git checkout -q --detach "$base"
  for file in "$@"; do
    mkdir -p "$(dirname "$file")"
    echo x > "$file"
  done
  commit
  ask "$(git rev-parse HEAD)" "$base"
}

apps="aes67-macos-driver aes67-macos-controller aes67-macos-manager"
core="aes67-core aes67-ravenna $apps"

check "the user's git configuration" "$edges" "$configured"

check "documentation only" none "$(pushes README.md docs/a.txt packages/aes67-core/README.md a.png)"
for file in CMakeLists.txt scripts/gate.sh external/x .githooks/pre-push .gitmodules packages/new/a.c; do
  check "$file" all "$(pushes "$file")"
done
check "profiles" "aes67-profiles $core" "$(pushes packages/aes67-profiles/a.h)"
check "core" "$core" "$(pushes packages/aes67-core/a.h)"
check "t41-ptp" "t41-ptp $core" "$(pushes packages/t41-ptp)"
check "ravenna" "aes67-ravenna $apps" "$(pushes packages/aes67-ravenna/a.h)"
check "driver" "$apps" "$(pushes packages/aes67-macos-driver/a.h)"
check "manager" "$apps" "$(pushes packages/aes67-macos-manager/a.swift)"
check "controller" "$apps" "$(pushes packages/aes67-macos-controller/a.swift)"
check "Linux only, public" none "$(pushes packages/aes67-linux-ptpd/a.c packages/aes67-linux-audio/a.c)"

linux="packages/aes67-linux-ptpd/a.c"
check "private" aes67-linux-ptpd "$(FAKE_REPLY='  "private": true,' pushes "$linux")"
check "no answer" aes67-linux-ptpd "$(FAKE_REPLY='' pushes "$linux")"
check "not GitHub" aes67-linux-ptpd "$(url=https://example.com/o/r.git pushes "$linux")"
check "on Linux" aes67-linux-ptpd "$(FAKE_OS=Linux pushes "$linux")"
check "core, private" "$core aes67-linux-audio aes67-linux-ptpd" \
  "$(FAKE_REPLY='' pushes packages/aes67-core/a.h)"

pushes packages/aes67-ravenna/a.h > /dev/null
tip="$(git rev-parse HEAD)"
check "new branch" "aes67-ravenna $apps" "$(ask "$tip" "$zero")"
check "deletion" none "$(ask "$zero" "$base")"
# A release tag points at what the default branch already has, so there is no
# difference to select by.
tag_push() { # local sha
  echo "refs/tags/v1 $1 refs/tags/v1 $zero" | "$select_sh" origin "$url" main 2>/dev/null
}
check "tag" all "$(tag_push "$base")"
check "tag deletion" none "$(tag_push "$zero")"
check "empty input" all "$("$select_sh" origin "$url" main < /dev/null)"
# With no room for a temporary file, bash 3.2 skips the loop that reads <<<.
# Later versions use a pipe there, so only 3.2 can show it.
if [ "$(/bin/bash -c 'echo "${BASH_VERSINFO[0]}"')" = 3 ]; then
  check "failed loop" all "$(trap '' XFSZ; ulimit -f 0; ask "$tip" "$base")"
fi
check "remote sha not here" all "$(ask "$tip" 1111111111111111111111111111111111111111)"
check "no remote sha" all "$(ask "$tip" "")"
git checkout -q --orphan unrelated
commit
check "no merge base" all "$(ask "$(git rev-parse HEAD)" "$zero")"

# The dependencies the build files name: a change to Y has to select all that a
# change to X does, for each X that needs Y.
selection_of() { # package
  local path="packages/$1/a.h" line
  [ "$1" = t41-ptp ] && path=packages/t41-ptp
  [ -f "$tmp/sel-$1" ] || FAKE_REPLY='' pushes "$path" > "$tmp/sel-$1"
  read -r line < "$tmp/sel-$1"
  echo "$line"
}
covers() { # Y X
  local wide name
  wide=" $(selection_of "$1") "
  [ "$wide" = " all " ] && return 0
  for name in $(selection_of "$2"); do
    [[ $wide == *" $name "* ]] || return 1
  done
}

case $'\n'"$edges"$'\n' in
  *$'\naes67-core aes67-profiles\n'*) ;;
  *) check "dependencies read from the tree" "aes67-core aes67-profiles among them" "$edges" ;;
esac
while read -r needs needed; do
  [ -n "$needs" ] || continue
  covers "$needed" "$needs" ||
    check "$needs needs $needed" "a change to $needed selects $needs" "$(selection_of "$needed")"
done <<< "$edges"
covers aes67-ravenna aes67-linux-ptpd &&
  check "a missing dependency is noticed" "not covered" covered

# The hook, with the selector, the gate and this test replaced.
mkdir -p scripts
printf '#!/bin/sh\ncat > /dev/null\n[ -n "$FAKE_SELECTION" ] && echo "$FAKE_SELECTION"\nexit "${FAKE_STATUS:-0}"\n' \
  > scripts/gate-select.sh
printf '#!/bin/sh\necho "gate:$*"\n' > scripts/gate.sh
printf '#!/bin/sh\nexit "${FAKE_TEST:-0}"\n' > scripts/test-gate-select.sh
chmod +x scripts/*.sh

hook() { # local sha
  echo "refs/heads/x $1 refs/heads/x $base" |
    AES67_ANALYSE=0 SKIP_LOCAL_CI=0 /bin/bash "$root/.githooks/pre-push" origin "$url" 2>/dev/null |
    grep '^gate:'
}

check "hook: none" "" "$(FAKE_SELECTION=none hook "$tip")"
check "hook: names" "gate:aes67-core t41-ptp" "$(FAKE_SELECTION='aes67-core t41-ptp' hook "$tip")"
check "hook: all" "gate:" "$(FAKE_SELECTION=all hook "$tip")"
check "hook: empty answer" "gate:" "$(FAKE_SELECTION='' hook "$tip")"
check "hook: failed selector" "gate:" "$(FAKE_SELECTION=none FAKE_STATUS=1 hook "$tip")"
check "hook: wrong map" "" "$(FAKE_SELECTION=all FAKE_TEST=1 hook "$tip")"
# A dependency added to a Linux package alone selects nothing, and has to be
# noticed all the same.
echo "refs/heads/x $tip refs/heads/x $base" |
  FAKE_SELECTION=none FAKE_TEST=1 SKIP_LOCAL_CI=0 /bin/bash "$root/.githooks/pre-push" origin "$url" > /dev/null 2>&1
check "hook: wrong map, nothing selected" 1 "$?"
cp "$select_sh" scripts/gate-select.sh
check "hook and selector" "gate:aes67-ravenna $apps" "$(hook "$tip")"
check "hook and selector: deletion" "" "$(hook "$zero")"

# scripts/gate.sh, over packages that only say their name.
all_packages="aes67-profiles $core aes67-linux-ptpd aes67-linux-audio t41-ptp"
mkdir -p "$tmp/tree/scripts"
cp "$root/scripts/gate.sh" "$tmp/tree/scripts/"
for name in $all_packages; do
  mkdir -p "$tmp/tree/packages/$name/scripts"
  printf '#!/bin/sh\necho "gate:%s"\n' "$name" > "$tmp/tree/packages/$name/scripts/gate.sh"
  chmod +x "$tmp/tree/packages/$name/scripts/gate.sh"
done
ran() {
  /bin/bash "$tmp/tree/scripts/gate.sh" "$@" 2>/dev/null | grep '^gate:' | tr '\n' ' '
}
check "gate.sh, no names" "$(printf 'gate:%s ' $all_packages)" "$(ran)"
check "gate.sh, two names" "gate:aes67-core gate:t41-ptp " "$(ran t41-ptp aes67-core)"
/bin/bash "$tmp/tree/scripts/gate.sh" nonsense > /dev/null 2>&1
check "gate.sh, unknown name" 2 "$?"

[ "$failed" = 0 ] && echo "gate-select: all checks passed"
exit "$failed"
