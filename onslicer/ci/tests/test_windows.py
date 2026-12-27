#!/usr/bin/env python3
"""Tests of check-windows.py, which keeps windows that wait for the user out of the fork's guards.

  python3 onslicer/ci/tests/test_windows.py
"""
import importlib.util
import os
import subprocess
import sys
import tempfile
import unittest

SCRIPT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "check-windows.py")
spec = importlib.util.spec_from_file_location("check_windows", SCRIPT)
check = importlib.util.module_from_spec(spec)
spec.loader.exec_module(check)


def finds(source, name="a/New.cpp"):
    return [problem.split(": ", 1) for problem in check.problems_in(name, source)]


class Windows(unittest.TestCase):
    def test_a_window_that_waits_stands_alone_in_window_loop(self):
        for good in ("const int answer = window_loop([&] { return dialog.ShowModal(); });",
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

    def test_only_the_call_itself_is_in_window_loop(self):
        for bad in ("window_loop([&] { return MessageDialog(parent, text).ShowModal(); });",
                    "window_loop([&] { MessageDialog dialog(parent, text); return dialog.ShowModal(); });",
                    "window_loop([&] { save(); return dialog.ShowModal(); });"):
            with self.subTest(bad):
                self.assertEqual(finds(bad), [["a/New.cpp:1", "window_loop() may hold only ShowModal(). Make the window before it."]])

    def test_a_progress_window(self):
        self.assertEqual(finds("window_loop([&] { progress.emplace(new ProgressDialog(title, text)); });"), [])
        self.assertEqual(finds("dynamic_cast<const ProgressDialog *>(dialog);\nclass ProgressDialog;"), [])
        self.assertEqual(len(finds("ProgressDialog progress(title, text);")), 1)
        made = "window_loop([&] { progress.emplace(new ProgressDialog(title, text)); });\n"
        self.assertEqual(finds(made + "const bool more = window_loop([&] { return progress->Update(5); });"), [])
        for step in ("progress->Update(5);", "progress.Pulse(text);"):
            self.assertEqual([place for place, _ in finds(made + step)], ["a/New.cpp:2"], step)
        self.assertEqual(finds("m_list.Update();"), [])  # some other window

    def test_a_function_of_the_app_that_opens_windows(self):
        self.assertIn("add the place to PLACES", finds("plater->load_project(path);")[0][1])
        known = "x/OnshapePanel.cpp"
        self.assertEqual(finds("wrap_before([] { return true; }, [path] { plater->load_project(path); });", known), [])
        for guard in ("guarded(what, [&] { %s });", "later([this] { if (a) { %s } });", "now(what, [&] { %s });", "safely([this] { %s });",
                      "m_while_open.wrap([this] { %s });", "all_or_nothing([&](bool &begun) { %s return true; }, undo);"):
            with self.subTest(guard):
                self.assertIn("stands in ", finds(guard % "plater->load_project(path);", known)[0][1])
        self.assertIn("stands in try.", finds("try { plater->save_project(); } catch (...) {}", "UpdateActions.cpp")[0][1])
        self.assertEqual(finds("guarded(what, [&] { read(); }); plater->load_project(path);", known), [])

    def test_the_script(self):
        with tempfile.TemporaryDirectory() as root:
            def run():
                done = subprocess.run([sys.executable, SCRIPT, root], capture_output=True, text=True)
                self.assertEqual(done.stderr, "")
                return done.returncode, done.stdout.splitlines()
            self.assertEqual(run(), (1, ["::error::no files of the fork found here", "0 files, 1 finds"]))
            os.makedirs(os.path.join(root, "src/slic3r/GUI/onslicer"))
            os.makedirs(os.path.join(root, "src/slic3r/GUI/Widgets"))
            for name, text in (("onslicer/A.cpp", "a.Show();\n"), ("Widgets/Of_upstream.cpp", "a.ShowModal();\n")):
                with open(os.path.join(root, "src/slic3r/GUI", name), "w") as file:
                    file.write(text)
            self.assertEqual(run(), (0, ["1 files, 0 finds"]))
            with open(os.path.join(root, "src/slic3r/GUI/onslicer/B.mm"), "w") as file:
                file.write("\na.ShowModal();\n")
            code, lines = run()
            self.assertEqual((code, lines[-1]), (1, "2 files, 1 finds"))
            self.assertTrue(lines[0].startswith("::error::src/slic3r/GUI/onslicer/B.mm:2: ShowModal()"), lines[0])


if __name__ == "__main__":
    unittest.main()
