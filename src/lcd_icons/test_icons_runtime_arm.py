"""Replay the left-badge native hooks, veneers and scoping in Unicorn."""
import os
from pathlib import Path
import struct
import sys
import unittest
import zlib

from unicorn import Uc, UcError, UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_INTR, UC_MODE_ARM
from unicorn.arm_const import (
    UC_ARM_REG_C1_C0_2, UC_ARM_REG_CPSR, UC_ARM_REG_FPEXC, UC_ARM_REG_LR, UC_ARM_REG_PC,
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4,
    UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_SP,
)

from build_icons import HERE, ICONS_NAME, RUNTIME_ABI

sys.path.insert(0, str(HERE.parent / "zvc_boot"))
from test_boot_arm import BOOT_BUILD, LCD_ICONS_FILE, PRELOAD, Boot, fixture_recipes, pack_bundle

VIEW, OBJ, MODULE, RAM, STACK = 0x20000000, 0x30000000, 0x41000000, 0x42000000, 0x43000000
DYNAMIC, RETURN = 0x44000000, 0x45000000
RESOLVE, RECORD, SIZE = VIEW + 0x8B7C28, OBJ + 0x85EDB0, VIEW + 0x8B042C
NORMAL_CALL, NORMAL_NATIVE = VIEW + 0x8B785A, VIEW + 0x8B7238
GRID_CALL = VIEW + 0x8B8076
PAS_IMAGE, GEN_IMAGE, RESMGR = VIEW + 0x8B03F4, VIEW + 0x18AAA8, VIEW + 0x18A2C8
IMAGE_SIZE, NATIVE_SIZE, CAVE = OBJ + 0x610B10, VIEW + 0x1864F0, VIEW + 0xA70E30
HOST, UI_VIEW, BELT, ICON, OUT = RAM, RAM + 0x100, RAM + 0x400, RAM + 0x3000, RAM + 0x4000
BASE, VTABLE = BELT + 0x410, VIEW + 0xC16E38
LOG, READ, WIDTH, HEIGHT = RETURN + 0x10, RETURN + 0x20, RETURN + 0x30, RETURN + 0x40
POSITION = RETURN + 0x50
FIRST, STOCK, FOCUSED = 0x0205FF70, 0x0205C870, 6
LUT_FIRST, LUT_SLOTS = FIRST + 12, 18
PACK, IDS = RAM + 0x9000, RAM + 0x9100
R = UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5


def words(*values):
    return struct.pack("<" + "I" * len(values), *values)


def float_word(number):
    return struct.unpack("<I", struct.pack("<f", number))[0]


