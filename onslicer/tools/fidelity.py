#!/usr/bin/env python3
"""Measures what a no-op rewrite of Bambu Studio projects changes.

  fidelity.py run  --tool <onslicer_roundtrip> --mode load-store --work <dir> <project.3mf>...
  fidelity.py diff <before.3mf> <after.3mf>

`run` rewrites every distinct project in a child process with a time limit and prints one table over all
of them, without file names. The details per project go to <work>/<mode>.json. The archives are compared with
the reader below, which shares no code with libslic3r: a comparison of two loaded models would not show what the
first load already dropped.

Needs numpy: uv run --with numpy onslicer/tools/fidelity.py ...

Objects are matched by their order in the build section and parts by their position, because a rewrite may
give out new ids.
"""
import argparse, collections, concurrent.futures, hashlib, json, os, re, subprocess, sys, tempfile, zipfile
import xml.etree.ElementTree as ET
import numpy as np

CORE = "{http://schemas.microsoft.com/3dmanufacturing/core/2015/02}"
PROD = "{http://schemas.microsoft.com/3dmanufacturing/production/2015/06}"
PAINT = ("paint_supports", "paint_seam", "paint_color", "paint_fuzzy_skin")
IDENTITY = [1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0]
TOLERANCE = 1e-4  # mm


def numbers(text, default=None):
    values = [float(x) for x in (text or "").split()]
    return values if len(values) == 12 else list(default or IDENTITY)


def apply(m, p):
    return tuple(m[0 + r] * p[0] + m[3 + r] * p[1] + m[6 + r] * p[2] + m[9 + r] for r in range(3))


def multiply(a, b):
    """a after b, both as 12 numbers column by column"""
    out = []
    for c in range(3):
        v = b[3 * c : 3 * c + 3]
        out += [a[0 + r] * v[0] + a[3 + r] * v[1] + a[6 + r] * v[2] for r in range(3)]
    return out + list(apply(a, b[9:12]))


def apply_all(m, points):
    m = np.asarray(m, float).reshape(4, 3)
    return np.asarray(points, float).reshape(-1, 3) @ m[:3] + m[3]


def close(a, b, tolerance=1e-6):
    return len(a) == len(b) and all(abs(x - y) <= tolerance for x, y in zip(a, b))


def rows(element):
    return {m.get("key"): m.get("value") for m in element.findall("metadata") if m.get("key") is not None}


def canonical(element):
    return (element.tag, tuple(sorted(element.attrib.items())), (element.text or "").strip(), tuple(canonical(c) for c in element))


class Archive:
    def __init__(self, path):
        self.zip = zipfile.ZipFile(path)
        self.names = self.zip.namelist()
        self.root = ET.fromstring(self.zip.read("3D/3dmodel.model"))
        self.metadata = {m.get("name"): (m.text or "") for m in self.root.findall(CORE + "metadata")}
        self.settings = json.loads(self.zip.read("Metadata/project_settings.config"))
        config = ET.fromstring(self.zip.read("Metadata/model_settings.config"))
        self.meshes = {}
        inline = {o.get("id"): o for o in self.root.iter(CORE + "object")}
        by_id = {o.get("id"): o for o in config.findall("object")}
        self.objects, position = [], {}
        for item in self.root.find(CORE + "build"):
            i = item.get("objectid")
            if i not in position:
                position[i] = len(self.objects)
                c = by_id.get(i)
                parts, configs = [], c.findall("part") if c is not None else []
                components = inline[i].findall("%scomponents/%scomponent" % (CORE, CORE))
                for n, k in enumerate(components or [None]):
                    pid = k.get("objectid") if k is not None else i
                    entry = (k.get(PROD + "path") if k is not None else None) or "/3D/3dmodel.model"
                    pc = configs[n] if n < len(configs) and configs[n].get("id") == pid else next((x for x in configs if x.get("id") == pid), None)
                    parts.append({"id": pid, "entry": entry[1:], "matrix": numbers(k.get("transform")) if k is not None else IDENTITY,
                                  "config": pc, "uuid": k.get(PROD + "UUID") if k is not None else None})
                self.objects.append({"id": i, "config": c, "parts": parts, "items": [], "uuid": inline[i].get(PROD + "UUID")})
            self.objects[position[i]]["items"].append({"matrix": numbers(item.get("transform")), "printable": item.get("printable", "1")})
        self.position = position
        self.plates = config.findall("plate")
        self.assemble = {}
        for a in config.findall("assemble/assemble_item"):
            if a.get("object_id") in position:
                key = (position[a.get("object_id")], "part" if a.get("volume_id") else "instance", a.get("volume_id") or a.get("instance_id"))
                self.assemble[key] = numbers(a.get("transform")) + [float(x) for x in (a.get("offset") or "0 0 0").split()]

    def text(self, name):
        return self.zip.read(name) if name in self.names else None

    def mesh(self, part):
        entry = part["entry"]
        if entry not in self.meshes:
            root = self.root if entry == "3D/3dmodel.model" else ET.fromstring(self.zip.read(entry))
            self.meshes[entry] = {}
            for o in root.iter(CORE + "object"):
                m = o.find(CORE + "mesh")
                if m is not None:
                    v = [(float(p.get("x")), float(p.get("y")), float(p.get("z"))) for p in m.find(CORE + "vertices")]
                    t = [dict(p.attrib) for p in m.find(CORE + "triangles")]
                    self.meshes[entry][o.get("id")] = (v, t)
        return self.meshes[entry][part["id"]]


