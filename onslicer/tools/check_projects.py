#!/usr/bin/env python3
"""Checks `onslicer-cli update`, `create` and `strip` on real projects, which stay on this computer.

  ONSLICER_CORPUS=<folder>[:<folder>...] check_projects.py --tool <onslicer-cli> --work <dir> [--official <binary in a copy of the app>]

Every distinct uncut mesh of every project gets a new mesh file, in three ways:
  same   the mesh that it has already. The result must mean the same in every detail.
  grow   half of the mesh moves away from the other half. The other half must keep its place on the plate and in the
         assembly view, and nothing but the changed parts may differ. The old mesh file is given.
  create a new project with the settings of this one and two parts, one of them twice. Every setting must have the
         same bytes, and the parts must stand on their plate.
  strip  links, a mesh file and a record are added to a copy and removed again. Every entry must have its old bytes.
  guess  the same as grow without the old mesh file. Here a refusal is a good answer ("split-part" for a body that the
         app split off a mesh), and so is a part that was placed by the
         wrong half when the project does not say where the part was ("center-from-geometry").
Needs numpy: uv run --with numpy onslicer/tools/check_projects.py ...
The results are read by fidelity.py, which shares no code with the tool. With --official the app itself also loads
each result, without a window, with its own settings folder and a time limit. It has to be a copy: an installed app is
never used for tests.
"""
import argparse, collections, concurrent.futures, glob, hashlib, json, os, struct, subprocess, sys, zipfile
import numpy as np
import fidelity

MODES = "same,grow,guess,create,strip"
STEP = 3.0  # mm, less on small parts
# What may differ in the comparison by index, because a mesh file has no vertex order.
BY_INDEX = ("mesh topology and order", "vertex bytes", "world position of vertices")
WRITTEN = ("entry 3D/3dmodel.model", "entry 3D/Objects/", "entry Metadata/model_settings.config", "part source reference")
GROWN = ("assembly view positions", "part matrix row", "brim ears", "entry Metadata/brim_ear_points.txt", "split of the position")


def offset(part):
    r = fidelity.rows(part["config"]) if part["config"] is not None else {}
    keys = ["source_offset_" + a for a in "xyz"]
    return [float(r[k]) for k in keys] if all(k in r for k in keys) else None


def corners(archive, part):
    """triangle, corner, axis"""
    key = (part["entry"], part["id"])
    if key not in archive.corners:
        v, t = archive.mesh(part)
        index = np.array([(int(d["v1"]), int(d["v2"]), int(d["v3"])) for d in t], int).reshape(-1, 3)
        archive.corners[key] = np.array(v, float).reshape(-1, 3)[index]
    return archive.corners[key]


def write_stl(path, triangles):
    rows = np.zeros(len(triangles), np.dtype([("normal", "<f4", 3), ("corners", "<f4", (3, 3)), ("extra", "<u2")]))
    rows["corners"] = triangles
    with open(path, "wb") as f:
        f.write(b"\0" * 80 + struct.pack("<I", len(rows)) + rows.tobytes())


def solid(t):
    """Without triangles that have two equal corners: an STL reader drops them."""
    same = lambda i, j: (t[:, i] == t[:, j]).all(axis=1)
    return t[~(same(0, 1) | same(1, 2) | same(2, 0))]


def assembly_matrix(archive, o, i, p, part):
    instance, own = archive.assemble.get((o, "instance", str(i))), archive.assemble.get((o, "part", str(p)))
    return instance and fidelity.multiply(instance[:12], own[:12] if own else part["matrix"])


