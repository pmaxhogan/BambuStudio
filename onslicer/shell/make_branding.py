#!/usr/bin/env python3
"""Draw the fork's own mark, layers that make a ring, in every file that shows the app's mark, and give the setup
wizard's globe the main color.

Writes onslicer/shell/branding/ with the file names of resources/. The package lays that folder over its
resources; the files in resources/ stay as they are. Run it again after a change here or of the main color
in onslicer/theme/colors.txt. The same input gives the same bytes:

    uv run --with pillow==13.0.0 --with resvg-py==0.6.0 onslicer/shell/make_branding.py

The vector files consist of plain paths, because the app's reader of SVG knows no text, masks or clip paths.
"""
import colorsys
import io
import re
import shutil
import struct
from pathlib import Path

import resvg_py
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
TARGET = ROOT / "onslicer" / "shell" / "branding"
MAIN = re.search(r"^main = (#[0-9A-F]{6})$", (ROOT / "onslicer/theme/colors.txt").read_text(), re.M)[1]
GRAY = "#434343"
GLOBE = "web/guide/11/earth.png"  # the setup wizard's region page
GLOBE_FILL = (23, 142, 59)  # the green of its land, which becomes the main color


def number(v):
    return f"{v:.2f}".rstrip("0").rstrip(".")


def bar(x, y, width, height, radius, fill):
    """A rectangle with round corners."""
    n, r = number, number(radius)
    arc = f"A{r} {r} 0 0 1 "
    right, low = x + width, y + height
    return (f'<path d="M{n(x + radius)} {n(y)}H{n(right - radius)}{arc}{n(right)} {n(y + radius)}V{n(low - radius)}'
            f'{arc}{n(right - radius)} {n(low)}H{n(x + radius)}{arc}{n(x)} {n(low - radius)}V{n(y + radius)}'
            f'{arc}{n(x + radius)} {n(y)}Z" fill="{fill}"/>')


# Each drawing is a list of bars: x, y, width, height, radius.
def rows(lines, height, radius):
    return [(x, y, width, height, radius) for y, *bars in lines for x, width in bars]


# On a square of 128, for the tile.
LAYERS = rows([(21.25, (41, 46)), (36.25, (27, 74)), (51.25, (21, 24), (83, 24)), (66.25, (21, 24), (83, 24)),
               (81.25, (27, 74)), (96.25, (41, 46))], 10.5, 5.25)
# The same for up to 24 pixels: fewer bars, on whole pixels at 16.
LAYERS_SMALL = rows([(16, (40, 48)), (40, (24, 24), (80, 24)), (64, (24, 24), (80, 24)), (88, (40, 48))], 16, 4)
# Without a tile the mark fills its picture. On whole pixels at 16 and 32.
PLAIN_SMALL = rows([(0, (3, 10)), (4, (0, 5), (11, 5)), (9, (0, 5), (11, 5)), (13, (3, 10))], 3, 0.75)
TILE = (0, 0, 128, 128, 32)


def draw(bars, fill, scale=1.0, left=0.0, top=0.0):
    return [bar(left + x * scale, top + y * scale, w * scale, h * scale, r * scale, fill) for x, y, w, h, r in bars]


def fitted(bars, width, height, fill):
    """As large as possible, in the middle."""
    x0, y0 = min(b[0] for b in bars), min(b[1] for b in bars)
    w, h = max(b[0] + b[2] for b in bars) - x0, max(b[1] + b[3] for b in bars) - y0
    scale = min(width / w, height / h)
    return draw(bars, fill, scale, (width - w * scale) / 2 - x0 * scale, (height - h * scale) / 2 - y0 * scale)


def svg(width, height, shapes):
    body = "\n".join(shapes)
    return (f'<svg width="{width}" height="{height}" viewBox="0 0 {width} {height}" fill="none" '
            f'xmlns="http://www.w3.org/2000/svg">\n{body}\n</svg>\n')


def tile(small=False, ground=MAIN):
    return svg(128, 128, draw([TILE], ground) + draw(LAYERS_SMALL if small else LAYERS, "white"))


