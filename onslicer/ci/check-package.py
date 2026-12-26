#!/usr/bin/env python3
"""Look into the two zips of a release before anybody can download them.

  check-package.py paths    <zip>...                  no paths with a private account name
  check-package.py identity <zip>...                  the app is Onslicer, not the stock app, and has
                                                      its own mark (pictures.py)
                                                      ("-macos-" in the name: the Mac app)
  check-package.py openssl  <zip>...                  OpenSSL's folders are the ones that the fork
                                                      sets, and nothing names the build folder
  check-package.py build <version> <number> <zip>...  the updater in it says the same build
                                                      as the manifest. Needs the whole text
                                                      "<version> build <number>" in the file

Exits with 1 and says why if something is wrong. The names must match
onslicer/shell/identity.cmake and onslicer/package-macos.sh.
"""
import plistlib
import re
import sys
import zipfile

import pictures

NAME = "Onslicer"
BUNDLE_ID = "dev.maxhogan.onslicer"
WINDOWS_EXE = "onslicer.exe"

# Accounts of GitHub's runners, and what build-mac.sh writes over the real one.
HARMLESS = re.compile(rb"runner|runneradmin|x+", re.I)
# Finished files that the fork does not build. Not searched.
UPSTREAM_FILES = re.compile(r"/(av|sw)[a-z]+-\d+\.dll$|/resources/web/", re.I)
HOME = re.compile(rb"(?:[A-Za-z]:[\\/]+Users[\\/]+|/Users/)([A-Za-z0-9._-]{1,40})[\\/]")


def wide(text):
    return text.encode("utf-16-le")


def check_paths(zips):
    problems = []
    for path in zips:
        with zipfile.ZipFile(path) as package:
            for entry in package.infolist():
                if entry.is_dir() or UPSTREAM_FILES.search(entry.filename):
                    continue
                data = package.read(entry)
                # The second pass finds text with 16 or 32 bit characters.
                for content in (data, data.replace(b"\0", b"")):
                    names = {name for name in HOME.findall(content) if not HARMLESS.fullmatch(name)}
                    if names:
                        # Not the name itself: this log is public.
                        problems.append(f"{entry.filename}: path of a home folder ({len(names)} account names)")
                        break
    return problems


def print_not_read(system, package):
    line = pictures.not_read(package)
    if line:
        print(f"{system}: pictures {line}")


def check_identity_mac(path):
    problems = []
    with zipfile.ZipFile(path) as package:
        names = package.namelist()
        apps = {name.split("/")[0] for name in names if not name.startswith("__MACOSX")}
        if apps != {f"{NAME}.app"}:
            problems.append(f"macOS: the zip holds {sorted(apps)}, not {NAME}.app")
        plists = [name for name in names if re.fullmatch(r"[^/]+\.app/Contents/Info\.plist", name)]
        info = plistlib.loads(package.read(plists[0])) if plists else {}
        wanted = {
            "CFBundleIdentifier": BUNDLE_ID,
            "CFBundleName": NAME,
            "CFBundleDisplayName": NAME,
            "CFBundleExecutable": NAME,
        }
        for key, value in wanted.items():
            if info.get(key) != value:
                problems.append(f"macOS: {key} is {info.get(key)!r}, not {value!r}")
        if "bambustudioopen" in repr(info.get("CFBundleURLTypes")):
            problems.append("macOS: it takes over the links of the stock app")
        problems += [f"macOS: {problem}" for problem in pictures.problems_of(package)]
        print_not_read("macOS", package)
    return problems


def check_identity_windows(path):
    problems = []
    with zipfile.ZipFile(path) as package:
        programs = {name.split("/")[-1].lower(): name for name in package.namelist() if name.lower().endswith(".exe")}
        if "bambu-studio.exe" in programs:
            problems.append("Windows: bambu-studio.exe is in the package")
        if WINDOWS_EXE not in programs:
            problems.append(f"Windows: {WINDOWS_EXE} is missing")
        else:
            data = package.read(programs[WINDOWS_EXE])
            for key in ("ProductName", "FileDescription"):
                # Version resource: key, zero, padding to 4 bytes, value, zero.
                if not re.search(re.escape(wide(key)) + rb"(?:\0\0){1,3}" + re.escape(wide(NAME + "\0")), data):
                    problems.append(f"Windows: {key} of {WINDOWS_EXE} is not {NAME!r}")
        problems += [f"Windows: {problem}" for problem in pictures.problems_of(package)]
        print_not_read("Windows", package)
    return problems


def check_openssl(zips):
    # From deps/OpenSSL, or written over the path of the build folder by hide-build-path.py
    # and build-mac.sh.
    safe = re.compile(rb"C:[\\/]Windows[\\/]System32[\\/]onslicerx*([\\/]|$)|/System/onslicer|/x+/", re.I)
    # GitHub builds in D:\a\<repository>\<repository>. In 8 and in 16 bit characters.
    folder_8 = rb"[A-Z]:[\\/]+a[\\/]+([\w.-]+)[\\/]+\1[\\/]"
    folder_16 = rb"[A-Z]\0:\0(?:[\\/]\0)+a\0(?:[\\/]\0)+((?:[\w.-]\0)+)(?:[\\/]\0)+\1[\\/]\0"
    build_folder = re.compile(folder_8 + b"|" + folder_16.replace(rb"\1", rb"\2"), re.I)
    problems = []
    for path in zips:
        found = 0
        with zipfile.ZipFile(path) as package:
            for entry in package.infolist():
                data = b"" if entry.is_dir() else package.read(entry)
                if build_folder.search(data):
                    problems.append(f"{entry.filename}: names the folder of the build machine")
                for kind, folder in re.findall(rb'(OPENSSLDIR|ENGINESDIR|MODULESDIR): "([^"\0]*)"', data):
                    found += 1
                    if not safe.match(folder):
                        problems.append(f"{entry.filename}: {kind.decode()} is a path of the build machine")
        if not found:
            problems.append(f"{path}: no program with OpenSSL. This check no longer understands the package.")
    return problems


def check_build(version, number, zips):
    wanted = rb"(?<!\d)" + re.escape(f"{version} build {number}".encode()) + rb"(?!\d)"
    problems = []
    for path in zips:
        with zipfile.ZipFile(path) as package:
            helpers = [name for name in package.namelist() if re.search(r"/onslicer-updater(\.exe)?$", name)]
            if len(helpers) != 1:
                problems.append(f"{path}: {len(helpers)} times onslicer-updater, not once")
            elif not re.search(wanted, package.read(helpers[0])):
                problems.append(f"{helpers[0]} is not {version} build {number}")
    return problems


def main():
    if sys.argv[1:2] == ["paths"] and len(sys.argv) > 2:
        problems = check_paths(sys.argv[2:])
    elif sys.argv[1:2] == ["identity"] and len(sys.argv) > 2:
        problems = []
        for path in sys.argv[2:]:
            problems += check_identity_mac(path) if "-macos-" in path.split("/")[-1] else check_identity_windows(path)
    elif sys.argv[1:2] == ["openssl"] and len(sys.argv) > 2:
        problems = check_openssl(sys.argv[2:])
    elif sys.argv[1:2] == ["build"] and len(sys.argv) > 4:
        problems = check_build(sys.argv[2], sys.argv[3], sys.argv[4:])
    else:
        sys.exit(__doc__)
    for problem in problems:
        print(problem)
    sys.exit(1 if problems else 0)


main()
