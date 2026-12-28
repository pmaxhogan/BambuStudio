#!/usr/bin/env python3
"""Look into the two zips of a release before anybody can download them.

  check-package.py paths    <zip>...                  no paths with a private account name
  check-package.py identity <zip>...                  the app is Onslicer, not the stock app, and has
                                                      its own mark (pictures.py)
                                                      ("-macos-" in the name: the Mac app)
  check-package.py openssl  <zip>...                  OpenSSL's folders are the ones that the fork
                                                      sets, and nothing names the build folder
  check-package.py build <version> <number> <zip>...  the updater in it says the same build as the
                                                      manifest, in the line that an installed app
                                                      looks for in its file. It, the program and the
                                                      list of files are where that app looks for
                                                      them, and no link leads out
                                                      ("-macos-" or "-windows-" in the name)
  check-package.py laid-over <theme> <own> <zip>...   the files of both folders, which the packages lay
                                                      over resources/, are in it byte for byte. Where
                                                      both have a file, the one in <own> counts

Exits with 1 and says why if something is wrong. If not, identity and laid-over
print one line for each zip with the number of files that they looked at, so that
the log shows that they ran. No file to look at is wrong too. The names must match
onslicer/shell/identity.cmake and onslicer/package-macos.sh.
"""
import functools
import os
import plistlib
import posixpath
import re
import stat
import sys
import zipfile

import pictures

NAME = "Onslicer"
BUNDLE_ID = "dev.maxhogan.onslicer"
WINDOWS_EXE = "onslicer.exe"
# Where an installed app looks for the updater of a new version, and up to which size it reads its build. "." is no folder:
# what is in it is at the top once it is unpacked.
UPDATER_MAC = re.compile(r"((?!\.)[^/]+\.app/)Contents/MacOS/onslicer-updater")
UPDATER_WINDOWS = re.compile(r"((?!\.)[^/]+/)onslicer-updater\.exe")
UPDATER_LIMIT = 64 << 20

# Accounts of GitHub's runners, and what build-mac.sh writes over the real one.
HARMLESS = re.compile(rb"runner|runneradmin|x+", re.I)
# Finished files that the fork does not build. Not searched.
UPSTREAM_FILES = re.compile(r"/(av|sw)[a-z]+-\d+\.dll$|/resources/web/", re.I)
HOME = re.compile(rb"(?:[A-Za-z]:[\\/]+Users[\\/]+|/Users/)([A-Za-z0-9._-]{1,40})[\\/]")


def wide(text):
    return text.encode("utf-16-le")


def read(package, name, problems, parse=lambda data: data):
    """The bytes of a file, or what parse makes of them. None and a problem if it cannot be read, so that the other
    finds are still printed."""
    try:
        return parse(package.read(name))
    except Exception as error:  # zipfile, zlib and plistlib have many of them
        problems.append(f"{getattr(name, 'filename', name)}: cannot be read ({type(error).__name__}: {error})")
        return None


def contents(package, problems, skip=lambda entry: False):
    """The name and the bytes of every file that can be read."""
    for entry in package.infolist():
        data = None if entry.is_dir() or skip(entry) else read(package, entry, problems)
        if data is not None:
            yield entry.filename, data


def check_names(system, package):
    """An unpacked package must stay in its own folder, and one file must not replace another."""
    problems, seen = [], set()
    for entry in package.infolist():
        name = entry.orig_filename  # Python on Windows changes the other one
        if name.startswith("/") or ".." in name.split("/") or re.search(r"[\\:\0]", name):
            problems.append(f"{system}: {name!r} leaves the folder of the app, or may do so on Windows")
        if any(part.endswith((".", " ")) and part not in (".", "..") for part in name.split("/")):
            problems.append(f"{system}: a part of {name!r} ends in a dot or a space. Windows leaves that out, so it means another file")
        if name.lower() in seen:
            problems.append(f"{system}: {name!r} is there twice")
        seen.add(name.lower())
    return problems


def check_paths(zips):
    problems = []
    for path in zips:
        with zipfile.ZipFile(path) as package:
            for name, data in contents(package, problems, lambda entry: UPSTREAM_FILES.search(entry.filename)):
                # The second pass finds text with 16 or 32 bit characters.
                for content in (data, data.replace(b"\0", b"")):
                    names = {name for name in HOME.findall(content) if not HARMLESS.fullmatch(name)}
                    if names:
                        # Not the name itself: this log is public.
                        problems.append(f"{name}: path of a home folder ({len(names)} account names)")
                        break
    return problems


