#!/usr/bin/env bash
# What both build jobs check in the package that they have just made. If this fails, nothing is uploaded.
# It only reads files and starts no program of the package. release.sh checks most of it again.
#
#   onslicer/ci/check-zip.sh <zip>
#
# Environment: BUILD_NUMBER (default 0 = not a release)
set -euo pipefail

zip="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
cd "$(dirname "$0")/../.."
python=python3
# Windows may have a python3 that only opens the store.
case "$OSTYPE" in
  msys* | cygwin*)
    python=python
    zip="$(cygpath -m "$zip")"
    ;;
esac
check() { "$python" onslicer/ci/check-package.py "$@" "$zip"; }

check paths
check openssl
if [ -f onslicer/update/app.cmake ]; then
  version="$(sed -n 's/^set(SLIC3R_VERSION "\(.*\)").*/\1/p' version.inc)"
  check build "$version" "${BUILD_NUMBER:-0}"
fi
if [ -f onslicer/shell/identity.cmake ] && ! check identity; then
  echo "::error::This package does not look like the fork's own app."
  exit 1
fi