class IconsRuntime(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.bundle = pack_bundle(fixture_recipes()[:1])
        cls.blob = (BOOT_BUILD / "manual-install" / ICONS_NAME).read_bytes()
        cls.boot = Boot(cls.bundle)
        cls.boot.files[LCD_ICONS_FILE] = cls.blob
        assert cls.boot.run() == 0, cls.boot.logs
        assert b"lcd icon gates installed dormant" in cls.boot.logs, cls.boot.logs
        cls.bridge = PRELOAD + cls.boot.cfg["ICON_BRIDGE_SO"]

    def setUp(self):
        directory = Path(os.environ["ZVC_ARM_FIXTURES"])
        blob = self.blob
        body = blob[16:]
        self.assertEqual(struct.unpack_from("<4sIII", blob), (b"ZVIC", RUNTIME_ABI, len(body), zlib.crc32(body)))
        self.u = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.u.reg_write(UC_ARM_REG_C1_C0_2, 0x00f00000)
        self.u.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
        size = (len(body) + 4095) & ~4095
        self.u.mem_map(MODULE, size)
        self.u.mem_write(MODULE, body)
        self.u.mem_protect(MODULE, size, 5)
        for base, size in ((RAM, 0x10000), (STACK, 0x10000), (RETURN, 0x1000)):
            self.u.mem_map(base, size)
        self.u.mem_write(HOST, words(1, 40, VIEW, OBJ, 0, 0, 0, 0, LOG | 1, READ | 1))
        self.u.mem_write(UI_VIEW + 0x15C, words(RAM + 0x8000, BELT))
        self.u.mem_write(BASE, words(VTABLE))
        self.u.mem_write(ICON, words(RAM + 0x4800))
        self.u.mem_write(RAM + 0x4824, words(WIDTH | 1, HEIGHT | 1))
        self.u.mem_write(RAM + 0x49b8, words(POSITION | 1))

        self.u.mem_map(self.bridge & ~4095, 4096, 3)
        self.u.mem_write(self.bridge, bytes(self.boot.u.mem_read(self.bridge, 28)))
        pages = set()
        for base, name, offsets in (
            (VIEW, "viewUnified2.so", (RESOLVE - VIEW, NORMAL_CALL - VIEW, NORMAL_NATIVE - VIEW, GRID_CALL - VIEW, PAS_IMAGE - VIEW, GEN_IMAGE - VIEW, RESMGR - VIEW, VTABLE - VIEW + 0x1b8, CAVE - VIEW, NATIVE_SIZE - VIEW)),
            (OBJ, "libObj.so", (RECORD - OBJ, IMAGE_SIZE - OBJ)),
        ):
            data = (directory / "ui" / name).read_bytes()
            for offset in offsets:
                addr = base + offset
                page = addr & ~4095
                if page not in pages:
                    self.u.mem_map(page, 4096)
                    pages.add(page)
                if addr == VTABLE + 0x1b8:
                    # Constructor uses the vtable header +8 as vptr.
                    h = struct.unpack_from("<16sHHIIIIIHHHHHH", data)
                    phdr = [struct.unpack_from("<8I", data, h[5] + i * h[9]) for i in range(h[10])]
                    _, off, va, *_ = next(p for p in phdr if p[0] == 1 and p[2] <= offset < p[2] + p[4])
                    entry, = struct.unpack_from("<I", data, offset - va + off)
                    self.assertEqual(entry, RESOLVE - VIEW + 1)
                    normal, = struct.unpack_from("<I", data, offset - va + off - 4)
                    self.assertEqual(normal, NORMAL_NATIVE - VIEW + 1)
                    self.u.mem_write(addr - 4, words(VIEW + normal, VIEW + entry))
                else:
                    patched = self.boot.memory if base == VIEW else self.boot.libobj_memory
                    self.u.mem_write(addr, bytes(patched[offset:offset + 256]))
                self.u.mem_protect(addr & ~4095, 4096, 5)
        self.logs = []
        self.allocations = []
        self.next_map = DYNAMIC
        self.sized = []
        self.stock_lookups = []
        self.width, self.height = 64, 40
        self.bind_native = False
        self.fail_allocate = False
        self.fail_probe = None
        self.bad_measurement = False
        self.u.hook_add(UC_HOOK_INTR, self.syscall)
        self.u.hook_add(UC_HOOK_CODE, self.native)

    def syscall(self, u, interrupt, _):
        self.assertEqual(interrupt, 2)
        n = u.reg_read(UC_ARM_REG_R7)
        a, b, c, d, e, f = (u.reg_read(r) for r in R)
        if n == 5:
            self.assertEqual((self.string(a), b, c), (b"/proc/self/mem", 0, 0))
            result = -13 if self.fail_probe == "open" else 3
        elif n == 180:
            self.assertEqual((a, d, f), (3, 0, 0))
            if self.fail_probe == e:
                result = -5
            else:
                try:
                    u.mem_write(b, bytes(u.mem_read(e, c)))
                    result = c
                except UcError:
                    result = -5
        elif n == 6:
            self.assertEqual(a, 3)
            result = 0
        else:
            self.assertEqual(n, 192)
            self.assertEqual((a, c, d, e, f), (0, 3, 0x22, 0xffffffff, 0))
            self.allocations.append(b)
            if self.fail_allocate:
                result = -12
            else:
                result = self.next_map
                mapped = (b + 4095) & ~4095
                u.mem_map(result, mapped, 3)
                self.next_map += mapped
        u.reg_write(R[0], result & 0xffffffff)

    def string(self, address):
        return bytes(self.u.mem_read(address, 160)).split(b"\0", 1)[0]

    def native(self, u, addr, _, __):
        a, b, c, _d = (u.reg_read(r) for r in R[:4])
        if addr == LOG:
            self.logs.append((self.string(a), struct.unpack("<" + "I" * c, u.mem_read(b, c * 4)) if c else ()))
            value = 0
        elif addr == READ:
            path = self.string(a)
            if path == b"/version.txt":
                text = (b"30110_06.2026060501\n" if os.environ["ZVI_TEST_FIRMWARE"] == "203"
                        else b"30110_05.2025031501\n")
            else:
                raise AssertionError(path)
            if text:
                u.mem_write(b, text)
            value = len(text)
        elif addr in (IMAGE_SIZE, NATIVE_SIZE):
            self.sized.append(a)
            value = a in range(FIRST, LUT_FIRST + 2 * LUT_SLOTS) and not self.bad_measurement
            u.mem_write(b, struct.pack("<H", 64 if value else 0))
            u.mem_write(c, struct.pack("<H", 40 if value else 0))
        elif addr == WIDTH:
            value = float_word(self.width)
        elif addr == HEIGHT:
            value = float_word(self.height)
        elif addr == NORMAL_NATIVE:
            value = STOCK + b if b < 19 else 0x0205C6BD
        elif addr == RESOLVE + 12:
            self.assertEqual(u.reg_read(UC_ARM_REG_R6), a + 0x1040)
            self.return_from_stock((R[4], R[5], UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8))
            value = STOCK + b if b < 19 else 0x0205C6BD
        elif addr == RECORD + 8:
            z = bool(u.reg_read(UC_ARM_REG_CPSR) & (1 << 30))
            self.assertEqual(z, c == 0xffffffff)
            self.return_from_stock((R[4], R[5], UC_ARM_REG_R7))
            self.stock_lookups.append(c)
            u.mem_write(a, words(0, 0))
            value = a
        elif addr == GEN_IMAGE:
            self.assertEqual(a, ICON + 0x1dc)
            u.mem_write(a + 0x210, words(b))
            value = 0
        elif addr in (RESMGR, POSITION):
            value = 0
        elif addr in (NORMAL_CALL + 4, GRID_CALL + 4) or (addr == SIZE + 4 and not self.bind_native):
            u.emu_stop()
            return
        else:
            return
        u.reg_write(R[0], value)
        u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))

    def return_from_stock(self, saved):
        stack = self.u.reg_read(UC_ARM_REG_SP)
        registers = (*saved, UC_ARM_REG_LR)
        values = struct.unpack("<" + "I" * len(registers),
                               self.u.mem_read(stack + 8, 4 * len(registers)))
        for register, value in zip(registers, values):
            self.u.reg_write(register, value)
        self.u.reg_write(UC_ARM_REG_SP, stack + 8 + 4 * len(registers))

    def invoke(self, start, *args, fifth=0):
        self.u.reg_write(UC_ARM_REG_LR, RETURN)
        self.u.reg_write(UC_ARM_REG_SP, STACK + 0xFFF0)
        self.u.mem_write(STACK + 0xFFF0, words(fifth))
        for reg, value in zip(R, args):
            self.u.reg_write(reg, value)
        self.u.emu_start(start | 1, RETURN, count=12000000)
        self.assertIn(self.u.reg_read(UC_ARM_REG_PC), (RETURN, SIZE + 4, NORMAL_CALL + 4, GRID_CALL + 4))
        return self.u.reg_read(R[0])

    def normal(self, belt, index):
        pointer = RAM + 0x7000
        self.u.mem_write(pointer + 44, struct.pack("<H", 0x1357))
        self.u.reg_write(UC_ARM_REG_R6, pointer)
        result = self.invoke(NORMAL_CALL, belt, index, 0, NORMAL_NATIVE | 1)
        self.assertEqual(self.u.reg_read(UC_ARM_REG_R2), 0x1357)
        return result

    def normal_grid(self, belt, index):
        self.u.reg_write(UC_ARM_REG_R9, index + 11)
        result = self.invoke(GRID_CALL, belt, index, 0, NORMAL_NATIVE | 1)
        self.assertEqual(self.u.reg_read(UC_ARM_REG_R1), index + 11)
        return result

    def enter(self, state=0):
        return self.invoke(MODULE, HOST, state, UI_VIEW, self.bridge)

    def lut_pack(self, fingerprint, *ids):
        self.u.mem_write(IDS, b"".join(i.ljust(32, b"\0") for i in (b"", *ids)))
        self.u.mem_write(PACK, words(fingerprint, len(ids) + 1, IDS))

    def assert_badge(self, resid):
        before = len(self.stock_lookups)
        self.u.mem_write(OUT, words(0, 0xffffffff))
        self.assertEqual(self.invoke(RECORD, OUT, 7, resid, 0), OUT)
        record, aux = struct.unpack("<II", self.u.mem_read(OUT, 8))
        self.assertEqual(len(self.stock_lookups), before)
        self.assertNotEqual(record, 0)
        self.assertEqual(aux, 0)
        self.assertEqual(self.u.mem_read(record, 16),
                         words(0x10000000 | resid, 0x80000000, 0x280040, 5120))
        return record

    def assert_stock_size(self, resid, stock):
        self.sized.clear()
        self.invoke(SIZE, resid, OUT, OUT + 2, 0, ICON, resid)
        self.assertEqual(self.u.reg_read(R[5]), stock)
        self.assertEqual(self.sized, [stock])

    def test_lut_cached_ids_after_exit_and_switch(self):
        self.lut_pack(1, b"fuji-provia")
        rt = self.invoke(MODULE, HOST, 0, UI_VIEW, self.bridge, fifth=PACK)
        badges = (self.normal_grid(BASE, 0), self.invoke(RESOLVE, BASE, 0),
                  self.normal_grid(BASE, 1), self.invoke(RESOLVE, BASE, 1))
        self.assertEqual(badges, (FIRST - 2, FIRST - 1, LUT_FIRST, LUT_FIRST + LUT_SLOTS))
        records = {rid: self.assert_badge(rid) for rid in badges}
        for fp in (1, 2):
            if fp == 2:
                self.lut_pack(fp, b"leica-m9-standard")
                self.invoke(MODULE, HOST, rt, UI_VIEW, self.bridge, fifth=PACK)
                self.assertEqual(self.normal_grid(BASE, 1), LUT_FIRST + 2 * LUT_SLOTS)
                # The second pack has not issued its focused slot yet.
                unissued = LUT_FIRST + 3 * LUT_SLOTS
                self.assertEqual(self.invoke(RECORD, OUT, 7, unissued, 0), OUT)
                self.assertEqual(self.stock_lookups, [unissued])
                self.sized.clear()
                self.invoke(SIZE, LUT_FIRST, OUT, OUT + 2, 0, ICON, LUT_FIRST)
                self.assertEqual(self.sized, [])
                self.assertEqual(self.u.mem_read(OUT, 4), words(0x280040))
                self.assertEqual(self.assert_badge(LUT_FIRST), records[LUT_FIRST])
            self.invoke(MODULE, HOST, rt, UI_VIEW | 1, self.bridge)
            self.assertEqual(self.normal_grid(BASE, 0), STOCK)
            self.assertEqual(self.invoke(RESOLVE, BASE, 1), STOCK + 1)
            for rid, ptr in records.items():
                with self.subTest(pack=fp, resid=rid):
                    self.assertEqual(self.assert_badge(rid), ptr)
                    self.assert_stock_size(rid, STOCK + int(rid >= LUT_FIRST))

    def test_lut_pack_switch_keeps_borrowed_record_valid(self):
        rt = self.enter()
        self.assertEqual(self.normal(BASE, 1), FIRST + 1)
        self.invoke(MODULE, HOST, rt, UI_VIEW | 1, self.bridge)
        self.lut_pack(1, b"fuji-provia", *([b"kodak-portra-400"] * 17))
        self.assertEqual(self.invoke(MODULE, HOST, rt, UI_VIEW, self.bridge, fifth=PACK), rt)
        self.assertEqual(self.normal_grid(BASE, 0), FIRST - 2)
        self.assertEqual(self.invoke(RESOLVE, BASE, 0), FIRST - 1)
        for resource in (FIRST - 2, FIRST - 1):
            self.assertEqual(self.invoke(RECORD, OUT, 7, resource, 0), OUT)
            record, aux = struct.unpack("<II", self.u.mem_read(OUT, 8))
            self.assertEqual(aux, 0)
            self.assertEqual(self.u.mem_read(record, 16),
                             words(0x10000000 | resource, 0x80000000, 0x280040, 5120))
        self.assertEqual(self.normal_grid(BASE, 1), LUT_FIRST)
        self.assertEqual(self.normal_grid(BASE, 18), LUT_FIRST + 17)
        self.assertEqual(self.invoke(RESOLVE, BASE, 1), LUT_FIRST + LUT_SLOTS)
        self.assertEqual(self.normal_grid(BASE + 4, 1), STOCK + 1)
        self.assertEqual(self.invoke(RECORD, OUT, 7, LUT_FIRST, 0), OUT)
        old_record, aux = struct.unpack("<II", self.u.mem_read(OUT, 8))
        self.assertEqual(aux, 0)
        self.assertEqual(self.u.mem_read(old_record, 16),
                         words(0x10000000 | LUT_FIRST, 0x80000000, 0x280040, 5120))
        old_image = bytes(self.u.mem_read(old_record + 16, 5120))
        self.bad_measurement = True
        self.invoke(SIZE, LUT_FIRST, OUT, OUT + 2, 0, ICON, LUT_FIRST)
        self.assertEqual(self.u.reg_read(R[5]), LUT_FIRST)
        self.assertEqual(struct.unpack("<HH", self.u.mem_read(OUT, 4)), (64, 40))
        self.bind_native = True
        self.invoke(PAS_IMAGE, ICON, LUT_FIRST)
        self.assertEqual(self.u.mem_read(ICON + 0x1dc + 0x210, 4), words(LUT_FIRST))
        self.bind_native = False
        self.height = 39
        self.invoke(SIZE, LUT_FIRST, OUT, OUT + 2, 0, ICON, LUT_FIRST)
        self.assertEqual(self.u.reg_read(R[5]), STOCK + 1)
        self.assertEqual(self.u.mem_read(ICON + 0x1d8, 4), words(STOCK + 1))
        self.height = 40
        self.invoke(MODULE, HOST, rt, UI_VIEW | 1, self.bridge)
        self.lut_pack(2, b"leica-m9-standard")
        self.fail_allocate = True
        self.assertEqual(self.invoke(MODULE, HOST, rt, UI_VIEW, self.bridge, fifth=PACK), rt)
        self.assertEqual(self.normal_grid(BASE, 1), STOCK + 1)
        self.fail_allocate = False
        self.assertEqual(self.invoke(MODULE, HOST, rt, UI_VIEW, self.bridge, fifth=PACK), rt)
        self.assertEqual(self.normal_grid(BASE, 2), STOCK + 2)
        resource = self.normal_grid(BASE, 1)
        self.assertEqual(resource, LUT_FIRST + 2 * LUT_SLOTS)
        self.assertEqual(self.invoke(RECORD, OUT, 7, resource, 0), OUT)
        new_record, aux = struct.unpack("<II", self.u.mem_read(OUT, 8))
        self.assertEqual(aux, 0)
        self.assertNotEqual(bytes(self.u.mem_read(new_record + 16, 5120)), old_image)
        self.assertEqual(bytes(self.u.mem_read(old_record + 16, 5120)), old_image)
        allocations = list(self.allocations)
        self.invoke(MODULE, HOST, rt, UI_VIEW | 1, self.bridge)
        self.lut_pack(1, b"fuji-provia", *([b"kodak-portra-400"] * 17))
        self.assertEqual(self.invoke(MODULE, HOST, rt, UI_VIEW, self.bridge, fifth=PACK), rt)
        self.assertEqual(self.allocations, allocations)
        self.assertEqual(self.normal_grid(BASE, 1), LUT_FIRST)
        self.assertEqual(self.invoke(RECORD, OUT, 7, LUT_FIRST, 0), OUT)
        self.assertEqual(self.u.mem_read(OUT, 8), words(old_record, 0))
        self.invoke(MODULE, HOST, rt, UI_VIEW | 1, self.bridge)
        self.assertEqual(self.enter(rt), rt)
        self.assertEqual(self.normal_grid(BASE, 1), FIRST + 1)
        self.assertEqual(self.invoke(RECORD, OUT, 7, LUT_FIRST, 0), OUT)
        self.assertEqual(self.u.mem_read(OUT, 8), words(old_record, 0))

    def test_generation_limit_keeps_published_packs(self):
        rt = 0
        for fp in range(1, 20):
            self.lut_pack(fp, b"fuji-provia")
            rt = self.invoke(MODULE, HOST, rt, UI_VIEW, self.bridge, fifth=PACK)
            expected = LUT_FIRST + (fp - 1) * 36 if fp <= 18 else STOCK + 1
            self.assertEqual(self.normal_grid(BASE, 1), expected)
            self.invoke(MODULE, HOST, rt, UI_VIEW | 1, self.bridge)
        self.assert_badge(LUT_FIRST)  # Oldest bank at the traversal limit.
        self.lut_pack(1, b"fuji-provia")
        self.invoke(MODULE, HOST, rt, UI_VIEW, self.bridge, fifth=PACK)
        self.assertEqual(self.normal_grid(BASE, 1), LUT_FIRST)
        self.assertEqual(len(self.allocations), 19)  # Runtime + 18 pinned banks

    def test_hooks_and_scoped_native_fallback(self):
        rt = self.enter()
        self.assertEqual(rt, DYNAMIC)
        self.assertEqual(self.u.mem_read(UI_VIEW + 0x19C, 1), b"\1")
        self.assertEqual(len(self.allocations), 1)
        self.assertGreaterEqual(self.allocations[0], 61636)
        self.assertEqual(self.sized, [])
        self.assertEqual(self.invoke(RESOLVE, BASE + 4, 2), STOCK + 2)
        self.assertEqual(self.normal(BASE + 4, 2), STOCK + 2)
        self.assertEqual(self.invoke(RESOLVE, BASE, 6), STOCK + 6)
        self.assertEqual(self.normal(BASE, 6), STOCK + 6)
        for index in range(6):
            self.assertEqual(self.normal(BASE, index), FIRST + index)
            self.assertEqual(self.invoke(RESOLVE, BASE, index), FIRST + FOCUSED + index)
            resid = FIRST + index
            self.assertEqual(self.invoke(RECORD, OUT, 7, resid, 0), OUT)
            record, aux = struct.unpack("<II", self.u.mem_read(OUT, 8))
            self.assertEqual(aux, 0)
            self.assertEqual(self.u.mem_read(record, 16),
                             words(0x10000000 | resid, 0x80000000, 0x280040, 5120))
        self.assertEqual(self.invoke(RECORD, OUT, 7, 0xffffffff, 0), OUT)
        self.invoke(SIZE, FIRST + 2, OUT, OUT + 2, 0, ICON, FIRST + 2)
        self.assertEqual(self.u.reg_read(R[5]), FIRST + 2)
        self.bad_measurement = True
        self.invoke(SIZE, FIRST + 2, OUT, OUT + 2, 0, ICON, FIRST + 2)
        self.assertEqual(self.u.reg_read(R[5]), STOCK + 2)
        self.bad_measurement = False
        self.width = 63
        self.invoke(SIZE, FIRST + 2, OUT, OUT + 2, 0, ICON, FIRST + 2)
        self.assertEqual(self.u.reg_read(R[5]), STOCK + 2)
        self.assertEqual(self.u.mem_read(ICON + 0x1d8, 4), words(STOCK + 2))
        self.assertEqual(self.sized[-1], STOCK + 2)
        self.u.mem_write(UI_VIEW + 0x19C, b"\0")
        self.assertEqual(self.invoke(MODULE, HOST, rt, UI_VIEW | 1, self.bridge), rt)
        self.assertEqual(self.u.mem_read(UI_VIEW + 0x19C, 1), b"\1")
        self.assertEqual(self.invoke(RESOLVE, BASE, 2), STOCK + 2)
        self.assertEqual(self.normal(BASE, 2), STOCK + 2)
        self.assert_badge(FIRST + 2)
        self.assert_stock_size(FIRST + 2, STOCK + 2)
        self.stock_lookups.clear()
        self.assertEqual(self.invoke(RECORD, OUT, 7, STOCK + 2, 0), OUT)
        self.assertEqual(self.stock_lookups, [STOCK + 2])
        self.assertTrue(any(label.startswith(b"lcd icon RecordPtr") for label, _ in self.logs))
        self.assertTrue(any(label.startswith(b"lcd PAS_Icon") for label, _ in self.logs))
        self.assertEqual(self.enter(rt), rt)
        self.assertEqual(self.invoke(RESOLVE, BASE, 2), FIRST + FOCUSED + 2)

    def test_grid_and_focus_bind_the_visible_native_child(self):
        self.enter()
        self.bind_native = True
        for resolve, variant in ((self.normal, 0), (self.normal_grid, 0),
                                 (lambda belt, row: self.invoke(RESOLVE, belt, row), FOCUSED)):
            for row in range(6):
                resource = resolve(BASE, row)
                self.assertEqual(resource, FIRST + variant + row)
                self.invoke(PAS_IMAGE, ICON, resource)
                self.assertEqual(self.u.mem_read(ICON + 0x1dc + 0x210, 4), words(resource))
        self.invoke(MODULE, HOST, DYNAMIC, UI_VIEW | 1, self.bridge)
        self.assertEqual(self.normal_grid(BASE, 2), STOCK + 2)

    def test_dormant_and_allocation_failure_keep_stock(self):
        self.assertEqual(self.invoke(RESOLVE, BASE, 2), STOCK + 2)
        self.assertEqual(self.normal(BASE, 2), STOCK + 2)
        self.assertEqual(self.invoke(RECORD, OUT, 7, FIRST + 2, 0), OUT)
        self.assertEqual(self.u.mem_read(OUT, 8), bytes(8))
        self.invoke(SIZE, STOCK + 2, OUT, OUT + 2, 0, ICON, STOCK + 2)
        self.assertEqual(self.u.reg_read(R[5]), STOCK + 2)
        self.fail_allocate = True
        self.assertEqual(self.enter(), 0)
        self.assertEqual(self.u.mem_read(self.bridge, 16), bytes(16))
        self.assertEqual(self.u.mem_read(UI_VIEW + 0x19C, 1), b"\0")
        self.assertEqual(self.invoke(RESOLVE, BASE, 2), STOCK + 2)
        self.assertEqual(self.normal(BASE, 2), STOCK + 2)

    def test_unreadable_native_chain_leaves_gates_dormant(self):
        for error in ("open", UI_VIEW + 0x160, BASE, VTABLE + 0x1b4):
            with self.subTest(error=error):
                self.fail_probe = error
                self.assertEqual(self.enter(), 0)
                self.assertEqual(self.u.mem_read(self.bridge, 16), bytes(16))
                self.assertEqual(self.allocations, [])
        self.fail_probe = None
        self.u.mem_write(UI_VIEW + 0x160, words(0x12345000))
        self.assertEqual(self.enter(), 0)
        self.assertEqual(self.allocations, [])

    def test_boot_optional_invalid_images_and_write_failure(self):
        for case in ("crc", "abi", "signature", "pwrite"):
            with self.subTest(case=case):
                boot = Boot(self.bundle)
                image = bytearray(self.blob)
                if case == "crc":
                    image[-1] ^= 1
                if case == "abi":
                    struct.pack_into("<I", image, 4, 3)
                boot.files[LCD_ICONS_FILE] = bytes(image)
                if case == "signature":
                    boot.memory[GRID_CALL - VIEW] ^= 1
                if case == "pwrite":
                    dispatch = boot.dispatch

                    def fail_grid_write(call, a, b, c, e):
                        if call == 181 and e == GRID_CALL:
                            boot.dispatch = dispatch
                            return dispatch(call, a, b, c // 2, e)
                        return dispatch(call, a, b, c, e)

                    boot.dispatch = fail_grid_write
                stock = bytes(boot.memory[RESOLVE - VIEW:RESOLVE - VIEW + 12])
                grid_stock = bytes(boot.memory[GRID_CALL - VIEW:GRID_CALL - VIEW + 4])
                original_lookup = bytes(boot.libobj_memory[RECORD - OBJ:RECORD - OBJ + 8])
                assert boot.run() == 0, boot.logs
                self.assertNotIn(b"lcd icon gates installed", boot.logs)
                self.assertEqual(boot.memory[RESOLVE - VIEW:RESOLVE - VIEW + 12], stock)
                self.assertEqual(boot.memory[GRID_CALL - VIEW:GRID_CALL - VIEW + 4], grid_stock)
                self.assertEqual(boot.libobj_memory[RECORD - OBJ:RECORD - OBJ + 8], original_lookup)
                self.assertEqual(boot.u.mem_read(self.bridge, 28), bytes(28))


if __name__ == "__main__":
    unittest.main(verbosity=2)

