#!/usr/bin/env bash
# Put onslicer/HOOKS.md in order after a merge: text first, then one table with one header,
# sorted by file, without exact duplicates. No text gets lost: columns that the table does
# not have move into "Why" under their own name. It names a wrong "Look only:", but only a
# person knows what the row means.
#
#   onslicer/ci/tidy-hooks.sh                  rewrite onslicer/HOOKS.md
#   onslicer/ci/tidy-hooks.sh --check <file>   only say what is wrong (check-hooks.sh)
set -euo pipefail

if [ "${1:-}" = --check ]; then mode=check file=$2; else mode=fix file="$(dirname "$0")/../HOOKS.md"; fi
python3 - "$mode" "$file" <<'PYTHON'
import re
import sys

mode, path = sys.argv[1:]
COLUMNS = ["File", "Function", "Change", "Why"]
LOOK_ONLY = re.compile(r"\blooks?[\s_-]*only\b", re.IGNORECASE)
lines = open(path, encoding="utf-8").read().splitlines()


def cells(line):
    return [cell.strip() for cell in re.split(r"(?<!\\)\|", re.sub(r"(?<!\\)\|$", "", line.strip()[1:]))]


def why_text(parts):
    parts = [part for part in parts if part]
    return [part if part[-1] in ".!?" else part + "." for part in parts[:-1]] + parts[-1:]


def note(number, text):
    print(f"onslicer/HOOKS.md:{number}: {text}", file=sys.stderr)


problems = 0
prose, rows, seen, changes = [], [], set(), {}
header, headers = COLUMNS, 0
for number, line in enumerate(lines, 1):
    if re.match(r"(<{7}|={7}|>{7})( |$)", line):
        note(number, "conflict marker. Solve the conflict first; usually both sides stay.")
        sys.exit(1)
    if not line.startswith("|"):
        if headers and line.strip():
            if mode == "check":
                note(number, "text below or inside the table")
            problems += 1
        prose.append(line)
        continue
    row = cells(line)
    if all(re.fullmatch(r":?-+:?", cell) for cell in row):
        continue
    if row[0] == "File":
        header, headers = row, headers + 1
        if headers > 1:
            if mode == "check":
                note(number, "second table header")
            problems += 1
        continue
    # A merge can put a normal row below a table with other columns.
    names = header if len(row) == len(header) else COLUMNS
    if len(row) != len(names):
        note(number, f"{len(row)} cells do not fit the {len(header)} columns. Write a | inside a cell as \\|.")
        sys.exit(1)
    values = dict(zip(names, row))
    why = [values.get("Why", "")]
    why += [f"{name}: {value}" for name, value in values.items() if name not in COLUMNS and value]
    row = [values["File"], values.get("Function") or "-", values.get("Change") or "-", " ".join(why_text(why))]
    if tuple(row) in seen:
        if mode == "check":
            note(number, f"duplicate row for {row[0]}")
        problems += 1
        continue
    seen.add(tuple(row))
    rows.append(row)
    # A sync drops such a change, and repairs all others.
    if LOOK_ONLY.search(" | ".join(row)) and not (re.match(r"Look only: \S", row[3]) and len(LOOK_ONLY.findall(" | ".join(row))) == 1):
        note(number, '"Look only:" has to stand at the start of "Why", in exactly this form and once. If the change is more than a shade, use other words.')
        problems += mode == "check"
    if row[2] == "-":
        note(number, f"no change given for {row[0]}, please add it")
    elif tuple(row[:3]) in changes:
        note(number, f"same change of {row[0]} as in line {changes[tuple(row[:3])]}, other reason. Keep one by hand.")
    changes.setdefault(tuple(row[:3]), number)

if mode == "check":
    sys.exit(1 if problems else 0)

text = re.sub(r"\n{3,}", "\n\n", "\n".join(prose)).strip()
rows.sort(key=lambda row: row[0].strip("`"))
table = [COLUMNS, ["---"] * 4, *rows]
with open(path, "w", encoding="utf-8", newline="\n") as out:
    out.write(text + "\n\n" + "\n".join("| " + " | ".join(row) + " |" for row in table).replace("| --- | --- | --- | --- |", "|---|---|---|---|") + "\n")
print(f"{len(rows)} rows, {problems} problems fixed")
PYTHON
