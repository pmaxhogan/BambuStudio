#!/usr/bin/env bash
# Build the Onshape engine, a helper program of the app, into helpers/. Does nothing as
# long as the engine is not in the tree. Its own script knows how to build it: programs
# go to bin/, data files to resources/ of the output folder.
#
#   onslicer/ci/build-engine.sh <macos|windows> <arm64|x86_64|x64>
set -euo pipefail

cd "$(dirname "$0")/../.."
script=onslicer/app/ci/build-helper.sh
if [ ! -f "$script" ]; then
  echo "No Onshape engine in this tree."
  exit 0
fi
mkdir -p helpers
# The engine is not tested on older versions of macOS. Ignored on Windows.
MACOSX_DEPLOYMENT_TARGET=13.0 bash "$script" "$1" "$2" "$PWD/helpers"
ls -lR helpers
test -n "$(ls helpers/bin)"
