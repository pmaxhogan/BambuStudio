#!/usr/bin/env python3
"""No window that waits for the user may stand inside of a guard of the fork.

  onslicer/ci/check-windows.py [folder of the source]

While such a window is open, the app goes on with other work. What goes wrong there is not the business of the code that
opened the window. onslicer/process/Guard.hpp has window_loop() for this. The rules for the fork's own files:

1. A call in WAITS stands in window_loop(), alone: window_loop([&] { return dialog.ShowModal(); }). The window is made
   before that, so that a problem in making it is told like any other.
2. A call in APP is a function of the app that opens windows itself. It never stands in a guard. This script follows it
   through the functions of the same file, but not into other files. So each function that has such a call needs a line in
   PLACES that says how it gets there. A new one is a find, and so is a line that no call needs any more.
3. DECIDED has the calls that break rule 1 or 2 on purpose.

show_error() is in neither list: it opens its window later. Text in comments and strings does not count. Not seen: a call
through a pointer (&wxDialog::ShowModal, or a function that is kept somewhere for later) or a macro, a progress window that
is kept in a header, other work in a step of the progress window when it stands in the block of an `if` or in what is handed
to Update(), and the lines of the fork in upstream files (onslicer/HOOKS.md). Only the fork's own folders are read.
WAITS and APP are written by hand: a function that opens a window or waits and stands in neither is not seen.
Can be found although it is right: Close() of a file, and Update() of another window in a file that has a progress window.
"""
import os
import re
import sys

FOLDERS = ("src/slic3r/GUI/onslicer", "onslicer")
WAITS = ("ShowModal", "ShowQuickModal", "wxMessageBox", "MessageBoxW", "wxGetTextFromUser", "wxGetPasswordFromUser", "wxGetNumberFromUser",
         "wxGetSingleChoice", "wxGetSingleChoiceIndex", "wxGetSelectedChoices", "wxGetColourFromUser", "wxGetFontFromUser", "wxAboutBox", "wxFileSelector", "wxLoadFileSelector", "wxSaveFileSelector", "wxDirSelector", "PopupMenu",
         "GetPopupMenuSelectionFromUser", "DoDragDrop", "show_info", "show_substitutions_info", "warning_catcher", "wxYield", "wxSafeYield", "Yield",
         "YieldFor", "Dispatch", "Run", "GetUserAgent", "AddScriptMessageHandler", "CreateWebView", "wxExecute",
         "CFUserNotificationDisplayAlert")  # and runModal, and RunScript() of a web view, but not WebView::RunScript()
# A progress window runs waiting events when it is made and at each step.
PROGRESS = r"\b(?:Progress|wxProgress)Dialog\b"
APP = ("load_project", "save_project", "new_project", "load_files", "add_file", "check_send_print_version_policy", "export_3mf",
       "reload_from_disk", "delete_from_model_and_list", "Close", "recreate_GUI", "undo", "redo")
TEST_SCRIPT = "an action of a test script, which runs outside of the guard"
PLACES = {  # (file, function, call): how it gets there
    ("OnshapePanel.cpp", "OnshapePanel::on_message", "load_project"): "wrap_before() runs it after its guarded part",
    ("OnshapePanel.cpp", "OnshapePanel::test_action", "save_project"): TEST_SCRIPT,
    ("OnshapePanel.cpp", "OnshapePanel::test_action", "reload_from_disk"): TEST_SCRIPT,
    ("OnshapePanel.cpp", "OnshapePanel::test_action", "delete_from_model_and_list"): TEST_SCRIPT,
    ("OnshapePanel.cpp", "OnshapePanel::test_action", "Close"): TEST_SCRIPT,
    ("OnshapePanel.cpp", "OnshapePanel::test_action", "recreate_GUI"): TEST_SCRIPT,
    ("OnshapePanel.cpp", "OnshapePanel::test_action", "undo"): TEST_SCRIPT,
    ("OnshapePanel.cpp", "OnshapePanel::test_action", "redo"): TEST_SCRIPT,
    ("UpdateActions.cpp", "quit_for_update", "Close"): "in an event of its own after the handler of the update, between two guards",
    ("HandoffActions.cpp", "send_to", "check_send_print_version_policy"): "in send_to(), before its guard. The hooks in Plater.cpp "
                                                                          "call it from handlers of upstream",
    ("HandoffActions.cpp", "open_project_in_studio", "save_project"): "guarded_handoff_around() runs it between its two guards. The hook in "
                                                                      "MainFrame.cpp calls it from the handler of a menu",
}
HELPER = ("the update helper is a program of its own, without an event loop, another window or a second thread: no code of the fork runs while "
          "this window is open")