def print_not_read(system, package):
    line = pictures.not_read(package)
    if line:
        print(f"{system}: pictures {line}")


def check_identity_mac(path, searched):
    problems = []
    with zipfile.ZipFile(path) as package:
        problems += check_names("macOS", package)
        names = package.namelist()
        apps = {name.split("/")[0] for name in names if not name.startswith("__MACOSX/")}
        if apps != {f"{NAME}.app"}:
            problems.append(f"macOS: the zip holds {sorted(apps)}, not {NAME}.app")
        plists = [name for name in names if re.fullmatch(r"[^/]+\.app/Contents/Info\.plist", name)]
        info = (read(package, plists[0], problems, plistlib.loads) if plists else None) or {}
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
        problems += [f"macOS: {problem}" for problem in pictures.problems_of(package, searched)]
        print_not_read("macOS", package)
    return problems


def check_identity_windows(path, searched):
    problems = []
    with zipfile.ZipFile(path) as package:
        problems += check_names("Windows", package)
        tops = {name.split("/")[0] + "/" * ("/" in name) for name in package.namelist()}
        if len(tops) != 1 or not tops.pop().endswith("/"):
            problems.append(f"Windows: the zip holds {sorted({name.split('/')[0] for name in package.namelist()})}, not one folder")
        found = [name for name in package.namelist() if name.split("/")[-1].lower() == WINDOWS_EXE]
        if len(found) > 1:
            problems.append(f"Windows: {len(found)} times {WINDOWS_EXE}, not once")
        programs = {name.split("/")[-1].lower(): name for name in package.namelist() if name.lower().endswith(".exe")}
        if "bambu-studio.exe" in programs:
            problems.append("Windows: bambu-studio.exe is in the package")
        if WINDOWS_EXE not in programs:
            problems.append(f"Windows: {WINDOWS_EXE} is missing")
        else:
            data = read(package, programs[WINDOWS_EXE], problems) or b""
            for key in ("ProductName", "FileDescription"):
                # Version resource: key, zero, padding to 4 bytes, value, zero.
                if not re.search(re.escape(wide(key)) + rb"(?:\0\0){1,3}" + re.escape(wide(NAME + "\0")), data):
                    problems.append(f"Windows: {key} of {WINDOWS_EXE} is not {NAME!r}")
        problems += [f"Windows: {problem}" for problem in pictures.problems_of(package, searched)]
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
            for name, data in contents(package, problems):
                if build_folder.search(data):
                    problems.append(f"{name}: names the folder of the build machine")
                for kind, folder in re.findall(rb'(OPENSSLDIR|ENGINESDIR|MODULESDIR): "([^"\0]*)"', data):
                    found += 1
                    if not safe.match(folder):
                        problems.append(f"{name}: {kind.decode()} is a path of the build machine")
        if not found:
            problems.append(f"{path}: no program with OpenSSL. This check no longer understands the package.")
    return problems


def updater_lines(data):
    """The versions and builds, as bytes, that an installed app reads in the file of an updater: "onslicer-updater
    <version> build <number>" and the end of the line. After the name the line is shorter than 100 characters, and the
    number has at most 9 digits. The rule is the one of onslicer/update: a package that passes here must not be refused
    there."""
    for match in re.finditer(rb"onslicer-updater (?=([^\n]{0,99})\n)", data):
        version, _, number = match.group(1).partition(b" build ")
        if re.fullmatch(rb"[0-9]{1,9}", number):
            yield version, number


def is_mac(path, package):
    name = path.split("/")[-1]
    if "-macos-" in name or "-windows-" in name:
        return "-macos-" in name
    return any(".app/" in entry for entry in package.namelist())  # any other name, by hand


def check_app(app, mac, package, problems):
    """What else an installed app needs in the folder of a new version, see onslicer/update/Install.cpp: the program,
    the list of its files, and no link that leads out."""
    names = package.namelist()
    folder = app + "Contents/MacOS/" * mac
    programs = [name[len(folder):] for name in names if re.fullmatch(re.escape(folder) + "[^/]+", name)]
    programs = [name for name in programs if not name.startswith("onslicer-")]
    if not mac:
        programs = [name for name in programs if name in (WINDOWS_EXE, "bambu-studio.exe")]
    if (NAME if mac else WINDOWS_EXE) not in programs and len(programs) != 1:
        problems.append(f"{folder} does not have the program of the app")
    files = app + "Contents/Resources/" * mac + "onslicer-files.txt"
    if files not in names:
        problems.append(f"{files} is missing")
    elif (lines := read(package, files, problems)) is not None and not lines.strip(b"\r\n"):
        problems.append(f"{files} is empty")
    for info in package.infolist():
        if stat.S_ISLNK(info.external_attr >> 16) and info.filename.startswith(app):
            target = (read(package, info.filename, problems) or b"").decode("utf-8", "replace")
            if not (posixpath.normpath(posixpath.join(posixpath.dirname(info.filename), target)) + "/").startswith(app):
                problems.append(f"{info.filename} is a link that leads out of the app")