def name(left, base, scale):
    """The word Onslicer, in lines of one width. Each letter starts at x = 0 and stands on y = 0."""
    letters = [("M25 -53A26.5 26.5 0 0 1 25 0A26.5 26.5 0 0 1 25 -53Z", 63),
               ("M0 -37V0M0 -20A16.5 17 0 0 1 33 -20V0", 46),
               ("M26 -31C22 -35.5 18 -37 13.5 -37C6 -37 1.5 -33 1.5 -28C1.5 -22 7 -20.5 14 -19C21 -17.5 27 -15.5 27 -9.5"
                "C27 -3.5 21 0 14 0C8 0 3.5 -1.5 0 -6", 41),
               ("M0 -57V0", 15), ("M0 -37V0M0 -52.5V-51.5", 14),
               ("M31.5 -31.5A18.5 18.5 0 1 0 31.5 -5.5", 44), ("M0 -18.5H37A18.5 18.5 0 1 0 31.5 -5.5", 51),
               ("M0 -37V0M0 -19A17 18 0 0 1 17 -37H18", 18)]
    out = []
    for path, step in letters:
        def place(match):
            command, values = match[1], [float(v) for v in match[2].split()]
            if command == "A":
                rx, ry, turn, large, sweep, x, y = values
                return (f"A{number(rx * scale)} {number(ry * scale)} {turn:.0f} {large:.0f} {sweep:.0f} "
                        f"{number(left + x * scale)} {number(base + y * scale)}")
            if command in "HV":
                return command + number((left if command == "H" else base) + values[0] * scale)
            return command + " ".join(number((base if i % 2 else left) + v * scale) for i, v in enumerate(values))

        out.append(f'<path d="{re.sub(r"([MHVCA])([^MHVCAZ]*)", place, path)}" stroke="white" '
                   f'stroke-width="{number(7.5 * scale)}" stroke-linecap="round" stroke-linejoin="round"/>')
        left += step * scale
    return out


def about():
    """The wide picture of the About window. The app writes the version below the name."""
    mark = draw(LAYERS, "white", 0.95, 63, 48)
    return svg(562, 238, [bar(0, 0, 562, 238, 0, MAIN)] + mark + name(197, 134, 0.93))


def nothing_yet():
    """The place of a print's picture while there is none: a part on a plate, in gray."""
    gray = lambda points: f'<path d="M{"L".join(points.split(","))}Z" fill="#ACACAC"/>'
    return svg(1000, 1000, [bar(0, 0, 1000, 1000, 0, "#EEEEEE"),
                            gray("500 330,602 382,500 434,398 382"), gray("390 400,492 452,492 568,390 516"),
                            gray("610 400,508 452,508 568,610 516"), bar(340, 600, 320, 18, 9, "#ACACAC")])


def pixels(text, width, height=None):
    data = resvg_py.svg_to_bytes(svg_string=text, width=width, height=height or width)
    return Image.open(io.BytesIO(bytes(data))).convert("RGBA")


def picture(size, ground=MAIN):
    return pixels(tile(size <= 24, ground), size)


def plain(size):
    return pixels(svg(size, size, fitted(PLAIN_SMALL, size, size, MAIN)), size)


def globe():
    """Upstream's globe with the hues of the main color: its land gets just that color, the lines a darker one."""
    def hsv(color):
        return colorsys.rgb_to_hsv(*(v / 255 for v in color))

    hue, saturation, value = hsv(bytes.fromhex(MAIN[1:]))
    _, fill_saturation, fill_value = hsv(GLOBE_FILL)
    image = Image.open(ROOT / "resources" / GLOBE).convert("RGBA")
    at, shades = image.load(), {}
    for y in range(image.height):
        for x in range(image.width):
            color = at[x, y]
            if color not in shades:
                _, s, v = hsv(color[:3])
                new = colorsys.hsv_to_rgb(hue, min(1, s * saturation / fill_saturation), min(1, v * value / fill_value))
                shades[color] = (*(round(part * 255) for part in new), color[3])
            at[x, y] = shades[color]
    return image


