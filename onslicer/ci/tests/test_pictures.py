#!/usr/bin/env python3
"""Tests of pictures.py, which keeps the official app's mark out of the packages.

  python3 onslicer/ci/tests/test_pictures.py
"""
import base64
import os
import plistlib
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
                           ("Onslicer/onslicer.exe", b"MZ" + b"\0" * 99 + png(64, shape)),
                           ("onslicer.exe", b"MZ" + b"\1" * 99 + dib(64, plain) + dib(64, shape))):
            with self.subTest(name):
                self.assertEqual(pictures.problem_of(name, data), WRONG)
        self.assertEqual(pictures.problem_of("onslicer.exe", b"MZ" + b"\1" * 99 + dib(64, plain)), "")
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
                self.assertEqual(pictures.problem_of("onslicer.exe", b"MZ" + b"\1" * 99 + data), WRONG)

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
            "a picture in it cannot be read: look at it. If it is not the official app's mark, put its SHA-256 into LOOKED_AT in "
            "onslicer/ci/pictures.py, or teach that file to read it")
        jpeg_2000 = b"\0\0\0\x0cjP  \r\n\x87\n" + bytes(40)
        for name, data in (("x.icns", icns((b"ic10", jpeg_2000))), ("x.icns", icns((b"ic12", plain), (b"ic10", jpeg_2000))),
                           ("x.icns", b"not an icon at all"), ("x.ico", b"not an icon at all"), ("x.ico", ico()),
                           ("x.ico", ico(plain, dib(64, [BLUE] * 64 * 64, 32, packed=1))), ("x.ico", ico(plain, plain[:200])),
                           ("x.png", png(64, [BLUE] * 64 * 64, laced=1)), ("x.png", plain[:200]), ("x.png", b"RIFF....WEBPVP8 "),
                           ("onslicer.exe", b"MZ" + bytes(99) + png(64, [BLUE] * 64 * 64, laced=1)), ("onslicer.exe", b"MZ" + bytes(99)),
                           ("x.svg", b'<svg><image href="data:image/png;base64,AAAA"/></svg>')):
            with self.subTest(name=name, start=data[:12]):
                self.assertEqual(pictures.problem_of(name, data), bad)
        # Not an icon of the app: a second program may have none. An empty file shows nothing.
        self.assertEqual(pictures.problem_of("onslicer-updater.exe", b"MZ" + bytes(99)), "")
        self.assertEqual(pictures.problem_of("x.png", b""), "")
        self.assertIsNone(pictures.problem_of("Onslicer.app/Contents/Resources/._Icon.icns", b"\0\5\x16\7"))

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
        program = b"MZ" + bytes(98) + resource("ProductName", "Onslicer") + resource("FileDescription", "Onslicer") + plain
        for name, folder, files in (
                ("x-macos-arm64.zip", "Onslicer.app/Contents/Resources", {"Onslicer.app/Contents/Info.plist": plistlib.dumps(info)}),
                ("x-windows-x64.zip", "Onslicer/resources", {"Onslicer/onslicer.exe": program})):
            with self.subTest(name):
                self.assertEqual(self.check_package(name, {**files, f"{folder}/images/a.png": plain}), (0, []))
                code, lines = self.check_package(name, {**files, f"{folder}/images/a.png": shape})
                self.assertEqual((code, len(lines)), (1, 1), lines)
                self.assertIn(f"{folder}/images/a.png: {WRONG}", lines[0])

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

    def test_the_icons_have_the_main_color(self):
        """After a change of the first line in colors.txt, make_branding.py has to run again."""
        main = next(line.split("=")[1].strip() for line in read("onslicer/theme/colors.txt").decode().splitlines() if line.startswith("main"))
        wanted = tuple(int(main[i:i + 2], 16) for i in (1, 3, 5))
        for name in ("BambuStudio_128px.png", "BambuStudio.ico", "BambuStudioTitle.ico", "BambuStudio-mac_256px.ico", "BambuStudio.icns", "../Icon.icns"):
            for picture in pictures.pictures_in(name.lower(), read("onslicer/shell/branding/images/" + name)):
                counts = {}
                for p in picture[2]:
                    counts[p] = counts.get(p, 0) + (p[3] == 255)
                with self.subTest(name, size=picture[0]):
                    self.assertEqual(max(counts, key=counts.get)[:3], wanted)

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
