#!/usr/bin/env python3
"""Which of these files does a push to onslicer build? Reads names from stdin, one per line.

The rules are the paths in .github/workflows/onslicer-ci.yml, so there is only one list.
Prints the names that a push builds. release.sh uses it: a commit is not released any more
when onslicer has a later one that gets a build of its own.
"""
import os
import re
import sys

WORKFLOW = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../.github/workflows/onslicer-ci.yml")


def patterns():
    with open(WORKFLOW, encoding="ascii") as file:
        lines = file.read().split("\n")
    start = next(i for i, line in enumerate(lines) if line.strip() == "paths:")
    depth = len(lines[start]) - len(lines[start].lstrip())
    found = []
    for line in lines[start + 1:]:
        text = line.strip()
        if not text or text.startswith("#"):
            continue
        if len(line) - len(line.lstrip()) <= depth:
            break
        # Only what matches() knows. GitHub also has ? + [ ], and "**/" for no folder at all.
        entry = re.fullmatch(r'- "(!?[\w./*-]+)"', text)
        if not entry or "**/" in entry[1]:
            sys.exit(f"needs-build: this line in onslicer-ci.yml is not understood: {text}")
        found.append(entry[1])
    if not found or found[0] != "**":
        sys.exit("needs-build: the paths in onslicer-ci.yml look different than expected")
    return found


def matches(pattern, name):
    parts = {"**": ".*", "*": "[^/]*"}
    return re.fullmatch("".join(parts.get(p, re.escape(p)) for p in re.split(r"(\*\*|\*)", pattern)), name)


def main():
    rules = patterns()
    for name in sys.stdin.read().split("\n"):
        built = False
        for rule in rules:  # the last one that matches wins
            if matches(rule.lstrip("!"), name):
                built = not rule.startswith("!")
        if name and built:
            print(name)


main()
