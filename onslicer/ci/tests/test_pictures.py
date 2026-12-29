#!/usr/bin/env python3
"""Tests of pictures.py, which keeps the official app's mark out of the packages.

  python3 onslicer/ci/tests/test_pictures.py
"""
import base64
import hashlib
import os
import plistlib
import re
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "../../..")
sys.path.insert(0, os.path.dirname(HERE))
import pictures  # noqa: E402

WRONG = "shows the official app's mark, and is not listed in onslicer/ci/pictures.py"


def read(name):
    with open(os.path.join(ROOT, name), "rb") as file:
        return file.read()


# 94 x 122, without a ground. If this file fails after a sync because upstream has drawn a new mark: do not just put the old
# picture here. The shape in pictures.py has to become the new one, or the check finds nothing any more.
SHAPE = read("resources/images/splash_logo.svg").decode()


def drawn(size, ink, ground, height=0.58, flip=False):
    """The shape in the middle of a square, with soft edges, as rows of (red, green, blue, alpha)."""
    quads, scale = pictures.quads_of(SHAPE), size * height / 122
    left, top = (size - 94 * scale) / 2, (size - 122 * scale) / 2

    def inside(x, y):
        x, y = (x - left) / scale, (y - top) / scale
        x = 94 - x if flip else x
        for (x0, y0, x1, y1), points in quads:
            if x0 <= x <= x1 and y0 <= y <= y1:
                (a, b), (c, d) = sorted(p[1] for p in points[:2]), sorted(p[1] for p in points[2:])
                part = (x - x0) / (x1 - x0)
                return a + (c - a) * part <= y <= b + (d - b) * part
        return False

    out = []
    for y in range(size):
        for x in range(size):
            share = sum(inside(x + i / 4 + 0.125, y + j / 4 + 0.125) for i in range(4) for j in range(4)) / 16
            out.append(tuple(round(a * share + b * (1 - share)) for a, b in zip(ink, ground)))
    return out


