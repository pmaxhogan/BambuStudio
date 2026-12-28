"""No picture in a package may show the official app's mark as if it were the fork's own.

The fork has its own mark (onslicer/shell/make_branding.py). The official one may only stand where it means the
vendor and its products: STAYS. A find that is not listed there fails the check, so a new picture needs a
decision: a file of the fork's own in onslicer/shell/branding, or a line in STAYS.

The mark is searched by its shape, in any color and also mirrored: four pieces around a cross of gaps. Not found:
a mark lower than 14 pixels or so, a faint one, one inside a photo, one whose pieces are drawn with curves, one that is
turned on its side, one in an SVG whose pieces are placed by "transform", an SVG inside a picture that is escaped or in
UTF-16, a PNG in a "data:" address with a charset, and pictures inside of web pages. A program, a library or a zip file in
the package is not opened, except onslicer.exe. PNG files with a side of more than LARGEST pixels and the kinds
in NOT_READ are not looked at: today they are photos and drawings of printers. not_read() counts them, and each
file with an ending that is on no list here, and the check prints that. An .svg, .png, .ico or .icns that cannot be read fails the check, also one size of an icon, and the find says
which bytes it is, so that somebody can take it out of the file and look at it. In the Windows program the search does not
see each form of a bitmap. So the fork's own icon has to be in there. Only the standard library is used.
"""
import base64
import hashlib
import os
import re
import struct
import zlib

LARGEST = 520
NOT_READ = (".jpg", ".jpeg", ".gif", ".webp", ".bmp", ".tif", ".tiff", ".jp2", ".jxl", ".heic", ".avif", ".apng", ".psd", ".tga", ".dds", ".xpm",
            ".cur", ".svgz", ".pdf", ".eps", ".emf", ".wmf", ".car")
# No pictures. Files without an ending are texts and the programs in the Mac app.
OTHERS = ("", ".json", ".js", ".mjs", ".ts", ".css", ".scss", ".less", ".html", ".htm", ".svelte", ".map", ".md", ".txt", ".ini", ".cfg", ".xml", ".plist",
          ".strings", ".vs", ".fs", ".py", ".mo", ".po", ".ttf", ".otf", ".woff", ".woff2", ".stl", ".3mf", ".step", ".stp", ".obj", ".gcode", ".cer",
          ".pem", ".exe", ".dll", ".dylib", ".so", ".node")
LOOKED_INTO = (".svg", ".png", ".ico", ".icns", ".exe")
# Below resources/. The build plates, the vendor's filaments, and files from its printers or from its camera.
STAYS = re.compile(r"""images/(
    bbl_bed_(3de|pei|pte|st)_bottom | bbl_bed_(3de|ep|pc|pei|pte|st)_left_bottom | bbl_bed_ep_left_bottom_h3c |
    BambuStudioBlack | bambu_mark | printer_file | liveview_logo)\.svg | images/bed_engineering_330\.png""", re.X)
# Pictures that this script cannot read. Somebody looked at exactly these (SHA-256 of the picture, not of the file it is in).
LOOKED_AT = {
    # resources/images/stl.icns, each size of it: a yellow solid on a page, "STL"
    "434e5255195099ce747ca28fc119a1a194cddd73d85a5ca7e33f2eca187900be",
    "2dd553dda4600bd4c26e2afe2b4c72c553f0209e5319b7cf2b79ac9fb38f9991",
    "36db9da41b909db84ad836b2992baa917e731a09876df40829fc407a3a14bf04",
    "939589aa64673841907469f614277f3d4d9941a4f8e82bdf2a6aab1af7de2f59",
    "cc8df7ad67ab8230dba63d0f47bd397ee2001890f6fbcd54187190f1b6953c94",
    "e9e36a9cfc07516ec7069650ba844c9b77686f1f9daff0756c66c2daf2dfcad0",
    "6ecde74ce1ab5ed05768b7e37b45448a2315cbb01bf679ac8028eac9a07e7cf3",
    "31cc2daa979b81184a62aa640968655c065a86c30bfbe66ea1b50c1d22abb370",
    "4cab11a81657f970245f59eee816b03bc5b881d7e2d3a76988e71e6aabb3b35e",
}
# The pictures of this icon have to be in the Windows program, byte for byte.
OWN_ICON = "onslicer/shell/branding/images/BambuStudio.ico"