class Report:
    def __init__(self):
        self.fields = collections.OrderedDict()

    def add(self, field, applies=True, details=()):
        details = [str(d) for d in details]
        if applies:
            self.fields.setdefault(field, []).extend(details)

    def dicts(self, field, a, b, same=lambda x, y: x == y):
        out = ["dropped " + str(k) for k in a if k not in b] + ["added " + str(k) for k in b if k not in a]
        out += ["changed " + str(k) for k in a if k in b and not same(a[k], b[k])]
        self.add(field, bool(a) or bool(b), out)


def same_text(a, b):
    """Numbers in a string may be written in another way."""
    if a == b:
        return True
    try:
        x, y = [float(v) for v in re.split(r"[ ,;]+", a.strip("%"))], [float(v) for v in re.split(r"[ ,;]+", b.strip("%"))]
    except (ValueError, AttributeError):
        return False
    return close(x, y)


def entry_kind(name):
    if name.startswith("Auxiliaries/"):
        return "Auxiliaries/.thumbnails/*" if "/.thumbnails/" in name else "Auxiliaries/*"
    return re.sub(r"(?<![0-9a-zA-Z])\d+(?=[._])", "N", name)


def compare(before, after):
    a, b, r = Archive(before), Archive(after), Report()
    for name in a.names:
        kind = "entry " + entry_kind(name)
        r.add(kind, True, ["dropped"] if name not in b.names else [] if a.zip.read(name) == b.zip.read(name) else ["changed"])
    for name in b.names:
        if name not in a.names:
            r.add("entry " + entry_kind(name), True, ["added"])

    r.dicts("model metadata", a.metadata, b.metadata)
    r.add("object count and order", True, [] if [len(o["parts"]) for o in a.objects] == [len(o["parts"]) for o in b.objects] else ["changed"])
    r.add("object ids", True, ["changed" for x, y in zip(a.objects, b.objects) if x["id"] != y["id"]])
    r.add("part ids", True, ["changed" for x, y in zip(a.objects, b.objects) for p, q in zip(x["parts"], y["parts"]) if p["id"] != q["id"]])
    r.add("mesh entry of a part", True, ["changed" for x, y in zip(a.objects, b.objects) for p, q in zip(x["parts"], y["parts"]) if p["entry"] != q["entry"]])
    for x, y in zip(a.objects, b.objects):
        if x["config"] is None or y["config"] is None:
            r.add("object settings", True, [] if x["config"] is y["config"] else ["object row missing"])
            continue
        r.dicts("object settings", rows(x["config"]), rows(y["config"]), same_text)
        r.add("instance count", True, [] if len(x["items"]) == len(y["items"]) else ["changed"])
        r.add("printable flag", True, ["changed" for i, j in zip(x["items"], y["items"]) if i["printable"] != j["printable"]])
        r.add("split of the position between part and instance", True, ["changed" for i, j in zip(x["items"], y["items"]) if not close(i["matrix"], j["matrix"], TOLERANCE)][:1])
        for p, q in zip(x["parts"], y["parts"]):
            pc, qc = p["config"], q["config"]
            if pc is not None and qc is not None:
                pr, qr = rows(pc), rows(qc)
                own = lambda d: {k: v for k, v in d.items() if k != "matrix" and not k.startswith("source_")}
                source = lambda d: {k: v for k, v in d.items() if k.startswith("source_")}
                r.dicts("part settings and name", own(pr), own(qr), same_text)
                r.dicts("part source reference", source(pr), source(qr), same_text)
                r.add("part type", True, [] if pc.get("subtype") == qc.get("subtype") else ["changed"])
                r.add("part guid", True, [] if pc.get("uuid") == qc.get("uuid") else ["added" if pc.get("uuid") is None else "changed"])
                same = close([float(v) for v in pr.get("matrix", "").split()], [float(v) for v in qr.get("matrix", "").split()], TOLERANCE)
                r.add("part matrix row (not read back)", "matrix" in pr, [] if same else ["changed"])
                extra = lambda e: sorted(canonical(c) for c in e if c.tag not in ("metadata", "mesh_stat"))
                r.add("text and shape data of a part", bool(extra(pc)), [] if extra(pc) == extra(qc) else ["changed"])
            (va, ta), (vb, tb) = a.mesh(p), b.mesh(q)
            corners = lambda t: [(d["v1"], d["v2"], d["v3"]) for d in t]
            r.add("mesh topology and order", True, [] if len(va) == len(vb) and corners(ta) == corners(tb) else ["changed"])
            r.add("vertex bytes", True, [] if va == vb else ["changed"])
            worst = 0.0
            for i, j in zip(x["items"], y["items"]):
                m, n = multiply(i["matrix"], p["matrix"]), multiply(j["matrix"], q["matrix"])
                count = min(len(va), len(vb))
                if count:
                    worst = max(worst, float(np.abs(apply_all(m, va[:count]) - apply_all(n, vb[:count])).max()))
            r.worst = max(getattr(r, "worst", 0.0), worst)
            r.add("world position of vertices (over %g mm)" % TOLERANCE, True, ["moved %.3g" % worst] if worst > TOLERANCE else [])
            for name in PAINT + ("face_property",):
                pa, pb = [d.get(name) for d in ta], [d.get(name) for d in tb]
                r.add(name, any(pa) or any(pb), [] if pa == pb else ["dropped" if not any(pb) else "changed"])

    r.add("plate count", True, [] if len(a.plates) == len(b.plates) else ["changed"])
    for x, y in zip(a.plates, b.plates):
        r.dicts("plate settings", rows(x), rows(y), same_text)
        inst = lambda z, p: {(z.position.get(rows(m)["object_id"], -1), rows(m)["instance_id"]): rows(m).get("identify_id") for m in p.findall("model_instance")}
        ia, ib = inst(a, x), inst(b, y)
        r.dicts("plate membership", dict.fromkeys(ia), dict.fromkeys(ib))
        r.add("identify_id of instances", bool(ia), ["changed" for k in ia if k in ib and ia[k] != ib[k]])
    r.dicts("assembly view positions", a.assemble, b.assemble, lambda u, v: close(u, v, TOLERANCE))
    r.fields["assembly view positions"] = [re.sub(r"\(\d+, '(\w+)', '\d+'\)", r"\1", d) for d in r.fields.get("assembly view positions", [])]

    text = a.text("Metadata/cut_information.xml")
    real_cut = bool(text) and re.search(rb'<cut_id id="[1-9]', text) is not None
    for field, name in (("cut information", "Metadata/cut_information.xml"), ("layer ranges", "Metadata/layer_config_ranges.xml"),
                        ("custom gcode per layer", "Metadata/custom_gcode_per_layer.xml"), ("slice information", "Metadata/slice_info.config")):
        x, y = a.text(name), b.text(name)
        if x:
            r.add(field + (" (cut projects)" if real_cut and field.startswith("cut") else ""), True,
                  ["dropped"] if not y else [] if canonical(ET.fromstring(x)) == canonical(ET.fromstring(y)) else ["changed"])
    for field, name in (("layer heights", "Metadata/layer_heights_profile.txt"), ("brim ears", "Metadata/brim_ear_points.txt")):
        x, y = a.text(name), b.text(name)
        if x:
            r.add(field, True, ["dropped"] if not y else [] if x.split() == y.split() else ["changed"])
    r.dicts("project settings", a.settings, b.settings)
    for name in a.names:
        if re.match(r"Metadata/(process|filament|machine|print)_setting", name):
            r.dicts("embedded presets", json.loads(a.zip.read(name)), json.loads(b.zip.read(name)) if name in b.names else {})
    return r