def app_problems(official, folder, project):
    """The app loads the project and writes it again."""
    app = os.path.join(folder, "app")
    os.makedirs(app + "/tmp", exist_ok=True)
    for old in glob.glob(app + "/app.3mf"):
        os.remove(old)
    try:
        r = subprocess.run([official, "--datadir", app + "/data", "--debug", "1", "--outputdir", app, "--export-3mf", "app.3mf", project],
                           env=dict(os.environ, TMPDIR=app + "/tmp/"), capture_output=True, timeout=60)
    except subprocess.TimeoutExpired:
        return ["official app: timeout"]
    if r.returncode != 0:
        return ["official app: exit %d" % r.returncode]
    fields = fidelity.compare(project, app + "/app.3mf").fields
    return ["official app changed: " + f for f in ("object count and order", "instance count", "part type", "plate membership", "world position of vertices (over 0.0001 mm)") if fields.get(f)]


def wedge(x, y, z):
    p = [(3, 5, 7), (3 + x, 5, 7), (3, 5 + y, 7), (3, 5, 7 + z)]
    return np.array([(p[0], p[2], p[1]), (p[0], p[1], p[3]), (p[0], p[3], p[2]), (p[1], p[2], p[3])], float)


def check_create(tool, official, folder, template, digest):
    names = [os.path.join(folder, n) for n in ("one.stl", "two.stl")]
    write_stl(names[0], wedge(30, 20, 10))
    write_stl(names[1], wedge(12, 25, 8))
    out = os.path.join(folder, "out.3mf")
    if os.path.exists(out):
        os.remove(out)
    r = subprocess.run([tool, "create", out, "--template", template, "--mesh", names[0], "--mesh", names[1] + "*2"], capture_output=True, timeout=300)
    try:
        result = json.loads(r.stdout)
    except ValueError:
        return digest, "crash %d" % r.returncode, {}, []
    findings = collections.Counter(f["code"] for f in result.get("findings", []))
    if result["status"] != "written":
        return digest, result["status"] + " " + result.get("error", ""), findings, []
    problems, before, after = [], zipfile.ZipFile(template), fidelity.Archive(out)
    after.corners = {}
    if before.read("Metadata/project_settings.config") != zipfile.ZipFile(out).read("Metadata/project_settings.config"):
        problems.append("settings differ")
    if [len(o["items"]) for o in after.objects] != [1, 2]:
        problems.append("other parts")
    for obj in after.objects:
        for item in obj["items"]:
            low = fidelity.apply_all(fidelity.multiply(item["matrix"], obj["parts"][0]["matrix"]), corners(after, obj["parts"][0]).reshape(-1, 3))[:, 2].min()
            if abs(low) > 1e-3:
                problems.append("a part is %.3g mm above the plate" % low)
    return digest, "written", findings, problems + (app_problems(official, folder, out) if official else [])


def check_strip(tool, official, folder, project, digest):
    full, out, link, mesh = [os.path.join(folder, n) for n in ("full.3mf", "out.3mf", "link.json", "mesh.stl")]
    for old in (full, out):
        if os.path.exists(old):
            os.remove(old)
    with open(link, "w") as f:
        json.dump({"schema": "onslicer.link/1", "project_id": "p_1", "links": []}, f)
    write_stl(mesh, wedge(30, 20, 10))
    add = ["--link-data", link, "--auxiliary", "Onshape/src/l_0.stl=" + mesh, "--auxiliary", ".recut/src-0.stl=" + mesh, "--metadata", "OnslicerRecut={}", "--output", full]
    outcomes = []
    for args in (["update", project] + add, ["strip", full, "--output", out]):
        r = subprocess.run([tool] + args + ["--temp-dir", folder], capture_output=True, timeout=300)
        try:
            outcomes.append(json.loads(r.stdout))
        except ValueError:
            return digest, "crash %d" % r.returncode, {}, []
        if outcomes[-1]["status"] != "written":
            return digest, args[0] + " " + outcomes[-1]["status"] + " " + outcomes[-1].get("error", ""), {}, []
    problems, before, after = [], zipfile.ZipFile(project), zipfile.ZipFile(out)
    if len(outcomes[1]["removed"]["entries"]) != 3 or len(outcomes[1]["removed"]["metadata"]) != 2:
        problems.append("removed something else")
    if before.namelist() != after.namelist():
        problems.append("other entries")
    else:
        problems += ["entry differs: " + os.path.dirname(n) for n in before.namelist() if before.read(n) != after.read(n)]
    # The app does not export a sliced file without any object, changed or not.
    loads = official and b"<item " in before.read("3D/3dmodel.model")
    return digest, "written", {}, problems + (app_problems(official, folder, out) if loads else [])


