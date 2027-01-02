#!/usr/bin/env python3
"""Stands in for gh in test_release_ci.py: answers from a JSON file and writes changes there.

It knows only the calls that the scripts in onslicer/ci make. Any other call fails, so a new
one shows up as a failed test. Every call is logged in state["calls"].
"""
import hashlib
import json
import os
import subprocess
import sys

path = os.environ["FAKE_GH_STATE"]
with open(path) as file:
    state = json.load(file)
args = sys.argv[1:]
state["calls"].append(args)


def done(code=0):
    with open(path, "w") as file:
        json.dump(state, file)
    sys.exit(code)


def fail(text):
    print(text, file=sys.stderr)
    done(1)


def options(names, flags=()):
    """The values of --name value (a list for each), and the arguments that belong to none."""
    found, rest, i = {name: [] for name in names}, [], 0
    while i < len(args):
        name = args[i]
        if name in found:
            found[name].append(args[i + 1])
            i += 1
        elif name not in flags:
            rest.append(name)
        i += 1
    return found, rest


def answer(value, query):
    if query:
        run = subprocess.run(["jq", "-r", query], input=json.dumps(value), text=True, capture_output=True)
        if run.returncode:
            fail(run.stderr)
        sys.stdout.write(run.stdout)
    else:
        print(json.dumps(value))


for broken in state.get("broken", []):
    if broken in " ".join(args):
        if "error_body" in state:  # gh prints the text of an API error to stdout
            print(state["error_body"])
        fail("gh: Server Error (HTTP 502)")

for name, left in state.get("break_after", {}).items():
    if any(name in arg for arg in args):
        state["break_after"][name] = left - 1
        if left == 0:  # this one call fails, the later ones work again
            fail("gh: Server Error (HTTP 502)")

opts, rest = options(
    ["--jq", "--repo", "--json", "--title", "--body", "--label", "--add-label", "--remove-label", "--assignee", "--color",
     "--description", "--limit", "--state", "--target", "--notes-file", "--dir", "--reason", "--comment", "--base",
     "--head", "-f", "--reviewer", "--pattern"],
    ["--paginate", "--silent", "--force", "--draft", "--yes", "--failed"],
)
jq = (opts["--jq"] or [""])[0]
what = rest[:2]

if rest[0] == "api":
    url = rest[1].split("?")[0]
    query = rest[1].partition("?")[2]
    parts = url.split("/")[3:]  # without repos/<owner>/<name>
    if parts[:1] == ["issues"] and parts[2:] == ["events"]:
        # Newest first: GitHub's documentation names no order.
        answer([i for i in state["issues"] if str(i["number"]) == parts[1]][0].get("events", [])[::-1], jq)
    elif parts[:1] == ["issues"]:
        answer([i for i in state["issues"] if "labels=" not in query or
                query.split("labels=")[1].split("&")[0] in [l["name"] for l in i["labels"]]], jq)
    elif parts == ["releases", "latest"]:
        public = [r for r in state["releases"] if not r["draft"] and r.get("latest")]
        if not public:
            fail("gh: Not Found (HTTP 404)")
        answer({"tag_name": public[-1]["tag"]}, jq)
    elif parts[:1] == ["pulls"]:
        answer(state["pulls"][0] if parts[1:] else state["pulls"], jq)
    elif parts[:1] in (["commits"], ["compare"]):
        # With owner and name: the same tag can be another commit in another repository.
        name = "/".join(url.split("/")[1:3] + parts)
        if name not in state["answers"]:
            fail("gh: Not Found (HTTP 404)")
        answer(state["answers"][name], jq)
    elif parts[:1] == ["statuses"]:
        state["statuses"].insert(0, dict([f.split("=", 1) for f in opts["-f"]], sha=parts[1]))
    elif parts[:1] == ["branches"]:
        answer({"commit": {"sha": state["branches"].get("/".join(parts[1:]), "")}}, jq)
    elif parts[:1] == ["check-runs"]:
        answer([{"message": m} for m in state["annotations"].get(parts[1], [])], jq)
    elif parts == ["actions", "workflows"]:
        answer({"workflows": state["workflows"]}, jq)
    elif parts[:2] == ["actions", "workflows"]:
        runs = [r for r in state["runs"] if r["path"].endswith(parts[2])]
        for want in query.split("&"):
            if want.startswith("branch="):
                runs = [r for r in runs if r["head_branch"] == want[7:]]
        answer({"workflow_runs": runs}, jq)
        state["hooks"] = state.get("hooks", {})
        for run in state["hooks"].pop("after-runs", []):  # something that happens right after the list was read
            state["runs"].append(run)
    elif parts[:2] == ["actions", "runs"] and "jobs" in parts:
        answer({"jobs": state["jobs"].get(parts[2], [])}, jq)
    elif parts[:2] == ["actions", "runs"]:
        answer([r for r in state["runs"] if str(r["id"]) == parts[2]][0], jq)
    else:
        fail(f"fake-gh: unknown {rest}")
