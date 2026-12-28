#!/usr/bin/env python3
"""Merges Dependabot's updates of the pinned GitHub Actions. See "Updates of the actions" in FORK.md.

  updates.py judge                          look at every open pull request, say yes or no to
                                            each and why, in the summary of the run. Writes
                                            the first yes to GITHUB_OUTPUT (sha, pr, branch)
  updates.py land                           push the commit SHA of pull request PR to onslicer
                                            and delete its branch BRANCH. Needs SYNC_TOKEN
  updates.py other-changes <old> <new>      the files that differ between two commits in more
                                            than the versions of actions (for release.sh)

SECURITY: land holds a token that may push workflow files. So nothing here runs or checks out
anything from an update: its files are only read out of git and compared, and what is pushed
is the commit that was compared and tested. Nothing comes from the event that started the run.
Names and commits from GitHub have to match a strict pattern before they are used.

No answer from GitHub never counts as a yes. Environment: GH_TOKEN, GITHUB_REPOSITORY.
"""
import base64
import json
import os
import re
import subprocess
import sys
import time

# What happens after a merge. onslicer-ci.yml reads this status of the commit:
#   pending   a build, whose release stays a draft
#   success   no build of its own. The app did not change, and the next build has the update
AFTER_MERGE = "pending"
CONTEXT = "onslicer-updates/tested"

DEPENDABOT = 49699333  # the id of the account. Somebody else could choose a name like it
OWNERS = ("actions", "microsoft")
WORKFLOW = "onslicer-ci.yml"
# Each of these must have ended in success. A check that did not run is "skipped" for GitHub.
JOBS = ("Checks / Fork files and hooks", "Checks / macOS arm64 / Deps, tests, app",
        "Checks / Windows x64 / Deps, tests, app", "Checks / Dry run of the release")
GATES = ("merge-staging", "merge-staging-wip")

SHA = re.compile(r"[0-9a-f]{40}")
BRANCH = re.compile(r"dependabot/github_actions/[A-Za-z0-9][A-Za-z0-9._/-]*")
FILE = re.compile(r"\.github/(workflows/onslicer-[a-z0-9-]+\.yml|actions/onslicer-[a-z0-9-]+/action\.yml)")
USES = re.compile(r"( *(?:- )?uses: )(([\w-]+)/[\w.-]+)((?:/[\w.-]+)*)@([0-9a-f]{40}) # v(\d+)\.(\d+)\.(\d+)")


class No(Exception):
    """Why an update is not merged."""


def run(*command):
    done = subprocess.run(command, capture_output=True)
    if done.returncode:
        print(done.stderr.decode("utf-8", "replace"), file=sys.stderr)
        done.check_returncode()
    return done.stdout


def api(path, query="."):
    return json.loads(run("gh", "api", path, "--jq", f"{query} | tojson"))


def versions(old, new):
    """The (repository, commit, tag) of each new version, when nothing else differs."""
    old, new = old.split(b"\n"), new.split(b"\n")
    if len(old) != len(new):
        raise No("adds or removes lines")
    found = []
    for before, after in zip(old, new):
        if before == after:
            continue
        try:
            before, after = USES.fullmatch(before.decode("ascii")), USES.fullmatch(after.decode("ascii"))
        except UnicodeDecodeError:
            before = None
        if not before or not after:
            raise No("changes a line that is not the version of an action")
        if before.group(1, 2, 4) != after.group(1, 2, 4):
            raise No(f"replaces the action {before[2]}{before[4]} with {after[2]}{after[4]}")
        if after[3] not in OWNERS:
            raise No(f"updates {after[2]}, which is not from {' or '.join(OWNERS)}")
        was, now = [tuple(map(int, line.group(6, 7, 8))) for line in (before, after)]
        if was[0] != now[0]:
            raise No(f"is a major update of {after[2]}")
        if was >= now:
            raise No(f"does not raise the version of {after[2]}")
        found.append((after[2], after[5], "v%d.%d.%d" % now))
    return found


