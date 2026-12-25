#!/usr/bin/env python3
"""Windows: overwrite the path of the build folder in all programs of a package.

  hide-build-path.py <package folder> [build folder]      default: the current folder

The compiler puts it into messages, and OpenSSL uses it: from there it loads openssl.cnf,
engines and modules at every start of the app, and all of them can name a DLL to run. On a
PC, D:\\a\\... is a folder that any account may be able to create. The new path is directly
below System32: only administrators can create a folder there. That is not true for all of
C:\\Windows (Temp, Tasks, tracing and others are open to every account). It is as long as
the old one, so nothing moves.
OpenSSL's option no-autoload-config would not do: curl asks for the file by itself.
deps/OpenSSL sets the folder of openssl.cnf too, but engines and modules follow --prefix.
build-mac.sh does the same for macOS, and check-package.py looks at the result.
"""
import os
import re
import sys

SAFE = "C:\\Windows\\System32\\onslicer"

package = sys.argv[1]
build = os.path.abspath(sys.argv[2] if len(sys.argv) > 2 else ".").rstrip("\\/") + "\\"
if len(build) <= len(SAFE):
    sys.exit(f"{build} is too short to be overwritten with {SAFE}")
hidden = SAFE.ljust(len(build) - 1, "x") + "\\"


def pattern(encoding):
    """The path with either slash, in any case, as text of this encoding."""
    parts = [b"[" + re.escape(b"\\/") + b"]" + b"\0" * (len(c.encode(encoding)) - 1) if c == "\\"
             else re.escape(c.encode(encoding)) for c in build]
    return re.compile(b"".join(parts), re.I)


total = 0
for folder, _, names in os.walk(package):
    for name in names:
        if not name.lower().endswith((".exe", ".dll")):
            continue
        path = os.path.join(folder, name)
        with open(path, "rb") as file:
            data = file.read()
        count, new = 0, data
        for encoding in ("latin-1", "utf-16-le"):
            new, n = pattern(encoding).subn(lambda _: hidden.encode(encoding), new)
            count += n
        if count:
            assert len(new) == len(data)
            with open(path, "wb") as file:
                file.write(new)
            print(f"{name}: {count} places")
            total += count
print(f"{build} is now {hidden} in {total} places")
