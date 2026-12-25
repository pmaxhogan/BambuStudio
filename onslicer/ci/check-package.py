#!/usr/bin/env python3
"""Look into the two zips of a release before anybody can download them.

  check-package.py paths    <zip>...                  no paths with a private account name
  check-package.py identity <mac.zip> <windows.zip>   the app is Onslicer, not the stock app

Exits with 1 and says why if something is wrong. The names must match
onslicer/shell/identity.cmake and onslicer/package-macos.sh.
"""
import plistlib
import re
import sys
import zipfile

NAME = "Onslicer"
BUNDLE_ID = "dev.maxhogan.onslicer"
WINDOWS_EXE = "onslicer.exe"

# Accounts of GitHub's runners, and what build-mac.sh writes over the real one.
HARMLESS = re.compile(rb"runner|runneradmin|x+", re.I)
# Upstream ships these as finished files, with the paths of their makers.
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


def check_identity(mac, windows):
    problems = []
    with zipfile.ZipFile(mac) as package:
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

    with zipfile.ZipFile(windows) as package:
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
    return problems


def main():
    if sys.argv[1:2] == ["paths"] and len(sys.argv) > 2:
        problems = check_paths(sys.argv[2:])
    elif sys.argv[1:2] == ["identity"] and len(sys.argv) == 4:
        problems = check_identity(*sys.argv[2:])
    else:
        sys.exit(__doc__)
    for problem in problems:
        print(problem)
    sys.exit(1 if problems else 0)


main()
