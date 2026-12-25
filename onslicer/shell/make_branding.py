#!/usr/bin/env python3
"""Tint the upstream app icons, so that the fork and the stock app are easy to tell apart.

Reads resources/, writes onslicer/shell/branding/ with the same file names. The build lays that folder over
the packaged resources; the upstream files stay as they are. Run it again when upstream changes an icon:

    uv run --with pillow onslicer/shell/make_branding.py
"""
import colorsys
import io
import re
import struct
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "resources"
TARGET = ROOT / "onslicer" / "shell" / "branding"
UPSTREAM_GREEN = "#00AE42"
FORK_BLUE = "#2F6FED"

SVG = ["images/BambuStudio.svg", "images/splash_logo.svg", "images/BambuStudio_about.svg"]
PNG = ["images/BambuStudio.png"] + [
    f"images/BambuStudio{n}.png" for n in ("_32px", "_128px", "_192px", "_192px_transparent", "-mac_128px")
]
ICO = ["images/BambuStudio.ico", "images/BambuStudioTitle.ico", "images/BambuStudio-mac_256px.ico"]
ICNS = ["images/BambuStudio.icns", "Icon.icns"]


def rgb(text):
    return tuple(int(text[i : i + 2], 16) / 255 for i in (1, 3, 5))


GREEN_HSV = colorsys.rgb_to_hsv(*rgb(UPSTREAM_GREEN))
BLUE_HSV = colorsys.rgb_to_hsv(*rgb(FORK_BLUE))


def tint_pixel(r, g, b):
    h, s, v = colorsys.rgb_to_hsv(r / 255, g / 255, b / 255)
    if s < 0.02:
        return r, g, b
    # The mix of green and white at an anti-aliased edge becomes the same mix of blue and white.
    share = min(1.0, s / GREEN_HSV[1])
    blue = colorsys.hsv_to_rgb(*BLUE_HSV)
    base = v if s > 0.98 else 1.0
    scale = min(1.0, v / GREEN_HSV[2]) if base != 1.0 else 1.0
    return tuple(round(255 * ((1 - share) + share * c * scale)) for c in blue)


def tint(image):
    image = image.convert("RGBA")
    cache = {}
    pixels = []
    for r, g, b, a in image.get_flattened_data():
        if (r, g, b) not in cache:
            cache[(r, g, b)] = tint_pixel(r, g, b)
        pixels.append((*cache[(r, g, b)], a))
    image.putdata(pixels)
    return image


def biggest(path):
    image = Image.open(path)
    if image.format == "ICO":
        image = image.ico.getimage(max(image.ico.sizes()))
    elif image.format == "ICNS":
        image = image.icns.getimage(max(image.info["sizes"], key=lambda s: s[0] * s[2]))
    return image


def main():
    (TARGET / "images").mkdir(parents=True, exist_ok=True)
    for name in SVG:
        text = (SOURCE / name).read_text()
        text = re.sub(re.escape(UPSTREAM_GREEN), FORK_BLUE, text, flags=re.IGNORECASE)
        (TARGET / name).write_text(text, newline="\n")
    for name in PNG:
        tint(Image.open(SOURCE / name)).save(TARGET / name, optimize=True)
    for name in ICO:
        sizes = sorted(Image.open(SOURCE / name).ico.sizes())
        tint(biggest(SOURCE / name)).save(TARGET / name, sizes=sizes)
    for name in ICNS:
        image = tint(biggest(SOURCE / name))
        # Written by hand, because Pillow can only write this format on macOS.
        chunks = b""
        for kind, size in ((b"icp4", 16), (b"icp5", 32), (b"ic07", 128), (b"ic08", 256), (b"ic09", 512), (b"ic10", 1024)):
            out = io.BytesIO()
            image.resize((size, size), Image.LANCZOS).save(out, "PNG", optimize=True)
            chunks += kind + struct.pack(">I", len(out.getvalue()) + 8) + out.getvalue()
        (TARGET / name).write_bytes(b"icns" + struct.pack(">I", len(chunks) + 8) + chunks)


if __name__ == "__main__":
    main()