def framed(size, small):
    """In the Dock an icon has a margin: the tile takes 824 of 1024 pixels."""
    out = Image.new("RGBA", (size, size))
    inner = round(size * 824 / 1024 / 2) * 2
    out.paste(pixels(tile(small), inner), ((size - inner) // 2,) * 2)
    return out


def png(image):
    out = io.BytesIO()
    image.save(out, "PNG", optimize=True)
    return out.getvalue()


def ico(images):
    """Sizes below 256 as bitmaps, 256 as PNG, which every program can read."""
    head, body = struct.pack("<HHH", 0, 1, len(images)), b""
    for image in images:
        size = image.width
        if size < 256:
            colors = image.transpose(Image.FLIP_TOP_BOTTOM).tobytes("raw", "BGRA")
            line = (size + 31) // 32 * 4
            clear = image.transpose(Image.FLIP_TOP_BOTTOM).getchannel("A").tobytes()
            mask = b"".join(sum(1 << (7 - i % 8 + 8 * (line - 1 - i // 8)) for i in range(size)
                                if clear[y * size + i] == 0).to_bytes(line, "big") for y in range(size))
            data = struct.pack("<IiiHHIIiiII", 40, size, 2 * size, 1, 32, 0, len(colors) + len(mask), 0, 0, 0, 0) + colors + mask
        else:
            data = png(image)
        head += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(data), 6 + 16 * len(images) + len(body))
        body += data
    return head + body


def icns():
    # Kind, pixels, and whether it is shown at 16 points.
    kinds = ((b"icp4", 16, True), (b"ic11", 32, True), (b"icp5", 32, False), (b"ic12", 64, False), (b"ic07", 128, False),
             (b"ic13", 256, False), (b"ic08", 256, False), (b"ic14", 512, False), (b"ic09", 512, False), (b"ic10", 1024, False))
    chunks = b""
    for kind, size, small in kinds:
        data = png(framed(size, small))
        chunks += kind + struct.pack(">I", len(data) + 8) + data
    return b"icns" + struct.pack(">I", len(chunks) + 8) + chunks


def files():
    sizes = (16, 20, 24, 32, 40, 48, 64, 256)
    see_through = picture(192)
    see_through.putalpha(see_through.getchannel("A").point(lambda a: (a + 1) // 2))
    on_white = Image.new("RGB", (399, 517), "white")
    mark = pixels(svg(399, 517, fitted(LAYERS, 399, 517, MAIN)), 399, 517)
    on_white.paste(mark, mask=mark)
    app, mac = ico([picture(s) for s in sizes]), icns()
    return {
        "Icon.icns": mac,
        "images/BambuStudio.icns": mac,
        "images/gcode.icns": mac,
        "images/BambuStudio.ico": app,
        # Title bars. Windows takes the picture of 32 pixels and makes it smaller, so all are the small drawing.
        "images/BambuStudioTitle.ico": ico([plain(s) for s in sizes]),
        "images/BambuStudio-mac_256px.ico": ico([framed(256, False)]),
        "images/BambuStudio.svg": tile(),
        "images/BambuStudio_about.svg": about(),
        # The splash screen centers a picture that is 94 wide.
        "images/splash_logo.svg": svg(94, 122, fitted(LAYERS, 94, 122, MAIN)),
        "images/BambuStudio.png": png(picture(154)),
        "images/BambuStudio_32px.png": png(picture(32)),
        "images/BambuStudio_128px.png": png(picture(128)),
        "images/BambuStudio_192px.png": png(picture(192)),
        "images/BambuStudio-mac_128px.png": png(picture(128)),
        "images/BambuStudio_192px_transparent.png": png(see_through),
        "images/BambuStudio_192px_grayscale.png": png(picture(192, GRAY)),
        # The icon of a window, always 16 pixels.
        "images/thermal_preconditioning_title.svg": svg(16, 16, fitted(PLAIN_SMALL, 16, 16, MAIN)),
        "web/image/logo.png": png(picture(154)),
        "web/image/logo2.png": png(on_white),
        GLOBE: png(globe()),
        "web/filament_create/img/logo.svg": svg(14, 22, fitted(PLAIN_SMALL, 14, 22, MAIN)),
        # Not the mark: it would say nothing about the print.
        "images/monitor_placeholder.svg": nothing_yet(),
    }


def main():
    made = files()
    shutil.rmtree(TARGET, ignore_errors=True)
    for path, content in made.items():
        if not (ROOT / "resources" / path).is_file():
            raise SystemExit(f"resources/{path} is gone. Where does the app show its mark now?")
        (TARGET / path).parent.mkdir(parents=True, exist_ok=True)
        (TARGET / path).write_bytes(content if isinstance(content, bytes) else content.encode("ascii"))
    print(f"{len(made)} files in {TARGET.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