WX = "988b1d16"  # the source of wxWidgets in which the next reason was read. A test compares it with the one that is built.
NEW_VIEW = (f"no other work runs in there. On Windows a new web view only keeps the name of the handler (wxWidgets {WX}, webview_edge.cpp:904 and :469), and "
            "on macOS and Linux upstream adds the handler in an event of its own")
DECIDED = {  # (file, function, call): the guards it may stand in, and why. For a call in WAITS: why it needs no window_loop()
    ("PartActions.cpp", "add_parts", "undo"): (("all_or_nothing",), "the way back after a change that went wrong: what fails here has to be told as a "
                                               "project that is changed in part. Around it are also run_parts() and later(), in OnshapePanel.cpp"),
    ("HandoffActions.cpp", "sliced_file", "export_3mf"): (("try", "guarded_handoff", "guarded_handoff_around"), "its only window is the message about "
                                                          "an error, and SaveStrategy::Silence, which is handed over, leaves that out"),
    ("OnshapePanel.cpp", "OnshapePanel::on_engine", "CreateWebView"): ((), NEW_VIEW),
    ("WebCheckDialog.cpp", "WebCheckDialog::WebCheckDialog", "CreateWebView"): ((), NEW_VIEW),
    ("helper.cpp", "show", "MessageBoxW"): ((), HELPER),
    ("helper.cpp", "show", "CFUserNotificationDisplayAlert"): ((), HELPER),
}
# These run what they are given inside of a guard. The tests look for functions of the fork that are missing here.
GUARDS = ("guarded", "later", "now", "safely", "wrap", "wrap_before", "all_or_nothing", "run_parts", "handled", "guarded_handoff",
          "show_send_menu", "create_target_row", "guarded_check", "BackgroundUpdate", "leave_to_helper", "quietly", "run_safely", "run",
          "open_in_target", "swap_folders", "recording", "guarded_handoff_around", "save_target", "fill_target_row", "for_site", "read_cookie",
          "delete_cookie", "cancel_file_picker_after")
OUTSIDE = {"wrap_before": 1, "guarded_handoff_around": 1}  # but this argument runs outside of the guard, counted from 0
LATER = ("CallAfter", "Bind")  # what is around these is over when their argument runs


def without_text(source):
    """Comments, strings and the lines of the preprocessor become blanks. Lines and columns stay."""
    def blank(match):
        text = match.group()
        return text if text[0] not in "/\"'R" else re.sub(r"[^\n]", " ", text)
    code = re.sub(r'//[^\n]*|/\*.*?\*/|\bR"(\w*)\(.*?\)\1"|"(?:\\.|[^"\\\n])*"|(?<![0-9a-fA-F])\'(?:\\.|[^\'\\\n])*\'', blank, source, flags=re.S)
    return re.sub(r"^[ \t]*#(?:\\\r?\n|[^\n])*", lambda match: re.sub(r"[^\n]", " ", match.group()), code, flags=re.M)


def opening(code, at):
    """The bracket that the one at `at` closes, or -1."""
    depth = 0
    for i in range(at, -1, -1):
        depth += (code[i] in ")}]") - (code[i] in "({[")
        if not depth:
            return i
    return -1


def closing(code, at):
    """The bracket that closes the one at `at`, or the end."""
    depth = 0
    for i in range(at, len(code)):
        depth += (code[i] in "({[") - (code[i] in ")}]")
        if not depth:
            return i
    return len(code)


