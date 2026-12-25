#!/usr/bin/env python3
"""Help with the conflicts of an upstream merge. Run it after onslicer/ci/merge-tag.sh stopped with conflicts.

    onslicer/ci/keep-hooks.py                   solve the easy conflicts
    onslicer/ci/keep-hooks.py --check <base tag> <new tag> [commit before the merge] [commit after it]
                                                which lines of the fork are gone, or new, after the merge?
    onslicer/ci/keep-hooks.py --new <base tag> <new tag>
                                                new lines of upstream that may need a hook. No conflict shows them.

Easy conflict: the fork only added lines, and the line of upstream above or below them is still there, once. The result is
upstream's new text with the fork's lines at that place. Everything else keeps its conflict markers, with the text of the
old release in the middle: there upstream rewrote the code around a hook, or the fork changed a line of upstream.

A solved conflict is a proposal: git found new lines of upstream right next to a hook, so read each place that the script
names. Does the hook still come before the thing that it must prevent?
"""
import collections
import os
import re
import subprocess
import sys
import tempfile


def git(*args, ok=(0,)):
    run = subprocess.run(["git", *args], capture_output=True)
    if run.returncode not in ok:
        sys.exit(f"git {' '.join(args)}: {run.stderr.decode(errors='replace').strip()}")
    return run.stdout.decode("utf-8", "surrogateescape")


def added(ours, base):
    """What ours has more than base, as [(line of base that follows, lines)]. None if ours changed a line of base."""
    out, i = [], 0
    for line in ours:
        if i < len(base) and line == base[i]:
            i += 1
        elif out and out[-1][0] == i:
            out[-1][1].append(line)
        else:
            out.append((i, [line]))
    return out if i == len(base) else None


def solve(ours, base, theirs):
    places = []
    for i, lines in added(ours, base) or []:
        above, below = base[i - 1] if i else None, base[i] if i < len(base) else None
        if above is None:
            place = 0
        elif below is None:
            place = len(theirs)
        elif above.strip() and theirs.count(above) == 1:
            place = theirs.index(above) + 1
        elif below.strip() and theirs.count(below) == 1:
            place = theirs.index(below)
        else:
            return None
        places.append((place, lines))
    if not places or [p for p, _ in places] != sorted(p for p, _ in places):
        return None
    out = list(theirs)
    for place, lines in reversed(places):
        out[place:place] = lines
    return out


def merge_file(path):
    """The merged text, and the line numbers of the solved and the open conflicts in it."""
    with tempfile.TemporaryDirectory() as folder:
        names = {stage: os.path.join(folder, stage) for stage in "123"}
        for stage, name in names.items():
            with open(name, "wb") as file:
                file.write(git("show", f":{stage}:{path}").encode("utf-8", "surrogateescape"))
        labels = [x for label in ("fork", "old release", "new release") for x in ("-L", label)]
        text = git("merge-file", "-p", "--diff3", *labels, names["2"], names["1"], names["3"], ok=range(128))
    out, solved, left, parts = [], [], [], None
    for line in text.splitlines(keepends=True):
        mark = line.rstrip("\r\n")
        if parts is None and mark == "<<<<<<< fork":
            parts, raw = [[]], [line]
        elif parts is None:
            out.append(line)
        else:
            raw.append(line)
            if mark == ["||||||| old release", "=======", ">>>>>>> new release"][len(parts) - 1]:
                parts.append([])
            else:
                parts[-1].append(line)
            if len(parts) == 4:
                result = solve(*parts[:3])
                (left if result is None else solved).append(len(out) + 1)
                out += raw if result is None else result
                parts = None
    return "".join(out), solved, left


def solve_all():
    stages = collections.defaultdict(set)
    for line in git("-c", "core.quotepath=off", "ls-files", "-u").splitlines():
        info, path = line.split("\t", 1)
        stages[path].add(info.split()[2])
    if not stages:
        print("no conflicts")
    still = 0
    for path, have in sorted(stages.items()):
        if have != {"1", "2", "3"}:
            print(f"OPEN    {path}: added, deleted or renamed on one side only")
            still += 1
            continue
        text, solved, left = merge_file(path)
        with open(path, "w", encoding="utf-8", errors="surrogateescape", newline="") as file:
            file.write(text)
        for line in solved:
            print(f"solved  {path}:{line}: read it")
        for line in left:
            print(f"OPEN    {path}:{line}")
        still += len(left)
        if not left:
            git("add", "--", path)
    return 1 if still else 0


def fork_lines(tag, commit):
    lines, path = collections.Counter(), None
    for line in git("diff", "--no-renames", "--diff-filter=M", "-U0", f"refs/tags/{tag}", commit).splitlines():
        if line.startswith("+++ b/"):
            path = line[6:]
        elif line.startswith("+") and line[1:].strip() and not line.startswith("+++ "):
            lines[path, line[1:].strip()] += 1
    return lines


def check(base, tag, before="origin/onslicer", after="HEAD"):
    old, new = fork_lines(base, before), fork_lines(tag, after)
    for word, lines in (("GONE", old - new), ("NEW", new - old)):
        for (path, line), _ in sorted(lines.items()):
            print(f"{word:5}{path}: {line}")
    return 1 if old - new else 0


NEW = {
    "A new way to print or upload": r"new (SelectMachine|SendToPrinter|SendMultiMachine)\w*\(|int NetworkAgent::(start_|upload_)"
    r"|\"(project_file|gcode_file)\"|::command_start_\w+\(",
    "The official app's folder, program or name": r"BambuStudio[\\/]|Application Support|GetUser(Local)?DataDir|\"BambuStudio"
    r"|com\.bambulab",
    "The name of the client in web requests": r"BBL-|SetUserAgent|CURLOPT_USERAGENT",
    "Updates of the app or of the plugin": r"check_update\(|request_new_version|enter_force_upgrade|(install|download)_plugin\(",
}


def new_lines(base, tag):
    paths = ["src", "resources/web", ":!src/slic3r/GUI/onslicer", ":!src/libslic3r/onslicer"]
    path, number, old, new = None, 0, set(), []
    for line in git("diff", "--no-renames", "-U0", f"refs/tags/{base}", f"refs/tags/{tag}", "--", *paths).splitlines():
        if line.startswith("+++ "):
            path = line[6:]
        elif line.startswith("@@"):
            number = int(re.match(r"@@ \S+ \+(\d+)", line)[1])
        elif line.startswith("-"):
            old.add(line[1:].strip())
        elif line.startswith("+"):
            new.append((path, number, line[1:].strip()))
            number += 1
    for title, pattern in NEW.items():
        hits = [x for x in new if re.search(pattern, x[2]) and x[2] not in old and not x[2].startswith(("//", "*"))]
        if hits:
            print(f"{title}:")
            for path, number, line in hits:
                print(f"  {path}:{number}: {line[:160]}")
    return 0


if __name__ == "__main__":
    os.chdir(git("rev-parse", "--show-toplevel").strip())
    if len(sys.argv) == 1:
        sys.exit(solve_all())
    if sys.argv[1] == "--check" and 4 <= len(sys.argv) <= 6:
        sys.exit(check(*sys.argv[2:]))
    if sys.argv[1] == "--new" and len(sys.argv) == 4:
        sys.exit(new_lines(*sys.argv[2:]))
    sys.exit(__doc__)
