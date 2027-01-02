#!/usr/bin/env python3
"""Tests of the scripts that decide what is released and whether anybody hears about a problem.

  python3 onslicer/ci/tests/test_release_ci.py

They run the real scripts in a small repository of their own, with fake-gh.py in place of gh.
Nothing reaches GitHub. Needs git, jq and bash. The numbers are those of the review of
December 2026.
"""
import json
import os
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest
import warnings
import zipfile
import zlib

CI = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REPO = "owner/fork"
OLD, NEW = "02.09.02.65", "02.09.03.50"
MAC, WINDOWS = "Build / macOS arm64 / Deps, tests, app", "Build / Windows x64 / Deps, tests, app"
NO_RUNNER = "The job was not acquired by Runner of type hosted even after multiple attempts"
TOO_LONG = "The job has exceeded the maximum execution time of 5h55m0s"
# macOS has no date -d, which lost-runner.sh uses on GitHub.
FAKE_DATE = '#!/bin/sh\nif [ "$1" = -d ]; then echo "Dec 25, 1:00 AM CT"; else exec /bin/date "$@"; fi\n'
CALIBRATION = "int NetworkAgent::start_{}(PrintParams params)\n"


# One gray pixel as a PNG file, in place of the icon of the program. OWN_ICON: the file that the program got it from.
ICON = b"\x89PNG\r\n\x1a\n" + b"".join(struct.pack(">I", len(d)) + k + d + struct.pack(">I", zlib.crc32(k + d)) for k, d in (
    (b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 0, 0, 0, 0)), (b"IDAT", zlib.compress(b"\0\x80")), (b"IEND", b"")))
OWN_ICON = struct.pack("<HHHBBBBHHII", 0, 1, 1, 1, 1, 0, 0, 1, 8, len(ICON), 22) + ICON


class Case(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.root)
        self.origin = os.path.join(self.root, "origin.git")
        self.work = os.path.join(self.root, "work")
        self.state_file = os.path.join(self.root, "state.json")
        self.state = {"calls": [], "issues": [], "releases": [], "statuses": [], "branches": {}, "annotations": {},
                      "runs": [], "jobs": {}, "workflows": [], "pr": {}, "broken": []}
        tools = os.path.join(self.root, "bin")
        os.mkdir(tools)
        os.symlink(os.path.join(CI, "tests", "fake-gh.py"), os.path.join(tools, "gh"))
        for name, text in {"sleep": "#!/bin/sh\n", "timeout": '#!/bin/sh\nshift\nexec "$@"\n',
                           "date": FAKE_DATE}.items():
            with open(os.path.join(tools, name), "w") as file:
                file.write(text)
            os.chmod(os.path.join(tools, name), 0o755)
        self.env = {k: v for k, v in os.environ.items() if not k.startswith(("GITHUB_", "GH_", "GIT_"))}
        self.env.update(PATH=tools + ":" + os.environ["PATH"], FAKE_GH_STATE=self.state_file, GITHUB_REPOSITORY=REPO,
                        GITHUB_REPOSITORY_OWNER="owner", GITHUB_OUTPUT=os.path.join(self.root, "output"),
                        GITHUB_STEP_SUMMARY=os.path.join(self.root, "summary"), GITHUB_RUN_ID="7", GITHUB_RUN_ATTEMPT="1",
                        GIT_CONFIG_GLOBAL="/dev/null", GIT_CONFIG_NOSYSTEM="1", GH_TOKEN="x")
        self.git("init", "-q", "--bare", "-b", "onslicer", self.origin, cwd=self.root)
        self.git("init", "-q", "-b", "onslicer", self.work, cwd=self.root)
        self.git("config", "user.name", "t")
        self.git("config", "user.email", "t@example.invalid")
        self.git("remote", "add", "origin", self.origin)
        shutil.copytree(CI, os.path.join(self.work, "onslicer/ci"), ignore=shutil.ignore_patterns("tests", "__pycache__"))
        os.makedirs(os.path.join(self.work, "onslicer/shell/branding/images"))
        with open(os.path.join(self.work, "onslicer/shell/branding/images/BambuStudio.ico"), "wb") as file:
            file.write(OWN_ICON)
        os.makedirs(os.path.join(self.work, ".github/workflows"))
        shutil.copy(os.path.join(CI, "../../.github/workflows/onslicer-ci.yml"), os.path.join(self.work, ".github/workflows"))
        self.commit({"src/slic3r/Utils/NetworkAgent.cpp": CALIBRATION.format("print")}, "upstream old")
        self.git("tag", "v" + OLD)
        self.commit({"src/fork.cpp": "1\n"}, "feat: fork")

    # helpers

    def break_git(self, command):
        """The next call "git <command>" fails, like a download from GitHub. The later ones work again."""
        once = os.path.join(self.root, "break-git")
        open(once, "w").close()
        with open(os.path.join(self.root, "bin/git"), "w") as file:
            file.write(f'#!/bin/sh\nif [ -e "{once}" ]; then case "$*" in {command}*)\n'
                       f'  rm "{once}"; echo "fatal: could not fetch from promisor remote" >&2; exit 128;; esac; fi\n'
                       f'exec {shutil.which("git")} "$@"\n')
        os.chmod(os.path.join(self.root, "bin/git"), 0o755)
        return once

    def git(self, *args, cwd=None):
        return subprocess.run(["git", *args], cwd=cwd or self.work, env=self.env, check=True, text=True,
                              capture_output=True).stdout.strip()

    def commit(self, files, subject):
        for name, text in files.items():
            path = os.path.join(self.work, name)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w") as file:
                file.write(text)
        self.git("add", "-A")
        self.git("commit", "-q", "--allow-empty", "-m", subject)
        return self.git("rev-parse", "HEAD")

    def push(self, ref="HEAD:refs/heads/onslicer"):
        self.git("push", "-q", "origin", ref)

    def new_upstream(self, functions=1):
        text = CALIBRATION.format("print") + "".join(CALIBRATION.format(f"new_{i}") for i in range(functions))
        self.commit({"src/slic3r/Utils/NetworkAgent.cpp": text}, "upstream new")
        self.git("tag", "v" + NEW)
        return self.commit({"src/fork.cpp": "2\n"}, "feat: fork again")

    def packages(self, version, build, name="Onslicer", number=None):
        """Two small zips that the real check-package.py accepts."""
        dist = tempfile.mkdtemp(dir=self.root)
        base = os.path.join(dist, f"onslicer-{version}-b{build}-")
        updater = f'onslicer-updater {version} build {number or build}\n\0OPENSSLDIR: "/System/onslicer"'
        info = {"CFBundleIdentifier": "dev.maxhogan.onslicer", "CFBundleName": name, "CFBundleDisplayName": name,
                "CFBundleExecutable": name}
        with zipfile.ZipFile(base + "macos-arm64.zip", "w") as package:
            package.writestr("Onslicer.app/Contents/Info.plist", plistlib.dumps(info))
            package.writestr("Onslicer.app/Contents/MacOS/Onslicer", "")
            package.writestr("Onslicer.app/Contents/MacOS/onslicer-updater", updater)
            package.writestr("Onslicer.app/Contents/Resources/onslicer-files.txt", "Contents/Info.plist\n")
            package.writestr("Onslicer.app/Contents/Resources/images/a.svg", "<svg/>")
        with zipfile.ZipFile(base + "windows-x64.zip", "w") as package:
            package.writestr("Onslicer/onslicer.exe", b"".join(
                f"{key}\0\0{name}\0".encode("utf-16-le") for key in ("ProductName", "FileDescription")) + ICON)
            package.writestr("Onslicer/onslicer-updater.exe", updater)
            package.writestr("Onslicer/onslicer-files.txt", "onslicer.exe\n")
            package.writestr("Onslicer/resources/images/a.svg", "<svg/>")
        return dist

    def run_script(self, *command, python=False, **env):
        with open(self.state_file, "w") as file:
            json.dump(self.state, file)
        for name in ("GITHUB_OUTPUT", "GITHUB_STEP_SUMMARY"):
            open(self.env[name], "w").close()
        # GitHub's runner ignores SIGPIPE too: a write into a closed pipe is an error message there.
        run = subprocess.run(["python3" if python else "bash", "onslicer/ci/" + command[0], *command[1:]], cwd=self.work, env={**self.env, **env},
                             text=True, capture_output=True, restore_signals=False)
        with open(self.state_file) as file:
            self.state = json.load(file)
        self.output = run.stdout + run.stderr
        with open(self.env["GITHUB_OUTPUT"]) as file:
            self.result = dict(line.rstrip("\n").split("=", 1) for line in file if "=" in line)
        return run.returncode

    def release(self, sha, version, build, publish="yes", dist=None, **env):
        return self.run_script("release.sh", dist or self.packages(version, build), SHA=sha, VERSION=version,
                               BUILD=str(build), PUBLISH=publish, **env)

    def approve(self, *args):
        self.git("checkout", "-q", "--", "onslicer/ci/upstream-review.sh")
        return self.run_script("upstream-review.sh", "approve", NEW, *args, PUBLISH="yes")

    def tags(self, draft):
        return [r["tag"] for r in self.state["releases"] if r["draft"] == draft]

    def latest(self):
        return [r["tag"] for r in self.state["releases"] if r.get("latest")]

    def called(self, *words):
        return [c for c in self.state["calls"] if c[: len(words)] == list(words)]

    def list_id(self):
        return self.state["issues"][-1]["body"].split("<!-- list: ")[1].split(" ")[0]


class UpdaterLine(unittest.TestCase):
    """check-package.py build: a package passes only when the updater of an installed app reads the same build in it."""

    LIMIT = 64 << 20

    def check(self, data, version=OLD, number="5"):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "onslicer-macos-arm64.zip")
            with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as package:
                package.writestr("Onslicer.app/Contents/MacOS/Onslicer", "")
                package.writestr("Onslicer.app/Contents/MacOS/onslicer-updater", data)
                package.writestr("Onslicer.app/Contents/Resources/onslicer-files.txt", "Contents/Info.plist\n")
            run = subprocess.run([sys.executable, os.path.join(CI, "check-package.py"), "build", version, number, path],
                                 capture_output=True, text=True)
        self.output = run.stdout + run.stderr
        self.assertNotIn("Traceback", self.output)
        return run.returncode

    def line(self, number="5", version=OLD, end="\n"):
        return f"onslicer-updater {version} build {number}{end}".encode()

    def test_the_whole_line_with_its_end(self):
        self.assertEqual(self.check(b"\1\0" + self.line() + b"\0\2"), 0, self.output)
        self.assertEqual(self.check(self.line() + b"\0" + self.line()), 0, self.output)

    def test_anything_but_the_whole_line(self):
        for name, data in {
            "no name": f"\0{OLD} build 5\n\0".encode(),
            "another program": f"\0onslicer {OLD} build 5\n\0".encode(),
            "no end": self.line(end="\0"),
            "the end of the file": self.line(end=""),
            "a space before the end": self.line(end=" \n"),
            "the end of a line of Windows": self.line(end="\r\n"),
            "words before the end": self.line(end=" (test)\n"),
            "another number": self.line("6"),
            "a longer number": self.line("51"),
            "no number": self.line(""),
            "a sign": self.line("+5"),
            "another version": self.line(version=NEW),
            "nothing": b"",
        }.items():
            with self.subTest(name):
                self.assertEqual(self.check(data), 1, self.output)
                self.assertIn(f"is not {OLD} build 5", self.output)

    def test_the_same_text_of_the_number(self):
        self.assertEqual(self.check(self.line("005")), 1, self.output)
        self.assertEqual(self.check(self.line() + b"\0" + self.line("005")), 1, self.output)

    def test_two_numbers_in_one_line(self):
        self.assertEqual(self.check(self.line("2 build 5")), 1, self.output)
        self.assertEqual(self.check(self.line("2 build 5"), version=f"{OLD} build 2"), 1, self.output)

    def test_a_second_line(self):
        self.assertEqual(self.check(self.line() + b"\0" + self.line("6")), 1, self.output)
        self.assertEqual(self.check(self.line("6") + b"\0" + self.line()), 1, self.output)
        self.assertEqual(self.check(self.line() + b"\0" + self.line(version=NEW)), 1, self.output)
        # Not read as a line with a number.
        self.assertEqual(self.check(self.line() + b"\0" + self.line("6", end="\0") + b"onslicer-updater \0usage\n"), 0, self.output)

    def test_nine_digits(self):
        self.assertEqual(self.check(self.line("123456789"), number="123456789"), 0, self.output)
        self.assertEqual(self.check(self.line("1234567890"), number="1234567890"), 1, self.output)

    def test_the_length_of_the_line(self):
        for length, code in (99, 0), (100, 1):  # after the name of the program
            version = "1" * (length - len(" build 5"))
            with self.subTest(length):
                self.assertEqual(self.check(self.line(version=version) + b"\0" * 100, version), code, self.output)

    def test_the_size_of_the_program(self):
        line = self.line()
        self.assertEqual(self.check(line + bytes(self.LIMIT - len(line))), 0, self.output)
        self.assertEqual(self.check(line + bytes(self.LIMIT - len(line) + 1)), 1, self.output)
        self.assertIn("64 MB", self.output)


