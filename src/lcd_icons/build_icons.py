"""Build the independent ARM brightness-badge prototype."""
import argparse
import hashlib
from functools import cache
from itertools import groupby
import math
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = Path(__file__).resolve().parent
OUT = HERE / "build"
ICONS_NAME = "zvc_lcd_icons.bin"
RUNTIME_ABI = 4
sys.path.insert(0, str(HERE.parent))
from arm_toolchain import arm_tool

LABELS = ("-2", "-1", "0", "+1", "+2", "Sun")
WIDTH, HEIGHT = 64, 40
PREVIEW_NAME = "preview_70x35_4x.png"
COMPARE_NAME = "compare_stock_vs_custom_4x.png"
DISPLAY_WIDTH, DISPLAY_HEIGHT = 70, 35

# Stroke paths in display proportions. Precompress X before sampling the texture.
GLYPHS = {
    "-": (8, (((1, 8), (7, 8)),)),
    "+": (9, (((1, 8), (8, 8)), ((4.5, 4.5), (4.5, 11.5)))),
    "0": (9, (((4.5, 1), (2.7, 1.5), (1.7, 3), (1.2, 5.3), (1.2, 10.7),
               (1.7, 13), (2.7, 14.5), (4.5, 15), (6.3, 14.5), (7.3, 13), (7.8, 10.7),
               (7.8, 5.3), (7.3, 3), (6.3, 1.5), (4.5, 1)),)),
    "1": (8, (((1.5, 4), (4.5, 1.1), (4.5, 14.8)), ((1.4, 14.8), (7.5, 14.8)))),
    "2": (9, (((1.3, 4.1), (2, 2.3), (3.4, 1.2), (5.4, 1.1), (7.1, 2.2),
               (7.7, 4), (7.4, 5.8), (6.3, 7.5), (1.3, 14.8), (8, 14.8)),)),
    "S": (10, (((8.4, 3), (7.2, 1.6), (5.1, 1), (3.3, 1.4), (1.8, 2.6), (1.4, 4.3),
                (2, 5.8), (3.6, 6.9), (6.5, 8), (8.1, 9.3), (8.6, 11), (8.1, 12.9),
                (6.7, 14.3), (4.7, 14.9), (2.5, 14.4), (1.1, 13.2)),)),
    "u": (9, (((1.3, 5.4), (1.3, 11.8), (1.9, 13.7), (3.3, 14.8), (5, 14.8),
                (6.7, 13.6), (7.6, 11.9)), ((7.6, 5.4), (7.6, 14.8)))),
    "n": (9, (((1.4, 14.8), (1.4, 5.4)), ((1.4, 8), (2.6, 6.2), (4.2, 5.3),
                (5.9, 5.5), (7.2, 6.7), (7.6, 8.7), (7.6, 14.8)))),
}


def resample(pixels, width, height, out_width, out_height):
    """Box filter in premultiplied color, then quantize straight RGBA4444."""
    def spans(old, new):
        result = []
        for i in range(new):
            start, end = i * old / new, (i + 1) * old / new
            result.append([(p, max(0, min(p + 1, end) - max(p, start)) / (end - start))
                           for p in range(math.floor(start), math.ceil(end))])
        return result

    out = []
    x_spans = spans(width, out_width)
    for ys in spans(height, out_height):
        for xs in x_spans:
            rgba = [0., 0., 0., 0.]
            for yi, dy in ys:
                for xi, dx in xs:
                    word = pixels[yi * width + xi]
                    weight = (word & 15) * dx * dy
                    rgba[3] += weight
                    for i, shift in enumerate((12, 8, 4)):
                        rgba[i] += ((word >> shift) & 15) * weight
            alpha = round(rgba[3])
            if alpha:
                red, green, blue = (round(v / rgba[3]) for v in rgba[:3])
                out.append(red << 12 | green << 8 | blue << 4 | alpha)
            else:
                out.append(0)
    return tuple(out)


