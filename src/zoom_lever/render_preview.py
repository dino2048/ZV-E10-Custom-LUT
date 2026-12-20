#!/usr/bin/env python3
"""Convert 272x288 RGBA4444 raw dial tiles into a 2x2 PNG contact sheet (pure stdlib)."""
import struct
import sys
import zlib
from pathlib import Path

W, H = 272, 288
NAMES = ("dial_p_idle.raw", "dial_turning.raw", "dial_preset1.raw", "dial_rejected.raw")


def write_png(path: Path, width: int, height: int, rgb_bytes: bytes) -> None:
    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    raw = bytearray()
    stride = width * 3
    for y in range(height):
        raw.append(0)
        raw.extend(rgb_bytes[y * stride:(y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b"")
    path.write_bytes(png)


def composite_tile(raw_bytes: bytes) -> list[tuple[int, int, int]]:
    out = []
    for y in range(H):
        for x in range(W):
            word = struct.unpack_from("<H", raw_bytes, (y * W + x) * 2)[0]
            r = ((word >> 12) & 0xF) * 17
            g = ((word >> 8) & 0xF) * 17
            b = ((word >> 4) & 0xF) * 17
            a = (word & 0xF) * 17
            # Subtle simulated viewfinder gradient background (sky blue-grey to dark)
            bg_r = 45 + (y * 35) // H + ((x ^ y) & 15) // 3
            bg_g = 62 + (y * 45) // H + ((x ^ y) & 15) // 3
            bg_b = 78 + (y * 30) // H + ((x ^ y) & 15) // 3
            inv = 255 - a
            out.append(((r * a + bg_r * inv) // 255, (g * a + bg_g * inv) // 255, (b * a + bg_b * inv) // 255))
    return out


def main() -> None:
    src_dir = Path(sys.argv[1])
    out_png = Path(sys.argv[2])
    tiles = [composite_tile((src_dir / n).read_bytes()) for n in NAMES]
    cw, ch = W * 2, H * 2
    buf = bytearray(cw * ch * 3)
    for idx, pixels in enumerate(tiles):
        ox = (idx % 2) * W
        oy = (idx // 2) * H
        for y in range(H):
            dst_row = ((oy + y) * cw + ox) * 3
            src_row = y * W
            for x in range(W):
                r, g, b = pixels[src_row + x]
                buf[dst_row + x * 3] = r
                buf[dst_row + x * 3 + 1] = g
                buf[dst_row + x * 3 + 2] = b
    write_png(out_png, cw, ch, bytes(buf))
    print(f"Wrote {out_png} ({cw}x{ch})")


if __name__ == "__main__":
    main()
