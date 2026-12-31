"""Replay the isolated touch module against the existing LUT ARM menu harness."""
import hashlib
import json
import os
from pathlib import Path
import struct
import sys
import unittest
import zlib

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "zvc_boot"))
from test_boot_arm import BOOT_BUILD, VIEW, ORIGINAL, LIBOBJ_ORIGINAL, fixture_recipes, pack_bundle
from test_sd_update_arm import LIBOBJ, OBJECT, SETTING_VIEW, Camera, put32
from unicorn import UC_HOOK_CODE, UC_PROT_READ, UC_PROT_EXEC
from unicorn.arm_const import (
    UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1,
    UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5,
    UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8, UC_ARM_REG_R9,
    UC_ARM_REG_R10, UC_ARM_REG_R11, UC_ARM_REG_SP,
)

IMAGE = 0x52000000
STATE = IMAGE + 0x10000
HOST, CONFIG, BASES = STATE + 0x400, STATE + 0x500, STATE + 0x600
BRIDGE = STATE + 0x700
WIDGET_SYSTEM, MSG = STATE + 0x1000, STATE + 0x1a00
UNIT, VTABLE, CACHE = STATE + 0x2000, STATE + 0x2100, STATE + 0x2200
FN, V4 = STATE + 0x3000, 0x54000000
PRESS, RELEASE, HIT, POSITION, CREATE_EVENT = 0x61810c, 0x618000, 0x613334, 0x6172cc, 0x11c89a
SPINAL_ZOOM, SPINAL_ZOOM_GOT_OFF = 0xa85b34, 0xa85e88
SITES = {
    RELEASE: "2d e9 f0 47 88 b0 4f f0 14 08 01 22",
    PRESS: "2d e9 f0 47 88 b0 4f f0 14 09 01 22",
    HIT: "b0 b5 86 b0 02 af 3b 1c 04 46 00 93",
    POSITION: "08 48 90 b5 78 44 08 4c 00 af 00 59",
}
CREATE_EVENT_SIG = "f8 b5 10 20 00 af 0e 46 15 46"
SPINAL_ZOOM_SIG = "f0 b5 d7 b0 d3 4c 0d 46 00 af"
LIB_HASH = {
    202: "bc0deb2f0e94218752e42ce6f5a3576d7456971eb63fbde705ffbd9b3a7fdeea",
    203: "cfdc59b94fa56116e9d99154ca03a2c1aaf6039dd272679b78b0b76e21c722ac",
}


def words(*values):
    return struct.pack("<" + "I" * len(values), *values)


def setting_vtable():
    # Follow the two PC-relative literals and GOT load in ViewSettingMenu's
    # constructor. The writable PT_LOAD has a 0x8000 VA/file offset delta.
    def word(offset):
        return struct.unpack_from("<I", ORIGINAL, offset)[0]

    slot = 0x2f2d10 + word(0x2f2d6c) + word(0x2f2d70)
    table = word(slot - 0x8000) + 8
    rtti = word(table - 4 - 0x8000)
    name = word(rtti + 4 - 0x8000)
    assert ORIGINAL.startswith(b"15ViewSettingMenu\0", name)
    assert word(table + 0x12c - 0x8000) == 0x30412b
    return VIEW + table


