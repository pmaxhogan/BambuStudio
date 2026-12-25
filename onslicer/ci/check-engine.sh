#!/usr/bin/env bash
# Run the engine's tests that need the real onslicer-cli, with the one from the finished
# package. The engine's own test run skips them, because it has no onslicer-cli.
#
#   onslicer/ci/check-engine.sh <folder with onslicer-cli>
#
# After build-engine.sh, whose compiled tests it uses. Fails when a test fails, and when
# fewer tests ran than there are: a filter that matches nothing is a success for cargo.
set -euo pipefail

AT_LEAST=10 # raise it with new tests, so that none gets lost
folder=$(cd "$1" && pwd)
cd "$(dirname "$0")/../.."
sample=$PWD/tests/onslicer/project/sample
cli=$folder/onslicer-cli
if [ -f "$cli.exe" ]; then
  cli=$(cygpath -m "$cli.exe")
  sample=$(cygpath -m "$sample")
fi
test -f "$cli"
test -f "$sample/sample.3mf"

log=$(mktemp)
trap 'rm -f "$log"' EXIT
code=0
# The deployment target of build-engine.sh, or cargo compiles everything again.
(
  cd onslicer/app/src-tauri
  MACOSX_DEPLOYMENT_TARGET=13.0 ONSLICER_CLI=$cli ONSLICER_SAMPLE=$sample ONSLICER_TEMPLATE=$sample/sample.3mf \
    cargo test --locked --lib -- --include-ignored the_real_tool_
) 2>&1 | tee "$log" || code=$?
if [ "$code" != 0 ]; then
  echo "::error::The engine does not work with the onslicer-cli of this package."
  exit 1
fi

there=$(grep -rhE 'fn the_real_tool_' onslicer/app/src-tauri/src | wc -l | tr -d ' ')
passed=$(sed -n 's/^test result: ok\. \([0-9]*\) passed; 0 failed; 0 ignored;.*/\1/p' "$log")
if [ "${passed:-0}" -lt "$AT_LEAST" ] || [ "$passed" != "$there" ]; then
  echo "::error::${passed:-0} tests with the real onslicer-cli ran. There are $there, and at least $AT_LEAST must be."
  exit 1
fi
echo "The engine passed $passed tests with $cli."