def raster_badge(label, focused=False):
    """Draw measured proportions on the stock-size canvas before texture conversion."""
    # Direct 1:1 64x40 canvas matching stock Std. frame (59x26 px) with zero downscaling.
    width, height = WIDTH, HEIGHT
    pixels = [0] * (width * height)
    ink, outline = (0xD71F, 0x500F) if focused else (0xDDDF, 0x0007)

    def rect(x0, y0, x1, y1, color):
        for y in range(y0, y1):
            pixels[y * width + x0:y * width + x1] = [color] * (x1 - x0)

    # Frame: x=[1..59] (W=59 px), y=[8..33] (H=26 px), exact 1:1 match to stock Std.
    for bounds in ((0, 7, 53, 11), (0, 7, 4, 35), (0, 31, 61, 35), (57, 18, 61, 35)):
        rect(*bounds, outline)
    for bounds in ((1, 8, 52, 10), (1, 8, 3, 34), (1, 32, 60, 34), (58, 19, 60, 34)):
        rect(*bounds, ink)
    if not focused:
        rect(1, 7, 52, 8, 0x0002)
        rect(3, 10, 52, 11, 0x0007)
        rect(0, 11, 1, 31, 0x0005)
        rect(3, 31, 58, 32, 0x0002)
        rect(1, 34, 60, 35, 0x0007)
        rect(60, 19, 61, 34, 0x0004)
    rect(0, 35, 1, 36, 0x0002)
    rect(1, 35, 61, 36, 0x0005)
    rect(1, 36, 61, 37, 0x0002)

    # Four-point diamond sampled at 6 subpixels per axis.
    samples = [(i + 0.5) / 6 for i in range(6)]
    def shape(bounds, classify, colors):
        x0, y0, x1, y1 = bounds
        for y in range(max(0, y0), min(height, y1)):
            for x in range(max(0, x0), min(width, x1)):
                fill = stroke = 0
                for dy in samples:
                    for dx in samples:
                        shade = classify(x + dx, y + dy)
                        fill += shade == 2
                        stroke += shade == 1
                w1, w2 = fill * (colors[0] & 15), stroke * (colors[1] & 15)
                weight = w1 + w2
                alpha = round(weight / 36)
                if alpha:
                    rgb = [round((((colors[0] >> k) & 15) * w1 + ((colors[1] >> k) & 15) * w2) / weight)
                           for k in (12, 8, 4)]
                    pixels[y * width + x] = rgb[0] << 12 | rgb[1] << 8 | rgb[2] << 4 | alpha

    def sparkle(x, y):
        distance = (abs(x - 58.5) / 6.2)**0.55 + (abs(y - 9.5) / 8.8)**0.55
        solid = 0.94 if focused else 0.90
        return 2 if distance <= solid else 1 if distance <= 1 else 0

    shape((51, 2, 64, 17), sparkle, (ink, outline))
    glyphs = [GLYPHS[char] for char in label]
    horizontal, vertical, tracking = 0.96, 1.00, 1.8
    total = sum(advance * horizontal for advance, _ in glyphs) + tracking * (len(glyphs) - 1)
    cursor = (61 - total) / 2
    segments = []
    for advance, paths in glyphs:
        for path in paths:
            for (x0, y0), (x1, y1) in zip(path, path[1:]):
                vx, vy = (x1 - x0) * horizontal, (y1 - y0) * vertical
                segments.append((cursor + x0 * horizontal, 12.5 + y0 * vertical,
                                 vx, vy, 1 / (vx * vx + vy * vy)))
        cursor += advance * horizontal + tracking
    radius = 1.45 if focused else 1.35

    def letter(x, y):
        distance = 99.
        for x0, y0, vx, vy, reciprocal in segments:
            dx, dy = x - x0, y - y0
            t = max(0., min(1., (dx * vx + dy * vy) * reciprocal))
            distance = min(distance, (dx - t * vx)**2 + (dy - t * vy)**2)
        if 11 <= y < 30 and distance <= radius * radius:
            return 2
        return int(distance <= (radius + 1.0)**2)

    shape((4, 10, 56, 31), letter, (ink, outline))
    return pixels