def check(job):
    tool, official, work, mode, path, digest = job
    folder = os.path.join(work, digest + "-" + mode)
    os.makedirs(folder, exist_ok=True)
    if mode == "create":
        return check_create(tool, official, folder, path, digest)
    if mode == "strip":
        return check_strip(tool, official, folder, path, digest)
    before = fidelity.Archive(path)
    before.corners = {}
    text = before.text("Metadata/cut_information.xml") or b"<objects/>"
    cut = {int(o.get("id")) - 1 for o in fidelity.ET.fromstring(text) for c in o.findall("cut_id") if c.get("id") not in ("0", str(2**64 - 1))}
    meshes, args = {}, []
    for o, obj in enumerate(before.objects):
        for p, part in enumerate(obj["parts"]):
            meshes.setdefault((part["entry"], part["id"]), []).append((o, p))
    used = {}
    for key, users in meshes.items():
        if any(o in cut for o, _ in users) or any(before.objects[o]["parts"][p]["config"] is None for o, p in users):
            continue
        o, p = users[0]
        part = before.objects[o]["parts"][p]
        at = offset(part) or [11.0, -7.0, 5.0]
        triangles = corners(before, part)
        low, high = triangles[:, :, 0].min(), triangles[:, :, 0].max()
        middle, step = (low + high) / 2, 0 if mode == "same" else min(STEP, (high - low) / 10)
        move = lambda s: triangles + at + np.where(triangles[:, :, :1] > middle, s, 0) * [1, 0, 0]
        name = os.path.join(folder, "mesh_%d.stl" % len(used))
        write_stl(name, move(step))
        used[key] = (triangles, middle)
        args += ["--part", "part:%s/%d=%s" % (before.objects[o]["id"], p, name)]
        if mode == "grow":
            write_stl(name + ".old.stl", move(0))
            args += ["--old-part", "part:%s/%d=%s.old.stl" % (before.objects[o]["id"], p, name)]
    if not args:
        return digest, "nothing to change", {}, []
    out = os.path.join(folder, "out.3mf")
    if os.path.exists(out):
        os.remove(out)
    args += ["--output", out, "--set", "paint=keep", "--set", "embed_sources=false", "--when-moved", "follow"]
    args += ["--rewrite-unchanged"] if mode == "same" else []
    r = subprocess.run([tool, "update", path] + args + ["--temp-dir", folder], capture_output=True, timeout=300)
    try:
        result = json.loads(r.stdout)
    except ValueError:
        return digest, "crash %d" % r.returncode, {}, []
    findings = collections.Counter(f["code"] for f in result.get("findings", []))
    if result["status"] != "written":
        refused = sorted({f["code"] for f in result.get("findings", []) if f["level"] == "refuse"})
        return digest, result["status"] + " " + (result.get("error") or ",".join(refused)), findings, []

    problems = []
    after = fidelity.Archive(out)
    after.corners = {}
    allowed = BY_INDEX + WRITTEN + (GROWN if mode != "same" else ())
    for field, changes in fidelity.compare(path, out).fields.items():
        if changes and not field.startswith(allowed) and not (field in fidelity.PAINT + ("face_property",)):
            problems.append("%s: %s" % (field, changes[0]))
    worst = worst_assembled = 0.0
    for o, (x, y) in enumerate(zip(before.objects, after.objects)):
        for i, (m, n) in enumerate(zip(x["items"], y["items"])):
            raised = None
            for index, (p, q) in enumerate(zip(x["parts"], y["parts"])):
                old, new = corners(before, p), corners(after, q)
                changed = used.get((p["entry"], p["id"]))
                if changed and len(old) != len(new):
                    old = solid(old)
                if len(old) != len(new):
                    problems.append("triangles %d -> %d" % (len(old), len(new)))
                    continue
                a, b = fidelity.multiply(m["matrix"], p["matrix"]), fidelity.multiply(n["matrix"], q["matrix"])
                assembled = [assembly_matrix(z, o, i, index, r) for z, r in ((before, p), (after, q))]
                stays = old.reshape(-1, 3)[:, 0] <= changed[1] if changed and mode != "same" else np.ones(old.size // 3, bool)
                if not stays.any():
                    continue
                moved = (fidelity.apply_all(b, new) - fidelity.apply_all(a, old))[stays]
                # A part that grew downwards is lifted back to the bed as a whole.
                if raised is None:
                    raised = moved[0][2] if mode != "same" else 0.0
                worst = max(worst, np.abs(moved - [0, 0, raised]).max())
                if all(assembled):
                    worst_assembled = max(worst_assembled, np.abs(fidelity.apply_all(assembled[1], new) - fidelity.apply_all(assembled[0], old))[stays].max())
    if worst_assembled > 1e-3:
        problems.append("a vertex moved by %.3g mm in the assembly view" % worst_assembled)
    if worst > 1e-3:
        problems.append("a vertex moved by %.3g mm" % worst)
    if mode == "same":
        for name in fidelity.PAINT:
            count = lambda archive: sum(1 for obj in archive.objects for p in obj["parts"] for d in archive.mesh(p)[1] if d.get(name))
            if (count(before) == 0) != (count(after) == 0):
                problems.append(name + " lost")
    if official:
        problems += app_problems(official, folder, out)
    # Without the old mesh and without a position in the project nobody can know which half stood still.
    if mode == "guess" and findings["center-from-geometry"]:
        problems = [p for p in problems if not p.startswith("a vertex moved")]
    return digest, "written, worst %.2g mm" % worst, findings, problems


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--tool", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--official")
    parser.add_argument("--jobs", type=int, default=6)
    parser.add_argument("--modes", default=MODES)
    args = parser.parse_args()
    unknown = set(args.modes.split(",")) - set(MODES.split(","))
    if unknown:
        parser.error("no such mode: " + ", ".join(sorted(unknown)))
    if args.official and os.path.realpath(args.official).startswith("/Applications/"):
        parser.error("--official takes a copy of the app, not the installed one")
    jobs, seen = [], set()
    for folder in filter(None, os.environ.get("ONSLICER_CORPUS", "").split(os.pathsep)):
        for path in sorted(glob.glob(os.path.join(folder, "**", "*.3mf"), recursive=True)):
            with open(path, "rb") as f:
                digest = hashlib.sha256(f.read()).hexdigest()[:12]
            if digest not in seen and zipfile.is_zipfile(path) and "Metadata/project_settings.config" in zipfile.ZipFile(path).namelist():
                seen.add(digest)
                jobs += [(args.tool, args.official, args.work, mode, path, digest) for mode in args.modes.split(",")]
    if not jobs:
        sys.exit("ONSLICER_CORPUS names no folder with projects")
    jobs.sort(key=lambda j: -os.path.getsize(j[4]))
    totals, failed = collections.defaultdict(collections.Counter), 0
    with concurrent.futures.ProcessPoolExecutor(args.jobs) as pool:
        for job, (digest, outcome, findings, problems) in zip(jobs, pool.map(check, jobs)):
            totals[job[3]][outcome.split(",")[0]] += 1
            for code, n in findings.items():
                totals[job[3] + " findings (projects)"][code] += 1
            if problems or not outcome.startswith(("written", "nothing") + (("refused center-unverified", "refused split-part") if job[3] == "guess" else ())):
                failed += 1
                print(digest, job[3], outcome, problems)
    for name in sorted(totals):
        print(name, dict(totals[name]))
    print("projects: %d, runs with a problem: %d" % (len(seen), failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