# The mark in a box of 1 x 1. Each piece: its own box, and points inside of it. Each gap: a line.
PIECES = [(0.0, 0.0, 0.464, 0.62), (0.0, 0.55, 0.464, 1.0), (0.536, 0.0, 1.0, 0.485), (0.536, 0.373, 1.0, 1.0)]
INSIDE = [(x, y) for x, rows in ((0.1, (0.06, 0.25, 0.45, 0.82, 0.94)), (0.23, (0.06, 0.25, 0.42, 0.8, 0.94)),
                                 (0.37, (0.06, 0.22, 0.38, 0.75, 0.94)), (0.63, (0.06, 0.2, 0.55, 0.75, 0.94)),
                                 (0.77, (0.06, 0.25, 0.6, 0.78, 0.94)), (0.9, (0.06, 0.28, 0.65, 0.8, 0.94))) for y in rows]
GAPS = [((0.5, 0.06), (0.5, 0.3), (1, 0)), ((0.5, 0.65), (0.5, 0.94), (1, 0)),
        ((0.04, 0.636), (0.42, 0.515), (0, 1)), ((0.58, 0.36), (0.96, 0.475), (0, 1))]


def shows_mark(boxes, cover):
    """`boxes`: areas that could be a piece or the whole mark. `cover(x, y)`: 0 to 1, is there ink at this point?"""
    seen = set()
    for left, top, right, bottom in boxes:
        for x0, y0, x1, y1 in [(0.0, 0.0, 1.0, 1.0)] + PIECES:
            for flip_x, flip_y in ((False, False), (True, False), (False, True), (True, True)):
                a, b = (1 - x1, 1 - x0) if flip_x else (x0, x1)
                c, d = (1 - y1, 1 - y0) if flip_y else (y0, y1)
                width, height = (right - left) / (b - a), (bottom - top) / (d - c)
                if not 0.55 < width / height < 1.0:
                    continue
                x, y = left - a * width, top - c * height
                key = (flip_x, flip_y, *(round(v / height * 40) for v in (x, y, width)), round(height))
                if key in seen:
                    continue
                seen.add(key)

                def at(u, v):
                    return cover(x + (1 - u if flip_x else u) * width, y + (1 - v if flip_y else v) * height)

                missing = 0
                for u, v in INSIDE:
                    missing += at(u, v) < 0.75
                    if missing > 2:
                        break
                if missing <= 2 and all(gap_is_open(at, *gap) for gap in GAPS):
                    return True
    return False


def gap_is_open(at, start, end, aside):
    for off in (0, 0.012, -0.012, 0.025, -0.025, 0.04, -0.04, 0.05, -0.05):
        total = 0.0
        for i in range(12):
            u, v = (start[k] + (end[k] - start[k]) * i / 11 + aside[k] * off for k in (0, 1))
            total += at(u, v)
        if total / 12 < 0.6:
            return True
    return False


# Vector files

def corners(path):
    """The corners of the parts of a path that consist of straight lines. A part with curves gives None."""
    out, now, x, y, start = [], [], 0.0, 0.0, (0.0, 0.0)
    for command, text in re.findall(r"([A-Za-z])([^A-Za-z]*(?:e-?\d+[^A-Za-z]*)*)", path):
        v = [float(n) for n in re.findall(r"-?(?:\d+\.?\d*|\.\d+)(?:e-?\d+)?", text)]
        low = command.islower()
        kind = command.upper()
        if kind == "Z":
            out.append(now)
            now, (x, y) = [], start
        elif kind == "H" or kind == "V":
            for n in v:
                x, y = (n + x * low, y) if kind == "H" else (x, n + y * low)
                if now is not None:
                    now.append((x, y))
        elif kind == "M" or kind == "L":
            for i in range(0, len(v) - 1, 2):
                x, y = v[i] + x * low, v[i + 1] + y * low
                if kind == "M" and i == 0:
                    if now:
                        out.append(now)
                    now, start = [], (x, y)
                if now is not None:
                    now.append((x, y))
        else:
            step = {"C": 6, "S": 4, "Q": 4, "T": 2, "A": 7}.get(kind, 0)
            if not step or len(v) < step:
                continue
            for i in range(0, len(v) - step + 1, step):
                x, y = v[i + step - 2] + x * low, v[i + step - 1] + y * low
            now = None
    return out + [now]