@cache
def textures():
    cases = [(label, focused) for focused in (False, True) for label in (*LABELS, "")]
    images = {case: tuple(raster_badge(*case)) for case in cases}
    # All 1:1 artwork colors are intentional. Only previews are resampled.
    colors = {pixel for image in images.values() for pixel in image}
    if len(colors) > 191:
        raise ValueError(f"RGBA4444 artwork exceeds 191 colors ({len(colors)})")
    return images


def badge(label, focused=False):
    return textures()[label, focused]


def rgba_runs(pixels, indices):
    runs = []
    for word, group in groupby(pixels):
        length = len(tuple(group))
        if length > 1:
            runs.append(0xbf + length - 2)
        runs.append(indices[word])
    return runs


def write_preview(path, image_rows):
    """Enlarge the native-size comparison on one common dark background."""
    zoom, gap = 4, 10
    width, height = DISPLAY_WIDTH * zoom, DISPLAY_HEIGHT * zoom
    w, h = max(map(len, image_rows)) * (width + gap) + gap, len(image_rows) * (height + gap) + gap
    background = (18, 25, 34)
    rows = [bytearray(background * w) for _ in range(h)]
    for iy, line in enumerate(image_rows):
        for ix, pixels in enumerate(line):
            x0, y0 = gap + ix * (width + gap), gap + iy * (height + gap)
            for y in range(DISPLAY_HEIGHT):
                display = bytearray()
                for x in range(DISPLAY_WIDTH):
                    word = pixels[y * DISPLAY_WIDTH + x]
                    alpha = (word & 15) / 15
                    rgb = [round(bg * (1 - alpha) + ((word >> k) & 15) * 17 * alpha)
                           for bg, k in zip(background, (12, 8, 4))]
                    display.extend(bytes(rgb) * zoom)
                for dy in range(zoom):
                    rows[y0 + y * zoom + dy][3*x0:3*(x0 + width)] = display

    def chunk(tag, value):
        return struct.pack(">I", len(value)) + tag + value + struct.pack(">I", zlib.crc32(tag + value))

    path.write_bytes(b"\x89PNG\r\n\x1a\n" +
                     chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(b"".join(b"\0" + row for row in rows), 9)) +
                     chunk(b"IEND", b""))


def run(tool, *args):
    return subprocess.check_output([str(arm_tool(tool)), *map(str, args)], text=True)


