#!/usr/bin/env python3
"""Tests of check-windows.py, which keeps windows that wait for the user out of the fork's guards.

  python3 onslicer/ci/tests/test_windows.py
"""
import contextlib
import importlib.util
import io
import os
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

SCRIPT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "check-windows.py")
spec = importlib.util.spec_from_file_location("check_windows", SCRIPT)
check = importlib.util.module_from_spec(spec)
spec.loader.exec_module(check)


def finds(source, name="a/New.cpp"):
    return [problem.split(": ", 1) for problem in check.problems_in(name, source)]


# Written out here as well: a name that gets lost in the script turns a test red.
WAITS = """ShowModal ShowQuickModal wxMessageBox MessageBoxW wxGetTextFromUser wxGetPasswordFromUser wxGetNumberFromUser wxGetSingleChoice
    wxGetSingleChoiceIndex wxGetSelectedChoices wxGetColourFromUser wxGetFontFromUser wxAboutBox wxFileSelector wxLoadFileSelector wxSaveFileSelector wxDirSelector PopupMenu GetPopupMenuSelectionFromUser DoDragDrop show_info
    show_substitutions_info warning_catcher wxYield wxSafeYield Yield YieldFor Dispatch Run GetUserAgent AddScriptMessageHandler CreateWebView wxExecute
    CFUserNotificationDisplayAlert""".split()
APP = """load_project save_project new_project load_files add_file check_send_print_version_policy export_3mf reload_from_disk delete_from_model_and_list
    Close recreate_GUI undo redo""".split()
# and wrap_before, which has a test of its own
GUARDS = """guarded later now safely wrap all_or_nothing run_parts handled guarded_handoff show_send_menu create_target_row guarded_check BackgroundUpdate
    leave_to_helper quietly run_safely run open_in_target swap_folders recording guarded_handoff_around save_target fill_target_row for_site read_cookie delete_cookie
    cancel_file_picker_after""".split()

PANEL = "x/OnshapePanel.cpp"
LOADS = "void OnshapePanel::on_message(Message m)\n{\n    %s\n}\n"  # a place that PLACES knows


def function_types(source):
    """using Late = std::function<...>;"""
    return set(re.findall(r"\busing\s+(\w+)\s*=\s*std::function\s*<", check.without_text(source)))


def parameters_of(text, types):
    """[(name, is its type one for functions?)]"""
    out, start, depth = [], 0, 0
    for i, c in enumerate(text + ","):
        depth += (c in "({[<") - (c in ")}]>")
        if c == "," and not depth:
            part, start = text[start:i].split("=")[0].strip(), i + 1
            pointer = re.search(r"\(\s*[*&]\s*(\w+)\s*\)", part)
            name = pointer or re.search(r"[\w>&*]\s*\b(\w+)$", part)
            if name:
                kind = part[:name.start(1)]
                out.append((name.group(1), bool(pointer or re.search(r"&&|\b(?:%s)\b" % "|".join(["function", "auto", *types]), kind))))
    return out


def guards_of_the_fork(source, types=()):
    """The functions that run something they are given inside of a guard: guarded() has a try, now() has guarded()."""
    code, out, functions = check.without_text(source), set(), {*types, *function_types(source)}
    for block in re.finditer(r"\{", code):
        function = check.function_of(code[:block.start()])
        if not function:
            continue
        name, at = function
        first = code.index("(", at + len(name))
        body, end = block.start(), check.closing(code, block.start())
        types = re.findall(r"\b(?:class|typename)\s+(\w+)", code[max(code.rfind(mark, 0, at) for mark in ";}") + 1:at])
        given = parameters_of(code[first + 1:check.closing(code, first)], [*types, *functions])
        for word, function in given:
            for use in re.finditer(r"(?<![.\w])%s\b(?!\s*(?:\.|->|::))" % word, code[body:end]):
                at = body + use.start()
                after = code[body + use.end():].lstrip()[:1]
                other = re.search(r"(\w+)\s*=\s*(?:std::\w+\s*(?:<[^<>()]*>)?\s*\(\s*|[^][;,(){}=]*)$", code[body:at])
                if other and other.group(1) != word and (other.group(1), function) not in given:
                    given.append((other.group(1), function))  # it has another name from here on
                around = [place for place in check.places_around(code, at) if place[2] > body]
                if after != "(":  # not called here. Is it handed to a guard?
                    around = [place for place in around if place[1] not in ("move", "forward")][:1] if function and after in (",", ")") else []
                    around = [place for place in around if place[0] == "call" and "[" not in re.sub(r"\[[^][]*\]", "", code[place[2]:at])]  # no capture
                if any(kind == "try" or (kind == "call" and call in check.GUARDS and check.OUTSIDE.get(call) != number) for kind, call, _, number in around):
                    out.add(name.split("::")[-1])
    return out


