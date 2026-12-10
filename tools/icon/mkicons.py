#!/usr/bin/env python3
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
"""Build SheepRazor's application and document icons.

Source art: sheep.png beside this script, the sheep and razor from the
SheepRazor logo (SHEEPRAZOR.jpg) redrawn on the logo's own pixel grid, one
pixel per logo cell.

Writes, under SheepShaver/src:
  MacOSX/SheepShaver.icns                   application icon, before macOS 26
  MacOSX/SheepShaver.icon/Assets/Image.png  layer of the macOS 26+ icon
  MacOSX/SheepVM.icns                       icon of .sheepvm folders
  Windows/SheepShaver.ico                   application icon on Windows

Needs Pillow. On macOS, iconutil makes the .icns files; elsewhere Pillow
does.

Usage: python3 tools/icon/mkicons.py [--out DIR] [--preview DIR]
  --out DIR      write the files under DIR instead of SheepShaver/src
  --preview DIR  also write every size as PNG, and contact sheets
"""

import argparse
import io
import os
import shutil
import struct
import subprocess
import sys
import tempfile

from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))

# Share of the canvas the art's longer side takes.
FILL = 0.90
# Cell size of the art in the macOS 26 icon layer, whose squircle is the
# whole 1024-pixel canvas.
GLASS_CELL = 12


def upscale(cells, k):
    """Each cell becomes a k x k block."""
    return cells.resize((cells.width * k, cells.height * k), Image.NEAREST)


def is_dark(rgb):
    return sum(rgb) < 120