class PlacesInThePackage(unittest.TestCase):
    """check-package.py build: a package passes only when an installed app finds everything in it. See unpack(),
    program_in() and leads_out() in onslicer/update/Install.cpp."""

    LINE = f"onslicer-updater {OLD} build 5\n"
    MAC = {"Onslicer.app/Contents/MacOS/Onslicer": "", "Onslicer.app/Contents/MacOS/onslicer-updater": LINE,
           "Onslicer.app/Contents/Resources/onslicer-files.txt": "Contents/MacOS/Onslicer\n"}
    WINDOWS = {"BambuStudio/onslicer.exe": "", "BambuStudio/onslicer-updater.exe": LINE, "BambuStudio/onslicer-files.txt": "onslicer.exe\n"}

    def check(self, files, system, links=(), damage=None):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, f"onslicer-{system}.zip")
            with zipfile.ZipFile(path, "w") as package:
                for name, data in files.items():
                    package.writestr(name, data)
                for name, target in links:
                    link = zipfile.ZipInfo(name)
                    link.create_system = 3
                    link.external_attr = 0o120755 << 16
                    package.writestr(link, target)
            if damage:
                with open(path, "rb") as file:
                    data = file.read()
                with open(path, "wb") as file:
                    file.write(data.replace(*damage))
            run = subprocess.run([sys.executable, os.path.join(CI, "check-package.py"), "build", OLD, "5", path], capture_output=True, text=True)
        self.output = run.stdout + run.stderr
        self.assertNotIn("Traceback", self.output)
        return run.returncode

    @staticmethod
    def renamed(files, old, new):
        return {name.replace(old, new): data for name, data in files.items()}

    def test_the_real_places(self):
        self.assertEqual(self.check(self.MAC, "macos-arm64"), 0, self.output)
        self.assertEqual(self.check(self.WINDOWS, "windows-x64"), 0, self.output)
        self.assertEqual(self.check(self.renamed(self.WINDOWS, "BambuStudio/", "Onslicer/"), "windows-x64"), 0, self.output)
        # By hand, a package has any name.
        self.assertEqual(self.check(self.MAC, "mine"), 0, self.output)
        self.assertEqual(self.check(self.WINDOWS, "mine"), 0, self.output)

    def test_the_updater_in_another_place(self):
        updater = "Onslicer.app/Contents/MacOS/onslicer-updater"
        for name in ("Onslicer.app/Contents/Helpers/onslicer-updater", "Onslicer.app/onslicer-updater", "Onslicer/onslicer-updater",
                     "more/" + updater, updater + ".exe", "onslicer-updater", "Onslicer.app/onslicer-updater.exe"):
            with self.subTest(name):
                self.assertEqual(self.check(self.renamed(self.MAC, updater, name), "macos-arm64"), 1, self.output)
        updater = "BambuStudio/onslicer-updater.exe"
        for name in ("BambuStudio/bin/onslicer-updater.exe", "more/" + updater, "BambuStudio/onslicer-updater", "onslicer-updater.exe",
                     "Something.app/Contents/MacOS/onslicer-updater"):
            with self.subTest(name):
                self.assertEqual(self.check(self.renamed(self.WINDOWS, updater, name), "windows-x64"), 1, self.output)
        self.assertEqual(self.check({**self.MAC, "Onslicer.app/Contents/Helpers/onslicer-updater": self.LINE}, "macos-arm64"), 1, self.output)

    def test_the_package_of_the_other_system(self):
        self.assertEqual(self.check(self.WINDOWS, "macos-arm64"), 1, self.output)
        self.assertEqual(self.check(self.MAC, "windows-x64"), 1, self.output)

    def test_a_folder_that_starts_with_a_dot(self):
        """Unpacked, "./BambuStudio/x" and "./x" are not in a folder named "."."""
        self.assertEqual(self.check(self.renamed(self.WINDOWS, "BambuStudio/", "./"), "windows-x64"), 1, self.output)
        self.assertEqual(self.check(self.renamed(self.MAC, "Onslicer.app/", "./Onslicer.app/"), "macos-arm64"), 1, self.output)

    def test_the_program_next_to_it(self):
        mac, windows = "Onslicer.app/Contents/MacOS/", "BambuStudio/"
        for files, system, old, new, code in (
                (self.MAC, "macos-arm64", mac + "Onslicer", "Onslicer.app/Contents/Onslicer", 1),
                (self.MAC, "macos-arm64", mac + "Onslicer", mac + "onslicer-cli", 1),
                (self.MAC, "macos-arm64", mac + "Onslicer", mac + "BambuStudio", 0),  # the only one there
                (self.WINDOWS, "windows-x64", windows + "onslicer.exe", windows + "bin/onslicer.exe", 1),
                (self.WINDOWS, "windows-x64", windows + "onslicer.exe", windows + "onslicer-cli.exe", 1),
                (self.WINDOWS, "windows-x64", windows + "onslicer.exe", windows + "other.exe", 1),
                (self.WINDOWS, "windows-x64", windows + "onslicer.exe", windows + "bambu-studio.exe", 0)):
            with self.subTest(new):
                self.assertEqual(self.check({name if name != old else new: data for name, data in files.items()}, system), code, self.output)
        one, two = {mac + "one": "", mac + "two": ""}, {name: data for name, data in self.MAC.items() if name != mac + "Onslicer"}
        self.assertEqual(self.check({**two, **one}, "macos-arm64"), 1, self.output)
        self.assertEqual(self.check({**self.MAC, **one}, "macos-arm64"), 0, self.output)

    def test_the_list_of_its_files(self):
        for files, system in (self.MAC, "macos-arm64"), (self.WINDOWS, "windows-x64"):
            with self.subTest(system):
                self.assertEqual(self.check(self.renamed(files, "onslicer-files.txt", "files.txt"), system), 1, self.output)
                self.assertIn("onslicer-files.txt", self.output)
                self.assertEqual(self.check(self.renamed(files, "onslicer-files.txt", "more/onslicer-files.txt"), system), 1, self.output)
                for text in "", "\n", "\r\n\r\n":
                    empty = {name: text if name.endswith("/onslicer-files.txt") else data for name, data in files.items()}
                    self.assertEqual(self.check(empty, system), 1, repr(text))
                    self.assertIn("onslicer-files.txt is empty", self.output)

    def test_links(self):
        for target, code in {
            "Onslicer": 0, "../Resources": 0, "../../Contents/./MacOS/Onslicer": 0, "../../../Onslicer.app/Contents": 0, "..": 0, "missing": 0,
            "../../..": 1, "../../../other": 1, "../../../../Onslicer.app": 1, "/Applications": 1, "/": 1, "../../../Onslicer.app2/x": 1,
        }.items():
            with self.subTest(target):
                self.assertEqual(self.check(self.MAC, "macos-arm64", [("Onslicer.app/Contents/MacOS/onslicer-link", target)]), code, self.output)
        self.assertIn("leads out", self.output)
        link = [("Onslicer.app/Contents/MacOS/onslicer-link", "some-target")]
        self.assertEqual(self.check(self.MAC, "macos-arm64", link, damage=(b"some-target", b"same-target")), 1, self.output)
        self.assertIn("onslicer-link: cannot be read", self.output)


class Release(Case):
    def test_newest_commit_is_published(self):
        sha = self.git("rev-parse", "HEAD")
        self.push()
        self.assertEqual(self.release(sha, OLD, 5), 0, self.output)
        self.assertEqual(self.latest(), [f"onslicer-v{OLD}-b5"])

    def test_the_release_warns_about_older_builds(self):
        self.push()
        self.assertEqual(self.run_script("release.sh", "--dry-run", self.packages(OLD, 5), SHA=self.git("rev-parse", "HEAD"),
                                         VERSION=OLD, BUILD="5"), 0, self.output)
        self.assertIn("Do not open a project saved with this build in an older build of Onslicer", self.output)

    def test_the_notes_end_after_4_kb(self):
        for i in range(100, 300):  # more than a pipe holds
            self.git("commit", "-q", "--allow-empty", "-m", f"feat: {i} " + "x" * 990)
        self.git("commit", "-q", "--allow-empty", "-m", "Merge branch 'side'")
        self.push()
        self.assertEqual(self.release(self.git("rev-parse", "HEAD"), OLD, 5), 0, self.output)
        notes = json.loads(re.search(r"^\{\n.*?^\}$", self.output, re.M | re.S).group())["notes"].split("\n")
        self.assertEqual([line[:11] for line in notes], ["- feat: 299", "- feat: 298", "- feat: 297", "- ..."])
        self.assertNotRegex(self.output, "(?i)broken pipe")

    def test_no_release_when_the_notes_cannot_be_read(self):
        self.push()
        self.break_git("log")
        self.assertNotEqual(self.release(self.git("rev-parse", "HEAD"), OLD, 5), 0, self.output)
        self.assertEqual(self.state["releases"], [])

    def test_switch_off_makes_a_draft(self):
        self.push()
        self.assertEqual(self.release(self.git("rev-parse", "HEAD"), OLD, 5, publish=""), 0, self.output)
        self.assertEqual((self.tags(True), self.tags(False)), ([f"onslicer-v{OLD}-b5"], []))

    def test_without_the_identity_it_stays_a_draft(self):
        self.push()
        sha = self.git("rev-parse", "HEAD")
        self.assertEqual(self.release(sha, OLD, 5, dist=self.packages(OLD, 5, name="BambuStudio")), 0, self.output)
        self.assertEqual((self.tags(True), self.tags(False)), ([f"onslicer-v{OLD}-b5"], []), self.output)

    def test_without_the_identity_of_its_source_it_is_red(self):
        sha = self.commit({"onslicer/shell/identity.cmake": "x\n", "onslicer/update/app.cmake": "x\n"}, "feat: identity")
        self.push()
        self.assertNotEqual(self.release(sha, OLD, 5, dist=self.packages(OLD, 5, name="BambuStudio")), 0)
        self.assertNotEqual(self.release(sha, OLD, 5, dist=self.packages(OLD, 5, number=4)), 0)
        self.assertEqual(self.state["releases"], [])
        self.assertEqual(self.release(sha, OLD, 5), 0, self.output)
        self.assertEqual(self.latest(), [f"onslicer-v{OLD}-b5"])

    def test_r3_a_failed_question_does_not_fail_the_dry_run(self):
        self.push()
        sha = self.git("rev-parse", "HEAD")

        def dry(**env):
            return self.run_script("release.sh", "--dry-run", self.packages(OLD, 5), SHA=sha, VERSION=OLD, BUILD="5", **env)

        self.assertEqual(dry(), 0, self.output)
        for broken in ("releases/latest", "/issues"):
            self.state["broken"] = [broken]
            self.assertEqual(dry(), 0, self.output)
        self.state["broken"] = []
        self.git("remote", "set-url", "origin", self.origin + "-gone")
        self.assertEqual(dry(), 0, self.output)
        self.assertNotEqual(self.release(sha, OLD, 5), 0, "a real release needs the answer")
        self.assertEqual(self.state["releases"], [])

    def test_r3_the_dry_run_still_fails_for_a_bad_package(self):
        self.push()
        self.assertNotEqual(self.run_script("release.sh", "--dry-run", self.packages(OLD, 5, name='D:/a/x/x/'),
                                            SHA=self.git("rev-parse", "HEAD"), VERSION=OLD, BUILD="5"), 0)

    def test_r5_a_waiting_draft_is_not_lost(self):
        self.push()
        sha = self.git("rev-parse", "HEAD")
        self.release(sha, OLD, 5, publish="")
        self.state["broken"] = ["release create"]
        self.release(sha, OLD, 5)
        self.assertEqual(self.tags(True) + self.tags(False), [f"onslicer-v{OLD}-b5"], self.output)
        self.state["broken"] = []
        self.assertEqual(self.release(sha, OLD, 5), 0, self.output)
        self.assertEqual((self.tags(True), self.tags(False)), ([], [f"onslicer-v{OLD}-b5"]), self.output)

    def test_r5_a_draft_with_missing_files_is_made_again(self):
        self.push()
        sha = self.git("rev-parse", "HEAD")
        self.release(sha, OLD, 5, publish="")
        self.state["releases"][0]["assets"].pop()
        self.assertEqual(self.release(sha, OLD, 5), 0, self.output)
        self.assertEqual((self.tags(True), self.tags(False)), ([], [f"onslicer-v{OLD}-b5"]), self.output)

    def test_r5_a_failed_question_for_the_draft_does_not_delete_it(self):
        self.push()
        sha = self.git("rev-parse", "HEAD")
        self.release(sha, OLD, 5, publish="")
        for broken in ("--json assets", "release download"):
            self.state["calls"], self.state["broken"] = [], [broken]
            self.assertNotEqual(self.release(sha, OLD, 5), 0, broken)
            self.assertEqual((self.called("release", "create"), self.called("release", "delete")), ([], []), broken)
            self.assertEqual((self.tags(True), self.tags(False)), ([f"onslicer-v{OLD}-b5"], []), broken)
        self.state["broken"] = []
        self.assertEqual(self.release(sha, OLD, 5), 0, self.output)
        self.assertEqual(self.latest(), [f"onslicer-v{OLD}-b5"])

    def test_r5_a_draft_of_another_commit_is_made_again(self):
        self.push()
        self.release(self.git("rev-parse", "HEAD"), OLD, 5, publish="")
        self.git("commit", "-q", "--amend", "-m", "feat: fork, written again")
        self.push("+HEAD:refs/heads/onslicer")
        sha = self.git("rev-parse", "HEAD")
        self.assertEqual(self.release(sha, OLD, 5), 0, self.output)
        self.assertEqual((self.tags(True), self.latest()), ([], [f"onslicer-v{OLD}-b5"]), self.output)
        with open(os.path.join(self.root, "stored", f"onslicer-v{OLD}-b5", "onslicer-update.json")) as file:
            self.assertEqual(json.load(file)["commit"], sha)

    def test_the_tag_goes_to_the_commit_that_was_built(self):
        self.push()
        sha = self.git("rev-parse", "HEAD")
        self.release(sha, OLD, 5, publish="")
        self.assertEqual(self.state["releases"][0]["target"], sha)
        self.state["releases"][0]["target"] = "onslicer"  # somebody changed the draft
        self.assertEqual(self.release(sha, OLD, 5), 0, self.output)
        self.assertEqual((self.latest(), self.state["releases"][0]["target"]), ([f"onslicer-v{OLD}-b5"], sha))

    def test_1_an_error_in_the_comparison_is_not_the_newest_build(self):
        self.push()
        sha = self.git("rev-parse", "HEAD")
        once = self.break_git("*diff")
        self.assertNotEqual(self.release(sha, OLD, 5), 0, self.output)
        self.assertFalse(os.path.exists(once))
        self.assertEqual(self.state["releases"], [], self.output)
        rules = os.path.join(self.work, ".github/workflows/onslicer-ci.yml")
        with open(rules) as file:
            text = file.read()
        with open(rules, "w") as file:
            file.write(text.replace('- "!**.md"', "- '!**.md'"))
        self.assertNotEqual(self.release(sha, OLD, 5), 0, self.output)
        self.assertIn("not understood", self.output)
        self.assertEqual(self.state["releases"], [], self.output)

    def test_r6_a_failed_question_for_this_release_stops(self):
        self.push()
        sha = self.git("rev-parse", "HEAD")
        self.release(sha, OLD, 5, publish="")
        self.state["broken"] = ["release view"]
        self.state["calls"] = []
        self.assertNotEqual(self.release(sha, OLD, 5), 0)
        self.assertEqual((self.called("release", "create"), self.called("release", "delete")), ([], []))

    def test_1_old_commit_makes_nothing(self):
        old = self.git("rev-parse", "HEAD")
        self.commit({"src/fork.cpp": "3\n"}, "feat: later")
        self.push()
        self.assertEqual(self.release(old, OLD, 5), 0, self.output)
        self.assertEqual(self.state["releases"], [], self.output)

    def test_1_later_documentation_does_not_matter(self):
        old = self.git("rev-parse", "HEAD")
        self.commit({"FORK.md": "x\n", "onslicer/ci/FIX-SYNC.md": "x\n", "onslicer/ci/new.sh": "x\n"}, "docs: later")
        self.push()
        self.assertEqual(self.release(old, OLD, 5), 0, self.output)
        self.assertEqual(self.latest(), [f"onslicer-v{OLD}-b5"])

    def test_1_a_source_file_renamed_to_a_document_counts_as_a_change(self):
        old = self.git("rev-parse", "HEAD")
        self.git("mv", "src/fork.cpp", "src/fork.md")
        self.commit({}, "chore: rename")
        self.push()
        self.assertEqual(self.release(old, OLD, 5), 0, self.output)
        self.assertEqual(self.state["releases"], [], self.output)

    def test_1_a_document_with_an_accent_does_not_matter(self):
        old = self.git("rev-parse", "HEAD")
        self.commit({"doc/caf\u00e9.md": "x\n"}, "docs: later")
        self.push()
        self.assertEqual(self.release(old, OLD, 5), 0, self.output)
        self.assertEqual(self.latest(), [f"onslicer-v{OLD}-b5"], self.output)

    def test_1_a_change_that_was_taken_back_does_not_matter(self):
        old = self.git("rev-parse", "HEAD")
        self.commit({"src/fork.cpp": "9\n"}, "feat: later")
        self.git("revert", "--no-edit", "HEAD")
        self.push()
        self.assertEqual(self.release(old, OLD, 5), 0, self.output)
        self.assertEqual(self.latest(), [f"onslicer-v{OLD}-b5"], self.output)

    def test_1_commit_from_elsewhere_makes_nothing(self):
        self.push()
        self.git("checkout", "-q", "-b", "work")
        self.assertEqual(self.release(self.commit({"src/a.cpp": "x\n"}, "feat: x"), OLD, 6), 0, self.output)
        self.assertEqual(self.state["releases"], [], self.output)

    def test_6_a_failed_question_for_latest_stops(self):
        self.push()
        self.state["releases"] = [{"tag": f"onslicer-v{OLD}-b9", "draft": False, "latest": True, "assets": []}]
        self.state["broken"] = ["releases/latest"]
        self.assertNotEqual(self.release(self.git("rev-parse", "HEAD"), OLD, 5), 0)
        self.assertEqual(self.latest(), [f"onslicer-v{OLD}-b9"])

    def test_6_an_older_build_is_not_published_after_a_newer_one(self):
        self.push()
        self.state["releases"] = [{"tag": f"onslicer-v{OLD}-b9", "draft": False, "latest": True, "assets": []}]
        self.release(self.git("rev-parse", "HEAD"), OLD, 5)
        self.assertEqual(self.tags(False), [f"onslicer-v{OLD}-b9"], self.output)


