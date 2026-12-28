#!/usr/bin/env python3
"""No name of a test makes Catch2 print without end.

  onslicer/ci/check-test-names.py <folder>...

When a test fails, our Catch2 (tests/catch2, 2.13.6) prints its name. If that needs a second line, it is indented up
to the first ": " of the name. With ": " in column 76 of 79, one character is left for the text, the line breaking no
longer moves on, and the program prints until somebody kills it. So the name of the failed test is lost.

GIVEN, WHEN, THEN and SCENARIO are fine: Catch2 puts "Given: " and the like in front, so their first ": " is near the left.
Not seen: a macro of our own with a TEST_CASE in it, and files that end in .cc, .cxx or .h. Counted in characters, while
Catch2 counts bytes. The tests of upstream are not looked at; CI runs one of its programs, libslic3r_cut_mesh_tests,
without a time limit.
"""
import os
import re
import sys

LIMIT = 70  # some room before 76
START = re.compile(r"\b(TEMPLATE_\w+|TEST_CASE_METHOD|TEST_CASE|DYNAMIC_SECTION|SECTION)\s*\(\s*(?:[\w:<>]+\s*,\s*)?")  # with the class of a TEST_CASE_METHOD
END = re.compile(r"\s*[,)]")
TEXT = re.compile(r'\s*"((?:\\.|[^"\\\n])*)"')
COMMENT = re.compile(r"(?m)^[ \t]*//.*$")


def names_in(text):
    """(line, macro, name) of every test and section. None as the name if a part that matters is only known when the test runs."""
    text = COMMENT.sub("", text)
    for start in START.finditer(text):
        at, parts = start.end(), []
        while part := TEXT.match(text, at):
            parts.append(re.sub(r"\\(.)", r"\1", part[1]))
            at = part.end()
        name = "".join(parts)
        known = parts and (END.match(text, at) or ": " in name)
        yield text.count("\n", 0, start.start()) + 1, start[1], name if known else None


def column(macro, name):
    """Where Catch2 prints the first ": ", from 0. -1 if there is none."""
    at = name.find(": ")
    return at if at < 0 or not macro.endswith("SECTION") else at + 2  # a section is indented


def main(folders):
    read = unread = wrong = 0
    for folder in folders:
        for root, _, files in sorted(os.walk(folder)):
            for file in sorted(files):
                if not file.endswith((".cpp", ".hpp", ".mm")):
                    continue
                path = os.path.join(root, file)
                with open(path, encoding="utf-8") as source:
                    for line, macro, name in names_in(source.read()):
                        if name is None:
                            unread += 1
                            continue
                        read += 1
                        if column(macro, name) >= LIMIT:
                            wrong += 1
                            print(f'::error file={path},line={line}::": " stands too far to the right in the name "{name}". If this test fails, '
                                  "Catch2 prints without end. Move the colon forward or leave it out.")
    print(f"{read} names of tests read, {wrong} wrong. {unread} are only known when the test runs.")
    return 1 if wrong or not read else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]) if sys.argv[1:] else __doc__)
