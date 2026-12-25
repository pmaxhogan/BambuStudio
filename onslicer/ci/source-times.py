#!/usr/bin/env python3
"""Reuse a saved build folder after a fresh checkout.

A checkout gives every file the current time, so a build tool would compile everything
again. This compares the content with that of the saved build instead.

  source-times.py save <build folder>      note the content of all files of the commit
  source-times.py restore <build folder>   give files with the same content an old time;
                                           new and changed files keep theirs
"""
import os
import subprocess
import sys

OLD = 1_000_000_000  # 2001, older than every object file


def contents():
    out = subprocess.run(["git", "ls-files", "-s", "-z"], check=True, stdout=subprocess.PIPE).stdout
    return dict(reversed(line.split(b"\t", 1)) for line in out.split(b"\0") if line)


command, folder = sys.argv[1:]
note = os.path.join(folder, "source-contents")
if command == "save":
    with open(note, "wb") as file:
        file.writelines(content + b"\t" + name + b"\0" for name, content in contents().items())
elif command == "restore":
    with open(note, "rb") as file:
        before = dict(reversed(line.split(b"\t", 1)) for line in file.read().split(b"\0") if line)
    now = contents()
    changed = [name for name, content in now.items() if before.get(name) != content]
    for name in now.keys() - set(changed):
        if os.path.isfile(name) and not os.path.islink(name):
            os.utime(name, (OLD, OLD))
    print(f"{len(now) - len(changed)} files as in the saved build, {len(changed)} new or changed:")
    for name in sorted(changed)[:100]:
        print("  " + name.decode())
else:
    sys.exit(__doc__)