def shrink_keeping_outline(cells, w, h, dark_share):
    """Very small sizes: each pixel takes the cells it covers. A pixel at
    least dark_share outline becomes outline; any other takes the average of its
    other colours; one less than 40% covered stays clear. Averaging alone
    would turn the outline to a grey blur."""
    src = cells.load()
    sx = cells.width / w
    sy = cells.height / h
    out = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    dst = out.load()
    for j in range(h):
        for i in range(w):
            x0, x1 = i * sx, min(cells.width, (i + 1) * sx)
            y0, y1 = j * sy, min(cells.height, (j + 1) * sy)
            area = cover = dark = 0.0
            acc = [0.0, 0.0, 0.0]
            light = 0.0
            for y in range(int(y0), int(-(-y1 // 1))):
                wy = min(y + 1, y1) - max(y, y0)
                for x in range(int(x0), int(-(-x1 // 1))):
                    wgt = wy * (min(x + 1, x1) - max(x, x0))
                    r, g, b, a = src[x, y]
                    area += wgt
                    wa = wgt * a / 255
                    cover += wa
                    if is_dark((r, g, b)):
                        dark += wa
                    else:
                        light += wa
                        acc[0] += r * wa
                        acc[1] += g * wa
                        acc[2] += b * wa
            if area == 0 or cover / area < 0.4:
                continue
            if dark / cover >= dark_share or light == 0:
                dst[i, j] = (18, 15, 14, 255)
            else:
                dst[i, j] = tuple(int(round(c / light)) for c in acc) + (255,)
    return out


def render(cells, size, fill=FILL):
    """The cell art centred on a size x size canvas.

    At two or more pixels per cell, each cell is a block of whole pixels.
    Below that, the art is drawn large and averaged down, with alpha
    premultiplied so that the outline does not leave a pale fringe; but
    from 0.22 to 0.4 pixel per cell, shrink_keeping_outline() does it.
    Thresholds chosen by eye on the sheep and the monitor."""
    if size <= 24:
        fill = 1.0          # every pixel counts
    ideal = fill * size / max(cells.size)
    if ideal >= 2:
        k = int(round(ideal))
        if max(cells.size) * k > size:
            k -= 1
        art = upscale(cells, k)
    elif 0.22 <= ideal < 0.4:
        art = shrink_keeping_outline(cells, max(1, round(cells.width * ideal)),
                                     max(1, round(cells.height * ideal)),
                                     0.55 if ideal < 0.3 else 0.35)
    else:
        big = upscale(cells, 16).convert("RGBa")
        w = max(1, round(cells.width * ideal))
        h = max(1, round(cells.height * ideal))
        art = big.resize((w, h), Image.BOX).convert("RGBA")
    canvas = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    canvas.alpha_composite(art, ((size - art.width) // 2, (size - art.height) // 2))
    return canvas


# --- the document icon: a monitor with the sheep in front ---------------

K = (18, 15, 14, 255)
CASE = (206, 206, 200, 255)
CASE_HI = (238, 238, 232, 255)
CASE_LO = (150, 150, 146, 255)
SCREEN = (110, 118, 206, 255)
SCREEN_HI = (146, 152, 228, 255)
WIN = (250, 248, 244, 255)
WIN_BAR = (190, 190, 186, 255)


def monitor_with_sheep(sheep):
    """A plain monitor in the logo's pixel style, the sheep standing in
    front of its lower left. Same cell size as the sheep."""
    W, H = 84, 84
    im = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)

    def box(x0, y0, x1, y1, c):            # inclusive cell rectangle
        d.rectangle([x0, y0, x1, y1], fill=c)

    # stand: neck and foot
    box(40, 52, 61, 61, K)
    box(42, 52, 59, 59, CASE_LO)
    box(32, 58, 69, 65, K)
    box(34, 60, 67, 63, CASE)
    box(34, 63, 67, 63, CASE_LO)
    # case
    box(16, 2, 83, 55, K)
    box(18, 4, 81, 53, CASE)
    box(18, 4, 81, 5, CASE_HI)
    box(18, 4, 19, 53, CASE_HI)
    box(18, 52, 81, 53, CASE_LO)
    box(80, 4, 81, 53, CASE_LO)
    # screen
    box(23, 8, 76, 47, K)
    box(25, 10, 74, 45, SCREEN)
    box(25, 10, 74, 11, SCREEN_HI)
    # a window on the screen, upper right
    box(47, 14, 71, 33, K)
    box(48, 15, 70, 32, WIN)
    box(48, 15, 70, 18, WIN_BAR)
    for y in (16, 17):
        box(50, y, 68, y, CASE_LO if y == 16 else CASE_HI)
    box(48, 19, 70, 19, K)
    # power light on the case
    box(74, 49, 77, 50, (90, 200, 110, 255))

    im.alpha_composite(sheep, (0, H - sheep.height))
    return im


# --- writers ---------------------------------------------------------------

ICNS_SIZES = [(16, 1), (16, 2), (32, 1), (32, 2), (128, 1), (128, 2),
              (256, 1), (256, 2), (512, 1), (512, 2)]


def write_icns(cells, path, previews):
    imgs = {}
    for pt, scale in ICNS_SIZES:
        px = pt * scale
        if px not in imgs:
            imgs[px] = render(cells, px)
    if previews is not None:
        previews[os.path.basename(path)] = imgs
    if shutil.which("iconutil"):
        with tempfile.TemporaryDirectory() as tmp:
            iconset = os.path.join(tmp, "icon.iconset")
            os.mkdir(iconset)
            for pt, scale in ICNS_SIZES:
                name = "icon_%dx%d%s.png" % (pt, pt, "@2x" if scale == 2 else "")
                imgs[pt * scale].save(os.path.join(iconset, name))
            subprocess.run(["iconutil", "-c", "icns", iconset, "-o", path], check=True)
    else:
        big = imgs[1024]
        big.save(path, append_images=[imgs[s] for s in sorted(imgs) if s != 1024])


def ico_bmp(img):
    """One 32-bit ICO frame: BITMAPINFOHEADER, bottom-up BGRA, AND mask."""
    w, h = img.size
    px = img.tobytes("raw", "BGRA")
    rows = [px[y * w * 4:(y + 1) * w * 4] for y in range(h)]
    xor = b"".join(reversed(rows))
    stride = ((w + 31) // 32) * 4
    alpha = img.getchannel("A").load()
    mask = bytearray()
    for y in reversed(range(h)):
        row = bytearray(stride)
        for x in range(w):
            if alpha[x, y] == 0:
                row[x // 8] |= 0x80 >> (x % 8)
        mask += row
    hdr = struct.pack("<IiiHHIIiiII", 40, w, h * 2, 1, 32, 0,
                      len(xor) + len(mask), 0, 0, 0, 0)
    return hdr + xor + bytes(mask)


def write_ico(cells, path, previews):
    sizes = [256, 64, 48, 32, 24, 16]
    imgs = {s: render(cells, s) for s in sizes}
    if previews is not None:
        previews[os.path.basename(path)] = imgs
    frames = []
    for s in sizes:
        if s == 256:
            buf = io.BytesIO()
            imgs[s].save(buf, "PNG")
            frames.append(buf.getvalue())
        else:
            frames.append(ico_bmp(imgs[s]))
    out = struct.pack("<HHH", 0, 1, len(sizes))
    offset = 6 + 16 * len(sizes)
    for s, data in zip(sizes, frames):
        out += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(data), offset)
        offset += len(data)
    with open(path, "wb") as f:
        f.write(out + b"".join(frames))


def write_glass_layer(cells, path, previews):
    """The layer of the macOS 26+ icon: art only, on a transparent 1024
    canvas. The system draws the squircle, its fill and the glass."""
    art = upscale(cells, GLASS_CELL)
    canvas = Image.new("RGBA", (1024, 1024), (0, 0, 0, 0))
    canvas.alpha_composite(art, ((1024 - art.width) // 2, (1024 - art.height) // 2))
    canvas.save(path)
    if previews is not None:
        previews[os.path.basename(path)] = {1024: canvas}


def contact_sheet(previews, path, bg):
    sizes = [16, 24, 32, 48, 64, 128, 256, 512]
    rows = list(previews.items())
    W = sum(s + 16 for s in sizes) + 16
    H = sum(max(s for s in sizes if s in imgs) + 24 for _, imgs in rows) + 8
    sheet = Image.new("RGBA", (W, H), bg)
    y = 8
    for _, imgs in rows:
        x = 16
        tallest = max(s for s in sizes if s in imgs)
        for s in sizes:
            if s in imgs:
                sheet.alpha_composite(imgs[s], (x, y))
            x += s + 16
        y += tallest + 24
    sheet.save(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(ROOT, "SheepShaver", "src"))
    ap.add_argument("--preview")
    a = ap.parse_args()

    sheep = Image.open(os.path.join(HERE, "sheep.png")).convert("RGBA")
    vm = monitor_with_sheep(sheep)
    previews = {} if a.preview else None

    mac = os.path.join(a.out, "MacOSX")
    win = os.path.join(a.out, "Windows")
    os.makedirs(os.path.join(mac, "SheepShaver.icon", "Assets"), exist_ok=True)
    os.makedirs(win, exist_ok=True)
    write_icns(sheep, os.path.join(mac, "SheepShaver.icns"), previews)
    write_icns(vm, os.path.join(mac, "SheepVM.icns"), previews)
    write_ico(sheep, os.path.join(win, "SheepShaver.ico"), previews)
    write_glass_layer(sheep, os.path.join(mac, "SheepShaver.icon", "Assets", "Image.png"), previews)

    if a.preview:
        os.makedirs(a.preview, exist_ok=True)
        for name, imgs in previews.items():
            for s, im in imgs.items():
                im.save(os.path.join(a.preview, "%s-%d.png" % (name.replace(".", "_"), s)))
        p = dict((k, v) for k, v in previews.items() if not k.endswith(".png"))
        contact_sheet(p, os.path.join(a.preview, "sheet-light.png"), (236, 236, 236, 255))
        contact_sheet(p, os.path.join(a.preview, "sheet-dark.png"), (40, 40, 44, 255))


if __name__ == "__main__":
    sys.exit(main())
