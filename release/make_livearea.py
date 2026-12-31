#!/usr/bin/env python3
"""Create the Vita bubble icon, LiveArea and loading image from the images of your own GOG installation.

The images are derived from the game's own artwork, so they are not part of this repository: build_vpk.sh runs this tool
on your copy and puts the result into your VPK.

Output in OUT/sce_sys (indexed 8-bit PNGs with 256 palette entries, as the Vita expects them):
  icon0.png                       128 x 128  bubble icon
  livearea/contents/bg.png        840 x 500  LiveArea background
  livearea/contents/startup.png   280 x 158  image above "Start"
  pic0.png                        960 x 544  shown while the game loads

Needs Pillow (pip install pillow) or, on macOS, the system tool sips.

    python3 make_livearea.py "GOG GAME FOLDER" OUT [VERSION SWEP1RCR.EXE]

With VERSION, the loading image shows it at the bottom left, in the game's own small font from the EXE and in the same size as in the main
menu.
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib


# GOG icon, cover as LiveArea background, cockpit image while loading.
SELECTION = {"sce_sys/icon0.png": "icon0-gog.png", "sce_sys/livearea/contents/bg.png": "bg-cover.png",
           "sce_sys/livearea/contents/startup.png": "startup.png", "sce_sys/pic0.png": "pic0-cockpit.png"}


# ---- reading and writing PNG ----

def read_png(path):
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: not a PNG file")
    pos, idat, palette, trns = 8, b"", None, None
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            width, height, depth, color, _, _, interlace = struct.unpack(">IIBBBBB", body)
        elif kind == b"PLTE":
            palette = [tuple(body[i:i + 3]) for i in range(0, len(body), 3)]
        elif kind == b"tRNS":
            trns = body
        elif kind == b"IDAT":
            idat += body
        pos += 12 + length
    if depth != 8 or interlace or color not in (2, 3, 6):
        raise ValueError(f"{path}: only 8-bit, non-interlaced RGB, RGBA or palette PNG files are supported")
    channels = {2: 3, 3: 1, 6: 4}[color]
    raw = zlib.decompress(idat)
    stride = width * channels
    rows, previous = [], bytearray(stride)
    for y in range(height):
        kind = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for x in range(stride):
            a = line[x - channels] if x >= channels else 0
            b = previous[x]
            c = previous[x - channels] if x >= channels else 0
            if kind == 1:
                line[x] = (line[x] + a) & 255
            elif kind == 2:
                line[x] = (line[x] + b) & 255
            elif kind == 3:
                line[x] = (line[x] + (a + b) // 2) & 255
            elif kind == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line)
        previous = line
    pixels = []
    for line in rows:
        for x in range(width):
            if color == 6:
                pixels.append(tuple(line[x * 4:x * 4 + 4]))
            elif color == 2:
                pixels.append(tuple(line[x * 3:x * 3 + 3]) + (255,))
            else:
                index = line[x]
                alpha = trns[index] if trns and index < len(trns) else 255
                pixels.append(palette[index] + (alpha,))
    return width, height, pixels


def chunk(kind, body):
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xffffffff)


def write_indexed_png(path, width, height, indices, palette, alpha):
    palette = list(palette) + [(0, 0, 0, 255)] * (256 - len(palette))  # always 256 entries
    raw = b"".join(b"\x00" + bytes(indices[y * width:(y + 1) * width]) for y in range(height))
    out = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 3, 0, 0, 0))
    out += chunk(b"PLTE", b"".join(bytes(p[:3]) for p in palette))
    if alpha:
        out += chunk(b"tRNS", bytes(p[3] for p in palette))
    out += chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")
    open(path, "wb").write(out)


def write_rgba_png(path, width, height, pixels):
    raw = b"".join(b"\x00" + b"".join(bytes(p) for p in pixels[y * width:(y + 1) * width]) for y in range(height))
    out = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
    out += chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")
    open(path, "wb").write(out)


# ---- colour reduction: median cut on a histogram, then Floyd-Steinberg ----

def median_cut(histogram, colors):
    boxes = [list(histogram.items())]
    while len(boxes) < colors:
        best, spread, axis = None, -1, 0
        for i, box in enumerate(boxes):
            if len(box) < 2:
                continue
            for channel in range(4):
                values = [c[channel] for c, _ in box]
                s = (max(values) - min(values)) * (2 if channel < 3 else 1)
                if s > spread:
                    best, spread, axis = i, s, channel
        if best is None:
            break
        box = sorted(boxes.pop(best), key=lambda item: item[0][axis])
        total, running, cut = sum(n for _, n in box), 0, 1
        for k, (_, n) in enumerate(box):
            running += n
            if running * 2 >= total:
                cut = max(1, min(len(box) - 1, k + 1))
                break
        boxes += [box[:cut], box[cut:]]
    palette = []
    for box in boxes:
        total = sum(n for _, n in box)
        palette.append(tuple(round(sum(c[ch] * n for c, n in box) / total) for ch in range(4)))
    return palette


def quantize(width, height, pixels, alpha):
    histogram = {}
    for p in pixels:
        if alpha and p[3] < 8:
            key = (0, 0, 0, 0)
        else:
            key = (p[0] & 0xf8, p[1] & 0xf8, p[2] & 0xf8, (p[3] & 0xe0) if alpha else 255)
        histogram[key] = histogram.get(key, 0) + 1
    histogram.pop((0, 0, 0, 0), None)
    palette = ([(0, 0, 0, 0)] if alpha else []) + median_cut(histogram, 256 - (1 if alpha else 0))
    cache = {}

    def nearest(r, g, b, a):
        key = (r >> 2, g >> 2, b >> 2, a >> 4)
        if key not in cache:
            cache[key] = min(range(len(palette)), key=lambda i: (palette[i][0] - r) ** 2 * 3 + (palette[i][1] - g) ** 2 * 4
                             + (palette[i][2] - b) ** 2 * 2 + (palette[i][3] - a) ** 2 * 4)
        return cache[key]

    error = [[0.0, 0.0, 0.0] for _ in range(width * 2)]
    indices = bytearray(width * height)
    for y in range(height):
        current, following = error[:width], [[0.0, 0.0, 0.0] for _ in range(width)]
        for x in range(width):
            p = pixels[y * width + x]
            if alpha and p[3] < 8:
                indices[y * width + x] = 0
                continue
            e = current[x]
            r, g, b = (min(255, max(0, round(p[c] + e[c]))) for c in range(3))
            a = p[3] if alpha else 255
            index = nearest(r, g, b, a)
            indices[y * width + x] = index
            q = palette[index]
            d = (r - q[0], g - q[1], b - q[2])
            for c in range(3):
                if x + 1 < width:
                    current[x + 1][c] += d[c] * 7 / 16
                if x > 0:
                    following[x - 1][c] += d[c] * 3 / 16
                following[x][c] += d[c] * 5 / 16
                if x + 1 < width:
                    following[x + 1][c] += d[c] / 16
        error = following + following
    return indices, palette


# ---- image operations ----

def to_png(source, target, size=None):
    """Convert (and optionally resize to size=(width, height)) an image file to PNG, with Pillow or macOS sips."""
    try:
        from PIL import Image
    except ImportError:
        Image = None
    if Image is not None:
        image = Image.open(source).convert("RGBA")
        if size:
            image = image.resize(size, Image.LANCZOS)
        image.save(target)
        return
    if shutil.which("sips") is None:
        raise SystemExit("make_livearea.py needs Pillow (pip install pillow) or the macOS tool sips")
    command = ["sips", "-s", "format", "png"] + (["-z", str(size[1]), str(size[0])] if size else []) + [source, "--out", target]
    subprocess.run(command, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def scaled(path, width, height, work):
    out = os.path.join(work, f"s{len(os.listdir(work))}.png")
    to_png(path, out, (width, height))
    return read_png(out)


def crop(image, x0, y0, width, height):
    w, _, pixels = image
    return width, height, [pixels[(y0 + y) * w + x0 + x] for y in range(height) for x in range(width)]


def save_png(image, work):
    path = os.path.join(work, f"c{len(os.listdir(work))}.png")
    write_rgba_png(path, *image)
    return path


def paste(canvas, image, x0, y0):
    cw, ch, cp = canvas
    w, h, pixels = image
    for y in range(h):
        for x in range(w):
            if not (0 <= x0 + x < cw and 0 <= y0 + y < ch):
                continue
            s = pixels[y * w + x]
            i = (y0 + y) * cw + x0 + x
            d = cp[i]
            a = s[3] / 255
            out_a = a + d[3] / 255 * (1 - a)
            if out_a <= 0:
                continue
            cp[i] = tuple(round((s[c] * a + d[c] * d[3] / 255 * (1 - a)) / out_a) for c in range(3)) + (round(out_a * 255),)


def rounded_panel(width, height, radius, color):
    pixels = []
    for y in range(height):
        for x in range(width):
            dx = max(radius - x, 0, x - (width - 1 - radius))
            dy = max(radius - y, 0, y - (height - 1 - radius))
            inside = dx * dx + dy * dy <= radius * radius
            pixels.append(color if inside else (0, 0, 0, 0))
    return width, height, pixels


# ---- the version on the loading image, in the font of the main menu ----

class Exe:
    """The sections of the game's EXE, read by address."""

    def __init__(self, path):
        self.data = open(path, "rb").read()
        header, = struct.unpack_from("<I", self.data, 0x3C)
        count, = struct.unpack_from("<H", self.data, header + 6)
        base, = struct.unpack_from("<I", self.data, header + 52)
        table = header + 24 + struct.unpack_from("<H", self.data, header + 20)[0]
        self.sections = [struct.unpack_from("<III", self.data, table + 40 * i + 12) for i in range(count)]
        self.sections = [(base + address, length, raw) for address, length, raw in self.sections]

    def read(self, address, form):
        for start, length, raw in self.sections:
            if start <= address and address + struct.calcsize(form) <= start + length:
                return struct.unpack_from(form, self.data, raw + address - start)
        raise ValueError(f"address {address:#x} is not in the EXE")


