#!/usr/bin/env python3
"""Look for rows of onslicer/HOOKS.md that a merge brought back.

  hooks-merges.py <commit> [<older commit>...]

A merge keeps the rows of both sides (merge=union). When one side changes a row and the other
side touches the row next to it, the old and the new row both stay, and git says nothing.
Looks at every merge in <commit> that is in none of the older commits, and only at rows that
are still there in <commit>.

Exits with 1 for a row that one side had changed or removed. Two rows for one function, one
from each side, are only named: usually those are two changes.
"""
import re
import subprocess
import sys

FILE = "onslicer/HOOKS.md"


def git(*args):
    return subprocess.run(["git", *args], text=True, capture_output=True, check=True, encoding="utf-8").stdout


def rows(commit):
    if not git("ls-tree", commit, "--", FILE):
        return {}
    found = {}
    for number, line in enumerate(git("show", f"{commit}:{FILE}").splitlines(), 1):
        if line.startswith("|") and not re.match(r"\|\s*(File\s*\||:?-)", line):
            cells = re.split(r"(?<!\\)\|", re.sub(r"(?<!\\)\|\s*$", "", line[1:]))
            found.setdefault(tuple(cell.strip() for cell in cells), number)
    return found


commit, *older = sys.argv[1:]
now = rows(commit)
back, pairs = {}, {}
for line in git("rev-list", "--merges", "--parents", commit, "--not", *older).splitlines():
    merge, *parents = line.split()
    merged = {row for row in rows(merge) if row in now}
    sides = [set(rows(parent)) for parent in parents]
    for base in git("merge-base", "--octopus", *parents).split():
        for row in merged & set(rows(base)):
            if any(row not in side for side in sides):
                back.setdefault(row, merge)
    if len(sides) == 2:
        for mine in merged & (sides[0] - sides[1]):
            for theirs in merged & (sides[1] - sides[0]):
                if mine[:2] == theirs[:2]:
                    pairs.setdefault((*sorted((now[mine], now[theirs])), *mine[:2]), merge)

for row, merge in sorted(back.items(), key=lambda item: now[item[0]]):
    print(f"::error file={FILE},line={now[row]}::Line {now[row]} ({row[0]}, {row[1]}) is an old row: one side of the merge "
          f"{merge[:9]} had changed or removed it. Delete it, or change it if the code still needs it.")
for (first, second, name, function), merge in sorted(pairs.items()):
    print(f"::warning file={FILE},line={second}::Lines {first} and {second} are both about {name}, {function}, one from each "
          f"side of the merge {merge[:9]}. Two changes, or twice the same?")
sys.exit(1 if back else 0)