class TouchReplay:
    def __init__(self):
        self.firmware = int(os.environ["ZVT_TEST_FIRMWARE"])
        assert hashlib.sha256(LIBOBJ_ORIGINAL).hexdigest() == LIB_HASH[self.firmware]
        self.native_selection = False
        self.cam = Camera(pack_bundle(fixture_recipes()[:1]), None, node_setup=self.setup_selection)
        self.u = self.cam.u
        self.calls, self.stock = [], []
        self.page_updates = self.cam.page_updates
        self.lookup_error = 0
        self.cache_reads = 0
        self.fn = False
        self.pb = False
        self.menu_open = False
        self.orientation = 1
        self.keys = []
        self.created_events = []
        self.pushed_events = []
        self.mfm_events = []
        self.spinal_events = []
        self.caution = self.cam.word(self.cam.root) - 0xfab968
        old_dispatch = self.cam.dispatch
        self.cam.dispatch = lambda n, *args: 123 if n == 224 else old_dispatch(n, *args)
        build = HERE / "build"
        self.manifest = json.loads((build / "manifest.json").read_text(encoding="ascii"))
        # Diagnostic builds have different code and binding offsets. Exercise
        # the exact framed module from the selected boot kit in both modes.
        blob = (BOOT_BUILD / "zvc_menu_touch.bin").read_bytes()
        magic, abi, length, crc = struct.unpack_from("<4sIII", blob)
        assert (magic, abi, length, crc) == (b"ZVMT", 5, len(blob) - 16, zlib.crc32(blob[16:]))
        image = blob[76:]
        offsets = struct.unpack_from("<15I", blob, 16)
        self.manifest["entries_thumb"] = dict(zip(("prepare", "press", "release", "create_event", "spinal_zoom", "mfm_handle", "zoom_ratio"), offsets[:7]))
        self.manifest["binding_slots"] = dict(zip(("state_slot", "resume_press", "resume_release", "resume_create_event", "resume_spinal_zoom", "spinal_got_off", "resume_mfm_handle", "resume_zoom_ratio"), offsets[7:]))
        if BOOT_BUILD.name != "flight-diag":
            assert hashlib.sha256(image).hexdigest() == self.manifest["sha256"]
        size = (len(image) + 4095) & ~4095
        assert 0 < len(image) <= 12288 and self.manifest["state_bytes"] <= HOST - STATE
        self.u.mem_map(IMAGE, size)
        self.u.mem_map(STATE, 0x4000)
        self.u.mem_map(V4, 0x400000)
        self.u.mem_map(LIBOBJ + 0x1300000, 0x200000)
        put32(self.u, OBJECT, VIEW + 0xc09e28)
        put32(self.u, VIEW + 0xc09e28 + 0x1b0, VIEW + 0x8629f9)
        put32(self.u, VIEW + 0xc09e28 + 0x1b4, VIEW + 0x861e07)
        self.u.mem_write(IMAGE, image)
        self.spinal_got_off = struct.unpack_from("<I", LIBOBJ_ORIGINAL, SPINAL_ZOOM_GOT_OFF)[0]
        for name, value in (("state_slot", STATE), ("resume_press", LIBOBJ + PRESS + 13),
                            ("resume_release", LIBOBJ + RELEASE + 13),
                            ("resume_create_event", LIBOBJ + CREATE_EVENT + 11),
                            ("resume_spinal_zoom", LIBOBJ + SPINAL_ZOOM + 11),
                            ("spinal_got_off", self.spinal_got_off),
                            ("resume_mfm_handle", LIBOBJ + 0x145178 + 9),
                            ("resume_zoom_ratio", LIBOBJ + 0x1c4f72 + 11)):
            put32(self.u, IMAGE + self.manifest["binding_slots"][name], value)
        self.u.mem_protect(IMAGE, size, UC_PROT_READ | UC_PROT_EXEC)
        self.u.mem_protect(STATE, 0x1000, 3)  # RW, no execute.
        self.u.mem_write(HOST, words(5, 36, 1, self.firmware, LIBOBJ, 0x135d000, BASES, 0, 0))
        self.u.mem_write(BASES, words(VIEW, self.caution, OBJECT, BRIDGE))
        self.u.mem_write(BRIDGE, words(0, 0, 0, 0, 0x3154565a, 0, 0, 0, 0))
        self.u.mem_write(LIBOBJ + 0x11c000, LIBOBJ_ORIGINAL[0x11c000:0x11d000])
        assert self.u.mem_read(LIBOBJ + CREATE_EVENT, 10) == bytes.fromhex(CREATE_EVENT_SIG)
        self.u.mem_write(LIBOBJ + 0x145000, LIBOBJ_ORIGINAL[0x145000:0x146000])
        assert self.u.mem_read(LIBOBJ + 0x145178, 8) == bytes.fromhex("2de9f84f00af8046")
        self.u.mem_map(LIBOBJ + 0xa85000, 0x1000)
        self.u.mem_write(LIBOBJ + 0xa85000, LIBOBJ_ORIGINAL[0xa85000:0xa86000])
        assert self.u.mem_read(LIBOBJ + SPINAL_ZOOM, 10) == bytes.fromhex(SPINAL_ZOOM_SIG)
        self.u.mem_write(LIBOBJ + 0x613000, LIBOBJ_ORIGINAL[0x613000:0x619000])
        for offset, signature in SITES.items():
            assert self.u.mem_read(LIBOBJ + offset, 12) == bytes.fromhex(signature)

        # Run both stock hit testing and coordinate retrieval. Model a laid
        # out widget and bind the getter's real per-firmware GOT slot.
        a, b = struct.unpack_from("<2I", LIBOBJ_ORIGINAL, 0x6172f0)
        got = LIBOBJ + 0x6172d4 + a + b
        assert LIBOBJ + 0x1300000 <= got < LIBOBJ + 0x1500000
        put32(self.u, got, STATE + 0x800)
        put32(self.u, STATE + 0x800, WIDGET_SYSTEM)
        for address in (UNIT, CACHE, LIBOBJ + PRESS + 12, LIBOBJ + RELEASE + 12,
                        LIBOBJ + CREATE_EVENT + 10, LIBOBJ + SPINAL_ZOOM + 10,
                        LIBOBJ + 0x145178 + 8, LIBOBJ + 0x12c714,
                        VIEW + 0x2f5f64, VIEW + 0x2f77f4,
                        VIEW + 0x590bb4, VIEW + 0x591370, VIEW + 0x59140c, VIEW + 0x5b9584,
                        VIEW + 0x24ce24, VIEW + 0x21dad4, LIBOBJ + 0x5f05ae, LIBOBJ + 0x613bd0,
                        self.caution + 0xb8e126, self.caution + 0xb8e0ca,
                        self.caution + 0xb8e5ea, LIBOBJ + 0x12c650, V4 + 0x23249e):
            self.u.hook_add(UC_HOOK_CODE, self.native, begin=address, end=address)
        put32(self.u, VTABLE + 0x50, UNIT | 1)
        put32(self.u, VTABLE + 0x8c, UNIT | 1)
        put32(self.u, OBJECT + 0x1c, OBJECT)
        self.u.mem_write(OBJECT + 0x21, b"\x02")
        for i in range(7):
            bounds = struct.unpack_from("<4H", self.cam.memory, 0xa8b248 + i * 8)
            assert bounds == struct.unpack_from("<4H", self.cam.memory, 0xa8b2c8 + i * 8)
            assert bounds == (17 + i * 86, 0, 91, 66)
            self.widget(OBJECT + 0xb9c + i * 0x220, *bounds)
            tab = self.cam.child(self.cam.root, i)
            put32(self.u, tab + 16, self.cam.root)
            self.u.mem_write(tab + 28, words(i + 1, i + 1, 2 if i == 0 else 1))
        for i in range(6):
            self.widget(OBJECT + 0x9350 + i * 0x1118, 40, 90 + i * 54, 540, 46)
        for i in range(12):
            self.widget(OBJECT + 0x166b4 + i * 0x220, 100 + 30 * i, 430, 24, 20)
        put32(self.u, self.cam.root + 24, 1)
        self.exposure_tab = self.cam.child(self.cam.root, 0)
        self.install_exposure_pages()
        self.attach_setting_view()

    def setup_selection(self, cam, vtable):
        # Bind before SetRoot: the custom tab copies slot 46 at mount time.
        base = vtable - 0xfab968
        cam.u.mem_map((base + 0xb8e000) & ~4095, 0x2000)
        path = os.environ.get("ZVC_CAUTION_CONFIG")
        if not path:
            return
        image = Path(path).read_bytes()
        assert hashlib.sha256(image).hexdigest() == (
            "14f42cc09ee1b9ddde5352482c13b68e5a5e97d9d79e8456087b5e0b7af6ff6a")
        cam.u.mem_write(base + 0xb8e000, image[0xb8e000:0xb8f000])
        for slot, offset in ((7, 0xb8e0b7), (13, 0xb8e15f), (46, 0xb8e56b),
                             (47, 0xb8e5eb), (60, 0xb8e7dd), (61, 0xb8e80b)):
            put32(cam.u, vtable + 4 * slot, base + offset)
        self.native_selection = True

    def attach_setting_view(self):
        manager = STATE + 0x3800
        got, slot = {202: (0x13dc76c, 0x14921d4),
                     203: (0x13dc7b4, 0x149221c)}[self.firmware]
        put32(self.u, LIBOBJ + got, LIBOBJ + slot)
        put32(self.u, LIBOBJ + slot, manager)
        self.u.mem_write(manager, words(1, manager + 0x40))
        put32(self.u, manager + 0x20, manager + 0x60)
        put32(self.u, manager + 0x40, SETTING_VIEW)
        put32(self.u, manager + 0x64, SETTING_VIEW)
        self.u.mem_write(SETTING_VIEW, words(setting_vtable(), 1))

    def install_exposure_pages(self):
        # The actual Custom LUT mount is already in the ARM harness. Model
        # the independent Mods expansion with its preserved 11-page graph
        # plus one page; point to the last page to catch fixed-page assumptions.
        table, pages = 0x70080000, 0x70081000
        row_vtable = self.cam.word(self.cam.root)
        for i in range(12):
            page = pages + i * 0x100
            put32(self.u, table + 4 * i, page)
            self.u.mem_write(page, words(row_vtable, page + 0x30, 3, 0, self.exposure_tab, 3, 1,
                                         i + 1, i + 1, 2 if i == 11 else 1))
            for j in range(3):
                leaf = page + 0x40 + j * 0x20
                put32(self.u, page + 0x30 + 4 * j, leaf)
                self.u.mem_write(leaf, words(row_vtable, 0, 0, 0, page, 4, 0))
        self.u.mem_write(self.exposure_tab + 4, words(table, 12))
        put32(self.u, self.exposure_tab + 24, 12)
        self.exposure_table = table
        self.exposure_page = pages + 11 * 0x100

    def install_three_pages(self):
        c = self.cam
        tab, table = c.child(c.root, 5), 0x70092000
        self.u.mem_write(tab + 4, words(table, 3))
        for i in range(3):
            page = table + 0x100 * (i + 1)
            put32(self.u, table + i * 4, page)
            self.u.mem_write(page, words(c.word(c.root), page + 0x30, 1, 0, tab, 3, 1,
                                         i + 1, i + 1, 2 if i == 0 else 1))
            put32(self.u, page + 0x30, c.stock_row)
        return tab

    def widget(self, widget, x, y, width, height):
        put32(self.u, widget, VTABLE)
        put32(self.u, widget + 0x30, VTABLE)
        self.u.mem_write(widget + 0x90, struct.pack("<4f", x, y, width, height))
        self.u.mem_write(widget + 0x130, bytes(8))

    def native(self, u, address, _size, _user):
        r0, r1, r2, r3 = (u.reg_read(reg) for reg in
                          (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3))
        result = 1
        if address == VIEW + 0x59140c:
            result = int(self.fn)
        elif address == VIEW + 0x591370:
            result = int(self.pb)
        elif address == VIEW + 0x2f5f64:
            root = self.cam.word(r0 + 0x1b8)
            tab_idx = self.cam.word(root + 24)
            tab_node = self.cam.child(root, tab_idx - 1) if tab_idx >= 1 else 0
            result = self.cam.word(tab_node + 24) if tab_node else 0xffffffff
        elif address == VIEW + 0x2f77f4:
            pass
        elif address == VIEW + 0x590bb4:
            result = int(self.menu_open)
        elif address == VIEW + 0x5b9584:
            result = int(self.orientation)
        elif address in (VIEW + 0x24ce24, VIEW + 0x21dad4):
            result = 0
        elif address == LIBOBJ + 0x5f05ae:
            put32(u, r3, self.lookup_error)
            result = 0 if self.lookup_error else OBJECT
        elif address == LIBOBJ + 0x613bd0:
            result = 2
        elif address == self.caution + 0xb8e126:
            if self.native_selection:
                return
            put32(u, r1, self.cam.word(r0 + 24))
        elif address == self.caution + 0xb8e0ca:
            if self.native_selection:
                return
            put32(u, r2, self.cam.child(r0, r1 - 1))
        elif address == self.caution + 0xb8e5ea:
            self.calls.append((1 if r0 == self.cam.root else 2, r0, r1))
            if self.native_selection and (r0 == self.cam.root or r0 == self.exposure_tab):
                return
            self.cam.select_index(r0, r1)
        elif address == LIBOBJ + 0x12c650:
            self.keys.append((r0, r1))
            result = 0
        elif address == LIBOBJ + 0x12c714:
            self.pushed_events.append(r0)
            result = 0
        elif address == LIBOBJ + 0x145178 + 8:
            ev_ptr = u.reg_read(UC_ARM_REG_R8)
            vptr, xy, st, _, flags = struct.unpack("<5I", u.mem_read(ev_ptr, 20))
            y = struct.unpack("<h", struct.pack("<H", xy & 0xffff))[0]
            x = struct.unpack("<h", struct.pack("<H", (xy >> 16) & 0xffff))[0]
            self.mfm_events.append((x, y, st, flags & 0xf))
            sp = u.reg_read(UC_ARM_REG_SP)
            frame = struct.unpack("<10I", u.mem_read(sp, 40))
            for reg, saved in zip((UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5,
                                   UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8,
                                   UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11,
                                   UC_ARM_REG_LR), frame):
                u.reg_write(reg, saved)
            u.reg_write(UC_ARM_REG_SP, sp + 40)
            result = 0
        elif address == V4 + 0x23249e:
            assert r0 == FN
            if r1 in (0, 1):
                put32(u, FN + 0x17c, (self.cam.word(FN + 0x17c) + 2*r1 - 1) % 12)
        elif address == CACHE:
            assert not r0 and r1
            self.cache_reads += 1
            put32(u, r1, 0x125c3008)  # Unmapped, aligned former PAS_MenuListTab.
        elif address == UNIT:
            result = 1
        elif address == LIBOBJ + CREATE_EVENT + 10:
            assert r0 == 16
            ev_id = u.reg_read(UC_ARM_REG_R6)
            flag = u.reg_read(UC_ARM_REG_R5)
            sp = u.reg_read(UC_ARM_REG_SP)
            frame = struct.unpack("<6I", u.mem_read(sp, 24))
            for reg, saved in zip((UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5,
                                   UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_LR), frame):
                u.reg_write(reg, saved)
            u.reg_write(UC_ARM_REG_SP, sp + 24)
            self.created_events.append((ev_id, flag))
            result = 0x55aa0001
        elif address == LIBOBJ + SPINAL_ZOOM + 10:
            assert u.reg_read(UC_ARM_REG_R4) == self.spinal_got_off
            ev_ptr = u.reg_read(UC_ARM_REG_R5)
            assert ev_ptr == r1
            sp = u.reg_read(UC_ARM_REG_SP)
            assert u.reg_read(UC_ARM_REG_R7) == sp
            key, _, val = struct.unpack("<3I", u.mem_read(ev_ptr, 12))
            frame = struct.unpack("<5I", u.mem_read(sp + 348, 20))
            for reg, saved in zip((UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6,
                                   UC_ARM_REG_R7, UC_ARM_REG_LR), frame):
                u.reg_write(reg, saved)
            u.reg_write(UC_ARM_REG_SP, sp + 348 + 20)
            self.spinal_events.append((r0, key, val))
            result = 0
        else:
            press = address == LIBOBJ + PRESS + 12
            assert (r0, r1, r2) == (WIDGET_SYSTEM, MSG, 1)
            assert u.reg_read(UC_ARM_REG_R9 if press else UC_ARM_REG_R8) == 20
            sp = u.reg_read(UC_ARM_REG_SP)
            frame = struct.unpack("<8I", u.mem_read(sp + 32, 32))
            for reg, saved in zip((UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
                                   UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_LR), frame):
                u.reg_write(reg, saved)
            u.reg_write(UC_ARM_REG_SP, sp + 64)
            self.stock.append(press)
            result = 0x90 if press else 0x91
        u.reg_write(UC_ARM_REG_R0, result)
        u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))

    def prepare(self, config=b"menu_touch=1\n"):
        self.u.mem_write(CONFIG, config)
        return self.cam.call(IMAGE + self.manifest["entries_thumb"]["prepare"], STATE, HOST, CONFIG, len(config))

    def install(self):
        assert self.prepare() == 1
        for name, offset in (("press", PRESS), ("release", RELEASE)):
            # The real hooks are only published in this emulated process.
            entry = IMAGE + self.manifest["entries_thumb"][name]
            self.u.mem_write(LIBOBJ + offset, bytes.fromhex("dff800f0") + words(entry) + bytes.fromhex("00bf00bf"))
            self.u.ctl_remove_cache(LIBOBJ + offset, LIBOBJ + offset + 12)
        ce_entry = IMAGE + self.manifest["entries_thumb"]["create_event"]
        self.u.mem_write(LIBOBJ + CREATE_EVENT, bytes.fromhex("00bfdff800f0") + words(ce_entry))
        self.u.ctl_remove_cache(LIBOBJ + CREATE_EVENT, LIBOBJ + CREATE_EVENT + 10)
        sz_entry = IMAGE + self.manifest["entries_thumb"]["spinal_zoom"]
        self.u.mem_write(LIBOBJ + SPINAL_ZOOM, bytes.fromhex("dff800f0") + words(sz_entry) + bytes.fromhex("00bf"))
        self.u.ctl_remove_cache(LIBOBJ + SPINAL_ZOOM, LIBOBJ + SPINAL_ZOOM + 10)
        mfm_entry = IMAGE + self.manifest["entries_thumb"]["mfm_handle"]
        self.u.mem_write(LIBOBJ + 0x145178, bytes.fromhex("dff800f0") + words(mfm_entry))
        self.u.ctl_remove_cache(LIBOBJ + 0x145178, LIBOBJ + 0x145178 + 8)

    def mfm(self, x, y, st, fid=0, vptr=0x11111111):
        ev_addr = STATE + 0x940
        xy = ((x & 0xffff) << 16) | (y & 0xffff)
        self.u.mem_write(ev_addr, words(vptr, xy, st, 0, fid, 0))
        return self.cam.call((LIBOBJ + 0x145178) | 1, ev_addr)

    def create_event(self, ev_id, flag=4):
        return self.cam.call((LIBOBJ + CREATE_EVENT) | 1, 0x12340000, ev_id, flag)

    def spinal_zoom(self, key, val, cb_id=7, *, ev_addr=None, size_bytes=24):
        if ev_addr is None:
            ev_addr = STATE + 0x900
        if size_bytes == 12:
            self.u.mem_write(ev_addr, words(key, 0, val))
        else:
            self.u.mem_write(ev_addr, words(key, 0, val, 0, 0, 0))
        self.cam.call((LIBOBJ + SPINAL_ZOOM) | 1, cb_id, ev_addr)

    def event(self, press, x, y, mouse=0, *, hooks=True):
        self.u.mem_write(MSG + 20, bytes([mouse]))
        if mouse < 4:
            self.u.mem_write(WIDGET_SYSTEM + 0x4a8 + 20 * mouse, struct.pack("<hh", x, y))
        entry = LIBOBJ + (PRESS if press else RELEASE) + 1
        if not hooks:
            entry = IMAGE + self.manifest["entries_thumb"]["press" if press else "release"]
        assert self.cam.call(entry, WIDGET_SYSTEM, MSG) == (0x90 if press else 0x91)

    def tap(self, x, y, **kwargs):
        self.event(True, x, y, **kwargs)
        self.event(False, x, y, **kwargs)


