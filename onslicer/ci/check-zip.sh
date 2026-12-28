#!/usr/bin/env bash
# What both build jobs check in the package that they have just made. If it fails, the job is red and no
# release gets the package. It starts no program of the package. release.sh checks most of it again.
#
# A package that only does not look like the fork's own app is renamed to refused-<zip>, and the job uploads it for a look.
#
#   onslicer/ci/check-zip.sh <zip> <folder>
#
# <folder>: the recolored files that the build made for this package (onslicer/theme/theme.cmake), seen from the top
# of the repository.
#
# Environment: BUILD_NUMBER (default 0 = not a release)
set -euo pipefail

[ $# -eq 1 ] || [ $# -eq 2 ] || { echo "usage: $0 <zip> <folder>" >&2; exit 2; }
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
# For names with other letters.
export PYTHONUTF8=1
refused=""
check() { "$python" onslicer/ci/check-package.py "$@" "$zip" || refused="$refused $1"; }

# All of them, because the build before took hours.
check paths
check openssl
if [ -f onslicer/update/app.cmake ]; then
  version="$(sed -n 's/^set(SLIC3R_VERSION "\(.*\)").*/\1/p' version.inc)"
  check build "$version" "${BUILD_NUMBER:-0}"
fi
if [ -f onslicer/shell/identity.cmake ]; then check identity; fi
if [ -f onslicer/theme/theme.cmake ]; then check laid-over "${2:-}" onslicer/shell/branding; fi

if [ "$refused" = " identity" ] || [ "$refused" = " laid-over" ] || [ "$refused" = " identity laid-over" ]; then
  mv "$zip" "$(dirname "$zip")/refused-$(basename "$zip")"
  echo "The package is now refused-$(basename "$zip"), so that somebody can look at it. No release takes this name."
fi
if [ -n "$refused" ]; then
  echo "::error::This package is refused by:$refused."
  exit 1
fi
