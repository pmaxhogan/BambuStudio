#!/usr/bin/env bash
# Run onslicer-engine and onslicer-cli from the finished package. On Windows they need the
# DLLs next to them, and a missing function is only noticed when it is called.
#
#   onslicer/ci/check-helpers.sh <folder with the programs>
set -euo pipefail
folder=$1
sample=tests/onslicer/project/sample

limited() { # The time limit is for older engines, which open a window.
  if command -v timeout > /dev/null; then timeout 60 "$@"; else perl -e 'alarm 60; exec @ARGV or die' "$@"; fi
}

program() {
  local file
  for file in "$folder/$1" "$folder/$1.exe"; do
    if [ -f "$file" ]; then echo "$file"; return; fi
  done
}

for name in onslicer-engine onslicer-cli; do
  file=$(program "$name")
  if [ -n "$file" ]; then limited "$file" --version; fi
done

cli=$(program onslicer-cli)
[ -n "$cli" ] || exit 0
work=$(mktemp -d ./check-helpers.XXXXXX)
trap 'rm -rf "$work"' EXIT
mkdir "$work/open"

run() { # <output file> <arguments>...
  local out=$1 code=0
  shift
  limited "$cli" "$@" --temp-dir "$work/open" > "$out" || code=$?
  echo "onslicer-cli $1: exit code $code"
  # 6 is done with warnings, see onslicer/CLI.md.
  if [ "$code" != 0 ] && [ "$code" != 6 ]; then
    cat "$out"
    echo "::error::onslicer-cli $1 from the finished package failed with exit code $code."
    exit 1
  fi
}

run "$work/sample.json" inspect "$sample/sample.3mf"
run "$work/create.json" create "$work/new.3mf" --template "$sample/sample.3mf" --mesh "$sample/bracket.stl"
run "$work/new.json" inspect "$work/new.3mf"
# The id of a new part needs the random generator of the system.
guid=$(grep -oE '[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}' "$work/create.json" | head -n 1 || true)
if [ -z "$guid" ] || ! grep -q "$guid" "$work/new.json"; then
  echo "::error::The project from onslicer-cli create does not contain the part that it reported."
  exit 1
fi
echo "onslicer-cli read the sample, made a project and read it again."