class MenuTouchArm(unittest.TestCase):
    def setUp(self):
        self.r = TouchReplay()

    def test_all_seven_tabs_and_exposure_12_page_tree(self):
        r = self.r
        self.assertEqual(r.cam.word(r.cam.root + 8), 7)
        # The test image must match the framed module included in the boot kit.
        self.assertEqual((BOOT_BUILD / "zvc_menu_touch.bin").read_bytes(),
                         (BOOT_BUILD / "manual-install/zvc_menu_touch.bin").read_bytes())
        self.assertEqual(r.cam.child(r.cam.root, 6), r.cam.tab)
        r.install()
        for i in (2, 3, 4, 5, 6, 7, 1):
            r.tap(17 + (i - 1) * 86 + 42, 28)
            self.assertEqual(r.cam.word(r.cam.root + 24), i)
            if i == 7:
                r.cam.redraw()
                self.assertEqual(r.cam.page_indicator(), "1/5")
        self.assertEqual(r.calls, [(1, r.cam.root, i) for i in (2, 3, 4, 5, 6, 7, 1)])
        # Every stock tab tap (1..6) must invoke ViewSettingMenu::updatePageItems
        # so live setting values and caution grey-outs are queried; Tab 7 is skipped.
        self.assertEqual(r.page_updates, [
            (SETTING_VIEW, 1, 2), (SETTING_VIEW, 1, 3), (SETTING_VIEW, 1, 4),
            (SETTING_VIEW, 1, 5), (SETTING_VIEW, 1, 6), (SETTING_VIEW, 12, 1),
        ])
        self.assertEqual((r.cam.word(SETTING_VIEW + 0x168), r.cam.word(SETTING_VIEW + 0x16c)), (1, 12))
        # Tapping Page 1 dot on Tab 1 must also refresh live items for (page=1, tab=1).
        r.tap(110, 438)
        self.assertEqual(r.cam.word(r.exposure_tab + 24), 1)
        self.assertEqual(r.page_updates[-1], (SETTING_VIEW, 1, 1))
        self.assertEqual((r.cam.word(SETTING_VIEW + 0x168), r.cam.word(SETTING_VIEW + 0x16c)), (1, 1))
        r.tap(100 + 30 * 11 + 10, 438)
        self.assertEqual(r.cam.word(r.exposure_tab + 24), 12)
        self.assertEqual(r.page_updates[-1], (SETTING_VIEW, 12, 1))
        r.tap(120, 158)
        self.assertEqual(r.calls[-1], (2, r.exposure_page, 2))
        self.assertEqual(r.cam.word(r.exposure_tab + 8), 12)
        self.assertEqual(r.cam.word(r.exposure_tab + 24), 12)
        self.assertEqual(r.cam.child(r.exposure_tab, 11), r.exposure_page)
        r.cam.right()
        self.assertEqual(r.cam.events[-1], ("stock-right",))

    def test_stock_row_focus_ok_and_three_page_tab_after_touch(self):
        r = self.r
        c = r.cam
        r.install()
        r.attach_setting_view()
        # Borrow an eligible row (property 12) so the real OK mapper accepts it.
        put32(r.u, c.word(r.exposure_page + 4) + 4, c.manage)
        c.redraw()
        r.tap(120, 158)
        self.assertEqual(c.word(SETTING_VIEW + 0x164), 1)
        self.assertEqual((c.map_key(3), c.map_key(4)), (4, 5))
        put32(r.u, OBJECT + 0x1fc, 3)
        r.tap(120, 158)
        self.assertEqual(c.word(OBJECT + 0x1fc), 3)
        self.assertEqual(r.keys, [(0x15010042, 4), (0x15010042, 2)])
        c.press(5, 1)
        self.assertEqual(c.events[-1], ("stock-ok",))

        tab = r.install_three_pages()
        r.tap(490, 28)
        for pos in (1, 2, 3):
            put32(r.u, tab + 24, pos)
            c.redraw()
            self.assertEqual(c.page_indicator(), f"{pos}/3")
            c.left()
            c.right()
            self.assertEqual(c.events[-2:], [("stock-left",), ("stock-right",)])
        r.event(True, 320, 200)
        r.event(False, 200, 200)
        self.assertEqual(r.keys[-1], (0x15010072, 2))
        # A truncated count on the known extension table must recover on redraw.
        put32(r.u, c.root + 8, 6)
        c.redraw()
        self.assertEqual(c.word(c.root + 8), 7)
        r.tap(570, 28)
        self.assertEqual(c.word(c.root + 24), 7)
        self.assertEqual(c.page_indicator(), "1/5")
        c.right()
        self.assertEqual(c.page_indicator(), "2/5")

    def test_lcd_right_wrap_releases_tab_and_page_selection(self):
        r = self.r
        c = r.cam
        r.install()
        r.attach_setting_view()

        def tap_tab(index):
            r.tap(59 + 86 * (index - 1), 28)
            self.assertEqual(c.word(c.root + 24), index)

        def swipe_right():
            r.event(True, 180, 200)
            r.event(False, 320, 200)
            self.assertEqual(r.keys[-2:], [(0x15010082, 4), (0x15010082, 2)])
            c.right()  # Deliver the recorded event to the firmware key mapper.

        def selected(parent):
            return [i + 1 for i in range(c.word(parent + 8))
                    if c.word(c.child(parent, i) + 36) in (2, 4, 6)]

        tap_tab(7)
        self.assertEqual(selected(c.root), [7])
        for pg in ("2/5", "3/5", "4/5", "5/5"):
            swipe_right()
            self.assertEqual(c.page_indicator(), pg)
        swipe_right()
        self.assertEqual(c.page_indicator(), "1/12")
        self.assertEqual(r.page_updates[-1], (SETTING_VIEW, 1, 1))
        self.assertEqual((c.word(SETTING_VIEW + 0x168), c.word(SETTING_VIEW + 0x16c)), (1, 1))
        self.assertEqual(c.word(c.page + 4), c.root_rows)
        self.assertEqual(c.word(c.tab + 8), 1)
        self.assertEqual(c.word(c.tab + 24), 1)
        self.assertEqual(selected(c.root), [1])
        self.assertEqual(selected(r.exposure_tab), [1])
        tap_tab(2)
        tap_tab(6)
        for source, attempts in ((6, 4), (1, 2)):
            for _ in range(attempts):
                tap_tab(source)
                tap_tab(7)
                self.assertEqual(c.page_indicator(), "1/5")
                self.assertEqual(selected(c.root), [7])
        tap_tab(1)
        c.left()
        self.assertEqual(selected(c.root), [7])
        self.assertEqual(c.page_indicator(), "5/5")
        swipe_right()
        self.assertEqual(selected(c.root), [1])
        tap_tab(7)
        self.assertEqual(selected(c.root), [7])

    def test_thirteen_native_right_swipes_after_lcd_wrap(self):
        r = self.r
        c = r.cam
        r.install()
        r.attach_setting_view()
        r.install_three_pages()
        c.native_right = True
        if r.native_selection:
            # The firmware direction handler uses serial numbers (slot 48).
            vtable = c.word(c.root)
            put32(r.u, vtable + 14 * 4, r.caution + 0xb8e1a9)
            put32(r.u, vtable + 48 * 4, r.caution + 0xb8e60d)

        # Stub the settings-service notification after the native node changes.
        def notify(u, address, size, user):
            u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))

        r.u.hook_add(UC_HOOK_CODE, notify, begin=VIEW + 0x2ffd74, end=VIEW + 0x2ffd74)
        r.tap(570, 28)
        for _ in range(5):
            c.right()
        r.tap(150, 28)
        r.tap(490, 28)
        self.assertEqual(c.page_indicator(), "1/3")
        observed = []
        for _ in range(13):
            r.event(True, 180, 200)
            r.event(False, 320, 200)
            self.assertEqual(r.keys[-2:], [(0x15010082, 4), (0x15010082, 2)])
            c.right()
            c.redraw()
            observed.append((c.word(c.root + 24), c.page_indicator()))
        self.assertEqual(observed, [(6, "2/3"), (6, "3/3"), (7, "1/5"), (7, "2/5"), (7, "3/5"), (7, "4/5"), (7, "5/5")] +
                         [(1, f"{i}/12") for i in range(1, 7)])
        r.tap(570, 28)
        self.assertEqual(c.word(c.root + 24), 7)

    def test_radio_touch_native_confirmation(self):
        r, c, u = self.r, self.r.cam, self.r.u
        r.install()
        r.attach_setting_view()
        r.tap(570, 28)
        c.right()
        c.set_cursor(0)
        c.native_radio = True
        pop = OBJECT + 0xfb20
        # Keep the actual open-position calculation, next/prev cursor stores,
        # getHighlightItemPos, vtable[9] lookup and the patched confirm call.
        for start, end in ((0x88d18c, 0x88d230), (0x88d276, 0x88d2a2),
                           (0x88cfb0, 0x88cfdc), (0x88c72c, 0x88c75a),
                           (0x88ceec, 0x88cf56), (0x860b36, 0x860b4c),
                           (0x861b4e, 0x861bae), (0x2faf0a, 0x2faf5c),
                           (0x303846, 0x303856), (0x3038e8, 0x3038ee)):
            u.mem_write(VIEW + start, ORIGINAL[start:end])

        def popup_plt(uc, address, size, data):
            if address == VIEW + 0x186d6c:
                # Stand in for widget animation, not the tab's selection.
                self.assertEqual(uc.reg_read(UC_ARM_REG_R0), pop)
                uc.mem_write(pop + 0x648d, bytes([uc.reg_read(UC_ARM_REG_R1)]))
                uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
            else:
                uc.reg_write(UC_ARM_REG_PC, VIEW + data + 1)

        for offset, dest in ((0x186d6c, 0), (0x187b2c, 0x88cf08),
                             (0x18a934, 0x88cf38), (0x187e30, 0x860b36)):
            u.hook_add(UC_HOOK_CODE, popup_plt, dest, begin=VIEW + offset, end=VIEW + offset)

        def choose(row_index, target, touch_open=True, touch_confirm=True):
            row = c.popup_row = c.child(c.page, row_index)
            initial = c.word(row + 0x18) - 1
            if touch_open:
                r.keys.clear()
                r.tap(200, 110 + row_index * 54)
                self.assertEqual(r.keys, [(0x15010042, 4), (0x15010042, 2)])
                self.assertEqual(c.word(OBJECT + 0x1fc), initial)
            # A stale index from a different entry route must be repaired too.
            put32(u, OBJECT + 0x1fc, 1 - initial)
            c.press(5, 1)
            self.assertEqual(c.word(OBJECT + 0x1fc), initial)
            put32(u, pop + 0x6490, row)
            u.mem_write(pop + 0x6480, bytes([6]))
            u.mem_write(pop + 0x648e, bytes([1]))
            u.reg_write(UC_ARM_REG_R4, pop)
            c.call(VIEW + 0x88d277, pop, stop=VIEW + 0x88d2a2)
            self.assertEqual(u.mem_read(pop + 0x648c, 2), bytes([0, initial]))
            for pos in (0, 1):
                for base, stride in ((0x1070, 0x398), (0x36a8, 0x220)):
                    r.widget(pop + base + stride * pos, 100, 110 + pos * 50, 350, 45)
            r.keys.clear()
            if touch_confirm:
                r.tap(200, 128 + target * 50)
                keys = [key for key, event in r.keys if event == 4]
                self.assertEqual(r.keys, [(key, ev) for key in keys for ev in (4, 2)])
                self.assertEqual(keys[-1], 0x15010042)
                for key in keys[:-1]:
                    c.call(VIEW + {0x15010062: 0x861b79, 0x15010052: 0x861b4f}[key], OBJECT)
            else:
                self.assertEqual(initial, target)
            u.reg_write(UC_ARM_REG_R4, SETTING_VIEW)
            c.call(VIEW + 0x303847, OBJECT, stop=VIEW + 0x303856)
            item = u.reg_read(UC_ARM_REG_R6)
            self.assertEqual(item, c.child(row, target))
            u.reg_write(UC_ARM_REG_R5, row)
            c.call(VIEW + 0x3038e9, stop=VIEW + 0x3038f2)
            self.assertFalse(c.is_open)
            self.assertEqual(c.word(SETTING_VIEW + 0x164), 1)
            u.mem_write(pop + 0x648e, bytes([0]))

        for target in (1, 0):
            for _ in range(20):
                choose(0, target)
                self.assertEqual(c.files["/setting/zvc/lcd_cal.bin"][5], target)
            choose(0, target, touch_open=False)
            choose(0, target, touch_confirm=False)
        c.set_cursor(4)
        choose(4, c.word(c.child(c.page, 4) + 0x18) - 1)
        if BOOT_BUILD.name == "flight-diag":
            lines = c.files["/setting/zvc/touch_diag.log"].splitlines()
            selects = [line.split() for line in lines if line.split()[1] == b"00000006"]
            self.assertTrue(selects)
            for fields in selects:
                self.assertRegex(fields[0], rb"^[0-9a-f]{8}[.][0-9a-f]{8}$")
                self.assertEqual(len(fields), 10)
                cur, index, selected = (int(n, 16) for n in fields[-3:])
                self.assertEqual((index, selected), (cur, cur + 1))

    def test_scrolled_stock_popup_uses_absolute_highlight(self):
        r, c = self.r, self.r.cam
        r.install()
        r.attach_setting_view()
        pop = OBJECT + 0xfb20
        put32(r.u, SETTING_VIEW + 0x164, 2)
        put32(r.u, pop + 0x6490, c.stock_row)
        put32(r.u, c.stock_row + 8, 12)
        r.u.mem_write(pop + 0x6480, bytes([3]))
        r.u.mem_write(pop + 0x648c, bytes([6, 1, 1]))
        for i in range(3):
            for base, stride in ((0x1070, 0x398), (0x36a8, 0x220)):
                r.widget(pop + base + i * stride, 150, 110 + i * 50, 90, 40)
        for i, directions in enumerate(([0x15010052], [], [0x15010062])):
            r.keys.clear()
            r.tap(180, 120 + 50 * i)
            self.assertEqual(r.keys, [(k, e) for k in directions + [0x15010042] for e in (4, 2)])

    def test_popup_touch_confirm_and_native_cancel_restore_list_keys(self):
        r = self.r
        c = r.cam
        r.install()
        r.attach_setting_view()
        popup = OBJECT + 0xfb20
        put32(r.u, SETTING_VIEW + 0x164, 2)
        c.is_open = True
        put32(r.u, popup + 0x6490, c.manage)
        r.u.mem_write(popup + 0x6480, bytes([1]))
        r.u.mem_write(popup + 0x648e, bytes([1]))
        for offset in (0x1070, 0x36a8, 0x64c, 0x60d8, 0x5c04, 0x2780):
            r.widget(popup + offset, 150, 110, 90, 40)
        self.assertEqual(c.map_key(6), 6)
        r.tap(180, 120)
        self.assertEqual(r.keys, [(0x15010042, 4), (0x15010042, 2)])
        # A real modal may hide the widget from global lookup.
        r.lookup_error = 1
        # The event queue is a spy. Leave this popup open for outside cancel.
        r.tap(700, 400)
        self.assertFalse(c.is_open)
        self.assertEqual(c.word(SETTING_VIEW + 0x164), 1)
        self.assertEqual((c.map_key(3), c.map_key(4)), (4, 5))

    def test_disabled_without_hooks_and_defensive_passthrough(self):
        r = self.r
        for config in (b"", b"menu_touch=0\n", b"menu_touch=1\nx"):
            self.assertEqual(r.prepare(config), 0)
            r.tap(556, 30, hooks=False)
        self.assertEqual(r.calls, [])
        self.assertEqual(r.stock, [True, False] * 3)
        for offset in (PRESS, RELEASE):
            self.assertEqual(r.u.mem_read(LIBOBJ + offset, 12), bytes.fromhex(SITES[offset]))
        r.install()
        r.event(True, 556, 30)
        self.assertEqual(r.prepare(b""), 0)
        r.event(False, 556, 30)
        self.assertEqual(r.calls, [])

    def test_mismatched_sites_and_not_ready_leave_stock_unpatched(self):
        r = self.r
        put32(r.u, HOST + 8, 0)
        self.assertEqual(r.prepare(), 0xffffffff)
        put32(r.u, HOST + 8, 1)
        put32(r.u, HOST + 24, 0)
        self.assertEqual(r.prepare(), 0xffffffff)
        # Site validation now belongs to the boot loader, not zvt_prepare.
        from test_boot_arm import Boot, DATA
        image = (BOOT_BUILD / "zvc_menu_touch.bin").read_bytes()
        # Positive boot gate check: valid image installs all 6 touch gates cleanly.
        ok_boot = Boot(pack_bundle(fixture_recipes()[:1]))
        ok_boot.files[DATA + "zvc_menu_touch.bin"] = image
        self.assertEqual(ok_boot.run(), 0)
        self.assertIn(b"menu touch gates installed", ok_boot.logs)
        for offset in (PRESS, RELEASE):
            boot = Boot(pack_bundle(fixture_recipes()[:1]))
            boot.files[DATA + "zvc_menu_touch.bin"] = image
            boot.libobj_memory[offset] ^= 1
            before = bytes(boot.libobj_memory[RELEASE:PRESS + 12])
            self.assertEqual(boot.run(), 0)
            self.assertEqual(boot.libobj_memory[RELEASE:PRESS + 12], before)
            self.assertNotIn(b"menu touch gates installed", boot.logs)

    def test_menu_under_inactive_and_passive_views(self):
        r = self.r
        r.install()
        vm, idle, osd, vt = (STATE + i for i in (0x3800, 0x3900, 0x3a00, 0x3b00))
        put32(r.u, vm, 4)
        put32(r.u, vm + 0x84, idle)
        put32(r.u, vm + 0x94, osd)
        r.u.mem_write(idle, words(vt, 0))
        put32(r.u, idle + 0x20, VIEW + 0x12345)
        r.u.mem_write(osd, words(vt, 1))
        # Stock ViewBase transforms both return CONTINUE without a trigger table.
        put32(r.u, vt + 0x50, LIBOBJ + 0x139121)
        put32(r.u, vt + 0x5c, LIBOBJ + 0x1390e9)
        # Execute both real transforms including getTriggerTable via the PLT.
        r.u.mem_map(LIBOBJ + 0x89f000, 0x1000)
        for start, end in ((0x109b9c, 0x109ba8), (0x1390e8, 0x13916c),
                           (0x89ff70, 0x89ff78)):
            r.u.mem_write(LIBOBJ + start, LIBOBJ_ORIGINAL[start:end])
        got = {202: 0x13d84bc, 203: 0x13d8504}[r.firmware]
        put32(r.u, LIBOBJ + got, LIBOBJ + 0x89ff71)
        proceed = struct.unpack_from("<I", LIBOBJ_ORIGINAL, 0x8a3b2c)[0]
        for offset in (0x50, 0x5c):
            self.assertEqual(r.cam.call(r.cam.word(vt + offset), osd, 0x15010042),
                             proceed)
        r.tap(231, 28)
        self.assertEqual(r.cam.word(r.cam.root + 24), 3)
        r.widget(OBJECT + 0x9350, 40, 140, 540, 46)
        r.tap(87, 161)
        self.assertEqual(len(r.keys), 2)
        put32(r.u, idle + 4, 1)  # Child with its own input mapping below OSD.
        r.tap(87, 161)
        self.assertEqual(len(r.keys), 2)
        put32(r.u, idle + 4, 0)
        r.tap(87, 161)
        self.assertEqual(len(r.keys), 4)

    def test_issue16_physical_entry_stale_menu_after_lookup_failure(self):
        r = self.r
        c = r.cam
        put32(r.u, HOST + 28, CACHE | 1)
        r.install()
        # Physical keys entered the native page before the first touch.
        put32(r.u, c.root + 24, 3)
        c.redraw()
        r.widget(OBJECT + 0x9350, 40, 140, 540, 46)
        r.lookup_error = 1
        before = bytes(r.u.mem_read(OBJECT + 0x1d8, 40))
        r.tap(87, 161)
        self.assertEqual(r.stock[-2:], [True, False])
        self.assertEqual((r.cache_reads, r.keys, r.calls, c.word(STATE + 12)), (0, [], [], 0))
        self.assertEqual(bytes(r.u.mem_read(OBJECT + 0x1d8, 40)), before)
        self.assertEqual(c.word(c.root + 24), 3)
        # A mode transition with no open popup must not revive list input.
        put32(r.u, SETTING_VIEW + 0x164, 2)
        r.tap(87, 161)
        put32(r.u, SETTING_VIEW + 0x164, 1)
        r.lookup_error = 0
        put32(r.u, SETTING_VIEW + 0x1b8, c.tab)
        r.tap(87, 161)
        self.assertEqual((r.cache_reads, r.keys, r.calls, c.word(STATE + 12)), (0, [], [], 0))
        put32(r.u, SETTING_VIEW + 0x1b8, c.root)
        r.tap(87, 161)
        self.assertEqual(r.keys, [(0x15010042, 4), (0x15010042, 2)])

    def test_issue16_native_child_covers_network_menu(self):
        r = self.r
        r.install()
        c = r.cam
        vm, child = STATE + 0x3800, STATE + 0x3900
        r.u.mem_write(child, words(VIEW + 0xb12340, 1))
        r.tap(231, 28)
        self.assertEqual(c.word(c.root + 24), 3)
        r.widget(OBJECT + 0x9350, 40, 140, 540, 46)
        r.tap(406, 163)
        self.assertEqual(c.word(STATE + 24), 4)
        self.assertEqual(r.keys, [(0x15010042, 4), (0x15010042, 2)])

        def snapshot():
            return (c.word(STATE + 12), list(r.keys), list(r.calls),
                    bytes(r.u.mem_read(OBJECT + 0x1d8, 40)), c.word(c.root + 24))

        before = snapshot()
        put32(r.u, vm, 3)  # Sparse table, inactive final slot.
        put32(r.u, vm + 0x74, child)
        r.tap(87, 161)
        self.assertEqual(snapshot(), before)
        self.assertEqual(r.stock[-2:], [True, False])
        r.tap(570, 28)
        r.event(True, 100, 160)
        r.event(False, 350, 160)
        r.event(True, 87, 161)
        put32(r.u, vm + 0x74, 0)
        r.event(False, 87, 161)
        self.assertEqual(snapshot(), before)
        r.tap(87, 161)
        self.assertEqual(r.keys, before[1] * 2)
        self.assertEqual(c.word(STATE + 12), before[0] + 1)

    def test_foreground_playback_and_transition(self):
        r = self.r
        r.install()
        vm, photo = STATE + 0x3800, STATE + 0x3900
        put32(r.u, vm, 2)
        r.event(True, 120, 110)
        r.u.mem_write(photo, words(VIEW + 0xba68a8, 1))
        put32(r.u, vm + 0x74, photo)
        r.event(False, 320, 110)
        self.assertEqual(r.keys, [])
        r.event(True, 120, 110)
        r.event(False, 320, 110)
        self.assertEqual(r.keys, [(0x15010082, 4), (0x15010082, 2)])
        put32(r.u, photo, VIEW + 0xc18cf0)
        r.event(True, 120, 110)
        r.event(False, 320, 110)
        self.assertEqual(len(r.keys), 2)
        put32(r.u, vm, 0)
        r.tap(570, 28)
        self.assertEqual(r.calls, [])

    def test_unpaired_invalid_and_transition_events(self):
        r = self.r
        r.install()
        r.event(False, 556, 30)
        r.event(True, 556, 30)
        r.event(False, 556, 30, mouse=1)
        r.tap(32767, 30)
        r.event(True, 556, 30)
        r.fn = True
        r.event(False, 556, 30)
        r.fn = False
        self.assertEqual(r.calls, [])
        self.assertEqual(r.keys, [])

    def test_star_immediate_import_after_lcd(self):
        r = self.r
        c = r.cam
        r.install()
        r.attach_setting_view()
        r.tap(570, 28)
        c.right()
        self.assertEqual(c.page_indicator(), "2/5")
        r.tap(490, 28)
        put32(r.u, c.tab + 24, 2)  # Virtual position left on the single physical page.
        r.tap(570, 28)
        r.tap(120, 215)
        self.assertEqual(c.word(STATE + 40), 0)
        self.assertEqual((c.word(STATE + 24), c.word(STATE + 28)), (3, 3))
        self.assertEqual((c.word(c.tab + 24), c.word(c.page + 24)), (1, 3))
        self.assertEqual(c.child(c.page, 2), c.row)
        r.tap(120, 215)
        self.assertEqual(c.word(STATE + 24), 4)
        self.assertEqual(r.keys, [(0x15010042, 4), (0x15010042, 2)])
        c.press(5, 1)
        self.assertTrue(c.full_screen)

    def test_star_repairs_stale_count_and_late_page_index(self):
        r = self.r
        c = r.cam
        r.install()
        put32(r.u, c.page + 8, 2)
        r.tap(570, 28)
        r.tap(120, 215)
        self.assertEqual(c.word(STATE + 40), 0)
        self.assertEqual(c.word(STATE + 24), 3)
        self.assertEqual(c.word(OBJECT + 0x1ec), 5)
        for offset, value in ((c.tab + 24, 0), (c.tab + 24, 2), (c.page + 8, 1)):
            put32(r.u, offset, value)  # After header redraw, before release.
            r.tap(120, 215)
            self.assertEqual(c.word(STATE + 40), 0)
            self.assertEqual(c.word(STATE + 24), 4)
            self.assertEqual(c.word(c.tab + 24), 1)
        calls = len(r.calls), len(r.keys)
        r.tap(120, 380)  # No sixth row on 1/5.
        self.assertEqual(c.word(STATE + 40), 199)
        self.assertEqual((len(r.calls), len(r.keys)), calls)

    def test_left_wrap_requires_live_list_and_matching_root(self):
        r = self.r
        c = r.cam
        r.install()
        put32(r.u, r.exposure_tab + 24, 1)
        c.redraw()
        for field, value in ((OBJECT + 0x1e0, 3), (OBJECT + 0xfb20 + 0x648e, 1),
                             (SETTING_VIEW + 0x1b8, 0)):
            with self.subTest(field=hex(field)):
                old = bytes(r.u.mem_read(field, 4))
                put32(r.u, field, value)
                c.left()
                self.assertEqual(c.events[-1], ("stock-left",))
                self.assertEqual(c.word(c.root + 24), 1)
                self.assertFalse(c.full_screen)
                r.u.mem_write(field, old)
        c.left()
        self.assertEqual(c.page_indicator(), "5/5")
        c.right()
        self.assertEqual(c.word(c.page + 4), c.root_rows)
        self.assertEqual(c.word(c.page + 8), 5)
        self.assertEqual(c.word(c.root + 24), 1)

    def test_left_wrap_builds_five_rows_and_hits_touch_switch(self):
        r = self.r
        r.install()
        for focus in (0, 1):
            with self.subTest(focus=focus):
                put32(r.u, r.exposure_tab + 24, 1)
                r.cam.redraw()
                self.assertEqual(r.cam.page_indicator(), "1/12")
                r.u.mem_write(OBJECT + 0x1d8, bytes([focus]))
                for pg in ("5/5", "4/5", "3/5", "2/5"):
                    r.cam.left()
                    self.assertEqual(r.cam.page_indicator(), pg)
                self.assertEqual(r.cam.word(r.cam.root + 24), 7)
                self.assertEqual(r.cam.word(r.cam.tab + 8), 1)
                self.assertEqual((r.cam.word(OBJECT + 0x1f4), r.cam.word(OBJECT + 0x1e8)), (2, 5))
                self.assertEqual(r.cam.labels(), ["屏幕校色", "自定义校色", "应用预设", "重置校色", "菜单触控"])
                self.assertEqual([r.cam.texts[OBJECT+0x9350+i*0x1118+0xb60]
                                  for i in (1, 2, 3)], [""] * 3)
                r.tap(200, 320)
                self.assertEqual(r.cam.word(r.cam.page + 24), 5)
                self.assertEqual(r.cam.cursor(), 4)
                self.assertEqual(r.cam.word(STATE + 24), 3)
                r.tap(110, 440)
                self.assertEqual(r.cam.word(STATE + 24), 2)
                self.assertEqual(r.keys[-1][0], 0x15010072)
                for pg in ("3/5", "4/5", "5/5", "1/12"):
                    r.cam.right()
                    self.assertEqual(r.cam.page_indicator(), pg)

    def test_fn_grid_edges_and_cancel(self):
        r = self.r
        r.install()
        r.fn = True
        put32(r.u, STATE + 72, V4)
        manager = STATE + 0x3800
        r.u.mem_write(manager, words(1, manager + 0x40))
        put32(r.u, manager + 0x20, manager + 0x60)
        put32(r.u, manager + 0x40, FN)
        put32(r.u, FN, V4 + 0x317bd8)
        put32(r.u, FN + 40, V4 + 0x317d84)
        r.u.mem_write(FN + 0x221, b"\1")
        for y, row in ((260, 0), (369, 0), (370, 1), (479, 1)):
            for i, x in enumerate((0, 109, 110, 214, 215, 319, 320, 424, 425, 529, 530, 639)):
                r.tap(x, y)
                self.assertEqual(r.cam.word(STATE + 28), 6 * row + i // 2)
        for start, end, target in (((109, 259), (110, 260), 1), ((109, 369), (110, 370), 7),
                                   ((110, 260), (110, 259), 1)):
            r.event(True, *start)
            r.event(False, *end)
            self.assertEqual(r.cam.word(STATE + 28), target)
        before = r.cam.word(STATE + 12)
        r.event(True, 110, 370)
        r.event(False, 220, 200)
        self.assertEqual(r.cam.word(STATE + 12), before)
        self.assertFalse(r.keys)
        put32(r.u, manager, 0)  # Detached Fn must not reuse its last widget.
        r.tap(100, 300)
        self.assertEqual(r.cam.word(STATE + 40), 301)
        r.tap(120, 259)
        self.assertEqual(r.cam.word(STATE + 24), 12)

    def test_stock_six_tab_layout_never_selects_slot_seven(self):
        r = self.r
        r.install()
        table = 0x70092000
        r.u.mem_write(table, bytes(r.u.mem_read(r.cam.word(r.cam.root + 4), 24)))
        r.u.mem_write(r.cam.root + 4, words(table, 6))
        r.cam.redraw()
        self.assertEqual(r.cam.word(r.cam.root + 8), 6)
        r.tap(556, 30)
        self.assertEqual(r.calls, [])
        r.tap(490, 30)
        self.assertEqual(r.calls, [(1, r.cam.root, 6)])

    def test_zoom_lever_create_event_filter(self):
        r = self.r
        r.install()
        r.cam.files["/proc/self/maps"] = (
            f"{VIEW:08x}-{VIEW + 0x1000000:08x} r-xp 00000000 00:00 0 /usr/lib/viewUnified2.so\n"
            f"{V4:08x}-{V4 + 0x400000:08x} r-xp 00000000 00:00 0 /usr/lib/viewUnified4.so\n"
        ).encode()
        manager = STATE + 0x3800
        view_base_obj = STATE + 0x3900
        view_mid_obj = STATE + 0x3940
        view_top_obj = STATE + 0x3980

        def set_stack(*entries_spec):
            """Populate ViewManager entries bottom-to-top: each item is (vtable, state[, trigger_tbl])."""
            objs = (view_base_obj, view_mid_obj, view_top_obj)
            put32(r.u, manager + 0x20, manager + 0x60)
            put32(r.u, manager, len(entries_spec))
            for i, spec in enumerate(entries_spec):
                vt, st = spec[0], spec[1]
                trig = spec[2] if len(spec) > 2 else (VIEW + 0x12345)
                obj = objs[i]
                put32(r.u, obj, vt)
                put32(r.u, obj + 4, st)
                put32(r.u, obj + 0x20, trig)
                put32(r.u, manager + 0x60 + i * 16 + 4, obj)

        zoom_seq = [0]
        def set_zoom(w_ev, t_ev, *, bump_seq=True):
            put32(r.u, BRIDGE + 20, w_ev)
            put32(r.u, BRIDGE + 24, t_ev)
            if bump_seq:
                zoom_seq[0] += 2
                put32(r.u, BRIDGE + 28, zoom_seq[0])

        # 1. Shooting Live View (ViewStlrec = VIEW + 0xba7f38, real HW FSM state == 0).
        set_stack((VIEW + 0xba7f38, 0))
        # Stock mode (0, 0): both W and T pass through untouched (ABI 3: +20=W, +24=T, +28=seq).
        set_zoom(0, 0)
        self.assertEqual(r.create_event(0x15010212, 4), 0x55aa0001)
        self.assertEqual(r.create_event(0x15010214, 4), 0x55aa0001)
        self.assertEqual(r.create_event(0x15010211, 4), 0x55aa0001)
        self.assertEqual(r.create_event(0x15010202, 4), 0x55aa0001)
        self.assertEqual(r.create_event(0x15010201, 4), 0x55aa0001)
        self.assertEqual(
            r.created_events[-5:],
            [(0x15010212, 4), (0x15010214, 4), (0x15010211, 4), (0x15010202, 4), (0x15010201, 4)],
        )

        # 2. W = Disable (1), T = PASM ShootMode (0x150A0B12, bit0=0 -> no release event).
        set_zoom(1, 0x150a0b12)
        r.created_events.clear()
        # Non-zoom key passes through.
        self.assertEqual(r.create_event(0x15010042, 4), 0x55aa0001)
        self.assertEqual(r.created_events, [(0x15010042, 4)])
        # W disabled: press, speed-change/repeat, release all return NULL in still (state=0),
        # movie (state=4), ViewDgtlZoomSetting over ViewStlrec, and unknown active popups.
        for stack in (
            ((VIEW + 0xba7f38, 0),),
            ((VIEW + 0xba1110, 4),),
            ((VIEW + 0xb9f4e8, 1),),
            ((VIEW + 0xba7f38, 0), (V4 + 0x303868, 1)),
            ((VIEW + 0xba7f38, 0), (V4 + 0x3030e0, 1)),
        ):
            set_stack(*stack)
            for ev in (0x15010212, 0x15010214, 0x15010211):
                self.assertEqual(r.create_event(ev, 4), 0)
        self.assertEqual(len(r.created_events), 1)

        # 3. Exact regression test: T = Stock (0), W = Shortcut (0x150A1212, ISO AUTO Min SS).
        #    After stock T zooms in (ViewDgtlZoomSetting over ViewStlrec), tapping W fires the
        #    shortcut, which immediately pushes ViewIsoAutoMinSS on top BEFORE W's 0x15010214
        #    speed/repeat and 0x15010211 release arrive. Neither 0x15010214 nor 0x15010211 may leak!
        #    Native Sony C1 semantics: flicking W again inside a shooting sub-dialog (e.g. Min SS
        #    or WB over ViewStlrec / ViewMovieRecPatch) fires the shortcut once more so Sony closes
        #    or switches straight back to live view without ever deadlocking.
        set_zoom(0x150a1212, 0)
        r.created_events.clear()
        set_stack((VIEW + 0xba7f38, 0), (V4 + 0x303868, 1))
        # Stock T zooms in and stops cleanly.
        self.assertEqual(r.create_event(0x15010202, 4), 0x55aa0001)
        self.assertEqual(r.create_event(0x15010204, 4), 0x55aa0001)
        self.assertEqual(r.create_event(0x15010201, 4), 0x55aa0001)
        # Tap W (full real-HW 2 -> 6 -> 4 -> 8 -> 1 -> 5 shadow sequence):
        # press fires shortcut while ViewDgtlZoomSetting is on top...
        self.assertEqual(r.create_event(0x15010212, 4), 0x55aa0001)
        self.assertEqual(r.created_events[-1], (0x150a1212, 4))
        # ...shortcut immediately pushes child view on top before shadow/repeat/release!
        set_stack((VIEW + 0xba7f38, 0), (V4 + 0x3030e0, 1))
        for ev in (0x15010216, 0x15010214, 0x15010218, 0x15010212, 0x15010211, 0x15010215):
            self.assertEqual(r.create_event(ev, 4), 0)
        # Native C1 semantics: tapping W again inside ViewIsoAutoMinSS (or another shooting
        # sub-dialog like WB) MUST fire once more (toggle close / jump) and never deadlock!
        self.assertEqual(r.create_event(0x15010212, 4), 0x55aa0001)
        self.assertEqual(r.created_events[-1], (0x150a1212, 4))
        for ev in (0x15010216, 0x15010214, 0x15010218, 0x15010211, 0x15010215):
            self.assertEqual(r.create_event(ev, 4), 0)
        self.assertEqual(
            r.created_events,
            [(0x15010202, 4), (0x15010204, 4), (0x15010201, 4), (0x150a1212, 4), (0x150a1212, 4)],
        )

        # 4. ViewCaution handling in Movie/Still mode:
        #    (a) Hidden/idle ViewCaution (state=0 or state=10) over ViewDgtlZoomSetting + ViewStlrec -> skipped!
        #    (b) Mode-switch 2s toast (ViewCaution state=13) over ViewMovieRecPatch -> transparent, fires shortcut!
        #    (c) Blocking warning (ViewCaution state=5) pushed right after press -> repeat & release swallowed!
        #    (d) New press while blocking warning (state=5, EVEN WITH EMPTY trigger table +0x20==0) -> swallowed!
        #    (e) First press edge arriving as low==4 (0x15010214) from IDLE -> fires once & locks cycle!
        r.created_events.clear()
        set_stack((VIEW + 0xba7f38, 0), (V4 + 0x303868, 1), (VIEW + 0xba4000, 0, 0))
        self.assertEqual(r.create_event(0x15010212, 4), 0x55aa0001)
        self.assertEqual(r.create_event(0x15010214, 4), 0)
        self.assertEqual(r.create_event(0x15010211, 4), 0)
        self.assertEqual(r.created_events, [(0x150a1212, 4)])
        # First press edge arriving as low==4 from IDLE (e.g. direct T->W flip)
        self.assertEqual(r.create_event(0x15010214, 4), 0x55aa0001)
        self.assertEqual(r.create_event(0x15010214, 4), 0)
        self.assertEqual(r.create_event(0x15010211, 4), 0)
        self.assertEqual(r.created_events, [(0x150a1212, 4), (0x150a1212, 4)])
        r.created_events.clear()
        set_stack((VIEW + 0xba1110, 4), (VIEW + 0xba4000, 13, 0))
        self.assertEqual(r.create_event(0x15010212, 4), 0x55aa0001)
        self.assertEqual(r.created_events, [(0x150a1212, 4)])
        # Blocking ViewCaution state=5 with trigger table == 0 (real ViewCaution inherits ViewBase transforms!).
        set_stack((VIEW + 0xba1110, 4), (VIEW + 0xba4000, 5, 0))
        self.assertEqual(r.create_event(0x15010214, 4), 0)
        self.assertEqual(r.create_event(0x15010211, 4), 0)
        # Fresh press on blocking warning (even with empty trigger table): silently swallowed.
        self.assertEqual(r.create_event(0x15010212, 4), 0)
        self.assertEqual(r.create_event(0x15010214, 4), 0)
        self.assertEqual(r.create_event(0x15010211, 4), 0)
        self.assertEqual(r.created_events, [(0x150a1212, 4)])

        # 5. Paired-release shortcut (T = AEL Hold 0x150A01C2 | 1 -> paired +1 release event).
        set_zoom(0x150a1212, 0x150a01c3)
        r.created_events.clear()
        set_stack((VIEW + 0xba7f38, 0))
        self.assertEqual(r.create_event(0x15010202, 4), 0x55aa0001)
        self.assertEqual(r.create_event(0x15010204, 4), 0)
        self.assertEqual(r.create_event(0x15010201, 4), 0x55aa0001)
        self.assertEqual(r.created_events, [(0x150a01c2, 4), (0x150a01c1, 4)])

        # 5b. Lost primary release (2 -> 6 -> 5 -> 2 -> 6 -> 1 -> 5) & delayed trailing 5
        #     (2 -> 6 -> 1 -> 2 -> 5 -> 4 -> 1 -> 5) for both standard and paired shortcuts.
        r.created_events.clear()
        # Standard shortcut W: lost primary release `1`, recovered by shadow `5`!
        self.assertEqual(r.create_event(0x15010212, 4), 0x55aa0001)
        self.assertEqual(r.create_event(0x15010216, 4), 0)
        self.assertEqual(r.create_event(0x15010215, 4), 0)
        self.assertEqual(r.create_event(0x15010212, 4), 0x55aa0001)
        self.assertEqual(r.create_event(0x15010216, 4), 0)
        self.assertEqual(r.create_event(0x15010211, 4), 0)
        self.assertEqual(r.create_event(0x15010215, 4), 0)
        self.assertEqual(r.created_events, [(0x150a1212, 4), (0x150a1212, 4)])
        # Paired shortcut T: lost primary release `1`, shadow `5` emits paired release 0x150a01c1!
        r.created_events.clear()
        self.assertEqual(r.create_event(0x15010202, 4), 0x55aa0001)
        self.assertEqual(r.create_event(0x15010206, 4), 0)
        self.assertEqual(r.create_event(0x15010205, 4), 0x55aa0001)
        self.assertEqual(r.create_event(0x15010202, 4), 0x55aa0001)
        self.assertEqual(r.create_event(0x15010201, 4), 0x55aa0001)
        self.assertEqual(r.create_event(0x15010205, 4), 0)
        self.assertEqual(r.created_events, [(0x150a01c2, 4), (0x150a01c1, 4), (0x150a01c2, 4), (0x150a01c1, 4)])
        # Delayed shadow `5` from cycle 1 arriving after cycle 2 starts: must NOT clear cycle 2!
        r.created_events.clear()
        self.assertEqual(r.create_event(0x15010212, 4), 0x55aa0001)  # cycle 1 press -> fire #1
        self.assertEqual(r.create_event(0x15010216, 4), 0)
        self.assertEqual(r.create_event(0x15010211, 4), 0)           # cycle 1 primary release (5 delayed)
        self.assertEqual(r.create_event(0x15010212, 4), 0x55aa0001)  # cycle 2 press -> fire #2
        self.assertEqual(r.create_event(0x15010215, 4), 0)           # stale 5 from cycle 1 -> ignored!
        self.assertEqual(r.create_event(0x15010214, 4), 0)           # cycle 2 hold -> still swallowed (no double fire!)
        self.assertEqual(r.create_event(0x15010211, 4), 0)
        self.assertEqual(r.create_event(0x15010215, 4), 0)
        self.assertEqual(r.created_events, [(0x150a1212, 4), (0x150a1212, 4)])

        # 5c. Runtime disable/re-enable & config change clears stale lever state via zoom_seq.
        r.created_events.clear()
        self.assertEqual(r.create_event(0x15010212, 4), 0x55aa0001)  # W pressed, no release arrives while hooks detached
        set_zoom(0, 0)                                                # switch both to Stock (bump zoom_seq)
        set_zoom(0x150a1212, 0x150a01c3)                              # re-enable W (bump zoom_seq)
        self.assertEqual(r.create_event(0x15010212, 4), 0x55aa0001)  # must fire immediately!
        self.assertEqual(r.create_event(0x15010211, 4), 0)
        self.assertEqual(r.create_event(0x15010215, 4), 0)
        self.assertEqual(r.created_events, [(0x150a1212, 4), (0x150a1212, 4)])
        # Paired AEL Hold switched to Stock mid-press: release still emits paired release 0x150a01c1!
        r.created_events.clear()
        self.assertEqual(r.create_event(0x15010202, 4), 0x55aa0001)
        set_zoom(0x150a1212, 0)
        self.assertEqual(r.create_event(0x15010201, 4), 0x55aa0001)
        self.assertEqual(r.created_events, [(0x150a01c2, 4), (0x150a01c1, 4)])
        set_zoom(0x150a1212, 0x150a01c3)

        # 6. Main Menu (getMenuExistenceStatus or ViewSettingMenu) & Fn Menu: all W/T events suppressed.
        r.created_events.clear()
        r.menu_open = True
        self.assertEqual(r.create_event(0x15010212, 4), 0)
        self.assertEqual(r.create_event(0x15010214, 4), 0)
        self.assertEqual(r.create_event(0x15010211, 4), 0)
        r.menu_open = False
        r.attach_setting_view()
        self.assertEqual(r.create_event(0x15010202, 4), 0)
        self.assertEqual(r.create_event(0x15010204, 4), 0)
        self.assertEqual(r.create_event(0x15010201, 4), 0)
        set_stack((VIEW + 0xba7f38, 0))
        r.fn = True
        self.assertEqual(r.create_event(0x15010212, 4), 0)
        self.assertEqual(r.create_event(0x15010211, 4), 0)
        r.fn = False
        self.assertEqual(r.created_events, [])

        # 7. Playback, ZoomPb, and Menu->Delete->Multiple Img (pb=True even with menu_open=True and ViewStlrec below):
        #    entire real-HW 2->6->4->8->1->5 cycle passes through to stock, and returning to shooting works!
        put32(r.u, BRIDGE + 20, 1)  # W = Disable
        put32(r.u, BRIDGE + 24, 0x150a1212)  # T = Shortcut
        r.created_events.clear()
        set_stack((VIEW + 0xba7f38, 4), (VIEW + 0xba68a8, 4), (V4 + 0x234500, 2))
        r.pb = True
        r.menu_open = True  # PB check takes priority over Menu check!
        pb_seq = (0x15010212, 0x15010216, 0x15010214, 0x15010218, 0x15010211, 0x15010215,
                  0x15010202, 0x15010206, 0x15010204, 0x15010208, 0x15010201, 0x15010205)
        for ev in pb_seq:
            self.assertEqual(r.create_event(ev, 4), 0x55aa0001)
        self.assertEqual(r.created_events, [(ev, 4) for ev in pb_seq])
        r.pb = False
        r.menu_open = False
        # Back in shooting: T fires cleanly on next press!
        set_stack((VIEW + 0xba7f38, 0))
        self.assertEqual(r.create_event(0x15010202, 4), 0x55aa0001)
        self.assertEqual(r.created_events[-1], (0x150a1212, 4))
        self.assertEqual(r.create_event(0x15010201, 4), 0)
        self.assertEqual(r.create_event(0x15010205, 4), 0)

        # 8. Direct ViewSinglePb / ViewZoomPb / empty stack (no shooting base): passthrough.
        r.created_events.clear()
        for stack in (
            ((VIEW + 0xba68a8, 4),),
            ((VIEW + 0xc18cf0, 1),),
            ((V4 + 0x123400, 1),),
            (),
        ):
            set_stack(*stack)
            self.assertEqual(r.create_event(0x15010212, 4), 0x55aa0001)
            self.assertEqual(r.create_event(0x15010211, 4), 0x55aa0001)
        self.assertEqual(len(r.created_events), 8)

        # 9. Movie-mode SpinalUtil::ZoomLeverCallback (libObj + 0xa85b34) per-direction filter:
        #    (a) T = Stock, W = Shortcut (0x150a1212):
        #        - Initial/unknown neutral (val=0) passes through so pre-hook stock zoom can always stop!
        #        - Stock T (0x800001bf val=0x8003, 0x800001f5) passes through at full speed + release stops cleanly.
        #        - Custom W (0x800001bf val=0x0003, 0x800001f3) + its release are swallowed (no movie zoom-out!).
        #        - Direct flip T (val=0x8005) -> W (val=0x0002) placed at the last 12 bytes of a mapped page
        #          (next page unmapped!) safely emits synthetic STOP (val=0) with ZERO out-of-bounds read,
        #          swallows W, and swallows W's trailing release!
        guard_page = 0x72000000
        r.u.mem_map(guard_page, 0x1000)
        edge_12b = guard_page + 0x1000 - 12  # next page (0x72001000) intentionally unmapped!
        set_zoom(0x150a1212, 0)  # W = Min SS, T = Stock
        r.spinal_events.clear()
        r.spinal_zoom(0x800001bf, 0x0000, ev_addr=edge_12b, size_bytes=12)  # initial neutral -> pass!
        r.spinal_zoom(0x800001bf, 0x8003, ev_addr=edge_12b, size_bytes=12)  # T start -> pass
        r.spinal_zoom(0x800001bf, 0x0000, ev_addr=edge_12b, size_bytes=12)  # T release -> pass
        r.spinal_zoom(0x800001bf, 0x0003, ev_addr=edge_12b, size_bytes=12)  # W start -> swallow
        r.spinal_zoom(0x800001bf, 0x0005, ev_addr=edge_12b, size_bytes=12)  # W hold -> swallow
        r.spinal_zoom(0x800001bf, 0x0000, ev_addr=edge_12b, size_bytes=12)  # W release -> swallow
        r.spinal_zoom(0x800001f3, 0x0002, ev_addr=edge_12b, size_bytes=12)  # W key -> swallow
        r.spinal_zoom(0x800001f5, 0x0002, ev_addr=edge_12b, size_bytes=12)  # T key -> pass
        # Direct flip T -> W without neutral on 12-byte page-boundary event:
        r.spinal_zoom(0x800001bf, 0x8005, ev_addr=edge_12b, size_bytes=12)  # T start -> pass
        r.spinal_zoom(0x800001bf, 0x0002, ev_addr=edge_12b, size_bytes=12)  # W -> synthetic stop (val=0), swallow W
        r.spinal_zoom(0x800001bf, 0x0000, ev_addr=edge_12b, size_bytes=12)  # W release -> swallow
        # Config bump resets BLOCKED state so neutral passes through again:
        r.spinal_zoom(0x800001bf, 0x0003, ev_addr=edge_12b, size_bytes=12)  # W start -> BLOCKED
        set_zoom(0x150a1212, 0)                                              # bump zoom_seq -> IDLE
        r.spinal_zoom(0x800001bf, 0x0000, ev_addr=edge_12b, size_bytes=12)  # neutral after config bump -> pass!
        self.assertEqual(
            r.spinal_events,
            [
                (7, 0x800001bf, 0x0000),
                (7, 0x800001bf, 0x8003),
                (7, 0x800001bf, 0x0000),
                (7, 0x800001f5, 0x0002),
                (7, 0x800001bf, 0x8005),
                (7, 0x800001bf, 0x0000),
                (7, 0x800001bf, 0x0000),
            ],
        )

        #    (b) W = Stock, T = Disable (1): symmetric check including direct W -> T flip at page edge.
        set_zoom(0, 1)  # W = Stock, T = Disable
        r.spinal_events.clear()
        r.spinal_zoom(0x800001bf, 0x0004, ev_addr=edge_12b, size_bytes=12)  # W start -> pass
        r.spinal_zoom(0x800001bf, 0x8004, ev_addr=edge_12b, size_bytes=12)  # T arrives while W active -> synthetic stop
        r.spinal_zoom(0x800001bf, 0x0000, ev_addr=edge_12b, size_bytes=12)  # T release -> swallow
        r.spinal_zoom(0x800001f3, 0x0002, ev_addr=edge_12b, size_bytes=12)  # W key -> pass
        r.spinal_zoom(0x800001f5, 0x0002, ev_addr=edge_12b, size_bytes=12)  # T key -> swallow
        self.assertEqual(
            r.spinal_events,
            [
                (7, 0x800001bf, 0x0004),
                (7, 0x800001bf, 0x0000),
                (7, 0x800001f3, 0x0002),
            ],
        )

    def test_playback_pinch_zoom_and_vertical_swipe(self):
        r = self.r
        r.install()
        vm, photo = STATE + 0x3800, STATE + 0x3900
        put32(r.u, vm, 2)
        r.u.mem_write(photo, words(VIEW + 0xba68a8, 1))  # ViewSinglePb
        put32(r.u, vm + 0x74, photo)

        # 1. Rotation-aware swipe in ViewSinglePb (reads top + 0x16c: 0=0deg, 1=90deg, 2=180deg, 3=270deg):
        #    disp_rot=3 (270deg): vertical swipe up (dy<0) -> RIGHT (0x15010082), down (dy>0) -> LEFT (0x15010072).
        put32(r.u, photo + 0x16c, 3)
        r.keys.clear()
        r.event(True, 300, 300)
        r.event(False, 302, 230)
        self.assertEqual(r.keys, [(0x15010082, 4), (0x15010082, 2)])
        r.keys.clear()
        r.event(True, 300, 200)
        r.event(False, 298, 270)
        self.assertEqual(r.keys, [(0x15010072, 4), (0x15010072, 2)])
        #    disp_rot=1 (90deg): inverted! down (dy>0) -> RIGHT (0x15010082), up (dy<0) -> LEFT (0x15010072).
        put32(r.u, photo + 0x16c, 1)
        r.keys.clear()
        r.event(True, 300, 200)
        r.event(False, 298, 270)
        self.assertEqual(r.keys, [(0x15010082, 4), (0x15010082, 2)])
        r.keys.clear()
        r.event(True, 300, 300)
        r.event(False, 302, 230)
        self.assertEqual(r.keys, [(0x15010072, 4), (0x15010072, 2)])
        #    disp_rot=2 (180deg): horizontal swipe inverted! dx<0 -> RIGHT, dx>0 -> LEFT.
        put32(r.u, photo + 0x16c, 2)
        r.keys.clear()
        r.event(True, 300, 200)
        r.event(False, 200, 202)
        self.assertEqual(r.keys, [(0x15010082, 4), (0x15010082, 2)])
        put32(r.u, photo + 0x16c, 0)

        # 2. Deterministic 1.10x pinch-open from ViewSinglePb (surviving 0x17005002 suspend):
        #    dist=100 -> dist=140 (>=1.08x) => locks opening target=110 (1.10x) -> enters ViewZoomPb via 0x15010202.
        r.mfm_events.clear()
        r.keys.clear()
        r.mfm(200, 240, 1, fid=0)
        self.assertEqual(r.mfm_events, [(200, 240, 1, 0)])
        r.mfm(300, 240, 1, fid=1)
        self.assertEqual(r.mfm_events[-1], (200, 240, 0, 0))  # synthetic fid=0 UP
        r.mfm(340, 240, 0x80000001, fid=1)  # dist=140 -> locks 110 (1.10x) -> enter ViewZoomPb
        self.assertEqual(r.keys, [(0x15010202, 4), (0x15010202, 2)])

        #    Emit 0x17005002 (touch transition suspend) BEFORE zvt_zoom_ratio runs: must preserve 110 target!
        r.mfm(0, 0, 1, fid=0, vptr=0x17005002)

        #    Verify zvt_zoom_ratio hook at libObj+0x1c4f72 overrides stock curMagRatio=590 -> 110,
        #    updates first (+16) and index (+13 >= 2), and clears pinch_opening/pinch_pending!
        frame_r7 = STATE + 0xa00
        src_r5 = STATE + 0xb00
        dst_r6 = STATE + 0xb40
        r.u.mem_write(src_r5, words(0x11, 0x22, 0x33, 0x44))
        zs = bytearray(18)
        struct.pack_into("<HHHHHBBHH", zs, 2, 590, 6000, 800, 250, 590, 16, 12, 0, 590)
        r.u.mem_write(frame_r7 + 132, bytes(zs))
        def run_zoom_ratio_hook():
            r.u.reg_write(UC_ARM_REG_R7, frame_r7)
            r.u.reg_write(UC_ARM_REG_R8, frame_r7 + 132)
            r.u.reg_write(UC_ARM_REG_R5, src_r5)
            r.u.reg_write(UC_ARM_REG_R6, dst_r6)
            r.u.emu_start(IMAGE + r.manifest["entries_thumb"]["zoom_ratio"], LIBOBJ + 0x1c4f72 + 10, count=10000)

        run_zoom_ratio_hook()
        self.assertEqual(struct.unpack("<H", r.u.mem_read(frame_r7 + 142, 2))[0], 110)
        self.assertEqual(struct.unpack("<H", r.u.mem_read(frame_r7 + 148, 2))[0], 110)
        self.assertGreaterEqual(r.u.mem_read(frame_r7 + 145, 1)[0], 2)  # index >= 2 prevents check ZOOM Cancel!
        self.assertEqual(struct.unpack("<I", r.u.mem_read(frame_r7 + 24, 4))[0], 110)
        self.assertEqual(bytes(r.u.mem_read(dst_r6, 16)), words(0x11, 0x22, 0x33, 0x44))

        # Lift both fingers -> next single-finger tap passes through to stock MFM cleanly.
        r.mfm(340, 240, 0, fid=1)
        r.mfm(200, 240, 0, fid=0)
        r.mfm(150, 150, 1, fid=0)
        self.assertEqual(r.mfm_events[-1], (150, 150, 1, 0))
        r.mfm(150, 150, 0, fid=0)

        # 3. In ViewZoomPb (0xc18cf0): pinch-in from 110% -> 100% stays in ViewZoomPb (idx>=2, no premature exit),
        #    slight over-pinch (91%) ALSO stays in ViewZoomPb (damped!), and deliberate pinch (<=82%, >=28px) exits!
        put32(r.u, photo, VIEW + 0xc18cf0)
        r.keys.clear()
        r.mfm(100, 240, 1, fid=0)
        r.mfm(300, 240, 1, fid=1)  # dist0=200, base_ratio=110
        r.mfm(282, 240, 0x80000001, fid=1)  # dist=182 -> raw_goal=100 -> Zoom Out to 100% (stays open!)
        self.assertEqual(r.keys, [(0x150200b2, 4), (0x150200b2, 2)])
        r.keys.clear()
        r.mfm(275, 240, 0x80000001, fid=1)  # still pending -> no queue flood!
        self.assertEqual(r.keys, [])
        run_zoom_ratio_hook()  # renderer consumes 100% frame (idx>=2 keeps ViewZoomPb open, clears pending!)
        self.assertGreaterEqual(r.u.mem_read(frame_r7 + 145, 1)[0], 2)
        r.mfm(266, 240, 0x80000001, fid=1)  # dist=166 -> raw_goal=91 (>82) -> damped, NO accidental exit!
        self.assertEqual(r.keys, [])
        r.mfm(245, 240, 0x80000001, fid=1)  # dist=145 -> raw_goal=80 <= 82 & widest(200)>=173 -> ENTER exit!
        self.assertEqual(r.keys, [(0x15010042, 4), (0x15010042, 2)])
        r.mfm(245, 240, 0, fid=1)
        r.mfm(100, 240, 0, fid=0)

        # 3b. Hardware driver 2->1 finger-ID renumbering collision at screen edge:
        #     While zooming in wide (dist=100 -> 529, target ~5.82x), driver renumbers remaining
        #     finger onto fid=0 (x0=596, x1=594 -> dist=2) before emitting UP for departed finger.
        #     Must abort pinch cleanly: ZERO ENTER exit, ZERO zoom-out, preserves in-flight ratio!
        r.keys.clear()
        r.mfm(200, 240, 1, fid=0)
        r.mfm(300, 240, 1, fid=1)  # anchor dist=100, base_ratio=100
        r.mfm(594, 172, 0x80000001, fid=1)  # wide spread (dist=399 -> zoom in)
        self.assertEqual(r.keys, [(0x150101e2, 4), (0x150101e2, 2)])
        run_zoom_ratio_hook()  # completes zoom in at 399% (3.99x), clears pending
        self.assertEqual(struct.unpack("<H", r.u.mem_read(frame_r7 + 142, 2))[0], 399)
        r.keys.clear()
        r.mfm(596, 172, 0x80000001, fid=0)  # collision! fid=0 teleports to fid=1 -> dist=2 px
        self.assertEqual(r.keys, [])  # MUST NOT send ENTER or Zoom Out!
        r.mfm(596, 172, 0, fid=0)  # remaining finger lifts cleanly
        # Next pinch starts fresh from preserved 3.99x without stale state:
        r.mfm(200, 240, 1, fid=0)
        r.mfm(300, 240, 1, fid=1)
        r.mfm(350, 240, 0x80000001, fid=1)  # dist=150 -> 3.99x * 1.5 = 5.99x (exact 1:1!)
        self.assertEqual(r.keys, [(0x150101e2, 4), (0x150101e2, 2)])
        run_zoom_ratio_hook()
        self.assertEqual(struct.unpack("<H", r.u.mem_read(frame_r7 + 142, 2))[0], 599)
        r.mfm(350, 240, 0, fid=1)
        r.mfm(200, 240, 0, fid=0)

        # 4. Non-playback view passes 2-finger events straight through to stock MFM.
        put32(r.u, photo, VIEW + 0xba7f38)
        r.keys.clear()
        r.mfm_events.clear()
        r.mfm(100, 200, 1, fid=0)
        r.mfm(300, 200, 1, fid=1)
        self.assertEqual(r.keys, [])
        self.assertEqual(r.mfm_events, [(100, 200, 1, 0), (300, 200, 1, 1)])


if __name__ == "__main__":
    unittest.main(verbosity=2)