def check_build(version, number, zips):
    problems = []
    for path in zips:
        with zipfile.ZipFile(path) as package:
            mac = is_mac(path, package)
            helpers = [name for name in package.namelist() if re.search(r"/onslicer-updater(\.exe)?$", name)]
            if len(helpers) != 1:
                problems.append(f"{path}: {len(helpers)} times onslicer-updater, not once")
                continue
            place = (UPDATER_MAC if mac else UPDATER_WINDOWS).fullmatch(helpers[0])
            if not place:
                problems.append(f"{helpers[0]} is not where an installed app looks for it")
                continue
            check_app(place[1], mac, package, problems)
            if package.getinfo(helpers[0]).file_size > UPDATER_LIMIT:
                problems.append(f"{helpers[0]} is larger than {UPDATER_LIMIT >> 20} MB. An installed app does not read its build then")
            elif set(updater_lines(read(package, helpers[0], problems) or b"")) != {(version.encode(), number.encode())}:
                problems.append(f"{helpers[0]} is not {version} build {number}, or does not say it in one whole line")
    return problems


def check_identity(zips):
    problems = []
    for path in zips:
        with zipfile.ZipFile(path) as package:
            mac = is_mac(path, package)
            count = sum(not entry.is_dir() for entry in package.infolist())
        searched = []
        found = (check_identity_mac if mac else check_identity_windows)(path, searched)
        if not found:
            print(f"identity: {path.split('/')[-1]}: {count} files, {len(searched)} of them searched for pictures")
        problems += found
    return problems


def files_in(folder):
    """The path of every file below the folder, by its name in there with "/"."""
    return {os.path.relpath(os.path.join(place, name), folder).replace(os.sep, "/"): os.path.join(place, name)
            for place, _, names in os.walk(folder) for name in names}


def check_laid_over(theme, own, zips):
    """A file of the fork that did not get into the package is not an error for the build, but the app would show it."""
    problems, wanted = [], {}
    for folder in theme, own:
        files = files_in(folder)
        if not files:
            problems.append(f"there are no files in {folder!r}. This check no longer understands the build.")
        wanted.update(files)
    for path in zips:
        with zipfile.ZipFile(path) as package:
            mac, names = is_mac(path, package), set(package.namelist())
            place = re.compile(r"[^/]+\.app/Contents/Resources/" if mac else r"[^/]+/resources/")
            found = {match[0] for match in map(place.match, names) if match}
            if len(found) != 1:
                problems.append(f"{path}: {len(found)} times the folder {'Resources' if mac else 'resources'}, not once")
                continue
            top = found.pop()
            for name in sorted(wanted):
                if top + name not in names:
                    problems.append(f"{top + name} is missing. It should be {wanted[name]}")
                    continue
                data = read(package, top + name, problems)
                with open(wanted[name], "rb") as file:
                    if data is not None and data != file.read():
                        problems.append(f"{top + name} is not {wanted[name]}")
        if not problems:
            print(f"laid-over: {path.split('/')[-1]}: {len(wanted)} files compared")
    return problems


def main():
    what, args = sys.argv[1:2], sys.argv[2:]
    checks = {"paths": check_paths, "identity": check_identity, "openssl": check_openssl}
    if what == ["build"] and len(args) > 2:
        zips = args[2:]
        check = functools.partial(check_build, args[0], args[1])
    elif what == ["laid-over"] and len(args) > 2:
        zips = args[2:]
        check = functools.partial(check_laid_over, args[0], args[1])
    elif what and what[0] in checks and args:
        zips = args
        check = checks[what[0]]
    else:
        sys.exit(__doc__)
    problems = []
    for path in zips:
        try:
            problems += check([path])
        except Exception as error:  # a broken package has to be refused with its name
            problems.append(f"{path}: cannot be read ({type(error).__name__}: {error})")
    for problem in problems:
        print(problem)
    sys.exit(1 if problems else 0)


main()