def bits(values, depth):
    """Values of `depth` bits, packed into bytes, the first one at the top."""
    number = 0
    for v in values:
        number = number << depth | v
    spare = -len(values) * depth % 8
    return (number << spare).to_bytes((len(values) * depth + spare) // 8, "big")


def png(size, pixels, depth=8, laced=0):
    """8 and 16: colors with alpha. 1, 2 and 4: a table of colors."""
    rows = [pixels[y * size:(y + 1) * size] for y in range(size)]
    table, kind = b"", 6
    if depth < 8:
        colors, kind = sorted(set(pixels)), 3
        table = b"".join(bytes(c[:3]) for c in colors)
        rows = [bits([colors.index(p) for p in row], depth) for row in rows]
    else:
        rows = [b"".join(v.to_bytes(1, "big") * (depth // 8) for p in row for v in p) for row in rows]
    parts = [(b"IHDR", struct.pack(">IIBBBBB", size, size, depth, kind, 0, 0, laced)), (b"PLTE", table),
             (b"IDAT", zlib.compress(b"".join(b"\0" + row for row in rows))), (b"IEND", b"")]
    return b"\x89PNG\r\n\x1a\n" + b"".join(struct.pack(">I", len(d)) + k + d + struct.pack(">I", zlib.crc32(k + d))
                                         for k, d in parts if d or k != b"PLTE")


def dib(size, pixels, depth=32, packed=0):
    colors = sorted(set(pixels)) if depth <= 8 else []
    out = b""
    for y in reversed(range(size)):
        row = pixels[y * size:(y + 1) * size]
        line = bits([colors.index(p) for p in row], depth) if colors else bytes(v for r, g, b, a in row for v in (b, g, r, a)[:depth // 8])
        out += line + bytes(-len(line) % 4)
    table = b"".join(bytes((c[2], c[1], c[0], 0)) for c in colors)
    return struct.pack("<IiiHHIIiiII", 40, size, 2 * size, 1, depth, packed, 0, 0, 0, len(colors), 0) + table + out + bytes((size + 31) // 32 * 4 * size)


def ico(*images):
    at, heads = 6 + 16 * len(images), b""
    for image in images:
        heads += struct.pack("<BBBBHHII", 0, 0, 0, 0, 1, 32, len(image), at)
        at += len(image)
    return struct.pack("<HHH", 0, 1, len(images)) + heads + b"".join(images)


def icns(*images):
    body = b"".join(kind + struct.pack(">I", 8 + len(data)) + data for kind, data in images)
    return b"icns" + struct.pack(">I", 8 + len(body)) + body


def only_two(pixels):
    """Without the soft edges."""
    ink, ground = max(set(pixels), key=sum), min(set(pixels), key=sum)
    return [ink if sum(p) * 2 > sum(ink) + sum(ground) else ground for p in pixels]


# What each onslicer.exe has to hold: the pictures of the fork's icon, each somewhere.
OWN = b"\1" * 7 + b"\2\3".join(raw for _, raw in pictures.sizes_in_ico(read("onslicer/shell/branding/images/BambuStudio.ico")))

WHITE, BLUE, GRAY, NOTHING = (255, 255, 255, 255), (47, 111, 237, 255), (67, 67, 67, 255), (0, 0, 0, 0)


class Pictures(unittest.TestCase):
    def test_any_color_size_and_ground(self):
        for size in (32, 48, 128, 192):
            for ink, ground in ((WHITE, BLUE), (WHITE, GRAY), (BLUE, NOTHING), (BLUE, WHITE)):
                with self.subTest(size=size, ink=ink, ground=ground):
                    self.assertEqual(pictures.problem_of("a/resources/images/x.png", png(size, drawn(size, ink, ground))), WRONG)

    def test_mirrored(self):
        self.assertEqual(pictures.problem_of("x.png", png(128, drawn(128, WHITE, BLUE, flip=True))), WRONG)
        self.assertEqual(pictures.problem_of("resources/web/filament_create/img/logo.svg",
                                             read("resources/web/filament_create/img/logo.svg")), WRONG)

    def test_inside_of_an_icon_and_of_a_program(self):
        shape, plain = drawn(64, WHITE, BLUE), [BLUE] * 64 * 64
        for name, data in (("x.ico", ico(png(64, plain), png(64, shape))), ("x.ico", ico(png(64, plain), dib(64, shape))),
                           ("x.icns", icns((b"ic12", png(64, shape)), (b"info", b"bplist00"))),
                           ("Onslicer/onslicer.exe", b"MZ" + OWN + png(64, shape)),
                           ("onslicer.exe", b"MZ" + OWN + dib(64, plain) + dib(64, shape))):
            with self.subTest(name):
                self.assertEqual(pictures.problem_of(name, data), WRONG)
        self.assertEqual(pictures.problem_of("onslicer.exe", b"MZ" + OWN + dib(64, plain)), "")
        self.assertEqual(pictures.problem_of("x.ico", ico(png(64, plain), dib(64, plain, 24))), "")

    def test_pictures_with_more_or_fewer_bits(self):
        shape = drawn(64, WHITE, BLUE)
        for depth in (1, 2, 4, 16):
            with self.subTest(png=depth):
                self.assertEqual(pictures.problem_of("x.png", png(64, only_two(shape) if depth < 8 else shape, depth)), WRONG)
        for depth in (1, 4, 8, 24):
            with self.subTest(icon=depth):
                data = dib(64, only_two(shape) if depth <= 8 else shape, depth)
                self.assertEqual(pictures.problem_of("x.ico", ico(png(64, [BLUE] * 64 * 64), data)), WRONG)
                self.assertEqual(pictures.problem_of("onslicer.exe", b"MZ" + OWN + data), WRONG)

    def test_small_sizes_in_the_icon_of_a_mac_app(self):
        def argb(size, pixels):  # each channel on its own: 1 to 128 bytes as they are, or one byte 3 to 130 times
            out = b"ARGB"
            for channel in (3, 0, 1, 2):
                line = bytes(p[channel] for p in pixels)
                while line:
                    same = len(line) - len(line.lstrip(line[:1]))
                    if same >= 3:
                        n = min(same, 130)
                        out += bytes((n + 125,)) + line[:1]
                    else:
                        n = min(len(line), 2)
                        out += bytes((n - 1,)) + line[:n]
                    line = line[n:]
            return out
        plain = png(64, [BLUE] * 64 * 64)
        self.assertEqual(pictures.problem_of("x.icns", icns((b"ic12", plain), (b"ic05", argb(32, drawn(32, WHITE, BLUE))))), WRONG)
        self.assertEqual(pictures.problem_of("x.icns", icns((b"ic12", plain), (b"ic05", argb(32, [BLUE] * 32 * 32)))), "")

    def test_what_cannot_be_read_is_a_find(self):
        plain, bad = png(64, [BLUE] * 64 * 64), (
            " in it cannot be read. Look at each one. If it is not the official app's mark, put its SHA-256 into LOOKED_AT in "
            "onslicer/ci/pictures.py, or teach that file to read it:\n")
        jpeg_2000 = b"\0\0\0\x0cjP  \r\n\x87\n" + bytes(40)
        for name, data in (("x.icns", icns((b"ic10", jpeg_2000))), ("x.icns", icns((b"ic12", plain), (b"ic10", jpeg_2000))),
                           ("x.icns", b"not an icon at all"), ("x.ico", b"not an icon at all"), ("x.ico", ico()),
                           ("x.ico", ico(plain, dib(64, [BLUE] * 64 * 64, 32, packed=1))), ("x.ico", ico(plain, plain[:200])),
                           ("x.png", png(64, [BLUE] * 64 * 64, laced=1)), ("x.png", plain[:200]), ("x.png", b"RIFF....WEBPVP8 "), ("x.png", plain[:20]),
                           ("onslicer.exe", b"MZ" + OWN + png(64, [BLUE] * 64 * 64, laced=1)),
                           ("x.svg", b'<svg><image href="data:image/png;base64,AAAA"/></svg>')):
            with self.subTest(name=name, start=data[:12]):
                self.assertIn(bad, pictures.problem_of(name, data))
        # Not an icon of the app: a second program may have none. An empty file shows nothing.
        self.assertEqual(pictures.problem_of("onslicer-updater.exe", b"MZ" + bytes(99)), "")
        self.assertEqual(pictures.problem_of("x.png", b""), "")
        self.assertIsNone(pictures.problem_of("Onslicer.app/Contents/Resources/._Icon.icns", b"\0\5\x16\7"))

    def test_the_log_is_enough_to_name_a_picture_that_cannot_be_read(self):
        packed, laced = dib(16, [BLUE] * 256, 32, packed=1), png(64, [BLUE] * 64 * 64, laced=1)
        packed = packed[:20] + struct.pack("<I", len(packed) - 40) + packed[24:]  # a packed one says how long it is
        for bad in (packed, laced):
            program = b"MZ" + bytes(99) + OWN + b"\7" * 5 + bad + b"version 1" * 99
            count = len(pictures.sizes_in_ico(read("onslicer/shell/branding/images/BambuStudio.ico"))) + 1
            with self.subTest(length=len(bad)):
                first, *lines = pictures.problem_of("onslicer.exe", program).splitlines()
                self.assertTrue(first.startswith(f"1 of {count} pictures in it cannot be read. Look at each one."), first)
                self.assertEqual(len(lines), 1)
                found = re.fullmatch(r"    SHA-256 ([0-9a-f]{64}), (\d+) bytes at (\d+), begins with ([0-9a-f]{80})", lines[0])
                self.assertIsNotNone(found, lines[0])
                size, at = int(found[2]), int(found[3])
                self.assertEqual(program[at:at + size], bad)
                self.assertEqual((found[1], found[4]), (hashlib.sha256(bad).hexdigest(), bad[:40].hex()))
                # Somebody looked at it. The next build of the program has other bytes around it.
                before = pictures.LOOKED_AT
                pictures.LOOKED_AT = before | {found[1]}
                try:
                    self.assertEqual(pictures.problem_of("onslicer.exe", b"MZ" + OWN + bad + b"version 2" * 7), "")
                    self.assertNotEqual(pictures.problem_of("onslicer.exe", b"MZ" + OWN + bad[:50] + bytes((bad[50] ^ 1,)) + bad[51:]), "")
                finally:
                    pictures.LOOKED_AT = before

    def test_whatever_is_wrong_with_a_file_its_name_is_in_the_find(self):
        """A picture that is cut off anywhere is a find, never a traceback."""
        whole, files = png(32, drawn(32, WHITE, BLUE)), {}
        for size in (5, 8, 17, 23, 30, 40, len(whole) // 2, len(whole) - 20):
            files[f"a/{size}.png"] = whole[:size]
        rows = b"".join(b"\0" + bytes(32 * 4) for _ in range(9)) + b"\0\1\2"  # 9 rows and a bit, not 32
        files["a/few.png"] = whole[:33] + struct.pack(">I", len(zlib.compress(rows))) + b"IDAT" + zlib.compress(rows) + bytes(4) + whole[-12:]
        files["a/kind.png"] = whole[:25] + b"\7" + whole[26:]
        files["a/none.png"] = whole[:16] + bytes(8) + whole[24:]
        files["a/a.ico"] = ico(dib(32, [BLUE] * 1024))[:90]
        files["a/b.svg"] = b'<svg><image href="data:image/png;base64,AAAAA"/></svg>'
        files["a/c.icns"] = icns((b"ic12", whole))[:60]
        with tempfile.TemporaryFile() as file:
            with zipfile.ZipFile(file, "w") as package:
                for name, data in files.items():
                    package.writestr(name, data)
            with zipfile.ZipFile(file) as package:
                found = pictures.problems_of(package)
        self.assertEqual([line.split(":")[0] for line in found], list(files))
        for line in found:
            self.assertIn("1 of 1 pictures in it cannot be read.", line)

    def test_the_windows_program_has_the_icon_of_the_fork(self):
        """The search for the wrong icon does not see each form of a bitmap, so the right one has to be there."""
        shape, plain = drawn(32, WHITE, BLUE), png(64, [BLUE] * 64 * 64)
        bitmap = dib(32, shape)
        sixteen = dib(32, [(0, 0, 0, 0)] * 1024, 24)[:14] + struct.pack("<H", 16) + dib(32, shape)[16:]
        long_header = struct.pack("<I", 124) + bitmap[4:40] + bytes(84) + bitmap[40:]
        no_planes = bitmap[:12] + b"\0\0" + bitmap[14:]
        for name, data in (("16 bits", sixteen), ("long header", long_header), ("no planes", no_planes), ("no other", b"")):
            with self.subTest(name):
                problem = pictures.problem_of("Onslicer/onslicer.exe", b"MZ" + bytes(99) + plain + data)
                self.assertIn("8 of 8 pictures of the fork's icon (onslicer/shell/branding/images/BambuStudio.ico) are not in it", problem)
        self.assertEqual(pictures.problem_of("Onslicer/onslicer.exe", b"MZ" + OWN), "")
        broken = bytearray(b"MZ" + OWN)
        broken[-9] ^= 1  # in the last one
        self.assertIn("1 of 8 pictures of the fork's icon", pictures.problem_of("Onslicer/onslicer.exe", bytes(broken)))
        self.assertEqual(pictures.problem_of("Onslicer/onslicer-updater.exe", b"MZ" + bytes(99)), "")

    def test_vector_files(self):
        self.assertEqual(pictures.problem_of("x.svg", SHAPE.encode()), WRONG)
        polygons = "".join('<polygon points="%s"/>' % " ".join(f"{x:.3f},{y:.3f}" for x, y in (p[0], p[1], p[3], p[2]))
                           for _, p in pictures.quads_of(SHAPE))
        self.assertEqual(pictures.problem_of("x.svg", f"<svg>{polygons}</svg>".encode()), WRONG)
        inside = base64.b64encode(png(64, drawn(64, WHITE, BLUE))).decode()
        self.assertEqual(pictures.problem_of("x.svg", f'<svg><image xlink:href="data:image/png;base64,{inside}"/></svg>'.encode()), WRONG)
        window = "".join(f'<path d="M{x} {y}h40v55h-40z"/>' for x in (0, 50) for y in (0, 67))
        self.assertEqual(pictures.problem_of("x.svg", f"<svg>{window}</svg>".encode()), "")

    def test_shapes_that_are_near(self):
        full = drawn(96, WHITE, BLUE)
        for name, keep in (("no upright gap", lambda x, y: 44 < x < 52), ("solid", lambda x, y: True)):
            filled = [WHITE if keep(i % 96, i // 96) and 27 <= i % 96 < 69 and 20 <= i // 96 < 76 else p for i, p in enumerate(full)]
            with self.subTest(name):
                self.assertEqual(pictures.problem_of("x.png", png(96, filled)), "")

    def check_package(self, name, files):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, name)
            with zipfile.ZipFile(path, "w") as package:
                for inside, data in files.items():
                    package.writestr(inside, data)
            run = subprocess.run([sys.executable, os.path.join(ROOT, "onslicer/ci/check-package.py"), "identity", path], capture_output=True, text=True)
        self.assertEqual(run.stderr, "")
        return run.returncode, run.stdout.splitlines()

    def test_the_check_of_a_package_looks_at_its_pictures(self):
        """One package for each system that is right but for one picture."""
        def resource(key, value):
            return (key + "\0").encode("utf-16-le") + b"\0\0" + (value + "\0").encode("utf-16-le")
        info = {key: "Onslicer" for key in ("CFBundleName", "CFBundleDisplayName", "CFBundleExecutable")}
        info["CFBundleIdentifier"] = "dev.maxhogan.onslicer"
        plain, shape = png(64, [BLUE] * 64 * 64), png(64, drawn(64, WHITE, BLUE))
        program = b"MZ" + bytes(98) + resource("ProductName", "Onslicer") + resource("FileDescription", "Onslicer") + OWN
        for name, folder, files in (
                ("x-macos-arm64.zip", "Onslicer.app/Contents/Resources", {"Onslicer.app/Contents/Info.plist": plistlib.dumps(info)}),
                ("x-windows-x64.zip", "Onslicer/resources", {"Onslicer/onslicer.exe": program})):
            with self.subTest(name):
                good = {**files, f"{folder}/images/a.png": plain, f"{folder}/a.txt": b"x", f"{folder}/images/": b""}
                # The program for Windows has pictures too.
                self.assertEqual(self.check_package(name, good),
                                 (0, [f"identity: {name}: 3 files, {2 if 'windows' in name else 1} of them searched for pictures"]))
                code, lines = self.check_package(name, {**files, f"{folder}/images/a.png": shape})
                self.assertEqual((code, len(lines)), (1, 1), lines)
                self.assertIn(f"{folder}/images/a.png: {WRONG}", lines[0])

    def test_a_package_without_pictures(self):
        """Nothing to search must not look like nothing wrong, and a picture that is too large is not searched."""
        large = png(600, [BLUE] * 600 * 600)
        for name, folder in ("x-macos-arm64.zip", "Onslicer.app/Contents/Resources"), ("x-windows-x64.zip", "Onslicer/resources"):
            for files in {}, {f"{folder}/a.txt": b"x"}, {f"{folder}/a.png": large}:
                with self.subTest(name, files=list(files)):
                    code, lines = self.check_package(name, files)
                    self.assertEqual(code, 1, lines)
                    self.assertIn(("macOS" if "macos" in name else "Windows") + ": the package has no pictures", lines)
                    self.assertFalse([line for line in lines if line.startswith("identity:")], lines)

    def test_the_check_says_what_it_did_not_look_at(self):
        plain = png(64, [BLUE] * 64 * 64)
        files = {"a/b.png": png(600, [BLUE] * 600 * 600), "a/c.png": plain, "a/d.jpg": b"x", "a/e.JPG": b"x", "a/f.gif": b"x", "a/g.txt": b"x"}
        with tempfile.TemporaryFile() as file:
            with zipfile.ZipFile(file, "w") as package:
                for name, data in files.items():
                    package.writestr(name, data)
            with zipfile.ZipFile(file) as package:
                self.assertEqual(pictures.problems_of(package), [])
                self.assertEqual(pictures.not_read(package), "not looked at: 1 .gif, 2 .jpg, 1 .png with a side of more than 520 pixels")

    def test_a_file_that_cannot_be_read_does_not_hide_the_others(self):
        mark = read("resources/images/BambuStudio.svg")
        with tempfile.TemporaryFile() as file:
            with zipfile.ZipFile(file, "w") as package:  # not packed, so that the bytes can be found below
                package.writestr("a/note.txt", b"the words of the note")
                package.writestr("a/small.png", b"the bytes of the png")
                package.writestr("a/new.svg", mark)
            file.seek(0)
            data = file.read()
            for text in (b"the words of the note", b"the bytes of the png"):
                self.assertEqual(data.count(text), 1)
                data = data.replace(text, text.upper())  # now the checksum is wrong
            file.seek(0)
            file.write(data)
            with zipfile.ZipFile(file) as package:
                found = pictures.problems_of(package)
                self.assertEqual(pictures.not_read(package), "")
        self.assertEqual(len(found), 3, found)
        self.assertRegex(found[0], r"^a/note\.txt: cannot be read \(BadZipFile")
        self.assertRegex(found[1], r"^a/small\.png: cannot be read \(BadZipFile")
        self.assertEqual(found[2], f"a/new.svg: {WRONG}")

    def test_every_other_kind_of_picture_is_counted(self):
        kinds = ("apng", "avif", "bmp", "car", "cur", "dds", "emf", "eps", "gif", "heic", "jp2", "jpeg", "jpg", "jxl", "pdf", "psd", "svgz",
                 "tga", "tif", "tiff", "webp", "wmf", "xpm")
        with tempfile.TemporaryFile() as file:
            with zipfile.ZipFile(file, "w") as package:
                package.writestr("a/ok.svg", "<svg/>")
                for kind in kinds:
                    package.writestr(f"a/x.{kind}", b"x")
            with zipfile.ZipFile(file) as package:
                self.assertEqual(pictures.not_read(package), "not looked at: " + ", ".join(f"1 .{kind}" for kind in kinds))

    def test_an_ending_that_nobody_has_decided_about_is_named(self):
        with tempfile.TemporaryFile() as file:
            with zipfile.ZipFile(file, "w") as package:
                for name in ("a/x.dll", "a/x.Unknown", "a/y.unknown", "a/x.jfif", "a/x.gif", "a/program", "a/b.c/", "a/.hidden", "a/x.json", "a/x.svg"):
                    package.writestr(name, b"" if name.endswith("/") else b"x")
            with zipfile.ZipFile(file) as package:
                self.assertEqual(pictures.not_read(package), "not looked at: 1 .gif, with an ending that onslicer/ci/pictures.py does not know: 1 .jfif, 2 .unknown")

    def test_every_ending_in_this_source_is_known(self):
        known = pictures.NOT_READ + pictures.OTHERS + pictures.LOOKED_INTO
        for folder in ("resources", "onslicer/shell/branding"):
            for base, folders, names in os.walk(os.path.join(ROOT, folder)):
                folders[:] = [name for name in folders if name != "node_modules"]
                for name in names:
                    self.assertIn(os.path.splitext(name.lower())[1], known, os.path.join(base, name))

    def test_the_icons_have_the_main_color(self):
        """After a change of the first line in colors.txt, make_branding.py has to run again."""
        main = next(line.split("=")[1].strip() for line in read("onslicer/theme/colors.txt").decode().splitlines() if line.startswith("main"))
        wanted = tuple(int(main[i:i + 2], 16) for i in (1, 3, 5))
        for name in ("BambuStudio_128px.png", "BambuStudio.ico", "BambuStudioTitle.ico", "BambuStudio-mac_256px.ico", "BambuStudio.icns", "../Icon.icns"):
            for picture in pictures.pictures_in(name.lower(), read("onslicer/shell/branding/images/" + name)):
                counts = {}
                for p in picture[2][2]:
                    counts[p] = counts.get(p, 0) + (p[3] == 255)
                with self.subTest(name, size=picture[2][0]):
                    self.assertEqual(max(counts, key=counts.get)[:3], wanted)

    def test_the_globe_of_the_setup_wizard_has_the_main_color(self):
        main = re.search(rb"^main = #([0-9A-F]{6})$", read("onslicer/theme/colors.txt"), re.M)[1].decode()
        data = read("onslicer/shell/branding/web/guide/11/earth.png")
        pixels = next(iter(pictures.pictures_in("earth.png", data)))[2][2]
        solid = [tuple(p[:3]) for p in pixels if p[3] == 255]
        land = solid.count(tuple(bytes.fromhex(main))) / len(solid)
        self.assertGreater(land, 0.35, "the land is not in the main color: run make_branding.py")
        self.assertFalse([p for p in set(solid) if p[1] > p[2] + 20], "a green is left in the globe")

    def test_every_picture_of_this_source(self):
        """What the packages will hold: resources/, and the fork's own files over it."""
        own = os.path.join(ROOT, "onslicer/shell/branding")
        count, wrong, listed = 0, [], set()
        for folder in (os.path.join(ROOT, "resources"), own):
            for base, _, names in os.walk(folder):
                if "node_modules" in base:
                    continue
                for name in names:
                    short = os.path.relpath(os.path.join(base, name), folder).replace(os.sep, "/")
                    if folder != own and os.path.exists(os.path.join(own, short)):
                        continue
                    with open(os.path.join(base, name), "rb") as file:
                        data = file.read()
                    problem = pictures.problem_of("resources/" + short, data)
                    count += problem is not None
                    if problem:
                        wrong.append(f"{short}: {problem}")
                    elif pictures.STAYS.fullmatch(short):
                        listed.add(short)
                        self.assertEqual(pictures.problem_of("elsewhere/" + short.split("/")[-1], data), WRONG, short)
        self.assertGreater(count, 1000)
        self.assertEqual(wrong, [])
        self.assertEqual(len(listed), 16)


if __name__ == "__main__":
    unittest.main()
