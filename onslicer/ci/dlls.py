#!/usr/bin/env python3
"""Find the DLLs that Windows programs need, from their import tables. Runs on every system.

  dlls.py collect <program> <folder> <search folder>...
      Copy the program and every DLL that it needs into one folder, except the Visual C++
      runtime (see below). Reports what is not found. An earlier search folder wins.
  dlls.py check <folder>
      Every DLL that a program or DLL in this folder needs has to be there or belong to Windows.
      The Visual C++ runtime does not belong to Windows either, but is only listed here.
      It stays out of the package: next to the program, the DLLs are no longer "System
      Libraries" of the AGPL, and there is no source code of them to offer. People install
      it from Microsoft, see the text in release.sh. The build machine always has it, so
      starting a program there does not show whether somebody else can.
"""
import os
import re
import shutil
import struct
import sys

VC_RUNTIME = re.compile(r"(msvcp|vcruntime|concrt|vcomp|vcamp|vccorlib|mfc)\d+.*\.dll", re.I)
# Names that stand for a set of functions, not for a file.
API_SET = re.compile(r"(api|ext)-ms-.*\.dll", re.I)


def imports(path):
    """Names of the DLLs that have to be there when the file is loaded."""
    with open(path, "rb") as file:
        data = file.read()
    header = struct.unpack_from("<I", data, 0x3C)[0] if data[:2] == b"MZ" else 0
    if not header or data[header:header + 4] != b"PE\0\0":
        raise ValueError(f"{path} is not a Windows program")
    sections, optional_size = struct.unpack_from("<H", data, header + 6)[0], struct.unpack_from("<H", data, header + 20)[0]
    optional = header + 24
    # 0x20B is a 64 bit program; its table of directories starts later.
    directories = optional + (112 if struct.unpack_from("<H", data, optional)[0] == 0x20B else 96)
    table = [struct.unpack_from("<IIII", data, optional + optional_size + 40 * i + 8) for i in range(sections)]

    def offset(address):
        for _, start, size, raw in table:
            if start <= address < start + size:
                return address - start + raw
        raise ValueError(f"{path}: address {address:#x} is in no section")

    found, entry = [], struct.unpack_from("<I", data, directories + 8)[0]
    while entry:
        name = struct.unpack_from("<I", data, offset(entry) + 12)[0]
        if not name:
            break
        start = offset(name)
        found.append(data[start:data.index(b"\0", start)].decode("ascii"))
        entry += 20
    return found


def of_windows(name):
    if API_SET.fullmatch(name):
        return True
    if VC_RUNTIME.fullmatch(name):
        return False
    root = os.environ.get("SystemRoot")
    # Elsewhere there is no way to know, so "check" only means something on Windows.
    return root is None or os.path.exists(os.path.join(root, "System32", name))


def files(folder):
    return {name.lower(): os.path.join(folder, name) for name in os.listdir(folder) if name.lower().endswith((".dll", ".exe"))}


def collect(program, folder, search):
    available = {}
    for place in reversed(search):
        available.update(files(place))
    os.makedirs(folder, exist_ok=True)
    present, missing = files(folder), {}
    todo = [program]
    while todo:
        path = todo.pop()
        name = os.path.basename(path)
        if not os.path.exists(os.path.join(folder, name)):
            shutil.copy2(path, folder)
            print(f"copied {name}")
        for needed in imports(path):
            key = needed.lower()
            if key in present:
                continue
            if key in available and not VC_RUNTIME.fullmatch(needed):
                present[key] = available[key]
                todo.append(available[key])
            elif not of_windows(needed):
                missing.setdefault(needed, name)
    for needed, user in sorted(missing.items()):
        print(f"not found: {needed}, needed by {user}")


def check(folder):
    present, missing = files(folder), {}
    if not present:
        sys.exit(f"no programs in {folder}")
    for name, path in sorted(present.items()):
        for needed in imports(path):
            if needed.lower() not in present and not of_windows(needed):
                missing.setdefault(needed, []).append(name)
    runtime = sorted(name for name in missing if VC_RUNTIME.fullmatch(name))
    if runtime:
        print(f"Needs Microsoft's Visual C++ runtime: {', '.join(runtime)}")
    others = sorted(set(missing) - set(runtime))
    for needed in others:
        print(f"::error::{needed} is not in the package, but {', '.join(missing[needed][:3])} needs it.")
    if others:
        sys.exit(1)
    print(f"{len(present)} programs and DLLs: everything that they need is there, or belongs to Windows or the runtime.")


if len(sys.argv) >= 5 and sys.argv[1] == "collect":
    collect(sys.argv[2], sys.argv[3], sys.argv[4:])
elif len(sys.argv) == 3 and sys.argv[1] == "check":
    check(sys.argv[2])
else:
    sys.exit(__doc__)