FONT, FONT_PAGE, FONT_GLYPHS = 0x4BF918, 8, 0x5C  # the smallest font: one page of 64 x 128 points with 4 bits, 16 bytes for every letter
PAGE_WIDTH, PAGE_HEIGHT = 64, 128
POINT = 544 / 480  # pixels for one point of the font, as in the main menu
MARGIN, SHADOW, OPACITY = 12, 1, 176 / 255
# The hyphen of the font looks like a dot. This one is as wide as the bars of the letters, drawn into an empty place of the page (as in the
# main menu, font_pages.c): step, up, back, column, row, width, height.
DASH = (8, -3, -1, 2, 113, 5, 2)


def draw_version(image, exe, text):
    """Write the text at the bottom left: white, partly transparent, with a shadow one point to the right and below."""
    width, height, pixels = image
    page, = exe.read(exe.read(FONT + FONT_PAGE, "<I")[0], f"<{PAGE_WIDTH * PAGE_HEIGHT // 2}s")
    points = [value / 15 for byte in page for value in (byte >> 4, byte & 15)]
    glyphs, = exe.read(FONT + FONT_GLYPHS, "<I")
    for x in range(DASH[5]):
        points[DASH[4] * PAGE_WIDTH + DASH[3] + x], points[(DASH[4] + 1) * PAGE_WIDTH + DASH[3] + x] = 1, 5 / 15
    letters, x, tall = [], 0, 0
    for letter in text.upper():  # the font has capitals only
        step, up, back, u, v, w, h = DASH if letter == "-" else exe.read(glyphs + 16 * (ord(letter) - 32), "<8h")[1:]
        if u >= 0:
            letters.append((x - back, -up, u, v, w, h))
            tall = max(tall, h - up)
        x += step

    def coverage(u, v):
        # Between the points of the font, with the edge drawn together, so that the letters stay sharp.
        u, v = u - 0.5, v - 0.5
        x0, y0 = int(u // 1), int(v // 1)
        fx, fy = u - x0, v - y0
        at = [[points[min(max(y0 + j, 0), PAGE_HEIGHT - 1) * PAGE_WIDTH + min(max(x0 + i, 0), PAGE_WIDTH - 1)] for i in (0, 1)] for j in (0, 1)]
        value = (at[0][0] * (1 - fx) + at[0][1] * fx) * (1 - fy) + (at[1][0] * (1 - fx) + at[1][1] * fx) * fy
        return min(max((value - 0.5) / 0.6 + 0.5, 0), 1)

    for offset, color in ((SHADOW, 0), (0, 255)):
        for right, down, u, v, w, h in letters:
            left = MARGIN + (right + offset) * POINT
            top = height - MARGIN - (tall - down - offset) * POINT
            for y in range(int(top), min(int(top + h * POINT) + 1, height)):
                for x in range(int(left), min(int(left + w * POINT) + 1, width)):
                    s, t = (x + 0.5 - left) / POINT, (y + 0.5 - top) / POINT
                    if 0 <= s < w and 0 <= t < h:
                        a = coverage(u + s, v + t) * OPACITY
                        old = pixels[y * width + x]
                        pixels[y * width + x] = tuple(round(c + (color - c) * a) for c in old[:3]) + old[3:]


def save_indexed(image, path, alpha):
    indices, palette = quantize(*image, alpha)
    write_indexed_png(path, image[0], image[1], indices, palette, alpha)
    print(f"{path}: {image[0]} x {image[1]}, {len(palette)} colours{' with transparency' if alpha else ''}")


def find_icon(game):
    """GOG's icon: in the installation folder, or in a subfolder such as app/ when the installer was extracted with
    innoextract."""
    name = "goggame-1288119483.ico"
    if os.path.isfile(os.path.join(game, name)):
        return os.path.join(game, name)
    for directory, folders, files in os.walk(game):
        folders[:] = sorted(f for f in folders if f.lower() != "data")
        if name in files:
            return os.path.join(directory, name)
    raise SystemExit(f"make_livearea.py: {name} not found in {game} or its subfolders")


def main():
    game, out = sys.argv[1], sys.argv[2]
    version, exe = sys.argv[3:5] if len(sys.argv) > 3 else (None, None)
    images = os.path.join(game, "data", "images")
    needed = [os.path.join(images, f"{name}.TGA") for name in ("splash", "GREYEDSPLASH", "star", "wars", "episode1", "racer")]
    missing = [path for path in needed if not os.path.isfile(path)]
    if missing:
        raise SystemExit(f"make_livearea.py: game image not found: {missing[0]}")
    icon = find_icon(game)
    os.makedirs(out, exist_ok=True)
    work = tempfile.mkdtemp(prefix="livearea-")
    splash = os.path.join(work, "splash.png")
    cockpit = os.path.join(work, "cockpit.png")
    to_png(os.path.join(images, "splash.TGA"), splash)
    to_png(os.path.join(images, "GREYEDSPLASH.TGA"), cockpit)

    # Bubble icon 128 x 128 (the Vita cuts it round).
    data = open(icon, "rb").read()
    count = struct.unpack("<H", data[4:6])[0]
    for i in range(count):
        w, _, _, _, _, _, size, offset = struct.unpack("<BBBBHHII", data[6 + 16 * i:22 + 16 * i])
        if (w or 256) == 256:
            gog = os.path.join(work, "gog256.png")
            open(gog, "wb").write(data[offset:offset + size])
    save_indexed(scaled(save_png(crop(read_png(gog), 40, 40, 176, 176), work), 128, 128, work),
                 os.path.join(out, "icon0-gog.png"), False)
    save_indexed(scaled(save_png(crop(read_png(splash), 30, 175, 300, 300), work), 128, 128, work),
                 os.path.join(out, "icon0-cover.png"), False)
    save_indexed(scaled(save_png(crop(read_png(cockpit), 170, 160, 300, 300), work), 128, 128, work),
                 os.path.join(out, "icon0-cockpit.png"), False)

    # LiveArea background 840 x 500 and loading image 960 x 544: 4:3 to the full width, cut at top and bottom.
    for name, source, bg_y, pic_y in (("cover", splash, 45, 60), ("cockpit", cockpit, 90, 120)):
        bg = crop(scaled(source, 840, 630, work), 0, bg_y, 840, 500)
        save_indexed(bg, os.path.join(out, f"bg-{name}.png"), False)
        pic = crop(scaled(source, 960, 720, work), 0, pic_y, 960, 544)
        if version:
            draw_version(pic, Exe(exe), version)
        save_indexed(pic, os.path.join(out, f"pic0-{name}.png"), False)

    # Start image 280 x 158: the logo from the game's logo parts on a translucent dark panel.
    parts = {}
    for name in ("star", "wars", "episode1", "racer"):
        path = os.path.join(work, f"{name}.png")
        to_png(os.path.join(images, f"{name}.TGA"), path)
        parts[name] = read_png(path)
    logo = (300, 104, [(0, 0, 0, 0)] * (300 * 104))
    paste(logo, parts["star"], 2, 0)
    paste(logo, parts["wars"], 154, 0)
    paste(logo, parts["episode1"], (300 - 283) // 2, 41)
    paste(logo, parts["racer"], (300 - 291) // 2, 68)
    logo = scaled(save_png(logo, work), 248, 86, work)
    startup = rounded_panel(280, 158, 18, (10, 12, 20, 170))
    # Centred, with the same gap at the top as at the left and right, measured at the visible pixels of the logo.
    lw, lh, lp = logo
    seen = [(x, y) for y in range(lh) for x in range(lw) if lp[y * lw + x][3] > 32]
    left, top = min(x for x, _ in seen), min(y for _, y in seen)
    right = max(x for x, _ in seen)
    gap = (280 - (right - left + 1)) // 2
    paste(startup, logo, gap - left, gap - top)
    print(f"start image: logo {right - left + 1} pixels wide, gap {gap}")
    save_indexed(startup, os.path.join(out, "startup.png"), True)

    for target, source in SELECTION.items():
        path = os.path.join(out, target)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        shutil.copyfile(os.path.join(out, source), path)
        print(f"{path} <- {source}")


if __name__ == "__main__":
    main()