def ctest_calls(text):
    """The command line of every call of ctest in a script or workflow. A line that goes on in the next one is one line.
    Not looked for: a name in a variable ($CTEST), "--target test" or "ninja test", Python, and scripts without an ending."""
    calls = []
    for line in re.sub(r"[\\`]\n\s*", " ", text).splitlines():
        if re.match(r"\s*(#|::|rem\b|(- )?name:)", line, re.I):
            continue
        line = re.sub(r"\s#.*", "", line)
        line = re.sub(r"""(["'])ctest\1(?!\s+-)""", "", line)  # only its name
        calls += re.findall(r"""\bctest(?:\.exe)?(?=\s*(?:$|[-|;&)$"'@<>%]|\d>))(?:>&|[^|;&])*""", line)
    return calls


def has_limit(call):
    return bool(re.search(r"\s--timeout[ =][1-9]\d*(\s|$)", call))


class Workflows(unittest.TestCase):
    """Settings in the workflow files that no script can test."""

    def text(self, name):
        with open(os.path.join(CI, "../../.github/workflows", name)) as file:
            return file.read()

    def test_8c_releases_wait_for_each_other(self):
        for name in ("onslicer-release.yml", "onslicer-review-upstream.yml"):
            self.assertRegex(self.text(name), r"group: onslicer-release\b.*\n +queue: max\b", name)

    def test_8b_tests_by_hand_have_their_own_group_and_title(self):
        text = self.text("onslicer-ci.yml")
        condition = "github.event_name == 'workflow_dispatch' && !inputs.app && "
        self.assertIn("run-name: ${{ " + condition + "'Tests only, by hand' || '' }}", text)
        self.assertRegex(text, r"group: onslicer-ci-.*" + re.escape(condition + "'-tests' || ''"))

    def test_runs_by_hand_off_the_main_branch_have_a_group_for_each_commit(self):
        part = "github.event_name == 'workflow_dispatch' && github.ref != 'refs/heads/onslicer' && format('-{0}', github.sha) || ''"
        self.assertRegex(self.text("onslicer-ci.yml"), r"group: onslicer-ci-.*" + re.escape("${{ " + part + " }}") + "\n")

    def test_names_that_the_scripts_look_for(self):
        self.assertRegex(self.text("onslicer-sync-upstream.yml"), r"\n  build:\n    name: Build\n")
        self.assertIn("name: Mirror master\n", self.text("onslicer-sync-upstream.yml"))
        self.assertIn("name: Tracking issue\n", self.text("onslicer-sync-upstream.yml"))
        for name in ("onslicer-ci.yml", "onslicer-branch-checks.yml"):
            self.assertIn("name: Waiting for a runner?\n", self.text(name))

    def test_every_run_of_the_tests_has_a_time_limit(self):
        root = os.path.join(CI, "../..")
        names = subprocess.run(["git", "-C", root, "ls-files", "--", "onslicer", ".github/workflows/onslicer-*", ".github/actions/onslicer-*"],
                               capture_output=True, text=True, check=True).stdout.splitlines()
        calls = []
        for name in names:
            if name.endswith((".sh", ".yml", ".yaml", ".ps1", ".cmd", ".bat")) and os.path.exists(os.path.join(root, name)):
                with open(os.path.join(root, name), encoding="utf-8") as file:
                    calls += [(name, call) for call in ctest_calls(file.read())]
        self.assertGreaterEqual(len(calls), 3)
        self.assertEqual([call for call in calls if not has_limit(call[1])], [])

    def test_shades_that_nobody_has_measured_are_a_warning(self):
        (command,) = re.findall(r"^        run: (awk .*)$", self.text("onslicer-checks.yml"), re.M)
        with tempfile.TemporaryDirectory() as folder:
            os.makedirs(folder + "/onslicer/theme")
            with open(folder + "/onslicer/theme/left.txt", "w", encoding="utf-8") as file:
                file.write("#   <path>: <how many> not measured, <which text>\n# src/a.cpp: 1 not measured, x\n\nsrc/a.cpp: 2 on #2D2D31 3.02, a link\n"
                           "src/a.cpp: 12 not measured, the name: a link\nsrc/b.cpp: 1 fine, not measured, never seen\n")
            run = subprocess.run(["bash", "-e", "-c", command], cwd=folder, text=True, capture_output=True)
        self.assertEqual((run.returncode, run.stdout, run.stderr),
                         (0, "::warning file=onslicer/theme/left.txt,line=5::src/a.cpp: 12 not measured, the name: a link\n", ""))

    def test_the_log_names_the_updater_tests_that_ran(self):
        """Not every computer may run the tests that start the real updater, so a person or a script looks for their names in the log of
        GitHub: "<seconds> s: <name>"."""
        for path in "onslicer/ci/build-mac.sh", ".github/workflows/onslicer-build.yml":
            with self.subTest(path), open(os.path.join(CI, "../..", path), encoding="utf-8") as file:
                (call,) = ctest_calls(file.read())
                self.assertRegex(call, r"\s-V\s", "shows what a test prints that passes")
        with open(os.path.join(CI, "../../tests/onslicer/update/CMakeLists.txt"), encoding="utf-8") as file:
            self.assertRegex(file.read(), r"(?ms)^list\(APPEND CATCH_EXTRA_ARGS --durations yes\).*^add_test\(.* \$\{CATCH_EXTRA_ARGS\}\)")

    def test_a_run_of_the_tests_is_found_however_it_is_written(self):
        for text in ("        run: ctest --test-dir x", "if ! ctest --test-dir x; then", "cd x && ctest -C Release", "& ctest --test-dir x", "ctest",
                     "\"$tools/ctest\" --test-dir x", "'ctest' -C Release", "ctest.exe --test-dir x | cat --timeout 5", "x=$(ctest)", "ctest > log.txt", "ctest 2>&1", "ctest %ARGS%", "ctest < x",
                     "ctest --test-dir x # --timeout 5", "ctest --timeout 0", "bash -c \"ctest --test-dir x\"", "ctest --test-dir x \\\n  -C Release"):
            with self.subTest(text):
                calls = ctest_calls(text)
                self.assertEqual(len(calls), 1)
                self.assertFalse(has_limit(calls[0]))
        for text in ("# ctest --test-dir x", "x # like ctest -C", "rem ctest -C Release", ":: ctest", "- name: Run ctest", '$failed += "ctest" }', "echo 'ctest failed'",
                     "myctest -C x"):
            with self.subTest(text):
                self.assertEqual(ctest_calls(text), [])
        for text in "ctest --test-dir x --timeout 1200", "ctest --test-dir x \\\n  --timeout 1200", "ctest --test-dir x `\n  --timeout=60 | cat", "ctest 2>&1 --timeout 5 > x":
            with self.subTest(text):
                self.assertEqual([has_limit(call) for call in ctest_calls(text)], [True])


