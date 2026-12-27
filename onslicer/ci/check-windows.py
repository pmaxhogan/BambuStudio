#!/usr/bin/env python3
"""No window that waits for the user may stand inside of a guard of the fork.

  onslicer/ci/check-windows.py [folder of the source]

While such a window is open, the app goes on with other work. What goes wrong there is not the business of the code that
opened the window. onslicer/process/Guard.hpp has window_loop() for this. The rules for the fork's own files:

1. A call in WAITS stands in window_loop(), alone: window_loop([&] { return dialog.ShowModal(); }). The window is made
   before that, so that a problem in making it is told like any other.
2. A call in APP is a function of the app that opens windows itself. It never stands in a guard. This script sees that only
   within one function, so each file has a line in PLACES that says how it gets there. A new one is a find.

show_error() is in neither list: it opens its window later. Text in comments and strings does not count.
"""
import os
import re
import sys

FOLDERS = ("src/slic3r/GUI/onslicer", "onslicer")
WAITS = ("ShowModal", "ShowQuickModal", "wxMessageBox", "wxGetTextFromUser", "wxFileSelector", "show_info", "warning_catcher",
         "wxYield", "wxSafeYield", "Yield", "YieldFor", "GetUserAgent", "wxExecute")
# A progress window runs waiting events when it is made and at each step.
PROGRESS = re.compile(r"\b(?:Progress|wxProgress)Dialog\b(?!\s*[*&>)])")
APP = ("load_project", "save_project", "new_project", "load_files", "add_file", "check_send_print_version_policy", "export_3mf",
       "reload_from_disk", "delete_from_model_and_list", "Close")
PLACES = {
    ("OnshapePanel.cpp", "load_project"): "wrap_before() runs it after its guarded part",
    ("OnshapePanel.cpp", "save_project"): "an action of a test script, which runs outside of the guard",
    ("OnshapePanel.cpp", "reload_from_disk"): "an action of a test script, which runs outside of the guard",
    ("OnshapePanel.cpp", "delete_from_model_and_list"): "an action of a test script, which runs outside of the guard",
    ("OnshapePanel.cpp", "Close"): "an action of a test script, which runs outside of the guard",
    ("UpdateActions.cpp", "Close"): "the handler of the update has no guard",
}
GUARDS = ("guarded", "later", "now", "safely", "wrap", "all_or_nothing")


def without_text(source):
    """Comments and strings become blanks. Lines and columns stay."""
    def blank(match):
        text = match.group()
        return text if text[0] not in "/\"'R" else re.sub(r"[^\n]", " ", text)
    return re.sub(r'//[^\n]*|/\*.*?\*/|\bR"(\w*)\(.*?\)\1"|"(?:\\.|[^"\\\n])*"|(?<![0-9a-fA-F])\'(?:\\.|[^\'\\\n])*\'', blank, source, flags=re.S)


def calls_around(code, at):
    """The calls that this place is an argument of, the inner one first: (name, where its arguments begin). A try block too."""
    out, depth = [], {"(": 0, "{": 0}
    for i in range(at - 1, -1, -1):
        c = code[i]
        if c in ")}":
            depth["(" if c == ")" else "{"] += 1
        elif c in "({":
            if depth[c]:
                depth[c] -= 1
                continue
            before = code[:i].rstrip()
            name = re.search(r"(\w+)(?:<[^<>;]*>)?$", before)
            if c == "(" and name:
                out.append((name.group(1), i + 1))
            elif c == "{" and name and name.group(1) == "try":
                out.append(("try", i + 1))
    return out


def problems_in(name, source):
    code, base, out = without_text(source), os.path.basename(name), []

    def add(at, text):
        out.append(f"{name}:{code.count(chr(10), 0, at) + 1}: {text}")

    for match in re.finditer(r"\b(%s)\s*\(" % "|".join(WAITS), code):
        call = match.group(1)
        around = calls_around(code, match.start())
        inner = next((place for place in around if place[0] == "window_loop"), None)
        if inner is None:
            add(match.start(), f"{call}() waits for the user or runs other work. Put it into window_loop().")
        elif not re.fullmatch(r"\s*\[[^\]]*\]\s*\{\s*(?:return\s+)?(?:\w+\s*(?:\.|->|::)\s*)*", code[inner[1]:match.start()]):
            add(match.start(), f"window_loop() may hold only {call}(). Make the window before it.")
    steps = re.finditer(r"(?:\.|->)(?:Update|Pulse)\s*\(", code) if PROGRESS.search(code) else []
    for match in [*PROGRESS.finditer(code), *steps]:
        before = code[:match.start()].split("\n")[-1]
        if re.search(r"\b(class|struct|include)\b", before) or "window_loop" in [place[0] for place in calls_around(code, match.start())]:
            continue
        add(match.start(), "A progress window runs other work. Make it and move it on in window_loop().")
    for match in re.finditer(r"(?:\.|->|\b)(%s)\s*\(" % "|".join(APP), code):
        call = match.group(1)
        around = [place[0] for place in calls_around(code, match.start())]
        guard = next((place for place in around if place in GUARDS + ("try",)), None)
        known = (base, call) in PLACES
        if guard and not (known and guard == "try"):
            add(match.start(), f"{call}() of the app opens windows and stands in {guard}. Call it outside of that.")
        elif not known:
            add(match.start(), f"{call}() of the app opens windows. Make sure that no guard is around it, and add the place to PLACES in onslicer/ci/check-windows.py.")
    return out


def files_of(root):
    for folder in FOLDERS:
        for base, _, names in os.walk(os.path.join(root, folder)):
            for name in sorted(names):
                if name.endswith((".cpp", ".hpp", ".mm", ".h")):
                    yield os.path.relpath(os.path.join(base, name), root).replace(os.sep, "/")


def main(root):
    found, seen = [], 0
    for name in files_of(root):
        with open(os.path.join(root, name), encoding="utf-8") as file:
            found += problems_in(name, file.read())
        seen += 1
    if not seen:
        found.append("no files of the fork found here")
    for problem in found:
        print(f"::error::{problem}")
    print(f"{seen} files, {len(found)} finds")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "../..")))