def quads_of(text):
    """Four corners, two sides upright and one level: only such parts can be a piece."""
    text = re.sub(r"<(mask|clipPath)\b.*?</\1>", "", text, flags=re.S)
    out = []
    parts = [part for path in re.findall(r"\sd=[\"']([^\"']*)[\"']", text) for part in corners(path)]
    for polygon in re.findall(r"<polygon\b[^>]*?\spoints=[\"']([^\"']*)[\"']", text):
        parts += corners("M" + polygon + "Z")
    for points in parts:
        points = [p for i, p in enumerate(points or []) if i == 0 or max(abs(p[0] - points[i - 1][0]), abs(p[1] - points[i - 1][1])) > 1e-6]
        if len(points) > 1 and max(abs(points[0][0] - points[-1][0]), abs(points[0][1] - points[-1][1])) < 1e-6:
            points.pop()
        if len(points) != 4:
            continue
        (left, right), (top, bottom) = ((min(p[k] for p in points), max(p[k] for p in points)) for k in (0, 1))
        w, h = right - left, bottom - top
        if w > 0 and 0.6 < h / w < 3 and all(min(p[0] - left, right - p[0]) < w * 0.06 for p in points) and \
                sum(min(p[1] - top, bottom - p[1]) < h * 0.03 for p in points) == 3:
            out.append(((left, top, right, bottom), sorted(points)))
    return out


def svg_shows_mark(text):
    quads = quads_of(text)
    if len(quads) < 4:
        return False

    def cover(x, y):
        for (left, top, right, bottom), points in quads:
            if left <= x <= right and top <= y <= bottom:
                (a, b), (c, d) = sorted(p[1] for p in points[:2]), sorted(p[1] for p in points[2:])
                part = (x - left) / (right - left)
                if a + (c - a) * part <= y <= b + (d - b) * part:
                    return 1.0
        return 0.0

    return shows_mark([box for box, _ in quads], cover)


# Pictures made of pixels: (width, height, a list of (red, green, blue, alpha)). None: cannot be read.

def bytes_of(row, depth):
    """One byte for each value of 1, 2 or 4 bits. Of 16 bits only the upper byte counts."""
    if depth == 16:
        return row[::2]
    return bytes(b >> shift & (1 << depth) - 1 for b in row for shift in range(8 - depth, -1, -depth)) if depth < 8 else row