class Windows(unittest.TestCase):
    def test_every_name_of_the_lists(self):
        self.assertEqual((sorted(WAITS), sorted(APP), sorted([*GUARDS, "wrap_before"])), (sorted(check.WAITS), sorted(check.APP), sorted(check.GUARDS)))
        for name in WAITS:
            with self.subTest(name):
                self.assertEqual(finds(f"{name}(a);"), [["a/New.cpp:1", f"{name}() waits for the user or runs other work. Put it into window_loop()."]])
                self.assertEqual(finds("window_loop([&] { return %s(a); });" % name), [])
        for name in APP:
            with self.subTest(name):
                self.assertIn("to PLACES in", finds(f"a->{name}();")[0][1])
        for name in GUARDS:
            with self.subTest(name):
                self.assertIn(f"stands in {name}: move it out.", finds(LOADS % (name + "([&] { plater->load_project(path); });"), PANEL)[0][1])

    def test_a_window_that_waits_stands_alone_in_window_loop(self):
        for good in ("const int answer = window_loop([&] { return dialog.ShowModal(); });",
                     "window_loop([&]() { return dialog.ShowModal(); });", "window_loop([&]() -> int { return dialog.ShowModal(); });",
                     "int ShowModal() override;", "int Dialog::ShowModal()\n{\n}", "window_loop([&] { [alert runModal]; });",
                     "window_loop([&] { return (*dialog).ShowModal(); });", "window_loop([&] { return [[NSAlert new] runModal]; });",
                     "return Slic3r::Onslicer::window_loop([&dialog] { return dialog->ShowModal(); }) == wxID_YES;",
                     "window_loop([&] { this->m_dialog.ShowModal(); });", "window_loop([] { wxYield(); });",
                     "window_loop([&] {\n    return m_browser->GetUserAgent();\n});",
                     "show_error(parent, text);", "dialog.Show();", "MyShowModal();", "// dialog.ShowModal();", "/* a\n b.ShowModal() */",
                     'log("ShowModal() ends"); auto c = \'"\'; auto n = 1\'000; f("x");', 'auto s = R"(wxYield())";'):
            with self.subTest(good):
                self.assertEqual(finds(good), [])
        for bad, call in (("if (dialog.ShowModal() != wxID_OK)", "ShowModal"), ("MessageDialog(parent, text).ShowModal();", "ShowModal"),
                          ("guarded(what, [&] { dialog.ShowModal(); });", "ShowModal"), ("wxMessageBox(text);", "wxMessageBox"), ("wxYield();", "wxYield"),
                          ("window_loop([&] { return a.ShowModal(); }) || b.ShowModal();", "ShowModal"), ("show_info(p, t);", "show_info"),
                          ("auto s = view->GetUserAgent();", "GetUserAgent"), ('auto n = 1\'000; d.ShowModal();', "ShowModal")):
            with self.subTest(bad):
                self.assertEqual(finds("\n\n" + bad), [["a/New.cpp:3", f"{call}() waits for the user or runs other work. Put it into window_loop()."]])

    def test_a_script_that_is_run_in_a_web_view(self):
        self.assertEqual(finds("WebView::RunScript(m_browser, script, true);"), [])  # does not wait
        for bad in ("m_browser->RunScript(script, &out);", "guarded(what, [&] { view.RunScript(script); });"):
            with self.subTest(bad):
                self.assertEqual(finds(bad), [["a/New.cpp:1", "RunScript() waits for the user or runs other work. Put it into window_loop()."]])
        self.assertEqual(finds("window_loop([&] { return m_browser->RunScript(script, &out); });"), [])

    def test_a_web_view_that_is_made(self):
        made = "%s\n{\n    m_browser = WebView::CreateWebView(this, url, name);\n}\n"
        self.assertEqual(finds(made % "void OnshapePanel::on_engine(const Status &status)", "x/OnshapePanel.cpp"), [])
        self.assertEqual(finds(made % "WebCheckDialog::WebCheckDialog(wxWindow *parent) : wxDialog(parent), m_a(1)", "x/WebCheckDialog.cpp"), [])
        self.assertEqual(len(finds(made % "void OnshapePanel::on_timer()", "x/OnshapePanel.cpp")), 1)

    def test_the_reason_is_about_the_wxwidgets_that_is_built(self):
        with open(os.path.join(os.path.dirname(SCRIPT), "../../deps/wxWidgets/wxWidgets.cmake"), encoding="utf-8") as file:
            built = re.findall(r"^\s*GIT_TAG\s+(\w+)", file.read(), flags=re.M)
        self.assertIn(check.WX, check.NEW_VIEW)
        self.assertEqual([tag[:len(check.WX)] for tag in built], [check.WX], "wxWidgets has changed: read the lines in NEW_VIEW of "
                         "onslicer/ci/check-windows.py again in the new source, then correct them and WX.")

    def test_what_upstream_does_when_it_makes_a_web_view(self):
        path = "src/slic3r/GUI/Widgets/WebView.cpp"
        with open(os.path.join(os.path.dirname(SCRIPT), "../..", path), encoding="utf-8") as file:
            source = file.read()
        body = re.search(r"^wxWebView\s*\*\s*WebView::CreateWebView\(.*?^\}", source, flags=re.M | re.S)
        self.assertIsNotNone(body, path)
        why = f"{path} has changed: is NEW_VIEW in onslicer/ci/check-windows.py still true?"
        code = check.without_text(body.group(0))
        waits = {name for name in check.WAITS if re.search(r"\b%s\s*\(" % name, code)} | set(re.findall(r"(?:\.|->)\s*(RunScript)\s*\(", code))
        self.assertEqual(waits - {"CreateWebView"}, {"AddScriptMessageHandler"}, why)
        self.assertRegex(body.group(0), r"#ifndef __WIN32__\n\s*webView->CallAfter\(\[webView, addScriptMessageHandler\]", why)
        self.assertIn('AddScriptMessageHandler("wx", false)', body.group(0), why)

    def test_a_call_below_a_line_of_the_preprocessor(self):
        self.assertEqual([place for place, _ in finds("#ifdef __APPLE__\n    wxYield();\n#endif\n    wxMessageBox(text);")], ["a/New.cpp:2", "a/New.cpp:4"])
        self.assertEqual([place for place, _ in finds("#if A || \\\n    B\n  load_files(paths);")], ["a/New.cpp:3"])
        self.assertEqual(finds("#define SHOW wxMessageBox(text)"), [])  # a macro is not seen, the script says so

    def test_a_window_that_waits_on_purpose(self):
        show = "void %s()\n{\n#ifdef _WIN32\n    MessageBoxW(nullptr, text);\n#else\n    CFUserNotificationDisplayAlert(0);\n#endif\n}\n"
        self.assertEqual(finds(show % "show", "onslicer/update/helper.cpp"), [])
        used = set()
        check.problems_in("onslicer/update/helper.cpp", show % "show", used)
        self.assertEqual(used, {("helper.cpp", "show", "MessageBoxW"), ("helper.cpp", "show", "CFUserNotificationDisplayAlert")})
        self.assertEqual(len(finds(show % "other", "onslicer/update/helper.cpp")), 2)
        self.assertEqual(len(finds(show % "show", "onslicer/update/Swap.cpp")), 2)

    def test_only_the_call_itself_is_in_window_loop(self):
        for bad in ("window_loop([&] { dialog.ShowModal(); save(); });", "window_loop([&] { return dialog.ShowModal() == wxID_OK && apply(); });",
                    "window_loop([&] { return MessageDialog(parent, text).ShowModal(); });",
                    "window_loop([&] { MessageDialog dialog(parent, text); return dialog.ShowModal(); });",
                    "window_loop([&] { save(); return dialog.ShowModal(); });"):
            with self.subTest(bad):
                self.assertEqual(finds(bad), [["a/New.cpp:1", "window_loop() may hold only ShowModal(). Do the rest before or after it."]])

    def test_a_window_of_macos(self):
        for bad, call in (("NSInteger answer = [alert runModal];", "runModal"), ("[[NSAlert new] runModal];", "runModal"), ("[self.panel runModal];", "runModal"),
                          ("if ([NSApp runModalForWindow:w] == 1)", "runModalForWindow")):
            with self.subTest(bad):
                self.assertEqual(finds(bad, "a/New.mm"), [["a/New.mm:1", f"{call} waits for the user or runs other work. Put it into window_loop()."]])
        self.assertEqual(finds("window_loop([&] { [alert runModal]; save(); });", "a/New.mm"), [["a/New.mm:1", "window_loop() may hold only runModal. Do the rest before or after it."]])

    def test_a_progress_window(self):
        self.assertEqual(finds("window_loop([&] { progress.emplace(new ProgressDialog(title, text)); });"), [])
        self.assertEqual(finds("dynamic_cast<const ProgressDialog *>(dialog);\nclass ProgressDialog;"), [])
        self.assertEqual(len(finds("ProgressDialog progress(title, text);")), 1)
        made = "window_loop([&] { progress.emplace(new ProgressDialog(title, text)); });\n"
        self.assertEqual(finds(made + "const bool more = window_loop([&] { return progress->Update(5); });"), [])
        for step in ("progress->Update(5);", "progress.Pulse(text);"):
            self.assertEqual([place for place, _ in finds(made + step)], ["a/New.cpp:2"], step)
        self.assertEqual(finds("m_list.Update();"), [])  # some other window
        for good in ("window_loop([&] { progress = std::make_unique<ProgressDialog>(title, text); });", "std::optional<ProgressDialog> p; window_loop([&] { p.emplace(title, text); });",
                     made + "window_loop([&] { return (*progress).Update(5); });"):
            with self.subTest(good):
                self.assertEqual(finds(good), [])
        for bad in ("window_loop([&] { progress->Update(5); save(); });", "window_loop([&] { return progress->Update(5) && save(); });", "window_loop([&] { save(); progress->Pulse(); });",
                    "window_loop([&] { return !progress->Update(5) || stop(); });", "window_loop([&] { return a ? progress->Update(5) : save(); });",
                    "window_loop([&] { progress->Update(5), save(); });",
                    "window_loop([&] { progress.emplace(new ProgressDialog(title, text)); save(); });", "window_loop([&] { save(); progress = std::make_unique<ProgressDialog>(title); });"):
            with self.subTest(bad):
                self.assertEqual(finds(made + bad), [["a/New.cpp:2", "window_loop() may hold only one step of the progress window. Do the rest before or after it."]])
        for made in ("auto progress = std::make_unique<ProgressDialog>(title, text);", "std::optional<ProgressDialog> progress;\nprogress.emplace(title, text);"):
            with self.subTest(made):
                self.assertEqual(len(finds(made)), 1)
                self.assertEqual(len(finds(made + "\nprogress->Update(5);")), 2)

    def test_a_function_of_the_app_that_opens_windows(self):
        load = "plater->load_project(path);"
        self.assertEqual(finds(LOADS % "wrap_before([] { return true; }, [path] { plater->load_project(path); });", PANEL), [])
        self.assertEqual(finds(LOADS % ("guarded(what, [&] { read(); }); " + load), PANEL), [])
        self.assertEqual(finds("bool load_project(const Path &path);"), [])
        for around, guard in (("later([this] { if (a) { %s } });", "later"), ("m_while_open.wrap([this] { %s });", "wrap"),
                              ("all_or_nothing([&](bool &begun) { %s return true; }, undo_it);", "all_or_nothing"), ("try { %s } catch (...) {}", "try"),
                              ("guarded(what, [&] { try { %s } catch (...) {} });", "try"), ("try { guarded(what, [&] { %s }); } catch (...) {}", "guarded"),
                              ("wrap_before([this] { %s return true; }, [] {});", "wrap_before"), ("wrap_before([] { return true; }, [] {}, [] { %s });", "wrap_before"),
                              ("guarded(what, [&] { wrap_before([] { return true; }, [path] { %s }); });", "guarded"),
                              ("const auto load_it = [&] { %s }; guarded(what, load_it);", "guarded")):
            with self.subTest(around):
                self.assertIn(f"stands in {guard}: move it out.", finds(LOADS % (around % load), PANEL)[0][1])

    def test_a_place_is_a_file_and_a_function_and_a_call(self):
        for source, name in ((LOADS % "plater->load_project(path);", "x/New.cpp"), (LOADS % "plater->save_project();", PANEL),
                             ("void OnshapePanel::on_show()\n{\n    plater->load_project(path);\n}\n", PANEL)):
            with self.subTest(source):
                self.assertIn("to PLACES in", finds(source, name)[0][1])
        self.assertIn("('OnshapePanel.cpp', 'OnshapePanel::on_show', 'load_project')", finds(source, name)[0][1])

    def test_a_function_that_is_called_in_a_guard(self):
        quits = "void quit_for_update()\n{\n    frame->Close();\n}\n"
        name = "UpdateActions.cpp"
        self.assertEqual(finds(quits + "void run()\n{\n    quit_for_update();\n}\n", name), [])
        self.assertIn("stands in handled:", finds(quits + "void run()\n{\n    handled([&] { quit_for_update(); });\n}\n", name)[0][1])
        self.assertIn("stands in handled:", finds(quits + "void run()\n{\n    handled(quit_for_update);\n}\n", name)[0][1])
        between = "void done()\n{\n    quit_for_update();\n}\n"
        self.assertIn("stands in handled:", finds(quits + between + "void run()\n{\n    handled([&] { done(); });\n}\n", name)[0][1])
        self.assertEqual(finds(quits + "void run()\n{\n    handled([&] { CallAfter([] { quit_for_update(); }); });\n}\n", name), [])
        named = "void run()\n{\n    BackgroundUpdate work([&](const std::string &file) { quit_for_update(); });\n    work.start();\n}\n"
        self.assertIn("stands in BackgroundUpdate:", finds(quits + named, name)[0][1])  # an object with a name
        self.assertEqual(finds(quits + named.replace("BackgroundUpdate", "Other"), name), [])
        self.assertEqual(finds(quits + "void run()\n{\n    run();\n    quit_for_update();\n}\n", name), [])  # it calls itself

    def test_a_call_that_stands_in_a_guard_on_purpose(self):
        part = "bool add_parts()\n{\n    return %s([&] { return add(); }, [&] { plater->undo(); });\n}\n"
        self.assertEqual(finds(part % "all_or_nothing", "x/PartActions.cpp"), [])
        self.assertIn("stands in guarded:", finds(part % "guarded", "x/PartActions.cpp")[0][1])
        again = "bool add_parts()\n{\n    guarded(what, [&] { all_or_nothing([&] { return add(); }, [&] { plater->undo(); }); });\n}\n"
        self.assertIn("stands in guarded:", finds(again, "x/PartActions.cpp")[0][1])
        self.assertIn("stands in all_or_nothing:", finds(part % "all_or_nothing", "x/New.cpp")[0][1])
        self.assertIn("stands in all_or_nothing:", finds((part % "all_or_nothing").replace("add_parts", "take_parts"), "x/PartActions.cpp")[0][1])

    def test_a_step_of_the_app_between_two_guards(self):
        for number, expected in enumerate((1, 0, 1, 1)):
            work = ["[&] { a(); }"] * 4
            work[number] = "[&] { return plater->save_project(); }"
            found = finds("void open_project_in_studio()\n{\n    guarded_handoff_around(%s);\n}\n" % ", ".join(work), "x/HandoffActions.cpp")
            self.assertEqual(len(found), expected, (number, found))
        self.assertIn("stands in save_target:", finds("void choose()\n{\n    save_target(parent, target, [&] { plater->save_project(); });\n}\n")[0][1])

    def test_every_guard_of_the_fork_is_known(self):
        self.assertEqual(guards_of_the_fork("template<class F> void hold(F &&run) { try { run(); } catch (...) {} }"), {"hold"})
        self.assertEqual(guards_of_the_fork("void hold(const std::function<void()> &run) { a(); guarded(what, [&] { run(); }); }"), {"hold"})
        self.assertEqual(guards_of_the_fork("void hold(std::function<void(int)> run) { guarded(what, [&] { a(); }); run(1); }"), set())
        for source in ("template<class F> void hold(F run) { try { run(); } catch (...) {} }", "template<class F> void hold(const F &run) { guarded(what, run); }",
                       "void hold(const Late &late, const std::string &text) { guarded(what, [&] { std::thread([late] { late(text); }).detach(); }); }",
                       "void hold(void (*run)()) { guarded(what, [&] { run(); }); }", "using Late = std::function<void()>; void hold(const Late &late) { guarded(what, late); }", "Class::hold(Prepare prepare) : m_a(1) { guarded(what, [&] { m_plan = prepare(1); }); }",
                       "void hold(Work work) { if (const Work &next = open ? work : other) guarded(what, next); }",
                       "void hold(Work work) { return [next = std::move(work)] { guarded(what, [&] { next(); }); }; }",
                       "void hold(Work work) { guarded(what, std::move(work)); }"):
            with self.subTest(source):
                self.assertEqual(guards_of_the_fork(source, {"Work"}), {"hold"})
        for source in ("void show(const std::string &text, wxWindow *parent) { guarded(text, [&] { parent->show(text); }); }", "void hold(Work work) { work(); guarded(what, [] {}); }",
                       "void hold(Work work) { wrap_before(check, work); }", "void hold(Event &event) { guarded(what, [&event, this] { veto(event); }); }",
                       "void hold(Target target) { guarded(target, [] {}); }", "void hold(Work work) { guarded(what, [work] {}); }"):
            with self.subTest(source):
                self.assertEqual(guards_of_the_fork(source, {"Work"}), set())
        found, root, sources = set(), os.path.join(os.path.dirname(SCRIPT), "../.."), []
        for name in check.files_of(root):
            with open(os.path.join(root, name), encoding="utf-8") as file:
                sources.append(file.read())
        types = set().union(*map(function_types, sources))
        for source in sources:
            found |= guards_of_the_fork(source, types)
        # A guard that is gone: take it out of GUARDS and out of the list at the top of this file.
        self.assertEqual(found, set(check.GUARDS))

    def test_the_script(self):
        with tempfile.TemporaryDirectory() as root:
            def run(places=None):
                with (contextlib.redirect_stdout(io.StringIO()) as out, mock.patch.dict(check.PLACES, places or {}, clear=True),
                      mock.patch.dict(check.DECIDED, clear=True)):
                    code = check.main(root)
                return code, out.getvalue().splitlines()
            self.assertEqual(run(), (1, ["::error::no files of the fork found here", "0 files, 1 finds"]))
            os.makedirs(os.path.join(root, "src/slic3r/GUI/onslicer"))
            os.makedirs(os.path.join(root, "src/slic3r/GUI/Widgets"))
            for name, text in (("onslicer/A.cpp", "a.Show();\n"), ("Widgets/Of_upstream.cpp", "a.ShowModal();\n")):
                with open(os.path.join(root, "src/slic3r/GUI", name), "w") as file:
                    file.write(text)
            self.assertEqual(run(), (0, ["1 files, 0 finds"]))
            place = ("A.cpp", "f", "undo")
            self.assertEqual(run({place: "why"}), (1, [f"::error::onslicer/ci/check-windows.py: no call needs the line {place} any more. Remove it.",
                                                        "1 files, 1 finds"]))
            with open(os.path.join(root, "src/slic3r/GUI/onslicer/B.mm"), "w") as file:
                file.write("\na.ShowModal();\n")
            code, lines = run()
            self.assertEqual((code, lines[-1]), (1, "2 files, 1 finds"))
            self.assertTrue(lines[0].startswith("::error file=src/slic3r/GUI/onslicer/B.mm,line=2::ShowModal()"), lines[0])
            done = subprocess.run([sys.executable, SCRIPT, root], capture_output=True, text=True)
            self.assertEqual((done.returncode, done.stderr), (1, ""))
            self.assertIn(lines[0], done.stdout)


if __name__ == "__main__":
    unittest.main()