@unittest.skipUnless(all(os.path.exists(os.path.join(CI, name)) for name in ("check-zip.sh", "pictures.py")), "one of the two checks is not here")
class NamesAndPictures(Case):
    """Two parts of the check `identity` in one package."""

    def test_a_file_that_cannot_be_read_hides_nothing(self):
        self.commit({"version.inc": f'set(SLIC3R_VERSION "{OLD}")\n', "onslicer/shell/identity.cmake": "x\n", "onslicer/update/app.cmake": "x\n"}, "base")
        for system in "macos", "windows":
            for end in "txt", "png":
                with self.subTest(system=system, end=end):
                    dist = self.packages(OLD, 5, name="BambuStudio")
                    (path,) = [os.path.join(dist, name) for name in os.listdir(dist) if system in name]
                    with zipfile.ZipFile(path, "a") as package:
                        package.writestr(package.namelist()[0].split("/")[0] + f"/bad.{end}", "somebody was here")
                    with open(path, "rb") as file:
                        data = file.read()
                    with open(path, "wb") as file:
                        file.write(data.replace(b"somebody was", b"somebody is "))
                    self.assertEqual(self.run_script("check-zip.sh", path, BUILD_NUMBER="5"), 1, self.output)
                    self.assertIn(f"bad.{end}: cannot be read", self.output)
                    self.assertIn("not 'Onslicer'", self.output)
                    self.assertNotIn("Traceback", self.output)

    def test_a_damaged_program_does_not_hide_a_picture(self):
        self.commit({"version.inc": f'set(SLIC3R_VERSION "{OLD}")\n', "onslicer/shell/identity.cmake": "x\n", "onslicer/update/app.cmake": "x\n"}, "base")
        with open(os.path.join(CI, "../../resources/images/BambuStudio.ico"), "rb") as file:
            mark = file.read()
        for system, damaged in ("macos", "Info.plist"), ("windows", "onslicer.exe"):
            with self.subTest(system):
                dist = self.packages(OLD, 5)
                (path,) = [os.path.join(dist, name) for name in os.listdir(dist) if system in name]
                with zipfile.ZipFile(path, "a") as package:
                    package.writestr(package.namelist()[0].split("/")[0] + "/resources/images/mark.ico", mark)
                    (entry,) = [e for e in package.infolist() if e.filename.endswith("/" + damaged)]
                    at = entry.header_offset + 30 + len(entry.filename) + len(entry.extra)
                with open(path, "r+b") as file:  # one byte in the middle of its data
                    file.seek(at + entry.compress_size // 2)
                    byte = file.read(1)[0]
                    file.seek(-1, os.SEEK_CUR)
                    file.write(bytes([byte ^ 255]))
                for what in "identity", "openssl":
                    self.assertEqual(self.run_script("check-package.py", what, path, python=True), 1, self.output)
                    self.assertRegex(self.output, re.escape(damaged) + ": cannot be read")
                    self.assertNotIn("Traceback", self.output)
                    if what == "identity":
                        self.assertIn("mark.ico: shows the official app's mark", self.output)


class NeedsBuild(unittest.TestCase):
    def test_the_paths_of_the_workflow(self):
        names = {"src/a/b.cpp": 1, "deps/CMakeLists.txt": 1, "version.inc": 1, "FORK.md": 0, "src/x/README.md": 0,
                 "onslicer/ci/check-zip.sh": 1, "onslicer/ci/check-package.py": 1, "onslicer/ci/pictures.py": 1,
                 "onslicer/ci/release.sh": 0, "onslicer/ci/tests/a.py": 0, "onslicer/ci/build-number.sh": 1,
                 "onslicer/ci/dlls.py": 1, "onslicer/ci/check-engine.sh": 1, "onslicer/app/a.ts": 1, ".github/workflows/onslicer-build.yml": 1,
                 ".github/workflows/onslicer-branch-checks.yml": 0, ".github/workflows/onslicer-merge-updates.yml": 0}
        run = subprocess.run(["python3", os.path.join(CI, "needs-build.py")], input="\n".join(names), text=True,
                             capture_output=True, check=True)
        self.assertEqual(run.stdout.split(), [name for name, built in names.items() if built])


    def result(self, old, new):
        """What needs-build.py says when the list in the workflow has another text."""
        with tempfile.TemporaryDirectory() as root:
            os.makedirs(root + "/onslicer/ci")
            os.makedirs(root + "/.github/workflows")
            shutil.copy(os.path.join(CI, "needs-build.py"), root + "/onslicer/ci")
            with open(os.path.join(CI, "../../.github/workflows/onslicer-ci.yml")) as file:
                text = file.read()
            self.assertIn(old, text)
            with open(root + "/.github/workflows/onslicer-ci.yml", "w") as file:
                file.write(text.replace(old, new, 1))
            run = subprocess.run(["python3", root + "/onslicer/ci/needs-build.py"], input="onslicer/ci/dlls.py\nFORK.md\n",
                                 text=True, capture_output=True)
            return run.returncode, run.stdout.split()

    def test_a_line_that_it_does_not_understand_is_an_error(self):
        line = '      - "onslicer/ci/install-cmake.sh"\n'
        good = (0, ["onslicer/ci/dlls.py"])
        self.assertEqual(self.result(line, line), good)
        for new in ("\n" + line, "      # why\n" + line):
            self.assertEqual(self.result(line, new), good, new)
        for new in ("      - 'onslicer/ci/install-cmake.sh'\n", "      - onslicer/ci/install-cmake.sh\n",
                    line.rstrip() + " # why\n", '      - "onslicer/ci/?.sh"\n', '      - "onslicer/ci/a+.sh"\n',
                    '      - "onslicer/ci/[ab].sh"\n', '      - "**/x.sh"\n', '      - "a/**/x.sh"\n'):
            code, built = self.result(line, new)
            self.assertNotEqual(code, 0, new)
            self.assertEqual(built, [], new)


class Approval(Case):
    def held(self, functions=1):
        self.sha = self.new_upstream(functions)
        self.push()
        self.assertEqual(self.release(self.sha, NEW, 8), 0, self.output)
        self.assertEqual((self.tags(True), self.tags(False)), ([f"onslicer-v{NEW}-b8"], []), self.output)

    def test_4_approval_of_the_list_publishes(self):
        self.held()
        self.assertEqual(self.approve(self.list_id()), 0, self.output)
        self.assertEqual(self.tags(False), [f"onslicer-v{NEW}-b8"])
        self.assertEqual(self.state["issues"][-1]["state"], "closed")

    def test_4_approval_of_another_list_does_not(self):
        self.held()
        seen = self.list_id()
        # Meanwhile another release run finds more and rewrites the issue.
        with open(os.path.join(self.work, "onslicer/ci/new-code-patterns.txt"), "a") as file:
            file.write("\n[hold] More\nPrintParams params\n")
        self.release(self.sha, NEW, 8)
        self.assertNotEqual(self.list_id(), seen, "the issue has the longer list now")
        self.assertNotEqual(self.approve(seen), 0, self.output)
        self.assertEqual(self.tags(False), [], "nobody has seen this list")

    def label_by_hand(self):
        issue = self.state["issues"][-1]
        issue["labels"].append({"name": "upstream-reviewed"})
        issue.setdefault("events", [])
        issue["events"].append(
            {"id": 1000 + len(issue["events"]), "event": "labeled", "label": {"name": "upstream-reviewed"},
             "actor": {"login": "owner"}})

    def test_4_a_label_set_by_hand_counts_for_nothing(self):
        self.held()
        self.label_by_hand()
        self.assertEqual(self.release(self.sha, NEW, 8), 0, self.output)
        self.assertEqual((self.tags(True), self.tags(False)), ([f"onslicer-v{NEW}-b8"], []), self.output)
        self.assertEqual([l["name"] for l in self.state["issues"][-1]["labels"]], ["upstream-review"])

    def test_4_a_label_set_by_hand_does_not_spoil_a_real_approval(self):
        self.held()
        self.label_by_hand()
        self.assertEqual(self.approve(self.list_id()), 0, self.output)
        self.assertEqual(self.tags(False), [f"onslicer-v{NEW}-b8"])

    def test_4_the_newest_event_of_the_label_decides(self):
        self.held()
        seen = self.list_id()
        self.state["broken"] = ["release edit"]
        self.approve(seen)  # a real approval, of which the publishing failed
        self.state["broken"] = []
        self.state["issues"][-1]["labels"] = [{"name": "upstream-review"}]
        self.label_by_hand()
        self.assertEqual(self.release(self.sha, NEW, 8), 0, self.output)
        self.assertEqual(self.tags(False), [], self.output)

    def test_7b_a_failed_question_only_postpones_an_approval(self):
        self.held()
        seen = self.list_id()
        later = self.commit({"src/fork.cpp": "4\n"}, "feat: later")
        self.push()
        self.assertEqual(self.approve(seen), 0, self.output)
        self.state["broken"] = ["/events"]
        self.assertNotEqual(self.release(later, NEW, 9), 0, self.output)
        self.assertEqual(self.state["issues"][-1]["state"], "closed")
        self.state["broken"] = []
        self.assertEqual(self.release(later, NEW, 9), 0, self.output)
        self.assertEqual(self.tags(False), [f"onslicer-v{NEW}-b9"], self.output)

    def test_8_a_failed_download_in_the_search_does_not_take_an_approval_away(self):
        self.held()
        seen = self.list_id()
        once = self.break_git(r"diff\ --no-renames")  # the search. The guard of release.sh uses --raw
        self.assertNotEqual(self.approve(seen), 0, self.output)
        self.assertFalse(os.path.exists(once))
        self.assertIn("could not fetch", self.output)
        self.assertEqual((self.tags(False), self.state["issues"][-1]["state"]), ([], "open"))
        self.assertEqual(self.list_id(), seen, "the same list can be approved again")
        self.assertIn({"name": "upstream-reviewed"}, self.state["issues"][-1]["labels"])
        self.assertEqual(self.approve(seen), 0, self.output)
        self.assertEqual(self.tags(False), [f"onslicer-v{NEW}-b8"])

    def test_4_nobody_can_say_who_set_the_label(self):
        self.held()
        self.state["issues"][-1]["labels"].append({"name": "upstream-reviewed"})
        self.state["broken"] = ["/events"]
        self.release(self.sha, NEW, 8)
        self.assertEqual(self.tags(False), [], self.output)

    def break_the_search(self, broken):
        self.git("checkout", "-q", "--", "onslicer/ci/new-code-patterns.txt")
        if broken:
            with open(os.path.join(self.work, "onslicer/ci/new-code-patterns.txt"), "w") as file:
                file.write("(")

    def test_4_a_failed_search_cannot_be_approved(self):
        self.sha = self.new_upstream()
        self.push()
        self.break_the_search(True)
        for _ in range(2):
            self.assertEqual(self.release(self.sha, NEW, 8), 0, self.output)
            self.assertEqual((self.tags(True), self.tags(False)), ([f"onslicer-v{NEW}-b8"], []), self.output)
            body = self.state["issues"][-1]["body"]
            self.assertIn("search failed", body)
            self.assertNotIn("-f list=", body)
            for word in (self.list_id(), "none", "failed"):
                self.assertNotEqual(self.approve(word), 0, self.output)
            self.assertEqual(self.tags(False), [], self.output)
            self.assertEqual([l["name"] for l in self.state["issues"][-1]["labels"]], ["upstream-review"])
        # The search works again.
        self.break_the_search(False)
        self.assertEqual(self.release(self.sha, NEW, 8), 0, self.output)
        self.assertEqual(self.tags(False), [])
        self.assertEqual(self.approve(self.list_id()), 0, self.output)
        self.assertEqual(self.tags(False), [f"onslicer-v{NEW}-b8"])

    def test_7b_an_issue_that_does_not_close_holds_nothing_back(self):
        self.test_4_a_search_that_works_again_and_finds_nothing_closes_the_issue("issue close")

    def test_4_a_search_that_works_again_and_finds_nothing_closes_the_issue(self, broken=None):
        self.sha = self.new_upstream(0)
        self.push()
        self.break_the_search(True)
        self.release(self.sha, NEW, 8)
        self.assertEqual((self.tags(False), self.state["issues"][-1]["state"]), ([], "open"))
        self.break_the_search(False)
        if broken:
            self.state["broken"] = [broken]
            self.assertEqual(self.release(self.sha, NEW, 8), 0, self.output)
            self.assertEqual(self.tags(False), [f"onslicer-v{NEW}-b8"], "nothing to look at")
            return
        self.assertEqual(self.release(self.sha, NEW, 8), 0, self.output)
        self.assertEqual((self.tags(False), self.state["issues"][-1]["state"]), ([f"onslicer-v{NEW}-b8"], "closed"))

    def test_4_the_issue_names_the_list(self):
        self.held()
        self.assertIn(f"-f list={self.list_id()}", self.state["issues"][-1]["body"])

    def test_5_a_failed_approval_keeps_the_draft(self):
        self.held()
        for broken in ("release list", "release view", "release download", "releases/latest", "release edit", "/events"):
            self.state["broken"] = [broken]
            self.assertNotEqual(self.approve(self.list_id()), 0, broken)
            self.assertNotIn("There is no", self.output, broken + ": no answer is not the same as no draft")
            self.assertEqual((self.tags(True), self.tags(False)), ([f"onslicer-v{NEW}-b8"], []), broken)
            self.assertEqual(self.state["issues"][-1]["state"], "open", broken)
        self.state["broken"] = []
        self.assertEqual(self.approve(self.list_id()), 0, self.output)
        self.assertEqual(self.tags(False), [f"onslicer-v{NEW}-b8"])

    def test_r1_a_failed_question_for_the_issue_is_red(self):
        self.held()
        seen = self.list_id()
        # The first question for the issue works, the one inside the check does not.
        self.state["break_after"] = {"/issues": 1}
        self.assertNotEqual(self.approve(seen), 0, self.output)
        self.assertEqual((self.tags(True), self.state["issues"][-1]["state"]), ([f"onslicer-v{NEW}-b8"], "open"))
        self.state["break_after"] = {}
        self.assertEqual(self.approve(seen), 0, self.output)
        self.assertEqual(self.tags(False), [f"onslicer-v{NEW}-b8"])

    def test_r1_without_a_draft_nothing_is_approved(self):
        self.held()
        self.state["releases"] = []
        self.assertNotEqual(self.approve(self.list_id()), 0, self.output)
        self.assertEqual(self.state["issues"][-1]["state"], "open")
        self.assertEqual([l["name"] for l in self.state["issues"][-1]["labels"]], ["upstream-review"])

    def test_r1_a_draft_without_the_identity_is_red(self):
        self.sha = self.new_upstream()
        self.push()
        self.release(self.sha, NEW, 8, dist=self.packages(NEW, 8, name="BambuStudio"))
        self.assertNotEqual(self.approve(self.list_id()), 0, self.output)
        self.assertEqual((self.tags(True), self.state["issues"][-1]["state"]), ([f"onslicer-v{NEW}-b8"], "open"))

    def test_r1_a_failed_question_keeps_an_approval(self):
        self.held()
        seen = self.list_id()
        self.state["broken"] = ["release edit"]
        self.approve(seen)
        self.state["broken"] = ["/events"]
        self.assertNotEqual(self.release(self.sha, NEW, 8), 0, self.output)
        self.state["broken"] = []
        self.assertEqual(self.release(self.sha, NEW, 8), 0, self.output)
        self.assertEqual(self.tags(False), [f"onslicer-v{NEW}-b8"])

    def test_4_switch_off_approves_nothing(self):
        self.held()
        seen = self.list_id()
        self.assertNotEqual(self.run_script("upstream-review.sh", "approve", NEW, seen, PUBLISH=""), 0)
        self.assertEqual(self.tags(False), [])
        self.assertEqual([l["name"] for l in self.state["issues"][-1]["labels"]], ["upstream-review"])

    def test_1_an_old_draft_is_not_published_but_the_approval_counts(self):
        self.held()
        seen = self.list_id()
        later = self.commit({"src/fork.cpp": "4\n"}, "feat: later")
        self.push()
        self.assertEqual(self.approve(seen), 0, self.output)
        self.assertEqual(self.tags(False), [])
        self.assertIn("was not published", self.output)
        self.assertEqual(self.release(later, NEW, 9), 0, self.output)
        self.assertEqual(self.tags(False), [f"onslicer-v{NEW}-b9"], self.output)

    def test_5_changed_files_are_not_published(self):
        self.held()
        self.state["releases"][0]["assets"][0]["digest"] = "sha256:0"
        self.assertNotEqual(self.approve(self.list_id()), 0)
        self.assertEqual((self.tags(True), self.tags(False)), ([f"onslicer-v{NEW}-b8"], []))

    def test_5_an_upload_that_fails_is_red(self):
        self.sha = self.new_upstream()
        self.push()
        self.state["broken"] = ["release create"]
        self.assertNotEqual(self.release(self.sha, NEW, 8), 0)

    def test_10_a_long_list_makes_an_issue_that_says_what_is_missing(self):
        self.held(600)
        self.assertIn("451 more", self.state["issues"][-1]["body"])


def job(name, conclusion, steps=3, number=1):
    return {"id": number, "name": name, "conclusion": conclusion, "steps": [{}] * steps, "html_url": f"https://x/{number}"}


class Sync(Case):
    def report(self, build, days=0, **env):
        created = subprocess.run(["jq", "-nr", f"now - {days * 86400 + 60} | floor | todate"], text=True, capture_output=True)
        self.state["pr"] = {"number": 3, "isCrossRepository": False, "createdAt": created.stdout.strip(),
                            "headRefName": "onslicer-sync/v" + NEW, "headRefOid": "", "baseRefName": "onslicer"}
        self.state["runs"] = [{"id": 7, "created_at": created.stdout.strip(), "head_branch": "onslicer",
                               "path": ".github/workflows/onslicer-sync-upstream.yml", "display_title": "Sync upstream into onslicer",
                               "status": "in_progress", "conclusion": None, "run_attempt": 1, "event": "schedule", "head_sha": "a"}]
        values = dict(MIRROR="ok", STATE="candidate", REASON="", TAG="v" + NEW, CURRENT="v" + OLD, TARGET_SHA="a", CONFLICTS="",
                      RELEASE="skipped", BRANCH="onslicer-sync/v" + NEW, SHA="b", PR="3", SKIPPED="", BUILD=build, LAND="")
        return self.run_script("sync-upstream.sh", "report", **{**values, **env})

    def test_3_two_days_without_a_mac_are_reported(self):
        self.state["jobs"]["7"] = [job(MAC, "cancelled", 0), job(WINDOWS, "success", number=2)]
        self.state["annotations"]["1"] = [NO_RUNNER]
        self.assertEqual(self.report("cancelled", days=1), 0, self.output)
        self.assertEqual(self.state["issues"], [], "one day is normal")
        self.assertEqual(self.report("cancelled", days=3), 0, self.output)
        self.assertEqual(len(self.state["issues"]), 1, self.output)
        self.assertIn("3 days", self.state["issues"][0]["body"])
        self.assertIn("onslicer-retry-lost-runner.yml", self.state["issues"][0]["body"])
        self.report("cancelled", days=4)
        self.assertEqual((len(self.state["issues"]), self.state["issues"][0]["comments"]), (1, 0), "one mail, not one a day")

    def test_7_a_job_at_its_time_limit_is_reported(self):
        self.state["jobs"]["7"] = [job(MAC, "success"), job(WINDOWS, "cancelled", number=2)]
        self.state["annotations"]["2"] = [TOO_LONG, "The operation was canceled."]
        self.assertEqual(self.report("cancelled"), 0, self.output)
        self.assertEqual(len(self.state["issues"]), 1, self.output)
        self.assertIn("red-v" + NEW, self.state["issues"][0]["body"])
        self.assertEqual(self.state["statuses"][0]["state"], "failure", "not built again every day")

    def test_r3_a_failed_mirror_job_does_not_make_the_merge_red(self):
        self.state["jobs"]["7"] = [job(MAC, "cancelled", 0), job("Mirror master", "failure", number=2)]
        self.state["annotations"]["1"] = [NO_RUNNER]
        self.assertEqual(self.report("cancelled", MIRROR=""), 0, self.output)
        self.assertEqual(self.state["statuses"], [])
        self.assertEqual(self.report("failure", MIRROR=""), 0, self.output)
        self.assertEqual(self.state["statuses"], [])

    def test_r3_a_failure_that_nobody_can_name_is_reported(self):
        self.state["jobs"]["7"] = [job(WINDOWS, "success")]
        self.assertEqual(self.report("failure"), 0, self.output)
        self.assertEqual(len(self.state["issues"]), 1, self.output)

    def test_7_a_cancel_by_hand_is_not_reported(self):
        self.state["jobs"]["7"] = [job(WINDOWS, "cancelled", number=2)]
        self.state["annotations"]["2"] = ["The operation was canceled."]
        self.assertEqual(self.report("cancelled", days=5), 0, self.output)
        self.assertEqual((self.state["issues"], self.state["statuses"]), ([], []))

    def test_3_no_answer_from_github_is_red(self):
        self.state["jobs"]["7"] = [job(MAC, "cancelled", 0)]
        self.state["broken"] = ["check-runs"]
        self.assertNotEqual(self.report("cancelled"), 0)

    def test_7_a_dropped_job_is_no_failure(self):
        self.state["jobs"]["7"] = [job(MAC, "cancelled", 0)]
        self.state["annotations"]["1"] = [NO_RUNNER]
        self.report("failure")
        self.assertEqual((self.state["issues"], self.state["statuses"]), ([], []))

    def prepare(self, files):
        """The merge of a new version into a fork with these files. The branch of the merge at GitHub, or ""."""
        self.commit(files, "feat: files")
        self.git("checkout", "-q", "-b", "upstream", "v" + OLD)
        self.commit({"version.inc": f'set(SLIC3R_VERSION "{NEW}")\n'}, "upstream new")
        self.git("tag", "v" + NEW)
        self.git("checkout", "-q", "onslicer")
        self.git("push", "-q", "--tags", "origin", "onslicer", "upstream:master")
        self.git("remote", "add", "upstream", self.origin)
        self.code = self.run_script("sync-upstream.sh", "prepare", TAG="v" + NEW)
        return self.git("ls-remote", "origin", "refs/heads/onslicer-sync/*")

    def staged(self, name="merge-staging"):
        self.commit({"src/fork.cpp": "staged\n"}, "feat: staged")
        self.push("HEAD:refs/heads/" + name)
        self.git("reset", "-q", "--hard", "HEAD^")

    def test_a_sync_waits_for_staged_commits(self):
        for name in ("merge-staging", "merge-staging-wip"):
            with self.subTest(name):
                self.setUp()
                self.staged(name)
                self.assertEqual(self.prepare({"onslicer/a.json": "{}\n"}), "", self.output)
                self.assertEqual((self.code, self.result["state"], self.result["reason"]), (0, "waits", "0"), self.output)

    def test_a_sync_does_not_wait_for_a_staging_branch_that_is_merged(self):
        self.push("HEAD:refs/heads/merge-staging")
        self.assertNotEqual(self.prepare({"onslicer/a.json": "{}\n"}), "", self.output)

    def test_commits_that_are_staged_during_the_build_stop_the_landing(self):
        self.staged()
        self.assertEqual(self.land("build_all.yml", token="t"), 0, self.output)
        self.assertEqual((self.result["result"], self.state["statuses"]), ("waits", []), self.output)
        self.assertNotEqual(self.git("ls-remote", "origin", "refs/heads/onslicer").split()[0], self.sha)
        self.report("success", LAND="waits")
        self.assertEqual(self.state["issues"], [])

    def test_a_wait_does_not_hide_a_failed_mirror(self):
        self.assertEqual(self.report("skipped", STATE="waits", REASON="0", MIRROR="error"), 0, self.output)
        self.assertIn("mirror-error", self.state["issues"][0]["body"])
        self.assertNotIn("waits-v", self.state["issues"][0]["body"])

    def test_a_wait_for_a_runner_does_not_hide_a_failed_mirror(self):
        self.state["jobs"]["7"] = [job(MAC, "cancelled", 0)]
        self.state["annotations"]["1"] = [NO_RUNNER]
        self.assertEqual(self.report("cancelled", days=1, MIRROR="error"), 0, self.output)
        self.assertIn("mirror-error", self.state["issues"][0]["body"])

    def conflict(self):
        self.assertEqual(self.report("skipped", STATE="conflict", CONFLICTS='["a.cpp"]'), 0, self.output)

    def issue(self):
        """The tracking issue as the last run left it. Every run reads the state again, so do not keep it."""
        return self.state["issues"][0]

    def wait(self, **env):
        values = dict(STATE="waits", REASON="0", BRANCH="", SHA="", PR="")
        self.assertEqual(self.report("skipped", **{**values, **env}), 0, self.output)

    def test_a_wait_keeps_what_is_known_about_the_merge(self):
        self.conflict()
        body = self.issue()["body"]
        self.wait()
        self.assertEqual((self.issue()["state"], self.issue()["body"], self.issue()["comments"]), ("open", body, 0), self.output)

    def test_a_skipped_release_during_a_wait_keeps_the_conflict(self):
        self.conflict()
        self.wait(SKIPPED="v02.09.02.66")
        for part in ("conflicts with the fork", "a.cpp", "Pull request: #3", "onslicer-sync/v" + NEW, "skipped-v02.09.02.66"):
            self.assertIn(part, self.issue()["body"])
        self.wait()
        self.assertNotIn("skipped-", self.issue()["body"])
        self.assertIn("conflicts with the fork", self.issue()["body"])

    def test_a_failed_prepare_keeps_what_is_known_about_the_merge(self):
        self.conflict()
        self.wait(STATE="", TAG="", CURRENT="", TARGET_SHA="")
        for part in ("failed before it could merge", "conflicts with the fork", "a.cpp", "Pull request: #3"):
            self.assertIn(part, self.issue()["body"])
        self.wait()
        self.assertEqual(self.issue()["state"], "open", self.output)
        self.assertNotIn("failed before it could merge", self.issue()["body"])
        self.assertIn("conflicts with the fork", self.issue()["body"])

    def test_a_mirror_error_that_is_gone_leaves_the_issue_at_the_next_run(self):
        self.conflict()
        self.wait(MIRROR="error")
        self.assertIn("mirror-error", self.issue()["body"])
        self.assertIn("conflicts with the fork", self.issue()["body"])
        self.wait()
        self.assertNotIn("mirror", self.issue()["body"].split("```json")[0])
        self.assertIn("conflicts with the fork", self.issue()["body"])

    def test_an_issue_with_nothing_true_left_is_closed_during_a_wait(self):
        self.wait(MIRROR="error")
        self.wait()
        self.assertEqual(self.state["issues"][0]["state"], "closed", self.output)

    def test_a_wait_leaves_an_issue_from_before_the_marks(self):
        self.conflict()
        body = re.sub(r"<!-- /?problem.*?-->\n", "", self.issue()["body"])
        self.issue()["body"] = body
        self.wait()
        self.assertEqual((self.issue()["state"], self.issue()["body"]), ("open", body), self.output)

    def test_a_wait_says_that_a_conflict_of_an_earlier_commit_is_not_checked_again(self):
        note = "This was found for an earlier commit and is not checked again while the sync waits."
        self.conflict()
        for tag in ("v" + NEW, "v" + NEW, "v02.09.04.10"):  # a newer commit, then a newer version too
            self.wait(TAG=tag, TARGET_SHA="c")
            self.assertEqual((self.issue()["state"], self.issue()["body"].count(note)), ("open", 1), self.output)
            for part in ("conflicts with the fork", "a.cpp", '"target_commit": "a"', "Pull request: #3"):
                self.assertIn(part, self.issue()["body"])
        self.wait(TAG="v02.09.04.10", CURRENT="v" + NEW, TARGET_SHA="c")
        self.assertEqual(self.issue()["state"], "closed", "the fork has that version now")

    def test_a_wait_takes_no_old_facts_when_it_keeps_no_problem(self):
        self.wait(REASON="7")
        self.state["jobs"]["7"] = [job("Mirror master", "failure")]
        self.wait(REASON="7", MIRROR="error")
        self.assertIn("Mirror master", self.state["issues"][0]["body"])

    def test_the_failed_jobs_of_a_wait_replace_the_kept_ones(self):
        self.conflict()
        self.state["jobs"]["7"] = [job("Mirror master", "failure")]
        self.wait(MIRROR="error")
        for part in ("Mirror master", "a.cpp", "conflicts with the fork"):
            self.assertIn(part, self.issue()["body"])

    def runner_wait(self, **env):
        self.state["jobs"]["7"] = [job(MAC, "cancelled", 0)]
        self.state["annotations"]["1"] = [NO_RUNNER]
        self.assertEqual(self.report("cancelled", days=1, **env), 0, self.output)

    def test_a_wait_for_a_runner_drops_the_conflict(self):
        self.conflict()
        self.runner_wait()
        self.assertEqual(self.issue()["state"], "closed", self.output)

    def test_a_wait_for_a_runner_keeps_a_red_build_of_the_same_commit_only(self):
        self.state["jobs"]["7"] = [job(MAC, "failure")]
        self.assertEqual(self.report("failure"), 0, self.output)
        self.runner_wait()
        self.assertEqual(self.issue()["state"], "open", self.output)
        self.assertIn("red-v" + NEW, self.issue()["body"])
        self.runner_wait(SHA="c")
        self.assertEqual(self.issue()["state"], "closed", self.output)

    def test_a_merge_that_was_built_drops_the_conflict(self):
        for land in ("waits", "moved"):
            with self.subTest(land):
                self.setUp()
                self.conflict()
                self.assertEqual(self.report("success", LAND=land), 0, self.output)
                self.assertEqual(self.issue()["state"], "closed", self.output)
                self.assertNotIn("in sync", " ".join(self.called("issue", "close")[-1]))

    def test_the_days_of_a_wait_are_those_of_the_oldest_waiting_commit(self):
        self.env["GIT_COMMITTER_DATE"] = f"@{int(time.time()) - 9 * 86400 - 60} +0000"
        self.commit({"src/fork.cpp": "staged long ago\n"}, "feat: staged long ago")
        del self.env["GIT_COMMITTER_DATE"]
        self.commit({"src/fork.cpp": "staged now\n"}, "feat: staged now")
        self.push("HEAD:refs/heads/merge-staging")
        self.git("reset", "-q", "--hard", "HEAD~2")
        self.prepare({"onslicer/a.json": "{}\n"})
        self.assertEqual((self.result["state"], self.result["reason"]), ("waits", "9"), self.output)

    def test_an_old_commit_that_a_staged_merge_brings_does_not_count(self):
        self.git("checkout", "-q", "-b", "side")
        self.env["GIT_COMMITTER_DATE"] = f"@{int(time.time()) - 30 * 86400} +0000"
        self.commit({"src/side.cpp": "1\n"}, "feat: old")
        del self.env["GIT_COMMITTER_DATE"]
        self.git("checkout", "-q", "onslicer")
        self.git("merge", "-q", "--no-ff", "-m", "merge side", "side")
        self.push("HEAD:refs/heads/merge-staging")
        self.git("reset", "-q", "--hard", "HEAD^")
        self.prepare({"onslicer/a.json": "{}\n"})
        self.assertEqual((self.result["state"], self.result["reason"]), ("waits", "0"), self.output)

    def test_a_week_of_waiting_is_reported(self):
        self.assertEqual(self.report("skipped", STATE="waits", REASON="6"), 0, self.output)
        self.assertEqual(self.state["issues"], [])
        self.assertEqual(self.report("skipped", STATE="waits", REASON="7"), 0, self.output)
        self.assertIn("waits-v" + NEW, self.state["issues"][0]["body"])
        self.assertIn("do not merge or delete", self.state["issues"][0]["body"])

    def test_a_merge_without_conflict_markers_is_pushed(self):
        self.assertNotEqual(self.prepare({"onslicer/a.json": "<<<<<<<\n"}), "", self.output)
        self.assertNotIn("onflict marker", self.output)

    def test_a_conflict_marker_blocks_the_merge(self):
        self.assertEqual(self.prepare({"onslicer/with space.json": "{\n<<<<<<< ours\n}\n"}), "", self.output)
        self.assertEqual((self.code, self.result["state"], self.result["reason"]), (0, "blocked", "markers"), self.output)
        self.assertIn("Conflict marker left in onslicer/with space.json", self.output)

    def test_no_merge_when_the_search_for_conflict_markers_fails(self):
        self.break_git(r"-C*\ grep")
        self.assertEqual(self.prepare({"onslicer/a.json": "<<<<<<< ours\n"}), "", self.output)
        self.assertNotEqual(self.code, 0, self.output)
        self.assertNotIn("state", self.result)

    def land(self, workflow, token="", listed=None):
        """A merge that changes a workflow file, and a server that refuses it like GitHub does."""
        if listed is None:
            listed = workflow == "build_all.yml"
        if listed:
            self.state["workflows"] = [{"id": 5, "path": ".github/workflows/" + workflow, "state": "disabled_manually"}]
        self.push()
        self.git("push", "-q", "origin", "HEAD:refs/heads/master")
        sha = self.commit({f".github/workflows/{workflow}": "on: push\n"}, "chore: merge")
        self.git("push", "-q", "origin", "HEAD:refs/heads/onslicer-sync/v" + NEW)
        hook = os.path.join(self.origin, "hooks/pre-receive")
        with open(hook, "w") as file:
            file.write('#!/bin/sh\n[ -e "$GIT_DIR/with-token" ] && exit 0\n'
                       "echo 'refusing to allow a GitHub App to create or update workflow without `workflows` permission'\nexit 1\n")
        os.chmod(hook, 0o755)
        # The second push is the one with SYNC_TOKEN: only that one has its own git configuration.
        real = shutil.which("git")
        with open(os.path.join(self.root, "bin/git"), "w") as file:
            file.write(f'#!/bin/sh\nif [ "$1" = push ] && [ -n "$GIT_CONFIG_COUNT" ]; then touch "{self.origin}/with-token"; fi\n'
                       f'exec {real} "$@"\n')
        os.chmod(os.path.join(self.root, "bin/git"), 0o755)
        self.state["pr"] = {"isCrossRepository": False, "headRefName": "onslicer-sync/v" + NEW, "headRefOid": sha,
                            "baseRefName": "onslicer", "state": "MERGED", "number": 3}
        self.sha = sha
        return self.run_script("sync-upstream.sh", "land", SHA=sha, PR="3", BRANCH="onslicer-sync/v" + NEW, SYNC_TOKEN=token)

    def test_2_a_merge_that_a_person_has_to_push_is_built_and_released(self):
        self.assertEqual(self.land("build_all.yml"), 0, self.output)
        self.assertEqual(self.result["result"], "workflows")
        # The first step of onslicer-ci.yml skips a commit whose newest status is success.
        self.assertNotEqual(self.state["statuses"][0]["state"], "success")

    def test_9_the_token_does_not_push_a_new_workflow(self):
        self.assertEqual(self.land("brand_new.yml", token="t"), 0, self.output)
        self.assertEqual(self.result["result"], "new-workflows", self.output)
        self.assertNotEqual(self.git("ls-remote", "origin", "refs/heads/onslicer").split()[0], self.sha)

    def test_9_the_token_pushes_a_known_workflow(self):
        self.commit({".github/workflows/build_all.yml": "on: workflow_dispatch\n"}, "upstream has it")
        self.assertEqual(self.land("build_all.yml", token="t"), 0, self.output)
        self.assertEqual(self.result["result"], "landed", self.output)
        self.assertEqual(self.git("ls-remote", "origin", "refs/heads/onslicer").split()[0], self.sha)

    def test_9_a_workflow_that_github_does_not_list_counts_as_new(self):
        # On master, and never run: GitHub does not list it (measured), so nobody could disable it.
        self.commit({".github/workflows/quiet.yml": "on: workflow_dispatch\n"}, "upstream has it")
        self.assertEqual(self.land("quiet.yml", token="t", listed=False), 0, self.output)
        self.assertEqual(self.result["result"], "new-workflows", self.output)

    def test_9_no_answer_pushes_nothing(self):
        self.state["broken"] = ["actions/workflows"]
        self.assertEqual(self.land("build_all.yml", token="t"), 0, self.output)
        self.assertEqual(self.result["result"], "other", self.output)

    def test_9_inherited_workflows_are_disabled_every_day(self):
        self.state["workflows"] = [{"id": 1, "path": ".github/workflows/onslicer-ci.yml"},
                                   {"id": 2, "path": ".github/workflows/new.yml"},
                                   {"id": 3, "path": "dynamic/dependabot/dependabot-updates"}]
        self.report("skipped", STATE="up-to-date")
        self.assertEqual([c[2] for c in self.called("workflow", "disable")], ["2"])

    def test_9_the_issue_says_what_to_do(self):
        self.report("success", LAND="new-workflows")
        self.assertIn("new workflow", self.state["issues"][0]["body"])


class Retry(Case):
    def run_of(self, number, sha, conclusion="cancelled", branch="onslicer", title="x", attempt=1, workflow="onslicer-ci.yml"):
        return {"id": number, "path": ".github/workflows/" + workflow, "event": "push", "status": "completed", "head_branch": branch,
                "conclusion": conclusion, "run_attempt": attempt, "head_sha": sha, "display_title": title, "created_at": "2026-12-25T00:00:00Z"}

    def setUp(self):
        super().setUp()
        self.state["jobs"]["10"] = [job(MAC, "cancelled", 0)]
        self.state["annotations"]["1"] = [NO_RUNNER]
        self.state["runs"] = [self.run_of(10, "a")]

    def reruns(self):
        return [c[2] for c in self.called("run", "rerun")]

    def quiet(self):
        return self.run_script("lost-runner.sh", "quiet", "10", "1")

    def test_r2_a_time_limit_makes_the_run_red(self):
        # GitHub calls such a run "cancelled" (measured), and that sends no mail.
        self.state["jobs"]["10"] = [job(WINDOWS, "cancelled", number=2)]
        self.state["annotations"]["2"] = [TOO_LONG]
        self.assertNotEqual(self.quiet(), 0, self.output)
        self.state["jobs"]["10"].append(job(MAC, "cancelled", 0))
        self.assertNotEqual(self.quiet(), 0, self.output)
        self.assertEqual(self.called("run", "cancel"), [])

    def test_a_dropped_job_ends_the_run_quietly(self):
        self.assertEqual(self.quiet(), 0, self.output)
        self.assertEqual((len(self.called("workflow", "run")), len(self.called("run", "cancel"))), (1, 1))

    def test_r4_a_failed_bookkeeping_job_does_not_stop_the_tries(self):
        for number, name in enumerate(("Waiting for a runner?", "Tracking issue", "Mirror master"), 2):
            self.state["calls"] = []
            self.state["jobs"]["10"] = [job(MAC, "cancelled", 0), job(name, "failure", number=number)]
            self.run_script("lost-runner.sh", "retry")
            self.assertEqual(self.reruns(), ["10"], name)
            self.assertEqual(self.quiet(), 0, self.output)
            self.assertEqual(len(self.called("run", "cancel")), 1, name)

    def test_a_dropped_job_is_tried_again(self):
        self.assertEqual(self.run_script("lost-runner.sh", "retry"), 0, self.output)
        self.assertEqual(self.reruns(), ["10"])

    def test_8a_not_when_a_newer_run_came_in_between(self):
        self.state["hooks"] = {"after-runs": [self.run_of(11, "b", conclusion=None)]}
        self.assertEqual(self.run_script("lost-runner.sh", "retry"), 0, self.output)
        self.assertEqual(self.reruns(), [])

    def test_8b_dropped_tests_by_hand_are_tried_again_too(self):
        self.state["runs"] = [self.run_of(9, "a", conclusion="success"), self.run_of(10, "a", title="Tests only, by hand")]
        self.run_script("lost-runner.sh", "retry")
        self.assertEqual(self.reruns(), ["10"])

    def test_only_the_newest_of_two(self):
        self.state["runs"].insert(0, self.run_of(9, "a"))
        self.state["jobs"]["9"] = self.state["jobs"]["10"]
        self.run_script("lost-runner.sh", "retry")
        self.assertEqual(self.reruns(), ["10"])

    def test_8b_tests_by_hand_do_not_hide_a_dropped_build(self):
        self.state["runs"].append(self.run_of(11, "a", conclusion="success", title="Tests only, by hand"))
        self.run_script("lost-runner.sh", "retry")
        self.assertEqual(self.reruns(), ["10"])

    def test_how_often(self):
        for branch, most in {"onslicer": 48, "merge-staging": 48, "dependabot/npm/a": 48, "merge-staging-wip": 6, "fork-shell": 6}.items():
            self.state["branches"][branch] = "a"
            for attempt, again in (most - 1, 1), (most, 0):
                with self.subTest(branch=branch, attempt=attempt):
                    self.state["calls"] = []
                    self.state["runs"] = [self.run_of(10, "a", branch=branch, attempt=attempt)]
                    self.assertEqual(self.run_script("lost-runner.sh", "retry"), 0, self.output)
                    self.assertEqual(self.reruns(), ["10"] * again, self.output)
                    self.assertEqual(self.run_script("lost-runner.sh", "quiet", "10", str(attempt)), 0, self.output)
                    self.assertEqual((len(self.called("workflow", "run")), len(self.called("run", "cancel"))), (again, again), self.output)

    def test_merge_staging_only_for_its_newest_commit(self):
        self.state["branches"]["merge-staging"] = "b"
        self.state["runs"] = [self.run_of(10, "a", branch="merge-staging")]
        self.assertEqual(self.run_script("lost-runner.sh", "retry"), 0, self.output)
        self.assertEqual(self.reruns(), [])

    def test_no_next_try_is_promised_when_the_branch_has_moved(self):
        self.state["runs"] = [self.run_of(10, "a", branch="fork-shell")]
        self.state["branches"]["fork-shell"] = "a"
        self.assertEqual(self.run_script("lost-runner.sh", "state", "10", "1"), 0, self.output)
        self.assertIn("if the branch is still at this commit then", self.output)
        self.state["branches"]["fork-shell"] = "b"
        self.assertEqual(self.run_script("lost-runner.sh", "state", "10", "1"), 0, self.output)
        self.assertIn("has moved on, so no further try starts", self.output)
        self.assertNotIn("starts by itself", self.output)

    def test_an_error_for_the_branch_is_not_a_branch_that_moved(self):
        self.state["runs"] = [self.run_of(10, "a", branch="fork-shell")]
        self.state["broken"] = ["/branches/"]
        self.state["error_body"] = '{"message":"Server Error"}'
        self.assertEqual(self.run_script("lost-runner.sh", "state", "10", "1"), 0, self.output)
        self.assertIn("it is not known whether another try starts", self.output)
        self.assertNotIn("has moved on", self.output)
        self.assertNotIn("starts by itself", self.output)
        self.assertEqual(self.run_script("lost-runner.sh", "retry"), 0, self.output)
        self.assertIn("GitHub did not say where the branch is", self.output)
        self.assertNotIn("has moved on", self.output)
        self.assertEqual(self.reruns(), [])

    def test_a_real_failure_is_left_alone(self):
        self.state["jobs"]["10"].append(job(WINDOWS, "failure", number=2))
        self.state["runs"][0]["conclusion"] = "failure"
        self.run_script("lost-runner.sh", "retry")
        self.assertEqual(self.reruns(), [])


class TestNames(Case):
    """check-test-names.py"""

    def check(self, *lines, name="test_a.cpp"):
        folder = os.path.join(self.root, "tests")
        shutil.rmtree(folder, ignore_errors=True)
        os.makedirs(folder + "/sub")
        with open(f"{folder}/sub/{name}", "w") as file:
            file.write("\n".join(lines) + "\n")
        return self.run_script("check-test-names.py", folder, python=True)

    def test_a_colon_far_to_the_right(self):
        for macro, limit in ('TEST_CASE("%s", "[a]") {', 70), ('TEST_CASE_METHOD(Fix::A<int>, "%s")', 70), ('    SECTION("%s") {', 68), \
                ('TEMPLATE_TEST_CASE("%s", "[a]", int)', 70), ('TEMPLATE_TEST_CASE_METHOD(Fix, "%s", "[a]", int)', 70):
            for at, code in (limit - 1, 0), (limit, 1), (76, 1), (90, 1):
                with self.subTest(macro=macro, at=at):
                    self.assertEqual(self.check("int a;", macro % ("x" * at + ": and more text behind it")), code, self.output)
                    self.assertEqual(self.output.count("test_a.cpp,line=2::"), code, self.output)

    def test_only_the_first_colon_with_a_space_counts(self):
        self.assertEqual(self.check('TEST_CASE("a: %s: b")' % ("x" * 75)), 0, self.output)
        self.assertEqual(self.check('TEST_CASE("%s::b:c")' % ("x" * 75)), 0, self.output)
        self.assertEqual(self.check('TEST_CASE("%s")' % ("x" * 200)), 0, self.output)

    def test_a_name_in_pieces(self):
        for text in 'TEST_CASE("%s"\n    "%s: b")', 'TEST_CASE(\n  "%s" "%s: b")', 'TEST_CASE("%s\\"%s: b")':
            with self.subTest(text):
                self.assertEqual(self.check(text % ("x" * 40, "y" * 36)), 1, self.output)

    def test_the_line_in_the_message(self):
        self.assertEqual(self.check("int a;", "", "", "  // why", 'TEST_CASE("%s: b")' % ("x" * 76)), 1, self.output)
        self.assertIn("test_a.cpp,line=5::", self.output)

    def test_names_with_a_word_of_catch_in_front(self):
        """Catch2 prints "Given: " before the name, so the first ": " is always near the left."""
        for macro in "GIVEN", "WHEN", "THEN", "SCENARIO":
            for at in 40, 68, 76, 90:
                self.assertEqual(self.check('TEST_CASE("a")', f'{macro}("{"x" * at}: b")'), 0, self.output)

    def test_a_name_of_which_a_part_is_known(self):
        for rest in ('SECTION("a" + rest)', 'DYNAMIC_SECTION("a" << rest)', 'SECTION("a" "b"\n + rest)', 'TEST_CASE("a" NAME)'):
            with self.subTest(rest):
                self.assertEqual(self.check('TEST_CASE("a" , "[b]")', 'SECTION("b" )', rest), 0, self.output)
                self.assertIn("2 names of tests read, 0 wrong. 1 are only known when the test runs.", self.output)
        self.assertEqual(self.check('SECTION("%s: b" + rest)' % ("x" * 76)), 1, self.output)

    def test_what_it_does_not_read(self):
        far = "x" * 76 + ": b"
        self.assertEqual(self.check('TEST_CASE("a")', f'// TEST_CASE("{far}")', f'CHECK(f("{far}"));', "SECTION(name + x)"), 0, self.output)
        self.assertIn("1 names of tests read, 0 wrong. 1 are only known when the test runs.", self.output)

    def test_no_test_at_all_is_red(self):
        self.assertEqual(self.check("int a;"), 1, self.output)
        self.assertEqual(self.check('TEST_CASE("a")', name="a.txt"), 1, self.output)


class Text(Case):
    """The step of onslicer-checks.yml that looks for characters which are not ASCII, and for CRLF."""

    def check(self):
        with open(os.path.join(CI, "../../.github/workflows/onslicer-checks.yml")) as file:
            step = re.search(r"- name: Fork-owned files are ASCII.*?\n +run: \|\n(.*?)\n {6}- name:", file.read(), re.S).group(1)
        run = subprocess.run(["bash", "-e", "-c", step], cwd=self.work, env=self.env, text=True, capture_output=True)
        self.output = run.stdout + run.stderr
        return run.returncode

    def test_files_of_the_fork(self):
        self.commit({"FORK.md": "plain\n", "src/upstream.cpp": "caf\u00e9\n"}, "docs: plain")
        self.assertEqual(self.check(), 0, self.output)
        for name, text in {"FORK.md": "caf\u00e9\n", "onslicer/with space.txt": "a\r\n", ".github/workflows/onslicer-x.yml": "\u2014"}.items():
            with self.subTest(name=name):
                path = os.path.join(self.work, name)
                before = self.git("rev-parse", "HEAD")
                with open(path, "w", encoding="utf-8", newline="") as file:
                    file.write(text)
                self.git("add", "-A")
                self.git("commit", "-q", "-m", "docs: bad")
                self.assertEqual(self.check(), 1, self.output)
                self.assertIn("::error::Non-ASCII characters or CRLF in: " + name, self.output)
                self.git("reset", "-q", "--hard", before)

    def test_a_failed_search_is_red(self):
        self.break_git("grep")
        self.assertNotEqual(self.check(), 0, self.output)


class Hooks(Case):
    """check-hooks.sh after a merge of two branches that both changed the table."""
    HEAD = "# Changes\n\n| File | Function | Change | Why |\n|---|---|---|---|\n"
    A, B, C = "| src/a.cpp | f | one | Why. |\n", "| src/b.cpp | g | two | Why. |\n", "| src/c.cpp | h | three | Why. |\n"

    def setUp(self):
        super().setUp()
        self.commit({"version.inc": f'set(SLIC3R_VERSION "{OLD}")\n', "onslicer/.gitattributes": "HOOKS.md merge=union\n"}, "base")

    def merge(self, base, ours, theirs):
        """The number of the merge's check. The merge itself never has a conflict."""
        self.commit({"onslicer/HOOKS.md": self.HEAD + base}, "docs: base")
        self.git("checkout", "-q", "-b", "side")
        self.commit({"onslicer/HOOKS.md": self.HEAD + theirs}, "docs: theirs")
        self.git("checkout", "-q", "onslicer")
        self.commit({"onslicer/HOOKS.md": self.HEAD + ours}, "docs: ours")
        self.git("merge", "-q", "--no-ff", "-m", "merge", "side")
        return self.run_script("check-hooks.sh")

    def test_an_old_row_that_came_back_is_red(self):
        changed = self.A.replace("Why.", "Better.")
        for ours, theirs in ((changed + self.B, self.A + self.C + self.B), (self.A + self.C + self.B, changed + self.B),
                             (self.B, self.A + self.C + self.B)):
            with self.subTest(ours=ours):
                self.assertEqual(self.merge(self.A + self.B, ours, theirs), 1, self.output)
                self.assertRegex(self.output, r"::error file=onslicer/HOOKS.md,line=\d+::Line \d+ \(src/a.cpp, f\) is an old row")
                self.assertEqual(self.output.count("::error"), 1, self.output)
                self.git("branch", "-q", "-D", "side")

    def test_a_row_that_a_sync_may_drop(self):
        """"Look only:" at the start of "Why". A row that nearly says so is an error: does a sync have to repair the place, or not?"""
        row = "| src/a.cpp | f | %s | %s |\n"
        for change, why, code in (("one", "Look only: a lighter shade.", 0), ("one", "It looks fine. Only the shade changes.", 0),
                                  ("one", "look only: a shade.", 1), ("one", "Look only a shade.", 1), ("one", "Look-only: a shade.", 1),
                                  ("one", "Looks only: a shade.", 1), ("one", "Lookonly: a shade.", 1), ("one", "Look only:", 1),
                                  ("one", "Look only:a shade.", 1), ("one", "A shade. Look only: no more.", 1), ("Look only: one", "A shade.", 1),
                                  ("a \\| b", "Look only: a shade.", 0), ("one", "Look only: a shade. Look only: twice.", 1)):
            with self.subTest(change=change, why=why):
                self.commit({"onslicer/HOOKS.md": self.HEAD + row % (change, why) + self.B}, "docs: table")
                self.assertEqual(self.run_script("check-hooks.sh"), code, self.output)
                self.assertEqual(self.output.count('onslicer/HOOKS.md:5: "Look only:" has to stand'), code, self.output)

    def test_an_open_place_of_a_row_that_a_sync_may_drop(self):
        only, other = "| `src/%s` | f | one | Look only: a shade. |\n", "| src/%s | g | two | Why. |\n"
        table = self.HEAD + only % "both.cpp" + other % "both.cpp" + only % "gone.cpp" + only % "only.cpp" + only % "only.cpp" + other % "other.cpp"
        names = [f"src/{name}.cpp" for name in ("both", "gone", "only", "other")]
        self.commit({"onslicer/HOOKS.md": table, **{name: "a\nb\nc\n" for name in names}}, "base")
        self.git("checkout", "-q", "-b", "new")
        self.git("rm", "-q", "src/gone.cpp")
        self.commit({name: "a\nupstream\nc\n" for name in names if "gone" not in name}, "upstream")
        self.git("checkout", "-q", "onslicer")
        self.commit({name: "a\nfork\nc\n" for name in names}, "fork")
        subprocess.run(["git", "merge", "-q", "new"], cwd=self.work, env=self.env, capture_output=True)
        self.assertEqual(self.run_script("keep-hooks.py", python=True), 1, self.output)
        hint = ': look only, do not repair it. See "Look only:" in onslicer/ci/FIX-SYNC.md'
        self.assertEqual(self.output.splitlines(), [
            "OPEN    src/both.cpp:2", "OPEN    src/gone.cpp: added, deleted or renamed on one side only" + hint, "OPEN    src/only.cpp:2" + hint, "OPEN    src/other.cpp:2"])

    def test_deleting_the_old_row_makes_it_green(self):
        changed = self.A.replace("Why.", "Better.")
        self.merge(self.A + self.B, changed + self.B, self.A + self.C + self.B)
        self.commit({"onslicer/HOOKS.md": self.HEAD + changed + self.C + self.B}, "docs: delete the old row")
        self.assertEqual(self.run_script("check-hooks.sh"), 0, self.output)
        self.assertNotIn("old row", self.output)

    def test_merges_that_are_on_onslicer_are_not_checked_again(self):
        self.merge(self.A + self.B, self.B, self.A + self.C + self.B)
        self.push()
        self.git("fetch", "-q", "origin")
        self.assertEqual(self.run_script("check-hooks.sh"), 0, self.output)

    def test_a_push_to_onslicer_is_checked_from_the_commit_before_it(self):
        before = self.git("rev-parse", "HEAD")
        self.merge(self.A + self.B, self.B, self.A + self.C + self.B)
        self.push()
        self.git("fetch", "-q", "origin")
        self.assertEqual(self.run_script("check-hooks.sh", BEFORE_PUSH=before), 1, self.output)
        self.assertIn("is an old row", self.output)
        # The next push does not look at the same merge again.
        merged = self.git("rev-parse", "HEAD")
        self.commit({"src/fork.cpp": "2\n"}, "feat: more")
        self.assertEqual(self.run_script("check-hooks.sh", BEFORE_PUSH=merged), 0, self.output)
        with open(os.path.join(CI, "../../.github/workflows/onslicer-checks.yml")) as file:
            self.assertRegex(file.read(), r"BEFORE_PUSH: \$\{\{ github.ref == 'refs/heads/onslicer' && github.event.before \|\| '' }}\n"
                                          r" *run: onslicer/ci/check-hooks.sh HEAD\n")

    def test_a_push_with_an_old_row_that_a_later_commit_deleted_is_fine(self):
        """Also when GitHub names a commit before the push that is not an ancestor, or none (a new branch)."""
        self.git("checkout", "-q", "-b", "elsewhere")
        elsewhere = self.commit({"src/fork.cpp": "3\n"}, "feat: elsewhere")
        self.git("checkout", "-q", "onslicer")
        before = self.git("rev-parse", "HEAD")
        self.merge(self.A + self.B, self.B, self.A + self.C + self.B)
        for commit in before, elsewhere, "0" * 40, "1" * 40:
            with self.subTest("the row is there", commit=commit):
                self.assertEqual(self.run_script("check-hooks.sh", BEFORE_PUSH=commit), 1, self.output)
        self.commit({"onslicer/HOOKS.md": self.HEAD + self.C + self.B}, "docs: delete the old row")
        self.commit({"src/fork.cpp": "2\n"}, "feat: more")
        for commit in before, elsewhere, "0" * 40, "1" * 40:
            with self.subTest("the row is deleted", commit=commit):
                self.assertEqual(self.run_script("check-hooks.sh", BEFORE_PUSH=commit), 0, self.output)
                self.assertNotIn("old row", self.output)

    def test_an_old_row_is_found_when_two_branches_were_merged_both_ways(self):
        """Two common commits: one has the row of src/a.cpp, the other one had removed it."""
        both, less = self.A + self.B, self.B
        for first, second in ((both + self.C, less), (less, both + self.C)):
            with self.subTest(first=first):
                self.commit({"onslicer/HOOKS.md": self.HEAD + both}, "docs: base")
                for branch in "one", "two":
                    self.git("branch", "-f", branch)
                for branch, table in ("one", first), ("two", second):
                    self.git("checkout", "-q", branch)
                    self.commit({"onslicer/HOOKS.md": self.HEAD + table}, "docs: " + branch)
                    self.git("tag", "-f", "common-" + branch)
                for branch, other, table in ("one", "two", less + self.C), ("two", "one", both + self.C):
                    self.git("checkout", "-q", branch)
                    self.git("merge", "-q", "--no-commit", "--no-ff", "common-" + other)
                    self.commit({"onslicer/HOOKS.md": self.HEAD + table}, "merge: into " + branch)
                self.assertEqual(len(self.git("merge-base", "--all", "one", "two").split()), 2)
                self.git("checkout", "-q", "onslicer")
                self.git("merge", "-q", "--ff-only", "one")
                self.git("merge", "-q", "--no-commit", "--no-ff", "two")
                self.commit({"onslicer/HOOKS.md": self.HEAD + both + self.C}, "merge: both")
                # Only this last merge: the one into "two" would give the row away by itself.
                run = subprocess.run(["python3", os.path.join(CI, "hooks-merges.py"), "HEAD", "one", "two"], cwd=self.work,
                                     env=self.env, text=True, capture_output=True)
                self.assertEqual((run.returncode, run.stderr), (1, ""), run.stdout)
                self.assertRegex(run.stdout, r"Line \d+ \(src/a.cpp, f\) is an old row")

    def test_the_merge_of_a_new_upstream_version_is_fine(self):
        """Upstream has no such table. A session that solves a conflict changes rows in the merge itself."""
        changed = self.A.replace("Why.", "Better.")
        self.commit({"onslicer/HOOKS.md": self.HEAD + self.A + self.B}, "docs: table")
        self.git("checkout", "-q", "-b", "upstream", "v" + OLD)
        self.commit({"version.inc": f'set(SLIC3R_VERSION "{NEW}")\n', "src/new.cpp": "1\n"}, "upstream new")
        self.git("tag", "v" + NEW)
        self.git("checkout", "-q", "onslicer")
        self.git("merge", "-q", "--no-commit", "--no-ff", "-X", "theirs", "v" + NEW)
        self.commit({"onslicer/HOOKS.md": self.HEAD + changed}, "chore: merge upstream")
        self.assertEqual(len(self.git("show", "-s", "--format=%P").split()), 2)
        self.assertEqual(self.run_script("check-hooks.sh"), 0, self.output)
        self.assertNotRegex(self.output, "old row|both about|Not searched")

    def test_a_shallow_clone_is_not_red(self):
        self.merge(self.A + self.B, self.A + self.B + self.C, self.A.replace("one", "more") + self.B)
        self.push()
        for depth in "1", "2", "3":
            with self.subTest(depth=depth):
                clone = os.path.join(self.root, "clone" + depth)
                self.git("clone", "-q", "--depth", depth, "file://" + self.origin, clone)
                run = subprocess.run(["python3", os.path.join(CI, "hooks-merges.py"), "HEAD"], cwd=clone, env=self.env,
                                     text=True, capture_output=True)
                self.assertEqual((run.returncode, run.stderr), (0, ""), run.stdout)

    def test_a_failed_download_is_only_a_warning(self):
        self.merge(self.A + self.B, self.B, self.A + self.C + self.B)
        for command in "rev-list", "ls-tree":
            with self.subTest(command=command):
                self.break_git(command)
                self.assertEqual(self.run_script("check-hooks.sh"), 0, self.output)
                self.assertRegex(self.output, "::warning .*Not searched .*could not fetch")

    def test_two_changes_of_one_function_are_only_named(self):
        more = self.A.replace("one", "another")
        self.assertEqual(self.merge(self.B, self.A + self.B, more + self.B), 0, self.output)
        self.assertRegex(self.output, r"::warning file=onslicer/HOOKS.md,line=\d+::Lines \d and \d are both about src/a.cpp, f")

    def test_a_changed_row_alone_is_fine(self):
        changed = self.A.replace("Why.", "Better.")
        filler = "".join(f"| src/x{i}.cpp | - | x | Why. |\n" for i in range(9))
        self.assertEqual(self.merge(self.A + filler + self.B, changed + filler + self.B, self.A + filler + self.B + self.C), 0, self.output)
        self.assertNotRegex(self.output, "old row|both about")


class LaidOver(unittest.TestCase):
    """check-package.py laid-over: the fork's own files are in the package, not the ones of resources/ below them."""

    THEME = {"images/a.svg": b"recolored", "web/page/x.css": b"recolored too", "images/both.svg": b"recolored"}
    OWN = {"Icon.icns": b"the fork's icon", "images/both.svg": b"the fork's picture"}
    GOOD = {**THEME, **OWN, "images/other.svg": b"as it is in resources/"}
    PLACES = {"macos-arm64": "Onslicer.app/Contents/Resources/", "windows-x64": "BambuStudio/resources/"}

    def check(self, files, system, theme=THEME, own=OWN, more=()):
        with tempfile.TemporaryDirectory() as folder:
            for name, content in ("theme", theme), ("own", own):
                for path, data in (content or {}).items():
                    path = os.path.join(folder, name, path)
                    os.makedirs(os.path.dirname(path), exist_ok=True)
                    with open(path, "wb") as file:
                        file.write(data)
            path = os.path.join(folder, f"onslicer-{system}.zip")
            with zipfile.ZipFile(path, "w") as package:
                for name, data in files.items():
                    package.writestr(self.PLACES[system] + name, data)
                for name in more:
                    package.writestr(name, "x")
            with open(path, "rb") as file:
                before = file.read()
            run = subprocess.run([sys.executable, os.path.join(CI, "check-package.py"), "laid-over", "theme", "own", os.path.basename(path)],
                                 cwd=folder, capture_output=True, text=True)
            with open(path, "rb") as file:
                self.assertEqual(file.read(), before, "the check changes nothing")
        self.output = run.stdout + run.stderr
        self.assertNotIn("Traceback", self.output)
        return run.returncode

    def test_all_files_are_there(self):
        for system in self.PLACES:
            with self.subTest(system):
                self.assertEqual(self.check(self.GOOD, system, more=["__MACOSX/a.txt"]), 0, self.output)
                # Three files of the theme and two of the fork's own, one of them in both.
                self.assertEqual(self.output, f"laid-over: onslicer-{system}.zip: 4 files compared\n")

    def test_each_file_that_was_left_is_named(self):
        for system, place in self.PLACES.items():
            self.assertEqual(self.check({**self.GOOD, "Icon.icns": b"the official icon"}, system), 1, self.output)
            self.assertEqual(self.output, f"{place}Icon.icns is not {os.path.join('own', 'Icon.icns')}\n")
            files = {**self.GOOD, "Icon.icns": b"the official icon", "web/page/x.css": b"green"}
            del files["images/a.svg"]
            self.assertEqual(self.check(files, system), 1, self.output)
            self.assertEqual([line.split(" ")[0] for line in self.output.splitlines()],
                             [place + name for name in ("Icon.icns", "images/a.svg", "web/page/x.css")])
            self.assertIn("a.svg is missing", self.output)

    def test_the_same_length_is_not_enough(self):
        self.assertEqual(self.check({**self.GOOD, "images/a.svg": b"Recolored"}, "windows-x64"), 1, self.output)

    def test_the_fork_s_own_picture_is_on_top(self):
        self.assertEqual(self.check({**self.GOOD, "images/both.svg": self.THEME["images/both.svg"]}, "windows-x64"), 1, self.output)
        self.assertIn(os.path.join("own", "images/both.svg"), self.output)

    def test_a_folder_that_is_gone(self):
        """Nothing to compare must not look like nothing wrong."""
        for args in {"theme": None}, {"own": None}, {"theme": None, "own": None}:
            with self.subTest(args):
                self.assertEqual(self.check(self.GOOD, "windows-x64", **args), 1, self.output)
                lines = self.output.splitlines()
                self.assertEqual(lines[:len(args)], [f"there are no files in '{name}'. This check no longer understands the build." for name in args])
                self.assertNotIn("laid-over:", self.output)

    def test_not_one_folder_with_the_resources(self):
        for more, files in ([], {}), (["Other/resources/a.txt"], self.GOOD):
            self.assertEqual(self.check(files, "windows-x64", more=more), 1, self.output)
            self.assertIn("times the folder resources, not once", self.output)

    def test_the_build_jobs_name_the_folder_that_the_theme_uses(self):
        def text(name):
            with open(os.path.join(CI, "../..", name), encoding="utf-8") as file:
                return file.read()
        theme = text("onslicer/theme/theme.cmake")
        self.assertIn('set(ONSLICER_THEMED_RESOURCES "${CMAKE_BINARY_DIR}/onslicer/themed-resources")\n', theme)
        self.assertIn("cmake --build build --target install", text(".github/workflows/onslicer-build.yml"))
        self.assertIn("$<TARGET_BUNDLE_CONTENT_DIR:BambuStudio>/onslicer-theme", theme)
        self.assertIn('    theme="$app/Contents/onslicer-theme"\n', text("onslicer/ci/build-mac.sh"))
        self.assertIn('cp -R "$app/Contents/onslicer-theme/" "$app/Contents/Resources/"\n', text("onslicer/package-macos.sh"))


class CheckZip(Case):
    """check-zip.sh, which both build jobs run on the package that they have just made."""

    def setUp(self):
        super().setUp()
        self.commit({"version.inc": f'set(SLIC3R_VERSION "{OLD}")\n', "onslicer/shell/identity.cmake": "x\n", "onslicer/update/app.cmake": "x\n"}, "base")

    def check(self, dist, system, **env):
        (name,) = [name for name in os.listdir(dist) if system in name]
        code = self.run_script("check-zip.sh", os.path.join(dist, name), **{"BUILD_NUMBER": "5", **env})
        self.assertEqual(self.output.count("::error"), int(code != 0), self.output)
        self.assertNotIn("Traceback", self.output)
        return code

    def changed(self, system, change):
        """The folder with a good package, after change(its path)."""
        dist = self.packages(OLD, 5)
        (path,) = [os.path.join(dist, name) for name in os.listdir(dist) if system in name]
        change(path)
        return dist

    def test_a_good_package_of_each_system(self):
        for system in "macos", "windows":
            with self.subTest(system):
                self.assertEqual(self.check(self.packages(OLD, 5), system), 0, self.output)

    def test_a_package_with_the_official_name(self):
        for system, words in ("macos", "macOS: CFBundleName is 'BambuStudio'"), ("windows", "Windows: ProductName of onslicer.exe is not 'Onslicer'"):
            with self.subTest(system):
                self.assertEqual(self.check(self.packages(OLD, 5, name="BambuStudio"), system), 1, self.output)
                self.assertIn(words, self.output)
                self.assertIn("::error::This package is refused by: identity.", self.output)

    def test_a_package_with_the_official_mark(self):
        if not os.path.exists(os.path.join(CI, "pictures.py")):
            self.skipTest("this source has no check of the pictures")
        with open(os.path.join(CI, "../../resources/images/BambuStudio.ico"), "rb") as file:
            mark = file.read()
        for system, name in ("macos", "Onslicer.app/Contents/Resources/images/mark.ico"), ("windows", "Onslicer/resources/images/mark.ico"):
            with self.subTest(system):
                dist = self.packages(OLD, 5)
                (path,) = [os.path.join(dist, name) for name in os.listdir(dist) if system in name]
                with zipfile.ZipFile(path, "a") as package:
                    package.writestr(name, mark)
                self.assertEqual(self.check(dist, system), 1, self.output)
                self.assertRegex(self.output, f"(?m)^(macOS|Windows): {re.escape(name)}: shows the official app's mark")

    def test_the_other_checks_still_run(self):
        self.assertEqual(self.check(self.packages(OLD, 5, number=4), "macos"), 1, self.output)
        self.assertIn(f"is not {OLD} build 5", self.output)
        self.assertEqual(self.check(self.packages(OLD, 5, name="D:/a/x/x/"), "windows"), 1, self.output)
        self.assertIn("names the folder of the build machine", self.output)

    def test_all_checks_run_and_say_what_they_find(self):
        for system in "macos", "windows":
            with self.subTest(system):
                dist = self.packages(OLD, 5, name="BambuStudio", number=4)
                (path,) = [os.path.join(dist, name) for name in os.listdir(dist) if system in name]
                with zipfile.ZipFile(path, "a") as package:
                    top = package.namelist()[0].split("/")[0]
                    package.writestr(f"{top}/a.txt", 'C:/Users/somebody/x OPENSSLDIR: "D:/somewhere"')
                self.assertEqual(self.check(dist, system), 1, self.output)
                for words in "path of a home folder", "OPENSSLDIR is a path of the build machine", f"is not {OLD} build 5", "not 'Onslicer'":
                    self.assertIn(words, self.output)
                self.assertIn("::error::This package is refused by: paths openssl build identity.", self.output)

    def test_only_identity_leaves_a_file_to_look_at(self):
        for system in "macos", "windows":
            for args, kept in ({}, False), ({"name": "BambuStudio"}, True), ({"name": "BambuStudio", "number": 4}, False), ({"number": 4}, False):
                with self.subTest(system=system, args=args):
                    dist = self.packages(OLD, 5, **args)
                    (name,) = [name for name in os.listdir(dist) if system in name]
                    self.assertEqual(self.check(dist, system), int(bool(args)), self.output)
                    self.assertEqual([n for n in os.listdir(dist) if system in n], ["refused-" + name if kept else name])

    def test_a_file_of_the_fork_that_was_not_laid_over(self):
        """December 2026: the fork's install rules left Icon.icns out, because the official file had the same time."""
        self.commit({"onslicer/theme/theme.cmake": "x\n", "onslicer/shell/branding/web/own.css": "blue", "build/theme/web/page.css": "blue"}, "feat: theme")

        def with_files(own, page):
            def change(path):
                with zipfile.ZipFile(path, "a") as package:
                    place = "Onslicer.app/Contents/Resources/" if "-macos-" in path else "Onslicer/resources/"
                    package.writestr(place + "images/BambuStudio.ico", OWN_ICON)
                    package.writestr(place + "web/own.css", own)
                    package.writestr(place + "web/page.css", page)
            return change

        for system in "macos", "windows":
            for own, page, theme, words in (("blue", "blue", ["build/theme"], None), ("green", "blue", ["build/theme"], "web/own.css is not "),
                                            ("blue", "green", ["build/theme"], "web/page.css is not "), ("blue", "blue", [], "no files in ''"),
                                            ("blue", "blue", ["build/other"], "no files in 'build/other'")):
                with self.subTest(system=system, own=own, page=page, theme=theme):
                    dist = self.changed(system, with_files(own, page))
                    (name,) = [name for name in os.listdir(dist) if system in name]
                    code = self.run_script("check-zip.sh", os.path.join(dist, name), *theme, BUILD_NUMBER="5")
                    self.assertEqual(code, int(words is not None), self.output)
                    if words:
                        self.assertIn(words, self.output)
                        self.assertIn("::error::This package is refused by: laid-over.", self.output)
                    self.assertEqual([n for n in os.listdir(dist) if system in n], ["refused-" + name if words else name])

    def test_nobody_downloads_a_refused_package(self):
        """The name of the file is the name of the artifact ("archive: false")."""
        def workflow(name):
            with open(os.path.join(CI, "../../.github/workflows", name)) as file:
                return file.read()
        for name in sorted(os.listdir(os.path.join(CI, "../../.github/workflows"))):
            text = workflow(name)
            if not name.startswith("onslicer-"):
                continue
            patterns = re.findall(r"(?m)^ +pattern: (.*)$", text)
            self.assertEqual(len(patterns), text.count("actions/download-artifact@"), f"{name}: a download without a pattern takes everything")
            self.assertNotIn("gh run download", text)
            for pattern in patterns:
                self.assertRegex(pattern, r"^onslicer-", name)
        dist = self.packages(OLD, 5)
        for name in os.listdir(dist):
            os.rename(os.path.join(dist, name), os.path.join(dist, "refused-" + name))
        self.push()
        sha = self.git("rev-parse", "HEAD")
        self.assertEqual(self.release(sha, OLD, 5, dist=dist), 1, self.output)
        self.assertIn("is missing. A release needs both.", self.output)
        self.assertEqual(self.run_script("release.sh", "--dry-run", dist, SHA=sha, VERSION=OLD, BUILD="5"), 1, self.output)
        self.assertIn("No package of", self.output)
        self.assertEqual(self.state["releases"], [])
        (step,) = [step for step in re.split(r"(?m)^      - ", workflow("onslicer-build.yml")) if "refused-" in step]
        self.assertRegex(step, r"actions/upload-artifact@")
        self.assertIn("if: failure() && inputs.app && hashFiles('refused-*.zip') != ''\n", step)
        self.assertIn("path: refused-*.zip\n          archive: false\n", step)

    def test_what_else_is_in_the_zip(self):
        def add(*names):
            def change(path):
                with zipfile.ZipFile(path, "a") as package:
                    for name in names:
                        info = zipfile.ZipInfo("x")
                        info.filename = name  # as it is, also with a backslash
                        package.writestr(info, "x")
            return change
        for system, top, program in ("macos", "Onslicer.app", "Contents/Info.plist"), ("windows", "Onslicer", "onslicer.exe"):
            for names, words in (((f"{top}/a.txt", f"{top}/a..b/c...d"), None), (("Other/a.txt",), "not one folder|not Onslicer.app"), (("a.txt",), "not one folder|not Onslicer.app"),
                                 (("Other.app/Contents/Info.plist",), "not one folder|not Onslicer.app"),
                                 ((f"{top}/../../a.txt",), "leaves the folder"), (("../a.txt",), "leaves the folder"), (("/a.txt",), "leaves the folder"),
                                 (("C:/a.txt",), "leaves the folder"), ((f"{top}\\..\\a.txt",), "leaves the folder"), ((f"{top}/C:x",), "leaves the folder"),
                                 ((f"{top}/{program}.",), "ends in"), ((f"{top}/{program} ",), "ends in"), ((f"{top}/b./a.txt",), "ends in"),
                                 ((f"{top}/{program}",), "is there twice"), ((f"{top}/B.txt", f"{top}/b.txt"), "is there twice")):
                with self.subTest(system=system, names=names):
                    with warnings.catch_warnings():
                        warnings.simplefilter("ignore")  # zipfile's own about two files with one name
                        dist = self.changed(system, add(*names))
                    self.assertEqual(self.check(dist, system), int(words is not None), self.output)
                    if words:
                        self.assertRegex(self.output, f"(?m)^(macOS|Windows): .*({words})")
        self.assertEqual(self.check(self.changed("macos", add("__MACOSX/a.txt")), "macos"), 0, self.output)  # from Apple's own zip
        self.assertEqual(self.check(self.changed("macos", add("__MACOSX-other/a.txt")), "macos"), 1, self.output)
        self.assertIn("not Onslicer.app", self.output)
        self.assertEqual(self.check(self.changed("windows", add("Onslicer/old/Onslicer.exe")), "windows"), 1, self.output)
        self.assertIn("Windows: 2 times onslicer.exe, not once", self.output)

    def test_a_zip_that_cannot_be_read(self):
        def half(path):
            with open(path, "r+b") as file:
                file.truncate(os.path.getsize(path) // 2)

        def empty(path):
            zipfile.ZipFile(path, "w").close()

        def wrong_sum(path):
            with zipfile.ZipFile(path, "a") as package:
                top = package.namelist()[0].split("/")[0]
                package.writestr(f"{top}/bad.txt", "somebody was here")
                package.writestr(f"{top}/worse.txt", "C:/Users/somebody/x")
            with open(path, "rb") as file:
                data = file.read()
            with open(path, "wb") as file:
                file.write(data.replace(b"somebody was", b"somebody is "))

        for system in "macos", "windows":
            for change, words in (half, "cannot be read"), (os.remove, "cannot be read"), (empty, "no program with OpenSSL"), (wrong_sum, "bad.txt: cannot be read"):
                with self.subTest(system=system, change=change.__name__):
                    if change is os.remove:
                        path = os.path.join(self.packages(OLD, 5), f"no-{system}-package.zip")
                        self.assertEqual(self.run_script("check-zip.sh", path), 1, self.output)
                        self.assertNotIn("Traceback", self.output)
                    else:
                        self.assertEqual(self.check(self.changed(system, change), system), 1, self.output)
                    self.assertIn(words, self.output)
                    if change is wrong_sum:
                        self.assertIn("worse.txt: path of a home folder", self.output, "the finds behind it are there too")

    def test_a_name_with_any_letters(self):
        def add(path):
            with zipfile.ZipFile(path, "a") as package:
                package.writestr("Onslicer/\u4e2d.txt", "C:/Users/somebody/x")
        self.assertEqual(self.check(self.changed("windows", add), "windows", PYTHONIOENCODING="", LC_ALL="C"), 1, self.output)
        self.assertIn("\u4e2d.txt: path of a home folder", self.output)

    def test_a_mac_package_with_any_name(self):
        """By hand, build-mac.sh gets whatever name somebody types."""
        dist = self.packages(OLD, 5)
        path = os.path.join(dist, "mine.zip")
        os.rename(os.path.join(dist, f"onslicer-{OLD}-b5-macos-arm64.zip"), path)
        self.assertEqual(self.check(dist, "mine"), 0, self.output)

    def test_a_source_without_the_identity(self):
        self.git("rm", "-q", "onslicer/shell/identity.cmake")
        self.commit({}, "refactor: no identity")
        self.assertEqual(self.check(self.packages(OLD, 5, name="BambuStudio"), "macos"), 0, self.output)

    def test_the_signature_is_checked_as_an_installed_app_does_it(self):
        with open(os.path.join(CI, "../update/Install.cpp"), encoding="utf-8") as file:
            (call,) = re.findall(r'verify\.start\(\{ (.*), path_to_utf8\(app\) \}', file.read())
        self.assertEqual(call, '"/usr/bin/codesign", "--verify", "--deep"')
        with open(os.path.join(CI, "build-mac.sh"), encoding="utf-8") as file:
            steps = [line.strip() for line in file]
        self.assertEqual(steps.count(" ".join(re.findall('"(.*?)"', call)) + ' "$own/$(basename "$app")"'), 1, call)

    def test_both_build_jobs_run_it_before_the_upload(self):
        with open(os.path.join(CI, "../../.github/workflows/onslicer-build.yml")) as file:
            steps = re.split(r"(?m)^      - ", file.read())
        with open(os.path.join(CI, "build-mac.sh")) as file:
            package = file.read().split("  package)")[1]
        self.assertRegex(package, r"ditto -c -k [^\n]*\n(?s:.*)\n    BUILD_NUMBER=\"\$BUILD_NUMBER\" onslicer/ci/check-zip.sh \"\$zip\" \"\$theme\"\n")
        (windows,) = [i for i, step in enumerate(steps) if step.startswith("name: Pack (Windows x64)")]
        (mac,) = [i for i, step in enumerate(steps) if "build-mac.sh package" in step]
        self.assertRegex(steps[windows], r"7z a (?s:.*)\n          onslicer/ci/check-zip.sh \"\$ZIP\" build/onslicer/themed-resources\n")
        (upload,) = [i for i, step in enumerate(steps) if "steps.name.outputs.base }}-*.zip" in step]
        self.assertLess(max(windows, mac), upload)
        for i in windows, mac, upload:
            self.assertNotRegex(steps[i], r"always\(\)|cancelled\(\)|failure\(\)|continue-on-error")


class Engine(Case):
    """check-engine.sh with a cargo that only prints a result."""
    with open(os.path.join(CI, "check-engine.sh")) as script:
        LEAST = int(re.search(r"(?m)^AT_LEAST=(\d+)", script.read())[1])

    def check(self, passed=LEAST, there=LEAST, ignored=0, code=0, folder="package"):
        sample = "tests/onslicer/project/sample/sample.3mf"
        tests = "".join(f"    async fn the_real_tool_does_{i}() {{\n" for i in range(there - 1))
        tests += "    fn agrees_with_the_project_tool() {\n"
        self.commit({sample: "x", "package/onslicer-cli": "x", "onslicer/app/src-tauri/src/project.rs": tests}, "feat: engine")
        cargo = os.path.join(self.root, "bin/cargo")
        with open(cargo, "w") as file:
            file.write(f'#!/bin/sh\necho "$PWD|$*|$ONSLICER_CLI|$ONSLICER_SAMPLE|$ONSLICER_TEMPLATE|$ONSLICER_TRI_SET" > "{self.root}/cargo-call"\n'
                       f'echo "test result: ok. {passed} passed; 0 failed; {ignored} ignored; 0 measured; 200 filtered out; '
                       f'finished in 1.00s"\nexit {code}\n')
        os.chmod(cargo, 0o755)
        return self.run_script("check-engine.sh", folder)

    def test_all_tests_ran_with_the_tool_of_the_package(self):
        self.assertEqual(self.check(), 0, self.output)
        with open(os.path.join(self.root, "cargo-call")) as file:
            where, call, *paths = file.read().strip().split("|")
        work = os.path.realpath(self.work)
        self.assertEqual(os.path.realpath(where), work + "/onslicer/app/src-tauri")
        self.assertEqual(call, "test --locked --lib -- --include-ignored the_real_tool_ agrees_with_the_project_tool")
        files = work + "/tests/onslicer/project"
        self.assertEqual([os.path.realpath(path) for path in paths],
                         [work + "/package/onslicer-cli", files + "/sample", files + "/sample/sample.3mf", files + "/tri_set"])
        self.assertEqual(self.check(passed=self.LEAST + 1, there=self.LEAST + 1), 0, self.output)

    def test_a_failed_test_is_red(self):
        self.assertNotEqual(self.check(code=101), 0)
        self.assertIn("::error::", self.output)

    def test_the_number_only_goes_up(self):
        self.assertGreaterEqual(self.LEAST, 28, "fewer tests on purpose? Then change it here too")

    def test_too_few_tests_are_red(self):
        fewer = self.LEAST - 1
        for numbers in ({"passed": 0}, {"passed": fewer}, {"passed": fewer, "there": fewer}, {"there": self.LEAST + 1},
                        {"ignored": 1}):
            self.assertNotEqual(self.check(**numbers), 0, numbers)
            self.assertIn("::error::", self.output, numbers)

    def test_a_package_without_the_tool_is_red(self):
        self.assertNotEqual(self.check(folder="onslicer"), 0)


if __name__ == "__main__":
    unittest.main()
