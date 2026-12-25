#!/usr/bin/env python3
"""Every library in deps/ has to come from one fixed version of its source.

A download needs a SHA-256. A git checkout needs a commit or a version tag. A branch is
refused: whoever can push to it would reach the users of the next release.
"""
import pathlib
import re
import sys

COMMIT_OR_VERSION = re.compile(r"[0-9a-f]{40}|v?\d+(\.\d+)+")

problems, found = [], 0
for path in sorted(pathlib.Path("deps").glob("*/*.cmake")):
    text = re.sub(r"(?m)#.*$", "", path.read_text(encoding="utf-8", errors="replace"))
    for call in re.finditer(r"(?:ExternalProject_Add|bambustudio_add_cmake_project)\s*\(([^()]*(?:\([^()]*\)[^()]*)*)\)", text):
        words = call.group(1).split()
        if "URL" in words:
            found += 1
            if "URL_HASH" not in words:
                problems.append(f"{path}: {words[0]} is downloaded without URL_HASH")
        elif "GIT_REPOSITORY" in words:
            found += 1
            tag = words[words.index("GIT_TAG") + 1].strip('"') if "GIT_TAG" in words else "the default branch"
            if not COMMIT_OR_VERSION.fullmatch(tag):
                problems.append(f"{path}: {words[0]} follows {tag}. Pin the commit, see onslicer/ci/FIX-SYNC.md")
for problem in problems:
    print(f"::error::{problem}")
if found < 20:
    sys.exit(f"Found only {found} libraries. This check no longer understands deps/.")
print(f"{found} libraries, {len(problems)} not fixed to one version")
sys.exit(1 if problems else 0)
