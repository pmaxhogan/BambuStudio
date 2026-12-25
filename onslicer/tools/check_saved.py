"""Did Bambu Studio keep our files when it saved a project?

    python3 check_saved.py <saved copy> [<project it was copied from>]

Prints "same", "changed", "missing" or "new" for each entry below Auxiliaries/ and for our metadata. Without a second
project it compares with tests/onslicer/project/sample/split-not-recorded.3mf. Exit code: 0 when nothing is lost,
1 when something is, 2 when the copy was never saved or is not a project. Changes nothing.
"""
import html, os, re, sys, zipfile

SAMPLE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../tests/onslicer/project/sample/split-not-recorded.3mf")


def read(path):
    with zipfile.ZipFile(path) as z:
        files = {n: z.read(n) for n in z.namelist() if n.startswith("Auxiliaries/") and not n.endswith("/")}
        model = z.read("3D/3dmodel.model").decode("utf-8")
    found = {k: html.unescape(v) for k, v in re.findall(r'<metadata name="([^"]+)">([^<]*)</metadata>', model)}
    return files, {k: v for k, v in found.items() if k.startswith("Onslicer")}, found.get("Application", "?")


def state(before, after):
    return "new" if before is None else "missing" if after is None else "same" if before == after else "changed"


def main():
    if len(sys.argv) not in (2, 3):
        print(__doc__)
        return 2
    copy, original = sys.argv[1], sys.argv[2] if len(sys.argv) == 3 else SAMPLE
    try:
        with open(copy, "rb") as a, open(original, "rb") as b:
            if a.read() == b.read():
                print("NOT SAVED: the copy is still the same file as the original. Save it in Bambu Studio first.")
                return 2
        (files, data, _), (saved_files, saved_data, app) = read(original), read(copy)
    except (OSError, KeyError, UnicodeDecodeError, zipfile.BadZipFile) as e:
        print("cannot read a project:", e)
        return 2
    print("saved by", app)
    lost = 0
    for before, after, kind in ((files, saved_files, ""), (data, saved_data, "metadata ")):
        for name in sorted(set(before) | set(after)):
            is_now = state(before.get(name), after.get(name))
            lost += is_now in ("changed", "missing")
            print("%-8s %s%s" % (is_now, kind, name))
    print("RESULT", "everything is there" if lost == 0 else "%d lost" % lost)
    return 1 if lost else 0


if __name__ == "__main__":
    sys.exit(main())