def read_png(data):
    width, height, depth, kind, _, _, laced = struct.unpack(">IIBBBBB", data[16:29])
    if laced:
        return None
    at, packed, palette, clear = 8, b"", b"", b""
    while at < len(data):
        size, name = struct.unpack(">I4s", data[at:at + 8])
        part = data[at + 8:at + 8 + size]
        packed += part if name == b"IDAT" else b""
        palette = part if name == b"PLTE" else palette
        clear = part if name == b"tRNS" else clear
        at += size + 12
    raw, n = zlib.decompress(packed), {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[kind]
    line = (width * n * depth + 7) // 8
    above, rows, n = bytearray(line), [], max(1, n * depth // 8)
    for y in range(height):
        how, row = raw[y * (line + 1)], bytearray(raw[y * (line + 1) + 1:(y + 1) * (line + 1)])
        if how == 1:
            for i in range(n, line):
                row[i] = (row[i] + row[i - n]) & 255
        elif how == 2:
            row = bytearray((a + b) & 255 for a, b in zip(row, above))
        elif how == 3:
            for i in range(line):
                row[i] = (row[i] + ((row[i - n] if i >= n else 0) + above[i] >> 1)) & 255
        elif how == 4:
            for i in range(line):
                a, b, c = row[i - n] if i >= n else 0, above[i], above[i - n] if i >= n else 0
                p, q, r = abs(b - c), abs(a - c), abs(a + b - c - c)
                row[i] = (row[i] + (a if p <= q and p <= r else b if q <= r else c)) & 255
        rows.append(bytes_of(row, depth))
        above = row
    if kind == 3:
        table = [tuple(palette[3 * i:3 * i + 3]) + (clear[i] if i < len(clear) else 255,) for i in range(len(palette) // 3)]
        return width, height, [table[i] for row in rows for i in row[:width]]
    if depth < 8:  # gray
        rows = [bytes(v * 255 // ((1 << depth) - 1) for v in row) for row in rows]
    n = {0: 1, 2: 3, 4: 2, 6: 4}[kind]
    get = {0: lambda r, i: (r[i], r[i], r[i], 255), 2: lambda r, i: (r[i], r[i + 1], r[i + 2], 255),
           4: lambda r, i: (r[i], r[i], r[i], r[i + 1]), 6: lambda r, i: tuple(r[i:i + 4])}[kind]
    return width, height, [get(row, i) for row in rows for i in range(0, width * n, n)]


def read_dib(data, at=0):
    """The kind of bitmap that icons have, from the bottom up. Below 32 bits a second picture says what is clear."""
    size, width, height, _, depth, packed, _, _, _, used = struct.unpack("<IiiHHIIiiI", data[at:at + 36])
    height, line = height // 2, (width * depth + 31) // 32 * 4
    colors = (used or 1 << depth) if depth <= 8 else 0
    start = at + size + 4 * colors
    if depth not in (1, 4, 8, 24, 32) or packed or len(data) < start + line * height:
        return None
    table, step = data[at + size:start], depth // 8
    clear, clear_line = start + line * height, (width + 31) // 32 * 4
    out = []
    for y in reversed(range(height)):
        row = data[start + line * y:start + line * (y + 1)]
        mask = bytes_of(data[clear + clear_line * y:clear + clear_line * (y + 1)], 1) or bytes(width)
        if depth <= 8:
            out += [(table[4 * i + 2], table[4 * i + 1], table[4 * i], 0 if m else 255) for i, m in zip(bytes_of(row, depth)[:width], mask)]
        else:
            out += [(row[i + 2], row[i + 1], row[i], row[i + 3] if depth == 32 else 0 if m else 255)
                    for i, m in zip(range(0, step * width, step), mask if depth == 24 else bytes(width))]
    return width, height, out


def read_argb(data):
    """The small sizes in the icon of a Mac app: "ARGB", then each channel for itself. A byte under 128: so many bytes
    and one more follow. From 128: the next byte, 125 times less than that."""
    out, at = bytearray(), 4
    while at < len(data):
        n = data[at]
        out += data[at + 1:at + 2 + n] if n < 128 else data[at + 1:at + 2] * (n - 125)
        at += 2 + n if n < 128 else 2
    side = round((len(out) / 4) ** 0.5)
    if not side or side * side * 4 != len(out):
        return None
    a, r, g, b = (out[i * side * side:(i + 1) * side * side] for i in range(4))
    return side, side, list(zip(r, g, b, a))


def small(picture):
    """At most 160 pixels each way: every nth one."""
    width, height, pixels = picture
    step = -(-max(width, height) // 160)
    return picture if step == 1 else (-(-width // step), -(-height // step),
                                      [pixels[y * width + x] for y in range(0, height, step) for x in range(0, width, step)])


def pixels_show_mark(picture):
    width, height, pixels = small(picture)
    counts = {}
    for p in pixels:
        p = p if p[3] > 60 else (0, 0, 0, 0)
        counts[p] = counts.get(p, 0) + 1
    colors = []
    for color in sorted(counts, key=counts.get, reverse=True):
        if all(sum(abs(a - b) for a, b in zip(color, c)) > 90 for c in colors):
            colors.append(color)
        if len(colors) == 5 or counts[color] < len(pixels) / 200:
            break
    for ink in colors:
        if ink[3] == 0:
            continue
        # How much of the ink a pixel has: 1 is the ink itself, 0 is a color that is far from it.
        far = min([sum(abs(a - b) for a, b in zip(ink, c)) for c in colors if c != ink] or [255])
        known = {}
        share = [known[p] if p in known else known.setdefault(p, max(0.0, 1 - sum(abs(a - b) for a, b in zip(ink, p)) / far))
                 for p in pixels]
        boxes = areas(share, width, height)
        if not 1 <= len(boxes) <= 400:
            continue

        def cover(x, y):
            x, y = x - 0.5, y - 0.5
            left, top = int(x // 1), int(y // 1)
            total = 0.0
            for i, wx in ((left, 1 - x + left), (left + 1, x - left)):
                for j, wy in ((top, 1 - y + top), (top + 1, y - top)):
                    if wx * wy > 0:
                        i2, j2 = min(max(i, 0), width - 1), min(max(j, 0), height - 1)
                        total += wx * wy * share[j2 * width + i2]
            return total

        if shows_mark(boxes, cover):
            return True
    return False


def areas(share, width, height):
    """Boxes around connected ink, and one around all of it."""
    todo, out = {i for i, s in enumerate(share) if s > 0.6}, []
    while todo:
        stack, xs, ys, count = [todo.pop()], [], [], 0
        while stack:
            i = stack.pop()
            y, x = divmod(i, width)
            xs.append(x)
            ys.append(y)
            for j in ([i - 1] if x else []) + ([i + 1] if x < width - 1 else []) + [i - width, i + width]:
                if j in todo:
                    todo.discard(j)
                    stack.append(j)
        out.append((min(xs), min(ys), max(xs) + 1, max(ys) + 1))
    if out:
        out.append((min(b[0] for b in out), min(b[1] for b in out), max(b[2] for b in out), max(b[3] for b in out)))
    return [b for b in out if b[3] - b[1] >= 5 and b[2] - b[0] >= 5]


def pngs_in(data):
    """All PNG pictures inside a file, each with its place."""
    at = data.find(b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR")
    while at >= 0:
        end = data.find(b"IEND", at)
        if end < 0:
            return
        yield at, data[at:end + 8]
        at = data.find(b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR", end)


def read(data):
    """A picture of a kind that icons have, or None: another kind, or a part of it is missing."""
    how = {b"\x89PNG": read_png, b"ARGB": read_argb, b"\x28\0\0\0": read_dib}.get(data[:4])
    try:
        width, height, pixels = how and how(data) or (0, 0, [])
    except (struct.error, zlib.error, LookupError, ValueError):
        return None
    return (width, height, pixels) if 0 < width * height == len(pixels) else None


def dibs_in(data):
    """The bitmaps of icons inside a program, each with its place. Only the usual form."""
    for match in re.finditer(rb"\x28\0\0\0([\x10-\xff]\0\0\0|\0\x01\0\0).{4}\x01\0[\x01\x04\x08\x18\x20]\0.\0\0\0", data, re.S):
        at = match.start()
        head = data[at:at + 40]
        if len(head) < 40:
            continue
        width, height, _, depth, packed, size = struct.unpack("<iiHHII", head[4:24])
        colors = (struct.unpack("<I", head[32:36])[0] or 1 << depth) if depth <= 8 else 0
        if height == 2 * width and colors <= 256:
            lines = size if packed else ((width * depth + 31) // 32 + (width + 31) // 32) * 4 * width
            yield at, data[at:at + 40 + 4 * colors + lines]


def sizes_in_ico(data):
    if data[:4] != b"\0\0\1\0" or len(data) < 6:
        return []
    heads = [data[i:i + 16] for i in range(6, 6 + 16 * struct.unpack("<H", data[4:6])[0], 16)]
    return [(at, data[at:at + size]) for size, at in (struct.unpack("<II", head[8:]) if len(head) == 16 else (0, 0) for head in heads)]


def sizes_in_icns(data):
    out, at = [], 8
    while data[:4] == b"icns" and at + 8 <= len(data):
        kind, size = struct.unpack(">4sI", data[at:at + 8])
        if kind not in (b"info", b"TOC ", b"icnV", b"name"):
            out.append((at + 8, data[at + 8:at + size]))
        at += max(size, 8)
    return out


def pictures_in(name, data):
    """The pictures in a file: where, its bytes, and what read() makes of them."""
    if not data or name.endswith(".png") and is_large(data):
        return []
    if name.endswith(".png"):
        parts = [(0, data)]
    elif name.endswith((".ico", ".icns")):
        parts = (sizes_in_ico if name.endswith(".ico") else sizes_in_icns)(data) or [(0, data)]
    elif name.endswith(".svg"):
        parts = [(part.start(1), from_base64(part[1])) for part in re.finditer(rb"data:image/[\w+.-]+;base64,([^\"')]*)", data)]
    else:  # a Windows program with its icons
        parts = [*pngs_in(data), *dibs_in(data)]
    return [(at, raw, read(raw)) for at, raw in parts]


def from_base64(text):
    text = re.sub(rb"[^A-Za-z0-9+/]", b"", text)
    return base64.b64decode(text[:len(text) - (len(text) % 4 == 1)] + b"==")  # one letter too many: it was cut off


def missing_in(program):
    """How many pictures of the fork's icon are not in the Windows program, and how many there are."""
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "../..", OWN_ICON), "rb") as file:
        own = [raw for _, raw in sizes_in_ico(file.read())]
    return sum(raw not in program for raw in own), len(own)


def is_large(png):
    return png[:4] == b"\x89PNG" and len(png) >= 24 and max(struct.unpack(">II", png[16:24])) > LARGEST


def problem_of(name, data):
    """What is wrong with this file, or "". None: this kind of file is not searched."""
    low = name.lower()
    if re.search(r"(^|/)\._[^/]*$", low):  # what macOS notes about a file, in some zips
        return None
    if not low.endswith(LOOKED_INTO):
        return None
    found = pictures_in(low, data)
    shown = any(pixels_show_mark(p) for _, _, p in found if p) or (low.endswith(".svg") and svg_shows_mark(data.decode("utf-8", "replace")))
    if shown and not STAYS.fullmatch(re.sub(r"^.*?/?resources/", "", name, flags=re.I)):
        return "shows the official app's mark, and is not listed in onslicer/ci/pictures.py"
    problems = []
    if re.search(r"(^|/)onslicer\.exe$", low):
        missing, count = missing_in(data)
        if missing:
            problems.append(f"{missing} of {count} pictures of the fork's icon ({OWN_ICON}) are not in it")
    unread = [(hashlib.sha256(raw).hexdigest(), at, raw) for at, raw, picture in found if not picture]
    unread = [part for part in unread if part[0] not in LOOKED_AT]
    if unread:
        problems.append("\n    ".join([
            f"{len(unread)} of {len(found)} pictures in it cannot be read. Look at each one. If it is not the official app's mark, put its "
            "SHA-256 into LOOKED_AT in onslicer/ci/pictures.py, or teach that file to read it:"] + [
            f"SHA-256 {key}, {len(raw)} bytes at {at}, begins with {raw[:40].hex()}" for key, at, raw in unread]))
    return "\n".join(problems)


def not_read(package):
    """What nobody has looked at in an open zip file, as one line. "" if there is nothing."""
    counts, unknown, large = {}, {}, 0
    for name in package.namelist():
        if name.endswith("/"):
            continue
        end = os.path.splitext(name.lower())[1]
        if end not in NOT_READ + OTHERS + LOOKED_INTO:
            unknown[end] = unknown.get(end, 0) + 1
        elif end in NOT_READ:
            counts[end] = counts.get(end, 0) + 1
        elif end == ".png" and not re.search(r"(^|/)\._[^/]*$", name):
            try:
                with package.open(name) as file:
                    large += is_large(file.read(24))
            except Exception:
                pass  # problems_of() names it
    parts = [f"{counts[end]} {end}" for end in sorted(counts)] + ([f"{large} .png with a side of more than {LARGEST} pixels"] if large else [])
    if unknown:
        parts.append("with an ending that onslicer/ci/pictures.py does not know: " + ", ".join(f"{unknown[end]} {end}" for end in sorted(unknown)))
    return "not looked at: " + ", ".join(parts) if parts else ""


def problems_of(package, searched=None):
    """Of an open zip file. The list searched gets the name of every file that was searched for the mark."""
    found, searched = [], [] if searched is None else searched
    for entry in package.infolist():
        if entry.is_dir():
            continue
        try:
            data = package.read(entry)
        except Exception as error:  # zipfile and zlib have many of them. The finds in the other files still count.
            found.append((entry.filename, f"cannot be read ({type(error).__name__}: {error})"))
        else:
            found.append((entry.filename, problem_of(entry.filename, data)))
            if found[-1][1] is not None and not (entry.filename.lower().endswith(".png") and is_large(data)):
                searched.append(entry.filename)
    if not searched and not any(problem for _, problem in found):
        return ["the package has no pictures"]
    return [f"{name}: {problem}" for name, problem in found if problem]