def changes(old, new):
    """(name, what changed) for each file. What changed is a list of versions or a No."""
    fields = run("git", "diff", "--raw", "-z", "--no-renames", "--no-abbrev", old, new).decode("utf-8", "replace").split("\0")
    for entry, name in zip(fields[::2], fields[1::2]):
        mode, new_mode, blob, new_blob, status = entry.lstrip(":").split(" ")
        try:
            if status != "M" or mode != new_mode:
                raise No("adds, deletes or converts a file")
            if not FILE.fullmatch(name):
                raise No("changes a file that is not a workflow of the fork")
            yield name, versions(run("git", "cat-file", "blob", blob), run("git", "cat-file", "blob", new_blob))
        except No as reason:
            yield name, reason


def branches():
    lines = run("git", "ls-remote", "origin", "refs/heads/*").decode().splitlines()
    return {name[len("refs/heads/"):]: sha for sha, name in (line.split("\t") for line in lines)}


def newest_run(query, wanted):
    """The newest run of the full checks that is wanted."""
    runs = api(f"repos/{REPO}/actions/workflows/{WORKFLOW}/runs?{query}&per_page=100", ".workflow_runs")
    return max(filter(wanted, runs), key=lambda one: one["id"], default=None)


def check_gate(heads):
    """No while somebody merges into onslicer."""
    for name in GATES:
        if heads.get(name, heads["onslicer"]) != heads["onslicer"] and \
                api(f"repos/{REPO}/compare/{heads['onslicer']}...{heads[name]}", ".ahead_by") != 0:
            raise No(f"waits: {name} has commits that are not on onslicer yet")
    if any(name.startswith("onslicer-sync/") for name in heads):
        raise No("waits: a sync with upstream is under way")
    # Also a build that lost its Mac: a newer commit would end its tries.
    build = newest_run("branch=onslicer", lambda one: one["event"] != "pull_request" and
                       one["head_branch"] == "onslicer" and one["display_title"] != "Tests only, by hand")
    if not build or build["status"] != "completed" or build["conclusion"] != "success":
        raise No("waits: the newest build of onslicer has not ended green")


def check(pull, heads):
    """Returns the commit to merge, or raises No."""
    head, base = pull["head"], heads["onslicer"]
    sha = head["sha"]
    if (pull["user"] or {}).get("id") != DEPENDABOT:
        raise No("was not opened by Dependabot")
    if (head["repo"] or {}).get("full_name") != REPO:
        raise No("comes from another repository")
    if pull["base"]["ref"] != "onslicer" or pull["draft"]:
        raise No("is a draft or not for onslicer")
    if not BRANCH.fullmatch(head["ref"]) or ".." in head["ref"] or not SHA.fullmatch(sha):
        raise No("has a branch with an unexpected name")

    commit = api(f"repos/{REPO}/commits/{sha}", "{author: .author.id, signed: .commit.verification.verified, parents: [.parents[].sha]}")
    # The checks run on GitHub's merge of the update into onslicer. With this parent, that merge
    # has the same files as the commit itself. It also means one commit, and a push without force.
    if commit["parents"] != [base]:
        raise No("is not one commit on top of onslicer as it is now. Dependabot has to renew it")
    if commit["author"] != DEPENDABOT or commit["signed"] is not True:
        raise No("has a commit that Dependabot did not make")

    run("git", "fetch", "--quiet", "--no-tags", "--depth", "2", "origin", sha)
    wanted = set()
    for name, change in changes(base, sha):
        if isinstance(change, No):
            raise No(f"{change} ({name})")
        wanted.update(change)
    if not wanted:
        raise No("changes nothing")
    for repository, pinned, tag in sorted(wanted):
        if api(f"repos/{repository}/commits/tags/{tag}", ".sha") != pinned:
            raise No(f"pins a commit of {repository} that is not {tag}")

    tests = newest_run(f"event=pull_request&head_sha={sha}", lambda one: one["event"] == "pull_request" and
                       one["head_sha"] == sha and (one["head_repository"] or {}).get("full_name") == REPO)
    if not tests or tests["status"] != "completed":
        raise No("waits for its checks")
    jobs = api(f"repos/{REPO}/actions/runs/{tests['id']}/jobs?filter=latest&per_page=100", ".jobs")
    for name in JOBS:
        results = [job["conclusion"] for job in jobs if job["name"] == name]
        if results != ["success"]:
            raise No(f"is not tested: \"{name}\" is {results[0] if results else 'missing'}")
    if tests["conclusion"] != "success":
        raise No(f"is not tested: the run of its checks ended with {tests['conclusion']}")

    check_gate(heads)
    return sha


