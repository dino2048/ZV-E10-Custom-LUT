"""Replay the standalone brightness-badge image in ARM Unicorn."""
import hashlib
import json
import os
from pathlib import Path
import struct
import unittest

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_PROT_READ, UC_PROT_EXEC
from unicorn.arm_const import (
    UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1,
    UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_SP,
)

from build_icons import HEIGHT, HERE, LABELS, WIDTH, badge, raster_badge, textures
from lut_font import GLYPH_H, GLYPH_ORDER, _raster_glyph_levels, _rle_encode

IMAGE, RAM, STACK, RETURN = 0x41000000, 0x42000000, 0x43000000, 0x44000000
VIEW, OBJ = 0x20000000, 0x30000000
BANK, INPUT, SCOPE, OUT = RAM, RAM + 0x11000, RAM + 0x11100, RAM + 0x11200
BANK_SIZE = 61636
RECORD_SIZE = 5136
FIRST = 0x0205ff10  # Test reservation only.
VIEW_HASH = "bdf0690fbeef898bba1114c5804e88fdb437b5e31598eac32df05925504f6e1a"
OBJ_HASH = {
    202: "bc0deb2f0e94218752e42ce6f5a3576d7456971eb63fbde705ffbd9b3a7fdeea",
    203: "cfdc59b94fa56116e9d99154ca03a2c1aaf6039dd272679b78b0b76e21c722ac",
}


def words(*values):
    return struct.pack("<" + "I" * len(values), *values)


