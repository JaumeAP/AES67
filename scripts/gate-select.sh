#!/bin/bash
# Says which package gates a push has to run, for .githooks/pre-push.
#
#   scripts/gate-select.sh <remote name> <remote url> <default branch>
#
# Standard input is what git hands pre-push, one ref per line. Standard output
# is one line: "all", "none", or the names scripts/gate.sh takes. Whatever
# cannot be determined answers "all", and the hook reads an empty answer or a
# failed run the same way.
#
# A package is selected when the push changes it, or changes a package it is
# built from. The map below comes from the CMakeLists and the build scripts;
# scripts/test-gate-select.sh fails when they name a dependency it misses.
#
# The Linux rule: when the push selects packages one by one, a Mac leaves the two
# Linux ones to GitHub Actions if GitHub confirms the repository is public. A run
# of every package ("all") includes them.
set -uo pipefail
export LC_ALL=C

remote="${1:-}"
url="${2:-}"
default_branch="${3:-main}"
zeros='^0+$'

everything() {
  echo all
  exit 0
}

# The files the push changes, per ref: against what the remote has, or, for a
# ref it does not have yet, against where it left the default branch.
files=""
saw_refs=0
while read -r _local_ref local_sha remote_ref remote_sha; do
  [ -z "${local_sha:-}" ] && continue
  saw_refs=1
  [[ $local_sha =~ $zeros ]] && continue # a deletion
  [ -n "${remote_sha:-}" ] || everything
  # A release is checked whole: what a tag points at is mostly on the default
  # branch already, and no difference would select it.
  [[ $remote_ref == refs/tags/* ]] && everything
  if [[ $remote_sha =~ $zeros ]]; then
    base="$(git merge-base "$local_sha" "refs/remotes/$remote/$default_branch" 2>/dev/null)" || everything
  else
    base="$remote_sha"
  fi
  changed="$(git -c core.quotepath=off diff --name-only --no-renames --no-relative \
    --ignore-submodules=none "$base" "$local_sha" -- 2>/dev/null)" || everything
  files+="$changed"$'\n'
done
[ "$saw_refs" = 1 ] || everything

selected=" "
add() {
  local name
  for name in "$@"; do
    case "$selected" in
      *" $name "*) ;;
      *) selected+="$name " ;;
    esac
  done
}

# Everything that builds the driver in, the driver included.
driver_up="aes67-macos-driver aes67-macos-controller aes67-macos-manager aes67-linux-audio"
core_up="aes67-core aes67-ravenna $driver_up aes67-linux-ptpd"

while IFS= read -r path; do
  case "$path" in
    "") ;;
    *.md | *.png | *.jpg | *.jpeg | *.gif | *.svg) ;;
    docs/* | .claude/* | .github/* | LICENSE | NOTICE | .gitignore) ;;
    packages/aes67-profiles/*) add aes67-profiles $core_up ;;
    packages/aes67-core/*) add $core_up ;;
    packages/t41-ptp | packages/t41-ptp/*) add t41-ptp $core_up ;;
    packages/aes67-ravenna/*) add aes67-ravenna $driver_up ;;
    packages/aes67-macos-driver/*) add $driver_up ;;
    # The two apps compile each other's files or carry each other, and both
    # link what the driver's gate builds, so that one runs first.
    packages/aes67-macos-controller/* | packages/aes67-macos-manager/*)
      add aes67-macos-driver aes67-macos-controller aes67-macos-manager ;;
    packages/aes67-linux-ptpd/*) add aes67-linux-ptpd ;;
    packages/aes67-linux-audio/*) add aes67-linux-audio ;;
    # The root CMakeLists, scripts/, external/, .githooks/ and anything this
    # script has not heard of.
    *) everything ;;
  esac
done <<< "$files" || everything # bash 3.2 needs a temporary file for <<<

# True only when GitHub itself says, to a request with no credentials, that the
# repository is public. A private one answers 404 to that; no network, a rate
# limit (60 an hour) or a remote that is not GitHub answer nothing either.
repository_is_public() {
  local pattern='^(https://github\.com/|git@github\.com:|ssh://git@github\.com/)([A-Za-z0-9_-]+)/([A-Za-z0-9_.-]+)$'
  local reply first
  [[ $url =~ $pattern ]] || return 1
  reply="$(curl -q -fsS --max-time 5 \
    "https://api.github.com/repos/${BASH_REMATCH[2]}/${BASH_REMATCH[3]%.git}" 2>/dev/null)" || return 1
  first="$(grep -o '"private": *[a-z]*' <<< "$reply")"
  first="${first%%$'\n'*}"
  [[ $first == *false ]]
}

# GitHub Actions builds the Linux packages on pull requests, and skips those
# jobs while the repository is private.
if [[ $selected == *" aes67-linux-"* ]] && [ "$(uname -s)" = "Darwin" ] && repository_is_public; then
  selected="${selected/ aes67-linux-ptpd / }"
  selected="${selected/ aes67-linux-audio / }"
  echo "gate-select: the Linux packages are left to GitHub Actions" >&2
fi

selected="${selected# }"
selected="${selected% }"
echo "${selected:-none}"
