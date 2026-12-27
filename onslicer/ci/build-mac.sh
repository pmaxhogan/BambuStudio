#!/usr/bin/env bash
# The macOS build, step by step. For CI; also works by hand on an Apple Silicon Mac.
#
#   onslicer/ci/build-mac.sh deps            into deps/build/$ARCH/BambuStudio_deps
#   onslicer/ci/build-mac.sh tests           upstream's cut tests and tests/onslicer
#   onslicer/ci/build-mac.sh app             after tests: reuses their objects
#   onslicer/ci/build-mac.sh package <zip>   put the parts together, sign, check, zip
#
# Environment: ARCH (default arm64, must be this machine's own), BUILD_NUMBER (fork build
# number, 0 = not a release). Needs the pinned CMake in PATH (install-cmake.sh).
set -euo pipefail

cd "$(dirname "$0")/../.."
ARCH=${ARCH:-arm64}
BUILD_NUMBER=${BUILD_NUMBER:-0}
build="build/$ARCH"
target=11.0

case "${1:-}" in
  deps)
    ./BuildMac.sh -d -x -a "$ARCH" -t "$target"
    ;;

  tests)
    deps="$PWD/deps/build/$ARCH/BambuStudio_deps/usr/local"
    cmake -S . -B "$build" -G Ninja \
      -DSLIC3R_BUILD_TESTS=ON -DONSLICER_BUILD_NUMBER="$BUILD_NUMBER" \
      -DBBL_RELEASE_TO_PUBLIC=1 -DBBL_INTERNAL_TESTING=0 \
      -DCMAKE_PREFIX_PATH="$deps" \
      -DCMAKE_INSTALL_PREFIX="$PWD/$build/BambuStudio" \
      -DCMAKE_INSTALL_RPATH="$deps" \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_MACOSX_RPATH=ON -DCMAKE_MACOSX_BUNDLE=ON \
      -DCMAKE_OSX_ARCHITECTURES="$ARCH" -DCMAKE_OSX_DEPLOYMENT_TARGET="$target"
    cmake --build "$build" --target libslic3r_cut_mesh_tests
    "$(find "$build/tests" -type f -perm -u+x -name libslic3r_cut_mesh_tests | head -n 1)"
    if [ -d tests/onslicer ]; then
      cmake --build "$build" --target tests/onslicer/all
      # In seconds, for a test without a limit of its own. The slowest one takes about 350.
      ctest --test-dir "$build/tests/onslicer" --output-on-failure --no-tests=error --timeout 1200
    fi
    ;;

  app)
    cmake -DSLIC3R_BUILD_TESTS=OFF "$build"
    ./BuildMac.sh -s -x -a "$ARCH" -t "$target"
    if [ -f src/onslicer/CMakeLists.txt ]; then
      cmake --build "$build" --target onslicer-cli
      mkdir -p helpers/bin
      find "$build/src" -type f -perm -u+x -name onslicer-cli -exec cp {} helpers/bin/ \;
      test -f helpers/bin/onslicer-cli
    fi
    ;;

  package)
    zip=$2
    app="$build/BambuStudio/BambuStudio.app"
    test ! -L "$app/Contents/Resources"
    if [ -d helpers/bin ]; then
      mkdir -p "$app/Contents/Helpers"
      cp -R helpers/bin/. "$app/Contents/Helpers/"
    fi
    if [ -d helpers/resources ]; then
      mkdir -p "$app/Contents/Resources/onslicer"
      cp -R helpers/resources/. "$app/Contents/Resources/onslicer/"
    fi
    # The compilers put full source paths into the programs, with the name of the account.
    # That is nobody's business. Same length, so that nothing in the files moves.
    exe="$(plutil -extract CFBundleExecutable raw "$app/Contents/Info.plist")"
    rpaths="$(otool -l "$app/Contents/MacOS/$exe" | sed -n "s|^ *path \($PWD/.*\) (offset.*|\1|p")"
    while IFS= read -r rpath; do
      if [ -n "$rpath" ]; then install_name_tool -delete_rpath "$rpath" "$app/Contents/MacOS/$exe"; fi
    done <<< "$rpaths"
    # 8, 16 and 32 bit characters: wxWidgets has its paths as wchar_t.
    # shellcheck disable=SC2016
    find "$app" -type f -print0 | HOME_DIR="$HOME/" xargs -0 perl -0777 -i -ne '
      BEGIN { $f = $ENV{HOME_DIR}; $t = "/" . "x" x (length($f) - 2) . "/"; }
      my $n = 0;
      for my $w (1, 2, 4) {
        my ($from, $to) = map { join "", map { pack "a$w", $_ } split // } $f, $t;
        $n += s/\Q$from\E/$to/g;
      }
      print STDERR "$ARGV: $n places\n" if $n;
      print;'
    # Nested code has to be signed before the bundle.
    for program in "$app"/Contents/Helpers/* "$app"/Contents/MacOS/*; do
      if [ -f "$program" ] && [ "$(basename "$program")" != "$exe" ]; then codesign --force --sign - "$program"; fi
    done
    # Anything but system libraries would exist only on the build machine.
    for program in "$app"/Contents/MacOS/* "$app"/Contents/Helpers/*; do
      [ -f "$program" ] || continue
      libraries="$(otool -L "$program")"
      if tail -n +2 <<< "$libraries" | grep -vE '^[[:space:]]+(/usr/lib/|/System/)'; then
        echo "::error::$program links libraries that are not part of macOS."
        exit 1
      fi
    done
    if [ -f onslicer/package-macos.sh ]; then
      # Renames the bundle and signs it ad hoc.
      rm -rf package
      mkdir package
      bash onslicer/package-macos.sh "$app" "$PWD/package"
      [ "$(find package -mindepth 1 -maxdepth 1 | wc -l)" -eq 1 ]
      app="$(echo package/*.app)"
    else
      codesign --force --deep --sign - "$app"
    fi
    codesign --verify --deep --strict "$app"
    if [ -f onslicer/update/app.cmake ]; then
      # Without it, the app could never install an update.
      test -x "$app/Contents/MacOS/onslicer-updater"
      codesign --verify --strict "$app/Contents/MacOS/onslicer-updater"
    fi
    exe="$(plutil -extract CFBundleExecutable raw "$app/Contents/Info.plist")"
    # With folders of its own, should --help ever read or write settings.
    program="$(cd "$app/Contents/MacOS" && pwd)/$exe"
    own="$(mktemp -d)"
    help="$(cd "$own" && TMPDIR="$own" ONSLICER_SETTINGS_ROOT="$own" "$program" --help)"
    rm -rf "$own"
    head -n 5 <<< "$help"
    onslicer/ci/check-helpers.sh "$app/Contents/Helpers"
    # The app downloads the proprietary network plugin at run time. Never pack it.
    if find "$app" | grep -iE 'bambu_networking|BambuSource'; then
      echo "::error::The package contains the proprietary network plugin."
      exit 1
    fi
    # ditto keeps the bundle's symlinks and signature; zip -r does not.
    ditto -c -k --keepParent "$app" "$zip"
    if [ -f onslicer/update/FileList.cpp ]; then
      # package-macos.sh wrote the list of files. Unpacked the way the updater does it: a
      # wrong list would stop every later update.
      own="$(mktemp -d)"
      ditto -x -k "$zip" "$own"
      "$app/Contents/MacOS/onslicer-updater" --check-file-list "$own/$(basename "$app")"
      rm -rf "$own"
    fi
    python3 onslicer/ci/check-package.py paths "$zip"
    python3 onslicer/ci/check-package.py openssl "$zip"
    if [ -f onslicer/update/app.cmake ]; then
      # release.sh checks this again, on a system that cannot start the updater.
      version="$(sed -n 's/^set(SLIC3R_VERSION "\(.*\)").*/\1/p' version.inc)"
      python3 onslicer/ci/check-package.py build "$version" "$BUILD_NUMBER" "$zip"
    fi
    ;;

  *)
    echo "usage: $0 deps|tests|app|package <zip>" >&2
    exit 2
    ;;
esac
