#!/usr/bin/env bash
# Windows: put onslicer-cli with its DLLs and the check for a real PC (cli-check/) into
# the folder cli-artifact, and run that check once, the way a PC does. A failed check fails
# the job, unless KIT_ONLY_WARNS is yes.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
exe=build/src/onslicer/Release/onslicer-cli.exe # Visual Studio
[ -f "$exe" ] || exe=build/src/onslicer/onslicer-cli.exe # Ninja
prefix=deps/build/BambuStudio_dep/usr/local
windows=$(cygpath -u "$SYSTEMROOT")/System32
only_windows=$windows:$windows/WindowsPowerShell/v1.0

python "$here/dlls.py" collect "$exe" cli-artifact/cli \
  "$prefix/bin/occt" "$prefix/bin" deps/GMP/gmp/lib/win64 deps/MPFR/mpfr/lib/win64
python "$here/hide-build-path.py" cli-artifact/cli
python "$here/dlls.py" check cli-artifact/cli
# Complete? Then it starts with nothing but Windows in the path.
PATH=$only_windows cli-artifact/cli/onslicer-cli.exe --version

[ -f onslicer/ci/cli-check/check.ps1 ] || exit 0
cp -R onslicer/ci/cli-check/. cli-artifact/
echo "::group::Check onslicer-cli the way a real PC does"
rc=0
PATH=$only_windows "$windows/cmd.exe" //d //c 'cli-artifact\check.cmd' || rc=$?
echo "::endgroup::"
[ "$rc" != 0 ] || exit 0
if [ "${KIT_ONLY_WARNS:-}" = yes ]; then level=warning; rc=0; else level=error; fi
echo "::$level::onslicer/ci/cli-check failed, see the FAIL lines."
exit "$rc"
