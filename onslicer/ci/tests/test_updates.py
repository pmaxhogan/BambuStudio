#!/usr/bin/env python3
"""Tests of onslicer/ci/updates.py: which updates of the actions are merged, and what follows.

  python3 onslicer/ci/tests/test_updates.py

The real script looks at the real workflow files of the fork, in a small repository of its own
and with fake-gh.py in place of gh. Nothing reaches GitHub, and no token is needed.
"""
import glob
import json
import os
import re
import shutil
import subprocess
import unittest

from test_release_ci import CI, MAC, NO_RUNNER, OLD, REPO, Case, job

ROOT = os.path.join(CI, "../..")
BOT = 49699333
CHECKOUT = "actions/checkout"
OLD_SHA, OTHER_SHA, NEW_SHA = "a" * 40, "b" * 40, "c" * 40
BUILD = ".github/workflows/onslicer-build.yml"
JOBS = ("Checks / Fork files and hooks", "Checks / macOS arm64 / Deps, tests, app",
        "Checks / Windows x64 / Deps, tests, app", "Checks / Dry run of the release")


def workflow(name):
    with open(os.path.join(ROOT, ".github/workflows", name)) as file:
        return file.read()


class Updates(Case):
    def setUp(self):
        super().setUp()
        for path in glob.glob(os.path.join(ROOT, ".github/*/onslicer-*")):
            to = os.path.join(self.work, os.path.relpath(path, ROOT))
            shutil.copytree(path, to) if os.path.isdir(path) else shutil.copy(path, to)
        # Not the version of today: these tests also run in the pull request that raises it.
        self.old = re.sub(CHECKOUT + r"@[0-9a-f]{40} # v[\d.]+", f"{CHECKOUT}@{OLD_SHA} # v5.2.1", workflow("onslicer-build.yml"))
        self.base = self.commit({BUILD: self.old}, "ci: all workflows")
        self.push()
        self.state.update(pulls=[], answers={f"{CHECKOUT}/commits/tags/v5.10.0": {"sha": NEW_SHA}})
        self.state["runs"] = [self.run_of(1, "push", self.base, "onslicer")]
        self.update()

    def run_of(self, number, event, sha, branch, conclusion="success", status="completed", title="x"):
        return {"id": number, "path": ".github/workflows/onslicer-ci.yml", "event": event, "status": status,
                "conclusion": conclusion, "head_branch": branch, "head_sha": sha, "display_title": title, "run_attempt": 1,
                "head_repository": {"full_name": REPO}, "actor": {"id": BOT}, "created_at": "2026-12-25T00:00:00Z"}

    def bump(self, tag="v5.10.0", sha=NEW_SHA, action=CHECKOUT):
        return self.old.replace(f"{CHECKOUT}@{OLD_SHA} # v5.2.1", f"{action}@{sha} # {tag}")

    def update(self, files=None, commits=1, change=None, author=BOT, signed=True):
        """Dependabot's pull request, with everything as it should be."""
        self.git("checkout", "-q", "-B", "update", self.base)
        parent = self.base
        for number in range(commits):
            parent = self.git("rev-parse", "HEAD")
            files_now = files if files is not None else {BUILD: self.bump()}
            self.sha = self.commit(files_now if number == 0 else {"onslicer/more.txt": "x"}, "ci: bump the minor-and-patch group")
        if change:
            change()
            self.git("add", "-A")
            self.git("commit", "-q", "--amend", "--no-edit")
            self.sha = self.git("rev-parse", "HEAD")
        self.branch = "dependabot/github_actions/minor-and-patch-0a1b2c"
        self.push(f"+HEAD:refs/heads/{self.branch}")
        self.git("checkout", "-q", "onslicer")
        self.state["answers"][f"{REPO}/commits/{self.sha}"] = {
            "author": {"id": author}, "commit": {"verification": {"verified": signed}}, "parents": [{"sha": parent}]}
        self.state["pulls"] = [{"number": 5, "user": {"id": BOT, "login": "dependabot[bot]"}, "draft": False, "merged": True,
                                "base": {"ref": "onslicer"},
                                "head": {"ref": self.branch, "sha": self.sha, "repo": {"full_name": REPO}}}]
        self.state["runs"] = self.state["runs"][:1] + [self.run_of(2, "pull_request", self.sha, self.branch)]
        self.state["jobs"]["2"] = [job(name, "success", number=i) for i, name in enumerate(JOBS)] + [
            job("Waiting for a runner?", "skipped", number=9)]

    def script(self, *args, **env):
        with open(self.state_file, "w") as file:
            json.dump(self.state, file)
        for name in ("GITHUB_OUTPUT", "GITHUB_STEP_SUMMARY"):
            open(self.env[name], "w").close()
        done = subprocess.run(["python3", os.path.join(CI, "updates.py"), *args], cwd=self.work, env={**self.env, **env},
                              text=True, capture_output=True)
        with open(self.state_file) as file:
            self.state = json.load(file)
        self.output = done.stdout + done.stderr
        with open(self.env["GITHUB_STEP_SUMMARY"]) as file:
            self.summary = file.read()
        with open(self.env["GITHUB_OUTPUT"]) as file:
            self.result = dict(line.rstrip("\n").split("=", 1) for line in file)
        return done.returncode

    def assert_no(self, reason):
        self.assertEqual(self.script("judge", AUTOMERGE="yes"), 0, self.output)
        self.assertEqual(self.result, {}, self.output)
        self.assertIn(reason, self.summary)
        self.assertEqual(self.state["statuses"], [])

    def assert_yes(self):
        self.assertEqual(self.script("judge", AUTOMERGE="yes"), 0, self.output)
        self.assertEqual(self.result, {"pr": "5", "sha": self.sha, "branch": self.branch}, self.output)

    # what is merged

    def test_a_good_update(self):
        self.assert_yes()
        self.assertIn("- #5: **yes**\n", self.summary)

    def test_a_good_update_of_every_action_that_the_fork_uses(self):
        files, seen = {}, set()

        def raised(match):
            action, major, minor = match[1], int(match[2]), int(match[3]) + 1
            repository, tag = "/".join(action.split("/")[:2]), f"v{major}.{minor}.0"
            self.state["answers"][f"{repository}/commits/tags/{tag}"] = {"sha": NEW_SHA}
            seen.add(action)
            return f"uses: {action}@{NEW_SHA} # {tag}"

        for path in glob.glob(os.path.join(self.work, ".github/workflows/onslicer-*")):
            with open(path) as file:
                text = file.read()
            new = re.sub(r"uses: ([^.\s][^@\s]*)@[0-9a-f]{40} # v(\d+)\.(\d+)\.\d+", raised, text)
            if new != text:
                files[".github/workflows/" + os.path.basename(path)] = new
        self.assertIn("microsoft/setup-msbuild", seen)
        self.assertIn("actions/cache/restore", seen)
        self.update(files)
        self.assert_yes()

    def test_the_switch_is_off(self):
        self.assertEqual(self.script("judge"), 0, self.output)
        self.assertIn("**yes**, but it is not merged", self.summary)
        self.assertRegex(workflow("onslicer-merge-updates.yml"),
                         r"if: vars\.ONSLICER_AUTOMERGE == 'yes' && steps\.judge\.outputs\.sha != ''")

    # what is not merged: its files

    def test_files(self):
        def delete():
            os.remove(os.path.join(self.work, ".github/workflows/onslicer-macos-intel.yml"))

        def make_executable():
            os.chmod(os.path.join(self.work, BUILD), 0o755)

        def link():
            os.remove(os.path.join(self.work, BUILD))
            os.symlink("onslicer-ci.yml", os.path.join(self.work, BUILD))

        new = self.bump()
        run_line = re.search(r"\n +(- )?run: .*", new).group()
        more = "changes a line that is not the version of an action"
        for name, files, change, reason in (
                ("a run line too", {BUILD: new.replace(run_line, run_line + " ", 1)}, None, more),
                ("a new line", {BUILD: new.replace(run_line, run_line + "\n        env: {}", 1)}, None, "adds or removes lines"),
                ("not ASCII", {BUILD: new.replace("name: ", "name: \u00e9", 1)}, None, more),
                ("a tag in place of a commit", {BUILD: self.bump(sha="v5.10.0")}, None, more),
                ("more behind the version", {BUILD: self.bump(tag="v5.10.0 x")}, None, more),
                ("another owner", {BUILD: self.bump(action="action5/checkout")}, None, "replaces the action"),
                ("another action", {BUILD: self.bump(action="actions/cache")}, None, "replaces the action"),
                ("another part of the action", {BUILD: self.bump(action="actions/checkout/sub")}, None, "replaces the action"),
                ("a major", {BUILD: self.bump(tag="v6.0.0")}, None, "is a major update of actions/checkout"),
                ("a lower version", {BUILD: self.bump(tag="v5.2.0")}, None, "does not raise the version"),
                ("the same version", {BUILD: self.bump(tag="v5.2.1")}, None, "does not raise the version"),
                ("another file too", {BUILD: new, "src/fork.cpp": "x\n"}, None, "is not a workflow of the fork (src/fork.cpp)"),
                ("a script too", {BUILD: new, "onslicer/ci/updates.py": "x\n"}, None, "is not a workflow of the fork (onslicer/ci/updates.py)"),
                ("upstream's workflow", {".github/workflows/build_all.yml": "x\n"}, None, "adds, deletes or converts a file"),
                ("a new workflow", {".github/workflows/onslicer-new.yml": new}, None, "adds, deletes or converts a file"),
                ("a deleted workflow", None, delete, "adds, deletes or converts a file"),
                ("an executable file", None, make_executable, "adds, deletes or converts a file"),
                ("a link", None, link, "adds, deletes or converts a file"),
                ("nothing", {}, None, "changes nothing")):
            with self.subTest(name):
                self.update(files, change=change)
                self.assert_no(reason)

    def test_an_owner_that_is_not_on_the_list(self):
        self.old = self.old.replace(CHECKOUT, "somebody/checkout")
        self.base = self.commit({BUILD: self.old}, "ci: another action")
        self.push()
        self.update({BUILD: self.old.replace("v5.2.1", "v5.10.0")})
        self.assert_no("updates somebody/checkout, which is not from actions or microsoft")

    def test_a_version_that_is_another_commit_in_the_repository_of_the_action(self):
        self.state["answers"][f"{CHECKOUT}/commits/tags/v5.10.0"] = {"sha": OTHER_SHA}
        self.assert_no("pins a commit of actions/checkout that is not v5.10.0")

    def test_the_repository_of_the_action_is_asked_and_no_other(self):
        del self.state["answers"][f"{CHECKOUT}/commits/tags/v5.10.0"]
        self.state["answers"][f"{REPO}/commits/tags/v5.10.0"] = {"sha": NEW_SHA}
        self.assert_no("GitHub did not answer")

    # what is not merged: where it comes from

    def test_two_commits(self):
        self.update(commits=2)
        self.assert_no("is not one commit on top of onslicer as it is now")

    def test_onslicer_moved(self):
        self.commit({"src/fork.cpp": "3\n"}, "feat: more")
        self.push()
        self.assert_no("is not one commit on top of onslicer as it is now")

    def test_origin(self):
        def at(path, value):
            def change(pull):
                for key in path[:-1]:
                    pull = pull[key]
                pull[path[-1]] = value
            return change

        for name, change, reason in (
                ("a name like Dependabot's", at(["user"], {"id": 1, "login": "dependabot[bot]"}), "was not opened by Dependabot"),
                ("a deleted account", at(["user"], None), "was not opened by Dependabot"),
                ("another repository", at(["head", "repo"], {"full_name": "x/fork"}), "comes from another repository"),
                ("a deleted repository", at(["head", "repo"], None), "comes from another repository"),
                ("another branch", at(["base", "ref"], "merge-staging"), "not for onslicer"),
                ("a draft", at(["draft"], True), "is a draft"),
                ("a bad name", at(["head", "ref"], "dependabot/github_actions/$(id)"), "unexpected name"),
                ("a bad path", at(["head", "ref"], "dependabot/github_actions/../../onslicer"), "unexpected name"),
                ("another ecosystem", at(["head", "ref"], "dependabot/npm_and_yarn/x"), "unexpected name"),
                ("a bad commit", at(["head", "sha"], "--upload-pack=id"), "unexpected name")):
            with self.subTest(name):
                self.update()
                change(self.state["pulls"][0])
                self.assert_no(reason)

    def test_a_commit_of_somebody_else(self):
        for name, facts in {"author": {"author": 1}, "signature": {"signed": False}}.items():
            with self.subTest(name):
                self.update(**facts)
                self.assert_no("has a commit that Dependabot did not make")

    # what is not merged: its checks

    def test_checks(self):
        def result(index, conclusion):
            return lambda: self.state["jobs"]["2"][index].update(conclusion=conclusion)

        for name, change, reason in (
                ("skipped files", result(0, "skipped"), '"Checks / Fork files and hooks" is skipped'),
                ("skipped Mac", result(1, "skipped"), '"Checks / macOS arm64 / Deps, tests, app" is skipped'),
                ("lost Mac", result(1, "cancelled"), '"Checks / macOS arm64 / Deps, tests, app" is cancelled'),
                ("red Windows", result(2, "failure"), '"Checks / Windows x64 / Deps, tests, app" is failure'),
                ("skipped dry run", result(3, "skipped"), '"Checks / Dry run of the release" is skipped'),
                ("no Mac", lambda: self.state["jobs"]["2"].pop(1), '"Checks / macOS arm64 / Deps, tests, app" is missing'),
                ("a red run", lambda: self.state["runs"][1].update(conclusion="failure"), "ended with failure"),
                ("a run that goes on", lambda: self.state["runs"][1].update(status="in_progress"), "waits for its checks"),
                ("a newer run", lambda: self.state["runs"].append(self.run_of(3, "pull_request", self.sha, self.branch, None, "queued")),
                 "waits for its checks"),
                ("no run", lambda: self.state["runs"].pop(1), "waits for its checks"),
                ("only a run of another commit", lambda: self.state["runs"][1].update(head_sha=OTHER_SHA), "waits for its checks"),
                ("only a run by hand", lambda: self.state["runs"][1].update(event="workflow_dispatch"), "waits for its checks")):
            with self.subTest(name):
                self.update()
                change()
                self.assert_no(reason)

    # what is not merged: somebody else merges

    def test_an_open_gate(self):
        for branch in ("merge-staging", "merge-staging-wip"):
            with self.subTest(branch):
                self.git("push", "-q", "origin", f"HEAD:refs/heads/{branch}")
                self.assert_yes()  # the same commit as onslicer
                self.git("checkout", "-q", "--detach")
                new = self.commit({"src/fork.cpp": branch}, "feat: a batch")
                self.push(f"HEAD:refs/heads/{branch}")
                self.git("checkout", "-q", "onslicer")
                compare = f"{REPO}/compare/{self.base}...{new}"
                self.state["answers"][compare] = {"ahead_by": 1}
                self.assert_no(f"waits: {branch} has commits that are not on onslicer yet")
                self.state["answers"][compare] = {"ahead_by": 0}  # older than onslicer
                self.assert_yes()
                del self.state["answers"][compare]
                self.assert_no("GitHub did not answer")
                self.git("push", "-q", "origin", "--delete", branch)

    def test_a_sync(self):
        self.push("HEAD:refs/heads/onslicer-sync/v1")
        self.assert_no("waits: a sync with upstream is under way")

    def test_the_newest_build_of_onslicer(self):
        for name, facts in {"goes on": {"status": "in_progress", "conclusion": None}, "is red": {"conclusion": "failure"},
                            "lost its Mac": {"conclusion": "cancelled"}}.items():
            with self.subTest(name):
                self.update()
                self.state["runs"].append({**self.run_of(9, "push", self.base, "onslicer"), **facts})
                self.assert_no("waits: the newest build of onslicer has not ended green")
        self.update()
        self.state["runs"].append(self.run_of(9, "workflow_dispatch", self.base, "onslicer", "failure", title="Tests only, by hand"))
        self.assert_yes()

    def test_no_answer_is_no(self):
        for broken in ("commits/tags", f"{REPO}/commits/", "/runs?event", "/jobs?", "/runs?branch"):
            with self.subTest(broken):
                self.state["broken"] = [broken]
                self.assert_no("GitHub did not answer")
        self.state["broken"] = ["pulls?"]
        self.assertEqual(self.script("judge"), 0, self.output)
        self.assertEqual(self.result, {})
        self.assertIn("::warning::GitHub did not answer", self.output)

    def test_the_second_one_waits(self):
        self.state["pulls"].append({**self.state["pulls"][0], "number": 6})
        self.assert_yes()
        self.assertIn("- #6: not looked at", self.summary)

    # the merge

    def land(self, token="t", **env):
        """Only a push with the token goes through."""
        real = shutil.which("git")
        with open(os.path.join(self.root, "bin/git"), "w") as file:
            file.write(f'#!/bin/sh\nif [ "$1" = push ]; then\n  [ -n "$GIT_CONFIG_VALUE_0" ] || exit 1\n'
                       f'  echo "$*" >> "{self.root}/pushes"\nfi\nexec {real} "$@"\n')
        os.chmod(os.path.join(self.root, "bin/git"), 0o755)
        return self.script("land", SHA=self.sha, PR="5", BRANCH=self.branch, SYNC_TOKEN=token, **env)

    def on_server(self):
        return dict(line.split("\t")[::-1] for line in self.git("ls-remote", "origin").splitlines())

    def test_it_lands_from_a_clone_like_the_one_in_the_workflow(self):
        self.work = os.path.join(self.root, "clone")
        self.git("clone", "-q", "--depth", "1", "--sparse", "--branch", "onslicer", "file://" + self.origin, self.work, cwd=self.root)
        self.git("sparse-checkout", "set", "onslicer/ci")
        self.assert_yes()
        self.assertFalse(os.path.exists(os.path.join(self.work, BUILD)), "nothing of the update is checked out")
        self.assertEqual(self.land(), 0, self.output)
        self.assertEqual(self.on_server()["refs/heads/onslicer"], self.sha)

    def test_it_lands(self):
        self.assertEqual(self.land(), 0, self.output)
        self.assertEqual(self.on_server()["refs/heads/onslicer"], self.sha)
        self.assertNotIn("refs/heads/" + self.branch, self.on_server())
        self.assertEqual([(s["sha"], s["context"], s["state"]) for s in self.state["statuses"]],
                         [(self.sha, "onslicer-updates/tested", "pending")])
        with open(os.path.join(self.root, "pushes")) as file:
            self.assertNotRegex(file.read(), r"--force|\+|dC")  # no force, and no token in the command line

    def test_the_branch_stays_until_github_shows_the_merge(self):
        self.state["pulls"][0]["merged"] = False
        self.assertEqual(self.land(), 0, self.output)
        self.assertIn("refs/heads/" + self.branch, self.on_server())

    def test_onslicer_moves_after_the_look(self):
        new = self.commit({"src/fork.cpp": "3\n"}, "feat: more")
        self.push()
        self.assertEqual(self.land(), 0, self.output)
        self.assertEqual(self.on_server()["refs/heads/onslicer"], new)
        self.assertIn("onslicer moved. #5 was not merged.", self.summary)

    def test_a_refused_push_is_red(self):
        with open(os.path.join(self.origin, "hooks/pre-receive"), "w") as file:
            file.write("#!/bin/sh\nexit 1\n")
        os.chmod(os.path.join(self.origin, "hooks/pre-receive"), 0o755)
        self.assertEqual(self.land(), 1, self.output)
        self.assertIn("Is SYNC_TOKEN expired", self.output)
        self.assertIn("refs/heads/" + self.branch, self.on_server())

    def test_without_the_token_nothing_happens(self):
        self.assertEqual(self.land(token=""), 0, self.output)
        self.assertEqual(self.on_server()["refs/heads/onslicer"], self.base)
        self.assertEqual(self.state["statuses"], [])

    def test_land_takes_only_what_judge_writes(self):
        for name, value in {"SHA": "onslicer", "PR": "5; id", "BRANCH": "onslicer"}.items():
            with self.subTest(name):
                env = {"SHA": self.sha, "PR": "5", "BRANCH": self.branch, "SYNC_TOKEN": "t", name: value}
                self.assertEqual(self.script("land", **env), 1, self.output)
                self.assertEqual(self.on_server()["refs/heads/onslicer"], self.base)

    # what follows a merge

    def test_the_build_before_an_update_is_still_released(self):
        self.push(self.sha + ":refs/heads/onslicer")
        self.assertEqual(self.release(self.base, OLD, 5), 0, self.output)
        self.assertEqual(self.latest(), [f"onslicer-v{OLD}-b5"], self.output)

    def test_not_when_more_than_versions_changed_after_it(self):
        for name, files in {"a step": {BUILD: self.bump() + "# x\n"}, "the app": {"src/fork.cpp": "3\n"}}.items():
            with self.subTest(name):
                self.update({BUILD: self.bump(), **files})
                self.push(f"+{self.sha}:refs/heads/onslicer")
                self.assertEqual(self.release(self.base, OLD, 5), 0, self.output)
                self.assertEqual(self.state["releases"], [])
                self.assertIn("later commit that gets its own build", self.output)

    def test_the_dry_run_in_a_pull_request_is_green(self):
        # GitHub tests a merge commit of its own, which is not on onslicer, and gives it no number.
        self.git("checkout", "-q", "--detach", self.base)
        self.git("merge", "-q", "--no-ff", "-m", "Merge", self.sha)
        merge = self.git("rev-parse", "HEAD")
        dist = self.packages(OLD, 0)
        for name in os.listdir(dist):
            os.rename(os.path.join(dist, name), os.path.join(dist, name.replace("-b0-", f"-{merge[:9]}-")))
        self.assertEqual(self.run_script("release.sh", "--dry-run", dist, SHA=merge, VERSION=OLD, BUILD="0"), 0, self.output)
        self.assertIn("passed for 2 of 2 packages", self.output)
        self.assertIn("is not on onslicer", self.output)

    def gate(self, *statuses):
        """The first step of onslicer-ci.yml, for a push."""
        step = re.search(r"        run: \|\n(          skip=.*?)\n\n", workflow("onslicer-ci.yml"), re.S).group(1)
        self.state["answers"][f"{REPO}/commits/{self.sha}/status"] = {
            "statuses": [{"context": context, "state": state} for context, state in statuses]}
        with open(self.state_file, "w") as file:
            json.dump(self.state, file)
        open(self.env["GITHUB_OUTPUT"], "w").close()
        subprocess.run(["bash", "-e", "-c", step], check=True, capture_output=True,
                       env={**self.env, "GITHUB_EVENT_NAME": "push", "SHA": self.sha, "SYNC_PR": "false"})
        with open(self.env["GITHUB_OUTPUT"]) as file:
            return file.read().split()

    def test_what_follows_a_merge(self):
        ours, sync = "onslicer-updates/tested", "onslicer-sync/build"
        for statuses, skip, draft in (
                ([], "false", "false"),
                ([(ours, "success")], "true", "false"),
                ([(ours, "pending")], "false", "true"),
                ([(sync, "success")], "true", "false"),
                ([(sync, "pending")], "false", "false"),
                ([("x/" + ours, "success")], "false", "false")):
            with self.subTest(statuses):
                self.assertEqual(self.gate(*statuses), [f"skip={skip}", f"draft={draft}"])
        self.assertIn("PUBLISH: ${{ !inputs.draft && vars.ONSLICER_PUBLISH || '' }}\n", workflow("onslicer-release.yml"))
        self.assertIn("draft: ${{ needs.gate.outputs.draft == 'true' }}\n", workflow("onslicer-ci.yml"))

    # a job that found no runner

    def retry(self, **facts):
        self.state["calls"] = []
        self.state["branches"] = {self.branch: self.sha}
        self.state["jobs"]["2"][1] = job(MAC, "cancelled", 0, number=1)
        self.state["annotations"]["1"] = [NO_RUNNER]
        self.state["runs"][1] = {**self.run_of(2, "pull_request", self.sha, self.branch, "cancelled"), **facts}
        self.assertEqual(self.run_script("lost-runner.sh", "retry"), 0, self.output)
        return [call[2] for call in self.called("run", "rerun")]

    def test_a_dropped_job_is_tried_again(self):
        self.assertEqual(self.retry(), ["2"], self.output)
        self.assertEqual(self.retry(run_attempt=30), ["2"], self.output)
        self.assertEqual(self.retry(run_attempt=48), [], self.output)
        for name, facts in {"another account": {"actor": {"id": 1}}, "another branch": {"head_branch": "x"},
                            "another repository": {"head_repository": {"full_name": "x/fork"}}}.items():
            with self.subTest(name):
                self.assertEqual(self.retry(**facts), [], self.output)

    # settings in the workflow file

    def test_the_workflow(self):
        text = workflow("onslicer-merge-updates.yml")
        self.assertIn("name: onslicer CI\n", workflow("onslicer-ci.yml"))
        self.assertIn("    workflows: [onslicer CI]\n", text)
        self.assertNotRegex(text, r"\n *(- )?uses:|github\.event|pull_request_target|--force")
        self.assertEqual(text.count("secrets."), 1)
        self.assertGreater(text.index("secrets.SYNC_TOKEN"), text.index("- name: Merge\n"))
        for line in re.findall(r"run: (?:\|\n((?: {10}.*\n)+)|(.*))", text):
            self.assertNotIn("${{", "".join(line))

    def test_the_names_of_the_jobs(self):
        checks, build = workflow("onslicer-checks.yml"), workflow("onslicer-build.yml")
        self.assertIn("    name: Checks\n", workflow("onslicer-ci.yml"))
        for name in ("Fork files and hooks", "Dry run of the release"):
            self.assertIn(f"    name: {name}\n", checks)
        self.assertIn('"name":"macOS arm64"', checks)
        self.assertIn("- name: Windows x64\n", checks)
        self.assertRegex(build, r"\n    name: .*Deps, tests")


if __name__ == "__main__":
    unittest.main()