elif what[0] == "release":
    found = [r for r in state["releases"] if len(rest) > 2 and r["tag"] == rest[2]]
    if what[1] == "list":
        answer([{"tagName": r["tag"], "isDraft": r["draft"]} for r in state["releases"]], jq)
    elif what[1] == "create":
        assets = []
        for name in rest[3:]:
            with open(name, "rb") as file:
                data = file.read()
            folder = os.path.join(os.path.dirname(path), "stored", rest[2])
            os.makedirs(folder, exist_ok=True)
            with open(os.path.join(folder, os.path.basename(name)), "wb") as file:
                file.write(data)
            assets.append({"name": os.path.basename(name), "size": len(data),
                           "digest": "sha256:" + hashlib.sha256(data).hexdigest()})
        state["releases"].append({"tag": rest[2], "draft": "--draft" in args, "assets": assets,
                                  "target": (opts["--target"] or ["onslicer"])[0]})
    elif not found:
        fail("release not found")
    elif what[1] == "view":
        answer({"isDraft": found[0]["draft"], "assets": found[0]["assets"]}, jq)
    elif what[1] == "delete":
        state["releases"].remove(found[0])
    elif what[1] == "download":
        folder = os.path.join(os.path.dirname(path), "stored", rest[2])
        for name in [n for n in os.listdir(folder) if n in (opts["--pattern"] or [n])]:
            with open(os.path.join(folder, name), "rb") as file, open(os.path.join(opts["--dir"][0], name), "wb") as to:
                to.write(file.read())
    elif what[1] == "edit":
        for target in opts["--target"]:
            found[0]["target"] = target
        for flag in rest[3:]:
            if flag == "--draft=false":
                found[0]["draft"] = False
            elif flag.startswith("--latest="):
                if flag == "--latest=true":
                    for release in state["releases"]:
                        release["latest"] = False
                found[0]["latest"] = flag == "--latest=true"
    else:
        fail(f"fake-gh: unknown {rest}")
elif what[0] == "issue":
    if what[1] == "create":
        number = 100 + len(state["issues"])
        state["issues"].append({"number": number, "state": "open", "title": opts["--title"][0], "body": opts["--body"][0],
                                "user": {"login": "github-actions[bot]"}, "labels": [{"name": l} for l in opts["--label"]],
                                "comments": 0})
        print(f"https://github.com/x/y/issues/{number}")
    elif what[1] == "list":
        answer([i for i in state["issues"] if i["state"] == "open" and
                opts["--label"][0] in [l["name"] for l in i["labels"]]], jq)
    else:
        issue = [i for i in state["issues"] if str(i["number"]) == rest[2]][0]
        if what[1] == "view":
            answer(issue, jq)
        elif what[1] == "close":
            issue["state"] = "closed"
        elif what[1] == "reopen":
            issue["state"] = "open"
        elif what[1] == "comment":
            issue["comments"] += 1
        elif what[1] == "edit":
            for body in opts["--body"]:
                issue["body"] = body
            # Like GitHub: a label that is there already makes no event.
            before = [l["name"] for l in issue["labels"]]
            issue["labels"] = [l for l in issue["labels"] if l["name"] not in opts["--remove-label"]]
            for name in opts["--add-label"]:
                if name not in before:
                    issue["labels"].append({"name": name})
                    issue.setdefault("events", []).append(
                        {"id": 1000 + len(issue.get("events", [])), "event": "labeled", "label": {"name": name},
                         "actor": {"login": "github-actions[bot]"}})
        else:
            fail(f"fake-gh: unknown {rest}")
elif what[0] == "pr":
    pull = state["pr"]
    if what[1] == "view":
        answer(pull, jq)
    elif what[1] == "list":
        answer([pull], jq)
    elif what[1] != "edit":
        fail(f"fake-gh: unknown {rest}")
elif what == ["run", "rerun"] or what == ["run", "cancel"]:
    pass
elif what == ["label", "create"]:
    pass
elif what[0] == "workflow" and what[1] in ("run", "disable"):
    pass
elif what == ["workflow", "list"]:
    answer(state["workflows"], jq)
else:
    fail(f"fake-gh: unknown {rest}")
done()
