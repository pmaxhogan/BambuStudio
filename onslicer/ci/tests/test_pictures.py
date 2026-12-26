#!/usr/bin/env python3
"""Tests of pictures.py, which keeps the official app's mark out of the packages.

  python3 onslicer/ci/tests/test_pictures.py
"""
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


SHAPE = read("resources/images/splash_logo.svg").decode()  # 94 x 122, without a ground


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


def png(size, pixels):
    raw = b"".join(b"\0" + bytes(v for p in pixels[y * size:(y + 1) * size] for v in p) for y in range(size))
    parts = ((b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)), (b"IDAT", zlib.compress(raw)), (b"IEND", b""))
    return b"\x89PNG\r\n\x1a\n" + b"".join(struct.pack(">I", len(d)) + k + d + struct.pack(">I", zlib.crc32(k + d)) for k, d in parts)


def dib(size, pixels):
    rows = b"".join(bytes(v for r, g, b, a in pixels[y * size:(y + 1) * size] for v in (b, g, r, a)) for y in reversed(range(size)))
    return struct.pack("<IiiHHIIiiII", 40, size, 2 * size, 1, 32, 0, 0, 0, 0, 0, 0) + rows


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
        shape = drawn(64, WHITE, BLUE)
        for name in ("x.ico", "x.icns", "Onslicer/onslicer.exe"):
            self.assertEqual(pictures.problem_of(name, b"MZ" + b"\0" * 99 + png(64, shape)), WRONG)
        self.assertEqual(pictures.problem_of("onslicer.exe", b"MZ" + b"\1" * 99 + dib(64, shape)), WRONG)
        self.assertEqual(pictures.problem_of("onslicer.exe", b"MZ" + b"\1" * 99 + dib(64, [BLUE] * 64 * 64)), "")

    def test_an_icon_that_cannot_be_read(self):
        self.assertEqual(pictures.problem_of("x.icns", b"icns\0\0\0\x10ic10\0\0\0\x08"), "no picture in this icon can be read")
        self.assertIsNone(pictures.problem_of("Onslicer.app/Contents/Resources/._Icon.icns", b"\0\5\x16\7"))

    def test_vector_files(self):
        self.assertEqual(pictures.problem_of("x.svg", SHAPE.encode()), WRONG)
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
