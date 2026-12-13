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
from test_boot_arm import BOOT_BUILD, VIEW, LIBOBJ_ORIGINAL, fixture_recipes, pack_bundle
from test_sd_update_arm import LIBOBJ, OBJECT, SETTING_VIEW, Camera, put32
from unicorn import UC_HOOK_CODE, UC_PROT_READ, UC_PROT_EXEC
from unicorn.arm_const import (
    UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1,
    UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5,
    UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8, UC_ARM_REG_R9,
    UC_ARM_REG_R10, UC_ARM_REG_SP,
)

IMAGE = 0x52000000
STATE = IMAGE + 0x10000
HOST, CONFIG, BASES = STATE + 0x400, STATE + 0x500, STATE + 0x600
WIDGET_SYSTEM, MSG = STATE + 0x1000, STATE + 0x1a00
UNIT, VTABLE = STATE + 0x2000, STATE + 0x2100
FN, V4 = STATE + 0x3000, 0x54000000
PRESS, RELEASE, HIT, POSITION = 0x61810c, 0x618000, 0x613334, 0x6172cc
SITES = {
    RELEASE: "2d e9 f0 47 88 b0 4f f0 14 08 01 22",
    PRESS: "2d e9 f0 47 88 b0 4f f0 14 09 01 22",
    HIT: "b0 b5 86 b0 02 af 3b 1c 04 46 00 93",
    POSITION: "08 48 90 b5 78 44 08 4c 00 af 00 59",
}
LIB_HASH = {
    202: "bc0deb2f0e94218752e42ce6f5a3576d7456971eb63fbde705ffbd9b3a7fdeea",
    203: "cfdc59b94fa56116e9d99154ca03a2c1aaf6039dd272679b78b0b76e21c722ac",
}


def words(*values):
    return struct.pack("<" + "I" * len(values), *values)