def build(output_dir=OUT, runtime=False, trace=False):
    output_dir.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=output_dir) as directory:
        tmp = Path(directory)
        images = [badge(label, focused) for focused in (False, True) for label in LABELS]
        images.extend([badge("", False), badge("", True)])
        palette = sorted({word for image in images for word in image})
        if len(palette) > 191:
            raise ValueError(f"RGBA4444 palette exceeds 191 entries ({len(palette)})")
        indices = {word: index for index, word in enumerate(palette)}
        stream = []
        offsets = {}
        rows = []
        for image in images:
            for start in range(0, len(image), WIDTH):
                scanline = tuple(rgba_runs(image[start:start + WIDTH], indices))
                if scanline not in offsets:
                    offsets[scanline] = len(stream)
                    stream.extend(scanline)
                rows.append(offsets[scanline])
        arrays = {"rgba_palette": palette, "rgba_stream": stream, "rgba_rows": rows}
        (tmp / "rgba.inc").write_text(
            "".join(f"static const {'uint8_t' if name == 'rgba_stream' else 'uint16_t'} {name}[] = {{" + ",".join(map(str, values)) + "};\n"
                    for name, values in arrays.items()), encoding="ascii")
        from lcd_icons.lut_font import generate_lut_font_inc
        (tmp / "lut_font.inc").write_text(generate_lut_font_inc(), encoding="ascii")
        rendered = [resample(image, WIDTH, HEIGHT, DISPLAY_WIDTH, DISPLAY_HEIGHT) for image in images]
        write_preview(tmp / PREVIEW_NAME, [rendered[:6], rendered[6:]])
        stock = OUT / "stock" / "202-image_cmn_43.uxc"
        if stock.is_file():
            from lcd_icons.stock_icons import stock_rows
            write_preview(tmp / COMPARE_NAME, [*stock_rows(stock), rendered[:6], rendered[6:]])
            (tmp / COMPARE_NAME).replace(output_dir / COMPARE_NAME)
        script, elf, raw = tmp / "icons.ld", tmp / "icons.elf", tmp / ICONS_NAME
        script.write_text("SECTIONS { .text 0 : { KEEP(*(.text.zvi_entry)) *(.text*) *(.rodata*) } "
                          ".other : { *(.data*) *(.got*) *(.bss*) *(COMMON) } "
                          "/DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) } }\n"
                          'ASSERT(SIZEOF(.other) == 0, "image must use host-owned state")\n',
                          encoding="ascii")
        entry = "zvi_runtime" if runtime else "zvi_build"
        sources = [HERE / "lcd_icons.c", HERE / "lut_badge.c"]
        if runtime:
            sources.append(HERE / "lcd_icons_runtime.c")
        run("gcc", "-march=armv7-a", "-mthumb", "-mfpu=vfpv3-d16", "-mfloat-abi=softfp", "-Os", "-fPIC", "-ffreestanding", "-fno-builtin",
            "-fno-stack-protector", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
            "-fvisibility=hidden", "-Wall", "-Wextra", "-Werror",
            *(["-DZVC_LCD_WRITE_TRACE"] if trace else []), "-nostdlib", "-Wl,--no-undefined", "-Wl,--build-id=none",
            f"-Wl,-T,{script}", f"-Wl,-e,{entry}", "-I", tmp, *sources, "-o", elf)
        if run("nm", "-u", elf).strip() or "R_ARM_" in run("readelf", "-Wr", elf):
            raise ValueError("icon image has undefined symbols or relocations")
        run("objcopy", "-O", "binary", "-j", ".text", elf, raw)
        blob = raw.read_bytes()
        entries = {}
        for line in run("nm", elf).splitlines():
            address, kind, name = line.split()
            if kind == "T" and name.startswith("zvi_"):
                entries[name] = int(address, 16) | 1
        if not 0 < len(blob) < 65536 or any(offset >= len(blob) for offset in entries.values()):
            raise ValueError("invalid icon image bounds")
        if runtime:
            if entries.get("zvi_runtime") != 1 or len(blob) + 16 > 32768:
                raise ValueError("invalid icon runtime entry or image size")
            blob = struct.pack("<4sIII", b"ZVIC", RUNTIME_ABI, len(blob), zlib.crc32(blob)) + blob
            raw.write_bytes(blob)
        manifest = {
            "abi": RUNTIME_ABI if runtime else 1,
            "bytes": len(blob),
            "sha256": hashlib.sha256(blob).hexdigest(),
            "entries_thumb": entries,
            "bank_bytes": 4 + 12 * (16 + WIDTH * HEIGHT * 2),
            "rgba_run_bytes": len(stream) + 2 * (len(palette) + len(rows)),
        }
        raw.replace(output_dir / raw.name)
        (tmp / PREVIEW_NAME).replace(output_dir / PREVIEW_NAME)
        (tmp / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="ascii")
        (tmp / "manifest.json").replace(output_dir / "manifest.json")
    print(f'{output_dir / ICONS_NAME}: {manifest["bytes"]} B, {manifest["sha256"]}')
    return blob


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", action="store_true")
    parser.add_argument("--trace", action="store_true")
    args = parser.parse_args()
    build(OUT / "runtime" if args.runtime else OUT, runtime=args.runtime, trace=args.trace)