def judge():
    try:
        pulls = api(f"repos/{REPO}/pulls?state=open&per_page=100")
        heads = branches() if pulls else {}
    except subprocess.CalledProcessError:
        # Not red: the next start looks again, and a red run would send an email.
        print("::warning::GitHub did not answer. Nothing was looked at.")
        return
    lines, chosen = [], None
    for pull in pulls:
        if pull["head"]["ref"].startswith("onslicer-sync/"):
            continue
        number = int(pull["number"])
        if chosen:
            lines.append(f"- #{number}: not looked at, one at a time")
            continue
        try:
            chosen = number, check(pull, heads), pull["head"]["ref"]
            lines.append(f"- #{number}: **yes**" + ("" if os.environ.get("AUTOMERGE") == "yes" else
                         ", but it is not merged: the repository variable ONSLICER_AUTOMERGE is not \"yes\""))
        except No as reason:
            lines.append(f"- #{number}: no, it {reason}")
        except subprocess.CalledProcessError:
            lines.append(f"- #{number}: no, GitHub did not answer a question about it")
    summary("### Updates of the actions\n\n" + ("\n".join(lines) or "No pull request is open."))
    if chosen:
        with open(os.environ["GITHUB_OUTPUT"], "a") as file:
            file.write("pr=%d\nsha=%s\nbranch=%s\n" % chosen)


def summary(text):
    print(text)
    with open(os.environ.get("GITHUB_STEP_SUMMARY", os.devnull), "a") as file:
        file.write(text + "\n")


def land():
    sha, number, branch = os.environ["SHA"], os.environ["PR"], os.environ["BRANCH"]
    if not (SHA.fullmatch(sha) and re.fullmatch(r"\d+", number) and BRANCH.fullmatch(branch)):
        sys.exit("::error::This is not what judge writes.")
    token = os.environ.get("SYNC_TOKEN", "")
    if not token:
        print("::warning::The secret SYNC_TOKEN is missing.")
        summary("Nothing was merged. The built-in token may not push workflow files, and the secret SYNC_TOKEN is missing.")
        return
    auth = base64.b64encode(f"x-access-token:{token}".encode()).decode()
    print(f"::add-mask::{auth}")
    # In the environment, because other programs can read a command line.
    with_token = {**os.environ, "GIT_CONFIG_COUNT": "1", "GIT_CONFIG_KEY_0": "http.https://github.com/.extraheader",
                  "GIT_CONFIG_VALUE_0": f"AUTHORIZATION: basic {auth}"}

    def push(*what):
        return subprocess.run(["git", "push", "origin", *what], env=with_token).returncode == 0

    # Before the push, because the push starts onslicer-ci.yml.
    run("gh", "api", f"repos/{REPO}/statuses/{sha}", "-f", f"state={AFTER_MERGE}", "-f", f"context={CONTEXT}",
        "-f", "description=An update of the actions. All checks passed in its pull request")
    # No force: if onslicer moved since judge looked, this fails, and the next run looks again.
    if not push(f"{sha}:refs/heads/onslicer"):
        if branches()["onslicer"] != run("git", "rev-parse", f"{sha}^").decode().strip():
            summary(f"onslicer moved. #{number} was not merged.")
            return
        sys.exit(f"::error::#{number} was not merged. Is SYNC_TOKEN expired, or without the Workflows permission?")
    summary(f"#{number} is merged.")
    # Deleting the branch before GitHub noticed the merge would close the pull request as unmerged.
    for _ in range(8):
        if api(f"repos/{REPO}/pulls/{number}", ".merged") is True:
            if branch in branches():
                push("--delete", branch)
            return
        time.sleep(5)
    print(f"::warning::GitHub does not show #{number} as merged yet. Its branch stays.")


def other_changes(old, new):
    for name, change in changes(old, new):
        if isinstance(change, No):
            print(name)


if __name__ == "__main__":
    command, arguments = (sys.argv[1:2] or [""])[0], sys.argv[2:]
    if command == "other-changes" and len(arguments) == 2:
        other_changes(*arguments)
    elif command in ("judge", "land") and not arguments:
        REPO = os.environ["GITHUB_REPOSITORY"]
        {"judge": judge, "land": land}[command]()
    else:
        sys.exit(__doc__)
