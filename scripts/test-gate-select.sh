#!/bin/bash
# Checks scripts/gate-select.sh in a throwaway repository, with curl and uname
# replaced, so it builds nothing and asks the network nothing. Run it by hand
# after changing the selection or a dependency between packages.
set -uo pipefail

select_sh="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/gate-select.sh"
tmp="$(mktemp -d)" || exit 1
trap 'rm -rf "$tmp"' EXIT
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_COMMON_DIR

mkdir "$tmp/bin" "$tmp/repo"
printf '#!/bin/sh\necho "$FAKE_OS"\n' > "$tmp/bin/uname"
printf '#!/bin/sh\n[ -n "$FAKE_REPLY" ] && printf "%%s\\n" "$FAKE_REPLY"\n' > "$tmp/bin/curl"
chmod +x "$tmp/bin/uname" "$tmp/bin/curl"
export PATH="$tmp/bin:$PATH" FAKE_OS=Darwin FAKE_REPLY='  "private": false,'

cd "$tmp/repo" || exit 1
git init -q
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

check "documentation only" "" "$(pushes README.md docs/a.txt packages/aes67-core/README.md a.png)"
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
check "Linux only, public" "" "$(pushes packages/aes67-linux-ptpd/a.c packages/aes67-linux-audio/a.c)"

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
check "deletion" "" "$(ask "$zero" "$base")"
check "remote sha not here" all "$(ask "$tip" 1111111111111111111111111111111111111111)"
check "no remote sha" all "$(ask "$tip" "")"
git checkout -q --orphan unrelated
commit
check "no merge base" all "$(ask "$(git rev-parse HEAD)" "$zero")"

[ "$failed" = 0 ] && echo "gate-select: all checks passed"
exit "$failed"
