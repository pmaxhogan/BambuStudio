#!/usr/bin/env bash
# Download the pinned CMake from Kitware into a folder and check it. Prints the version
# and the folder with the programs, one per line. For CI and for the local builder.
#
#   onslicer/ci/install-cmake.sh <folder>
#
# Why CMake is pinned here instead of using upstream's steps:
# - macOS: upstream pins 3.31.0 through `brew extract`, which fails on current runner
#   images because homebrew/core is not tapped. Same version, direct download.
# - Windows: the "Visual Studio 18 2026" generator needs CMake 4.2 or newer, and CMake
#   4.5 rejects a source_group() call in Boost 1.84 (libs/locale). 4.2.x is the oldest
#   line that has the generator.
# The version is part of the deps cache key, so changing it rebuilds the deps.
set -euo pipefail

case "$(uname -s)" in
  Darwin)
    version=3.31.0
    file="cmake-$version-macos-universal.tar.gz"
    sha=50d5b9f370e71c8eee87c123b7fb9272caf2bf2b372ea7c9423f10f1cd52813b
    bin="${file%.tar.gz}/CMake.app/Contents/bin"
    ;;
  MINGW* | MSYS*)
    version=4.2.5
    file="cmake-$version-windows-x86_64.zip"
    sha=7eca5a76046d1b2fa2ba9e64b161e6d016c78470d9dfc6491a9f9ee666c7e2b4
    bin="${file%.zip}/bin"
    ;;
  *)
    echo "install-cmake: unsupported system" >&2
    exit 1
    ;;
esac

mkdir -p "$1"
cd "$1"
if [ ! -d "$bin" ]; then
  curl -fsSL --retry 5 --retry-all-errors -o "$file" \
    "https://github.com/Kitware/CMake/releases/download/v$version/$file"
  if [[ $file == *.zip ]]; then
    echo "$sha *$file" | sha256sum -c - >&2
    7z x -bso0 "$file" >&2
  else
    echo "$sha  $file" | shasum -a 256 -c - >&2
    tar -xzf "$file"
  fi
  rm "$file"
fi
grep -qF "cmake version $version" <<< "$("$bin/cmake" --version)"
echo "$version"
echo "$PWD/$bin"