def function_of(before):
    """`before` ends where a block begins. If it is the body of a function: its name, and where that stands."""
    end = len(before.rstrip())
    while True:
        rest = re.sub(r"(?:\b(?:const|noexcept|override|final|mutable)\b|->\s*[\w:<>*& ]+)\s*$", "", before[:end]).rstrip()
        if len(rest) == end:
            break
        end = len(rest)
    while end and before[end - 1] in ")}":
        start = opening(before, end - 1)
        name = re.search(r"~?\w+(?:::~?\w+)*$", before[:max(start, 0)].rstrip())
        if not name:
            return None
        head = before[:name.start()].rstrip()
        if head.endswith(",") or (head.endswith(":") and not head.endswith("::")):  # a member that a constructor sets
            end = len(head[:-1].rstrip())
            continue
        if before[end - 1] == "}" or name.group() in ("if", "for", "while", "switch", "catch"):
            return None
        return name.group(), name.start()
    return None


def places_around(code, at):
    """What this place is in, the inner one first: (kind, name, where it begins, number of the argument).
    Kinds: call, try, function, and named for a function without a name of its own that is kept in a variable."""
    out, depth, comma = [], 0, 0
    for i in range(at - 1, -1, -1):
        c = code[i]
        if c in ")}]":
            depth += 1
        elif c in "({[" and depth:
            depth -= 1
        elif c == "," and not depth:
            comma += 1
        elif c in "({[":
            before = code[:i].rstrip()
            name = re.search(r"(\w+)\s*(?:<[^<>;]*>)?$", before)
            if c == "(" and name:
                kind = re.search(r"\b(%s)\s+\w+$" % "|".join(GUARDS), before)  # an object with a name: BackgroundUpdate work([&] {...});
                out.append(("call", (kind or name).group(1), i + 1, comma))
            elif c == "{":
                kept = re.search(r"\b(\w+)\s*=\s*\[[^\[\]]*\]\s*(?:\([^()]*\))?\s*(?:mutable\s*)?(?:->\s*[\w:]+\s*)?$", before)
                function = None if kept else function_of(before)
                if name and name.group(1) == "try":
                    out.append(("try", "try", i + 1, 0))
                elif kept:
                    out.append(("named", kept.group(1), kept.start(1), 0))
                elif function:
                    out.append(("function", *function, 0))
            comma = 0
    return out


def function_at(code, at):
    return next((name for kind, name, _, _ in reversed(places_around(code, at)) if kind == "function"), "")


def guards_around(code, at, seen=()):
    """The guards that this place runs in, also when the function around it is called or handed over in one."""
    out = []
    for kind, name, start, number in places_around(code, at):
        if kind == "try" or (kind == "call" and name in GUARDS and OUTSIDE.get(name) != number):
            out.append(name)
        elif kind == "call" and name in LATER:
            return out
        elif kind in ("named", "function") and start not in seen:
            for use in re.finditer(r"\b%s\b" % re.escape(name.split("::")[-1]), code):
                if not start <= use.start() < start + len(name):
                    out += guards_around(code, use.start(), (*seen, start))
            if kind == "function":
                return out
    return out


def is_declared(code, at):
    """int ShowModal() override;  or  int Dialog::ShowModal() {"""
    word = re.search(r"(\w+)\s+(?:\w+::)*$", code[:at])
    return bool(word) and word.group(1) not in ("return", "else", "do", "case", "throw", "and", "or", "not")


def is_alone(code, start, at, end):
    """Is the call from `at` to `end` all that window_loop(), whose argument begins at `start`, has to do?"""
    head = r"\s*\[[^\]]*\]\s*(?:\(\s*\)\s*)?(?:->\s*[\w:]+\s*)?\{\s*(?:return\s+)?(?:(?:\w+|\(\s*\*\s*\w+\s*\))\s*(?:\.|->|::)\s*)*"
    return bool(re.fullmatch(head, code[start:at]) and re.match(r"\s*;?\s*\}\s*\)", code[end:]))


def is_one_statement(code, start):
    """Is there only one statement in window_loop(), whose argument begins at `start`?"""
    begin = code.find("{", start)
    body, depth = code[begin + 1:closing(code, begin)].strip(), 0
    for i, c in enumerate(body):
        depth += (c in "({[") - (c in ")}]")
        if not depth and (c in "&|?," or (c == ";" and i < len(body) - 1)):
            return False
    return True