def table(reports, failures):
    lines = ["| what | projects that have it | unchanged | changed | most common changes (projects) |", "|---|---|---|---|---|"]
    fields = collections.OrderedDict((f, None) for r in reports for f in r.fields)
    for f in sorted(fields, key=lambda f: (f.startswith("entry "),)):
        have = [r for r in reports if f in r.fields]
        bad = [r for r in have if r.fields[f]]
        kinds = collections.Counter(re.sub(r"moved .*", "moved", d) for r in bad for d in set(r.fields[f]))
        lines.append("| %s | %d | %d | %d | %s |" % (f, len(have), len(have) - len(bad), len(bad), ", ".join("%s (%d)" % k for k in kinds.most_common(12))))
    lines.append("")
    lines.append("projects compared: %d, failed: %d, largest move of a vertex: %.3g mm" % (len(reports), len(failures), max([getattr(r, "worst", 0) for r in reports] or [0])))
    lines += ["failed: " + f for f in failures]
    return "\n".join(lines)


def check(job):
    tool, mode, work, timeout, path, digest = job
    out = os.path.join(work, "%s-%s.3mf" % (mode, digest))
    with tempfile.TemporaryDirectory(dir=work) as scratch:
        try:
            p = subprocess.run([tool, mode, path, out, scratch], capture_output=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            return path, digest, None, "timeout"
    if p.returncode != 0:
        return path, digest, None, "exit %d %s" % (p.returncode, p.stderr.decode(errors="replace").strip()[-200:])
    return path, digest, compare(path, out), p.stdout.decode(errors="replace").strip()[-300:]


def run(args):
    os.makedirs(args.work, exist_ok=True)
    seen, jobs = set(), []
    for path in args.projects:
        with open(path, "rb") as f:
            digest = hashlib.sha256(f.read()).hexdigest()[:12]
        if digest not in seen and "Metadata/project_settings.config" in zipfile.ZipFile(path).namelist():
            seen.add(digest)
            jobs.append((args.tool, args.mode, args.work, args.timeout, path, digest))
    # The largest files first, so that none of them is left over at the end.
    jobs.sort(key=lambda j: -os.path.getsize(j[4]))
    reports, failures, details = [], [], {}
    with concurrent.futures.ProcessPoolExecutor(args.jobs) as pool:
        for path, digest, r, message in pool.map(check, jobs):
            if r is None:
                failures.append(digest + " " + message)
                continue
            reports.append(r)
            details[digest] = {"path": path, "worst": getattr(r, "worst", 0), "tool": message, "fields": {k: v for k, v in r.fields.items() if v}}
    with open(os.path.join(args.work, args.mode + ".json"), "w") as f:
        json.dump(details, f, indent=1)
    print(table(reports, failures))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    p = commands.add_parser("run")
    p.add_argument("--tool", required=True)
    p.add_argument("--mode", default="load-store")
    p.add_argument("--work", required=True)
    p.add_argument("--timeout", type=float, default=120)
    p.add_argument("--jobs", type=int, default=8)
    p.add_argument("projects", nargs="+")
    p = commands.add_parser("diff")
    p.add_argument("before")
    p.add_argument("after")
    args = parser.parse_args()
    if args.command == "run":
        return run(args)
    r = compare(args.before, args.after)
    changed = {k: v for k, v in r.fields.items() if v}
    print(json.dumps(changed, indent=1))
    return 1 if changed else 0


if __name__ == "__main__":
    sys.exit(main())