class Icons(unittest.TestCase):
    def setUp(self):
        manifest = json.loads((HERE / "build/manifest.json").read_text(encoding="ascii"))
        blob = (HERE / "build/zvc_lcd_icons.bin").read_bytes()
        self.assertEqual(hashlib.sha256(blob).hexdigest(), manifest["sha256"])
        self.entries = manifest["entries_thumb"]
        self.u = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.u.mem_map(IMAGE, 0x10000)
        self.u.mem_write(IMAGE, blob)
        self.u.mem_protect(IMAGE, 0x10000, UC_PROT_READ | UC_PROT_EXEC)
        self.u.mem_map(RAM, 0x12000, 3)
        self.u.mem_map(STACK, 0x1000, 3)
        self.u.mem_map(RETURN, 0x1000)

    def call(self, name, *args):
        sp = STACK + 0xfe0
        self.u.reg_write(UC_ARM_REG_SP, sp)
        self.u.reg_write(UC_ARM_REG_LR, RETURN)
        for reg, arg in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
            self.u.reg_write(reg, arg)
        if len(args) > 4:
            self.u.mem_write(sp, words(*args[4:]))
        self.u.emu_start(IMAGE + self.entries["zvi_" + name], RETURN, count=1000000)
        self.assertEqual(self.u.reg_read(UC_ARM_REG_PC), RETURN)
        return self.u.reg_read(UC_ARM_REG_R0)

    def test_firmware_gates(self):
        version = int(os.environ["ZVI_TEST_FIRMWARE"])
        fixture = Path(os.environ["ZVC_ARM_FIXTURES"])
        for base, name, offset, digest in (
            (VIEW, "viewUnified2", 0x8b7c28, VIEW_HASH),
            (OBJ, "libObj", 0x85edb0, OBJ_HASH[version]),
        ):
            data = (fixture / "ui" / (name + ".so")).read_bytes()
            self.assertEqual(hashlib.sha256(data).hexdigest(), digest)
            self.u.mem_map(base + (offset & ~4095), 8192)
            self.u.mem_write(base + offset, data[offset:offset + 12])
        self.u.mem_write(INPUT, words(version, 0, VIEW, 0x8b8000, OBJ, 0x860000))
        self.assertEqual(self.call("supported", INPUT), 0)
        self.u.mem_write(INPUT + 4, words(1))
        self.assertEqual(self.call("supported", INPUT), 1)
        for address in (VIEW + 0x8b7c28, OBJ + 0x85edb0):
            first = bytes(self.u.mem_read(address, 1))
            self.u.mem_write(address, bytes([first[0] ^ 1]))
            self.assertEqual(self.call("supported", INPUT), 0)
            self.u.mem_write(address, first)
        self.u.mem_write(INPUT, words(201))
        self.assertEqual(self.call("supported", INPUT), 0)

    def test_linear_rgba4444_records_and_alpha(self):
        self.assertEqual(LABELS, ("-2", "-1", "0", "+1", "+2", "Sun"))
        cases = [(label, focused) for focused in (False, True) for label in LABELS]
        self.assertEqual(len({badge(*case) for case in cases}), 12)
        self.assertEqual(self.call("build", BANK, FIRST, WIDTH, HEIGHT), 1)
        for level, case in enumerate(cases):
            address = BANK + 4 + RECORD_SIZE * level
            self.assertEqual(self.u.mem_read(address, 16),
                             words(0x10000000 | (FIRST + level), 0x80000000, 0x280040, 5120))
            pixels = struct.unpack("<2560H", self.u.mem_read(address + 16, 5120))
            self.assertEqual(pixels, badge(*case))
            self.assertIn(0, pixels)
            self.assertIn(0xD71F if case[1] else 0xDDDF, pixels)
            self.assertTrue(any(0 < (p & 15) < 15 for p in pixels))
        self.assertEqual(self.call("lookup", BANK, FIRST + 12, OUT), 0)

    def test_palette_and_font_runs(self):
        images = textures()
        self.assertEqual(len(images), 14)
        self.assertLessEqual(len({p for image in images.values() for p in image}), 191)
        for case, image in images.items():
            self.assertEqual(image, tuple(raster_badge(*case)))
            self.assertEqual(len(image), WIDTH * HEIGHT)
        self.assertEqual(GLYPH_ORDER, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ+-")
        for ch in GLYPH_ORDER:
            width, levels = _raster_glyph_levels(ch)
            self.assertEqual(len(levels), width * GLYPH_H)
            self.assertLessEqual(4 * width - 6, 50)  # Widest four-character label.
            decoded = [b & 15 for b in _rle_encode(levels) for _ in range((b >> 4) + 1)]
            self.assertEqual(decoded, levels, ch)

    def test_stock_size_frame_palette_and_spark(self):
        for focused in (False, True):
            canvas = raster_badge("Sun", focused)
            def pixel(x, y):
                return canvas[y * WIDTH + x]
            self.assertEqual((WIDTH, HEIGHT, len(canvas)), (64, 40, 2560))
            ink = 0xD71F if focused else 0xDDDF
            self.assertEqual([y for y in range(HEIGHT) if pixel(10, y) == ink], [8, 9, 32, 33])
            self.assertEqual([x for x in range(WIDTH) if pixel(x, 33) == ink], list(range(1, 60)))
            self.assertEqual(pixel(58, 9), ink)
            self.assertTrue(any(0 < (pixel(x, y) & 15) < 15 for y in range(17) for x in range(51, 64)))
            self.assertEqual([pixel(10, y) for y in (7, 10, 31, 34)],
                             [0x500F] * 4 if focused else [2, 7, 2, 7])

    def test_resolver_and_borrowed_lookup_are_scoped(self):
        self.assertEqual(self.call("build", BANK, FIRST, WIDTH, HEIGHT), 1)
        self.u.mem_write(INPUT, bytes([2, 1, 0, 5, 4, 3]))
        belt = 0x50000000
        self.assertEqual(self.call("scope", SCOPE, BANK, belt, INPUT), 1)
        self.assertEqual(self.call("resolve", SCOPE, belt, 0, 17), FIRST + 2)
        self.assertEqual(self.call("resolve", SCOPE, belt + 4, 0, 17), 17)
        self.assertEqual(self.call("resolve", SCOPE, belt, 6, 17), 17)
        self.assertEqual(self.call("resolve", SCOPE, belt, 0, 0xffffffff), 0xffffffff)
        self.u.mem_write(OUT, words(99, 99))
        self.assertEqual(self.call("lookup", BANK, FIRST - 1, OUT), 0)
        self.assertEqual(self.u.mem_read(OUT, 8), words(99, 99))
        self.assertEqual(self.call("lookup", BANK, FIRST + 5, OUT), 1)
        self.assertEqual(self.u.mem_read(OUT, 8), words(BANK + 4 + RECORD_SIZE * 5, 0))
        self.u.mem_write(INPUT, bytes([0, 1, 2, 3, 4, 4]))
        self.assertEqual(self.call("scope", SCOPE, BANK, belt, INPUT), 0)
        self.assertEqual(self.call("resolve", SCOPE, belt, 0, 17), FIRST + 2)

    def test_invalid_dimensions_and_reservation_leave_bank_untouched(self):
        self.u.mem_write(BANK, b"\x5a" * BANK_SIZE)
        for args in ((FIRST, 0, WIDTH - 1, HEIGHT), (FIRST, 0, WIDTH, HEIGHT - 1), (0x03ffffff, 0, WIDTH, HEIGHT),
                     (0, 0, WIDTH, HEIGHT), (FIRST, 2, WIDTH, HEIGHT)):
            self.assertEqual(self.call("build", BANK, *args), 0)
        self.assertEqual(self.u.mem_read(BANK, BANK_SIZE), b"\x5a" * BANK_SIZE)

    def test_lut_short_codes(self):
        for look_id, expected in ((b"kodak-2383", b"2383"), (b"kodak-trix-400", b"TX4"),
                                  (b"kodak-tmax-p3200", b"3200"), (b"cinestill-800t", b"800T"),
                                  (b"FUJI-VELVIA", b"VLV"), (b"custom_42", b"CUST"),
                                  (b"a", b"LUT"), (b"", b"LUT")):
            with self.subTest(look_id=look_id):
                self.u.mem_write(INPUT, look_id + b"\0")
                self.call("make_lut_code", INPUT, OUT)
                self.assertEqual(bytes(self.u.mem_read(OUT, 5)).split(b"\0")[0], expected)


if __name__ == "__main__":
    unittest.main(verbosity=2)