def problems_in(name, source, used=None):
    """`used` gets the lines of PLACES and DECIDED that this file needs."""
    code, base, out = without_text(source), os.path.basename(name), []

    def add(at, text):
        out.append(f"{name}:{code.count(chr(10), 0, at) + 1}: {text}")

    def in_loop(at):
        return next((start for kind, call, start, _ in places_around(code, at) if call == "window_loop"), None)

    waits = [(m.start(), closing(code, m.end() - 1) + 1, m.group(1) + "()") for m in re.finditer(r"\b(%s)\s*\(" % "|".join(WAITS), code)
             if not is_declared(code, m.start())]
    waits += [(m.start(1), closing(code, m.end() - 1) + 1, "RunScript()") for m in re.finditer(r"(?:\.|->)\s*(RunScript)\s*\(", code)]
    for m in re.finditer(r"\s(runModal\w*)\b", code):
        begin = next((i for i in range(m.start(), -1, -1) if code[i] == "[" and closing(code, i) > m.start()), None)
        if begin is not None:
            waits.append((begin, closing(code, begin) + 1, m.group(1)))
    for at, end, call in sorted(waits):
        start, key = in_loop(at), (base, function_at(code, at), call.rstrip("()"))
        if start is None and key in DECIDED:
            if used is not None:
                used.add(key)
        elif start is None:
            add(at, f"{call} waits for the user or runs other work. Put it into window_loop().")
        elif not is_alone(code, start, at, end):
            add(at, f"window_loop() may hold only {call}. Do the rest before or after it.")

    if re.search(PROGRESS, code):
        made = [m.start() for m in re.finditer(PROGRESS + r"(?!\s*[*&>)])", code) if not re.search(r"\b(class|struct|include)\b", code[:m.start()].split("\n")[-1])]
        made += [m.start() for m in re.finditer(r"\bmake_(?:unique|shared)\s*<[^<>;]*" + PROGRESS + r"\s*>\s*\(", code)]
        for kept in re.finditer(r"\boptional\s*<[^<>;]*" + PROGRESS + r"\s*>\s*&?\s*(\w+)", code):
            made += [m.start() for m in re.finditer(r"\b%s\s*\.\s*emplace\s*\(" % kept.group(1), code)]
        for at in sorted({*made, *(m.start() for m in re.finditer(r"(?:\.|->)(?:Update|Pulse)\s*\(", code))}):
            start = in_loop(at)
            if start is not None and not is_one_statement(code, start):
                add(at, "window_loop() may hold only one step of the progress window. Do the rest before or after it.")
            elif start is None:
                add(at, "A progress window runs other work. Make it and move it on in window_loop().")

    for match in re.finditer(r"\b(%s)\s*\(" % "|".join(APP), code):
        at, call = match.start(), match.group(1)
        if is_declared(code, at):
            continue
        key, guards = (base, function_at(code, at), call), guards_around(code, at)
        if used is not None:
            used.add(key)
        guard = next((guard for guard in guards if guard not in DECIDED.get(key, ((),))[0]), None)
        if guard:
            add(at, f"{call}() of the app opens windows and stands in {guard}: move it out.")
        elif key not in PLACES and key not in DECIDED:
            add(at, f"{call}() of the app opens windows. Make sure that no guard is around it, also in other files, and add {key} to PLACES in "
                    "onslicer/ci/check-windows.py.")
    return out


def files_of(root):
    for folder in FOLDERS:
        for base, _, names in os.walk(os.path.join(root, folder)):
            for name in sorted(names):
                if name.endswith((".cpp", ".hpp", ".mm", ".h")):
                    yield os.path.relpath(os.path.join(base, name), root).replace(os.sep, "/")


def main(root):
    found, used, seen = [], set(), 0
    for name in files_of(root):
        with open(os.path.join(root, name), encoding="utf-8") as file:
            found += problems_in(name, file.read(), used)
        seen += 1
    if not seen:
        found.append("no files of the fork found here")
    found += [f"onslicer/ci/check-windows.py: no call needs the line {key} any more. Remove it." for key in [*PLACES, *DECIDED] if key not in used]
    for problem in found:
        place = re.match(r"([^:\s]+):(\d+): ", problem)  # GitHub shows it at the line
        print(f"::error file={place[1]},line={place[2]}::{problem[place.end():]}" if place else f"::error::{problem}")
    print(f"{seen} files, {len(found)} finds")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "../..")))