class TouchReplay:
    def __init__(self):
        self.firmware = int(os.environ["ZVT_TEST_FIRMWARE"])
        assert hashlib.sha256(LIBOBJ_ORIGINAL).hexdigest() == LIB_HASH[self.firmware]
        self.native_selection = False
        self.cam = Camera(pack_bundle(fixture_recipes()[:1]), None, node_setup=self.setup_selection)
        self.u = self.cam.u
        self.calls, self.stock = [], []
        self.fn = False
        self.keys = []
        self.caution = self.cam.word(self.cam.root) - 0xfab968
        old_dispatch = self.cam.dispatch
        self.cam.dispatch = lambda n, *args: 123 if n == 224 else old_dispatch(n, *args)
        build = HERE / "build"
        self.manifest = json.loads((build / "manifest.json").read_text(encoding="ascii"))
        # Diagnostic builds have different code and binding offsets. Exercise
        # the exact framed module from the selected boot kit in both modes.
        blob = (BOOT_BUILD / "zvc_menu_touch.bin").read_bytes()
        magic, abi, length, crc = struct.unpack_from("<4sIII", blob)
        assert (magic, abi, length, crc) == (b"ZVMT", 1, len(blob) - 16, zlib.crc32(blob[16:]))
        image = blob[40:]
        offsets = struct.unpack_from("<6I", blob, 16)
        self.manifest["entries_thumb"] = dict(zip(("prepare", "press", "release"), offsets[:3]))
        self.manifest["binding_slots"] = dict(zip(("state_slot", "resume_press", "resume_release"), offsets[3:]))
        if BOOT_BUILD.name != "flight-diag":
            assert hashlib.sha256(image).hexdigest() == self.manifest["sha256"]
        size = (len(image) + 4095) & ~4095
        assert 0 < len(image) <= 8192 and self.manifest["state_bytes"] <= HOST - STATE
        self.u.mem_map(IMAGE, size)
        self.u.mem_map(STATE, 0x4000)
        self.u.mem_map(V4, 0x400000)
        self.u.mem_map(LIBOBJ + 0x1300000, 0x200000)
        put32(self.u, OBJECT, VIEW + 0xc09e28)
        put32(self.u, VIEW + 0xc09e28 + 0x1b0, VIEW + 0x8629f9)
        put32(self.u, VIEW + 0xc09e28 + 0x1b4, VIEW + 0x861e07)
        self.u.mem_write(IMAGE, image)
        for name, value in (("state_slot", STATE), ("resume_press", LIBOBJ + PRESS + 13),
                            ("resume_release", LIBOBJ + RELEASE + 13)):
            put32(self.u, IMAGE + self.manifest["binding_slots"][name], value)
        self.u.mem_protect(IMAGE, size, UC_PROT_READ | UC_PROT_EXEC)
        self.u.mem_protect(STATE, 0x1000, 3)  # RW, no execute.
        self.u.mem_write(HOST, words(1, 36, 1, self.firmware, LIBOBJ, 0x135d000, BASES, 0, 0))
        self.u.mem_write(BASES, words(VIEW, self.caution, OBJECT))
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
        for address in (UNIT, LIBOBJ + PRESS + 12, LIBOBJ + RELEASE + 12,
                        VIEW + 0x59140c, LIBOBJ + 0x5f05ae, LIBOBJ + 0x613bd0,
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
        put32(self.u, LIBOBJ + 0x149221c, manager)
        self.u.mem_write(manager, words(1, manager + 0x40))
        put32(self.u, manager + 0x20, manager + 0x60)
        put32(self.u, manager + 0x40, SETTING_VIEW)
        put32(self.u, SETTING_VIEW, VIEW + 0xba2c8c)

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
        elif address == LIBOBJ + 0x5f05ae:
            put32(u, r3, 0)
            result = OBJECT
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
        elif address == V4 + 0x23249e:
            assert r0 == FN
            if r1 in (0, 1):
                put32(u, FN + 0x17c, (self.cam.word(FN + 0x17c) + 2*r1 - 1) % 12)
        elif address == UNIT:
            result = 1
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
                self.assertEqual(r.cam.page_indicator(), "1/2")
        self.assertEqual(r.calls, [(1, r.cam.root, i) for i in (2, 3, 4, 5, 6, 7, 1)])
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
        r.tap(120, 158)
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
        self.assertEqual(c.page_indicator(), "1/2")
        c.right()
        self.assertEqual(c.page_indicator(), "2/2")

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
        swipe_right()
        self.assertEqual(c.page_indicator(), "2/2")
        swipe_right()
        self.assertEqual(c.page_indicator(), "1/12")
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
                self.assertEqual(c.page_indicator(), "1/2")
                self.assertEqual(selected(c.root), [7])
        tap_tab(1)
        c.left()
        self.assertEqual(selected(c.root), [7])
        self.assertEqual(c.page_indicator(), "2/2")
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
        c.right()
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
        self.assertEqual(observed, [(6, "2/3"), (6, "3/3"), (7, "1/2"), (7, "2/2")] +
                         [(1, f"{i}/12") for i in range(1, 10)])
        r.tap(570, 28)
        self.assertEqual(c.word(c.root + 24), 7)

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
        for offset in (PRESS, RELEASE):
            boot = Boot(pack_bundle(fixture_recipes()[:1]))
            boot.files[DATA + "zvc_menu_touch.bin"] = image
            boot.libobj_memory[offset] ^= 1
            before = bytes(boot.libobj_memory[RELEASE:PRESS + 12])
            self.assertEqual(boot.run(), 0)
            self.assertEqual(boot.libobj_memory[RELEASE:PRESS + 12], before)
            self.assertNotIn(b"menu touch gates installed", boot.logs)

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
        self.assertEqual(c.page_indicator(), "2/2")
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
        self.assertEqual(c.word(OBJECT + 0x1ec), 4)
        for offset, value in ((c.tab + 24, 0), (c.tab + 24, 2), (c.page + 8, 1)):
            put32(r.u, offset, value)  # After header redraw, before release.
            r.tap(120, 215)
            self.assertEqual(c.word(STATE + 40), 0)
            self.assertEqual(c.word(STATE + 24), 4)
            self.assertEqual(c.word(c.tab + 24), 1)
        calls = len(r.calls), len(r.keys)
        r.tap(120, 320)  # No fifth row on 1/2.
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
        self.assertEqual(c.page_indicator(), "2/2")
        c.right()
        self.assertEqual(c.word(c.page + 4), c.root_rows)
        self.assertEqual(c.word(c.page + 8), 4)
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
                r.cam.left()
                self.assertEqual(r.cam.page_indicator(), "2/2")
                self.assertEqual(r.cam.word(r.cam.root + 24), 7)
                self.assertEqual(r.cam.word(r.cam.tab + 8), 1)
                self.assertEqual((r.cam.word(OBJECT + 0x1f4), r.cam.word(OBJECT + 0x1e8)), (2, 2))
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
                r.cam.right()
                self.assertEqual(r.cam.page_indicator(), "1/12")

    def test_fn_grid_edges_and_cancel(self):
        r = self.r
        r.install()
        r.fn = True
        put32(r.u, STATE + 72, V4)
        manager = STATE + 0x3800
        put32(r.u, LIBOBJ + 0x149221c, manager)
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


if __name__ == "__main__":
    unittest.main(verbosity=2)
