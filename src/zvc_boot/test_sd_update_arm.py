"""Run the boot installer, actual preload UI actions, and the ARM FL4 bridge."""
import struct
import unittest
import zlib
import os
from pathlib import Path

from test_boot_arm import (
    ACTIVE, BOOT_BUILD, DATA, MEMORY, PACKS, PACK_SELECTIONS, ORIGINAL, PRELOAD, VIEW,
    Boot, build_constants, fixture_recipes, pack_bundle, pack_config,
)
from test_fl4_arm import KernelReplay, RETURN_PC
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import (
    UC_ARM_REG_C1_C0_2, UC_ARM_REG_FPEXC, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
    UC_ARM_REG_R3, UC_ARM_REG_R5, UC_ARM_REG_SP,
)

SD = "/card/ZVC/"
RAW = "/dev/mmca1"
DEST = DATA + "zve10_looks.bin"
TMP = DEST + ".tmp"
LIBOBJ = 0x30000000
CAVE = VIEW + 0xA6EA30
LV = CAVE + 0x1400
OBJECT = 0x70020000
SETTING_VIEW = 0x70060000
TOP_TITLE = OBJECT + 0x5470
PAGE_NUMBER = OBJECT + 0x77E8
PAGE_COUNT = OBJECT + 0x7B80
LEFT_ARROW = OBJECT + 0x7F18
RIGHT_ARROW = OBJECT + 0x8138
FIRST_LABEL = OBJECT + 0x9350 + 0x7C8
LABEL_STRIDE = 0x1118
NATIVE_MENU = VIEW + 0x2FACF8
NATIVE_OK = VIEW + 0x304114
OPEN_POPUP_PLT = VIEW + 0x1884E8
HIGHLIGHT_POS_PLT = VIEW + 0x187E2C
LCD_MODEL_INIT = VIEW + 0x18C020
LCD_MODEL_QUERY = VIEW + 0x6C90F2
LCD_MODEL_VIEW_QUERY = VIEW + 0x18DB70
LCD_MODEL_GET = VIEW + 0x18EAB4
LCD_MODEL_FREE = VIEW + 0x18B880
NATIVE_LEFT = VIEW + 0x300170
NATIVE_RIGHT = VIEW + 0x3001B0
OK_GATE = 0x2FB2A0
ACTION = VIEW + 0x30412B
POPUP = OBJECT + 0x20000
LABEL = OBJECT + 0x2000
SCRATCH = OBJECT + 0x4000
CFG = build_constants()


def put32(u, addr, value):
    u.mem_write(addr, struct.pack("<I", value))



class Camera(Boot):
    def __init__(self, old, config, files=None, temporary_mount=False, raw=None, dynamic_chroma=True,
                 *, storage=None, node_setup=None):
        super().__init__(old, config, storage=storage)
        self.files["/proc/mounts"] = (
            b"/dev/mmca1 /card vfat rw 0 0\n" if not temporary_mount and raw is None else b""
        )
        self.dirs["/card"] = self.dirs["/card/ZVC"] = b""
        self.files.update({SD + name: value for name, value in (files or {}).items()})
        self.raw = raw
        if raw is not None:
            self.files[RAW] = b""
        self.next_mmap = 0x50000000
        self.raw_offsets = []
        self.events = []
        self.open_requests = []
        self.page_updates = []
        self.texts = {}
        self.arrow_modes = {}
        self.page_resources = {}
        self.numbers = {}
        self.is_open = False
        self.native_radio = False
        self.brightness_level = 2
        self.reject_global_brightness = False
        self.event_id = 0
        self.fail_rename = False
        self.fail_hot_load = False
        self.fail_hot_commit = False
        self.fail_config_sync = False
        self.temporary_mount = temporary_mount
        self.mounted = False
        self.stale_mount_dir = temporary_mount
        self.de24_armed = 0
        self.de24_mode = 1  # DE24_MODE_MEAN
        self.de24_cont = 0
        self.kernel = KernelReplay(self, dynamic_chroma=dynamic_chroma)
        kernel_dispatch = self.dispatch

        def record(call, a, b, c, e):
            if call == 4 and a == 0x7E61:
                if c == 0:
                    return (self.de24_armed & 1) | ((self.de24_mode & 0xF) << 4) | (0x100 if self.de24_cont else 0)
                if c == 1:
                    self.de24_armed = 1
                    return 0
                if c == 2:
                    self.de24_armed = 0
                    return 0
                if c == 3:
                    if b >= 7:
                        return -22
                    self.de24_mode = b
                    return 0
                if c == 4:
                    self.de24_cont = 1 if b else 0
                    return 0
                return -22
            if call == 4 and a in (0x7E5C, 0x7E5E):
                self.events.append(("bridge", a, c))
                if a == 0x7E5E and 0x240 <= c <= 0x240 + 18:
                    self.events.append(("hot-selection", c - 0x240, b))
            if call == 4 and a == 0x7E5C and self.fail_hot_load:
                return -22
            if call == 4 and a == 0x7E5E and c == 0x260 and self.fail_hot_commit:
                return -22
            return kernel_dispatch(call, a, b, c, e)

        self.dispatch = record
        assert self.run() == 0, self.logs
        self.events.clear()
        self.u.mem_map(VIEW, 0xE00000)
        self.u.mem_write(LCD_MODEL_QUERY, ORIGINAL[0x6C90F2:0x6C90F6])
        self.u.mem_map(LIBOBJ, 0x620000)
        self.u.mem_map(LIBOBJ + 0x6fb000, 0x1000)
        self.u.mem_map(LIBOBJ + 0x8a1000, 0x1000)
        # LkmLanguageIF::GetMode stub: movs r0,#7 (Simplified Chinese); bx lr.
        self.u.mem_write(LIBOBJ + 0x15ED0C, struct.pack("<I", 0x47702007))
        for off, size in ((0xA6EA30, 12000), (0x86292C, 8), (0x88D99C, 4), (0x3038EE, 4),
                          (OK_GATE, 0x90),
                          (0x304114, 0x67C), (0x2FF988, 8), (0x861EE6, 0x22), (0x8629F8, 0x52)):
            self.u.mem_write(VIEW + off, bytes(self.memory[off:off + size]))
        assert ORIGINAL[0x862124:0x862130] == bytes.fromhex("80b5013900afc0f8fc1180bd")
        self.u.mem_write(VIEW + 0x862124, ORIGINAL[0x862124:0x862130])
        # Run the stock graph-to-cursor update and dispatch. Heavy widget drawing is stubbed.
        for start, end in ((0x861C34, 0x861D76), (0x860BE4, 0x860D10),
                           (0x86022C, 0x860242), (0x861A08, 0x861B4E), (0x861E06, 0x861EA2),
                           (0x2FC982, 0x2FD15A), (0x2FEDCE, 0x2FEDD2),
                           (0x2F3CB8, 0x2F3CD4), (0x2F43D4, 0x2F43F4),
                           (0x303260, 0x303324), (0x2F5564, 0x2F55AC),
                           (0x2F56CC, 0x2F56F0), (0x2F5F22, 0x2F5F64),
                           (0x2FB22E, OK_GATE), (0x2F6D54, 0x2F6D74), (0x2F2C58, 0x2F2C62),
                           (0x2F5B0C, 0x2F5B30), (0x2F61C8, 0x2F6206),
                           (0x2FC8AC, 0x2FC982), (0x2FB4C6, 0x2FB558),
                           (0x2F6818, 0x2F68B0), (0x2F4B5A, 0x2F4BD6), (0x2F5998, 0x2F59BC),
                           (0x30002C, 0x30021C),
                           (0x8625C0, 0x8625CA), (0x862732, 0x862868), (0x8DA7A2, 0x8DA7A8),
                           (0x88D36C, 0x88D3A6), (0x88D54C, 0x88D582),
                           (0x88C75A, 0x88C776), (0x88C844, 0x88C86C),
                           (0x88C8FC, 0x88C914), (0x88C968, 0x88C970),
                           (0x88CC84, 0x88CD2C), (0xA98374, 0xA9840C)):
            self.u.mem_write(VIEW + start, ORIGINAL[start:end])
        self.u.reg_write(UC_ARM_REG_C1_C0_2, self.u.reg_read(UC_ARM_REG_C1_C0_2) | 0x00F00000)
        self.u.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
        self.u.mem_write(VIEW + 0x88C630, ORIGINAL[0x88C630:0x88C72C])
        self.u.mem_write(VIEW + 0x2F43F4, ORIGINAL[0x2F43F4:0x2F4420])
        widget_vtable = OBJECT + 0x9000
        put32(self.u, OBJECT, widget_vtable)
        put32(self.u, widget_vtable + 0x1B0, VIEW + 0x8629F9)
        put32(self.u, widget_vtable + 0x1B4, VIEW + 0x861E07)
        for i in range(6):
            put32(self.u, POPUP + 0x1070 + 920*i, widget_vtable)
            put32(self.u, POPUP + 0x36A8 + 544*i, widget_vtable)
        put32(self.u, widget_vtable + 0x110, LIBOBJ + 0x11573F + 0x1000)
        put32(self.u, widget_vtable + 0x108, LIBOBJ + 0x11573F + 0x1000)
        for address in (VIEW + 0x862934, OPEN_POPUP_PLT, HIGHLIGHT_POS_PLT,
                        LCD_MODEL_INIT, LCD_MODEL_QUERY, LCD_MODEL_VIEW_QUERY, LCD_MODEL_GET, LCD_MODEL_FREE,
                        VIEW + 0x88CDC4, LIBOBJ + 0x11573E, LIBOBJ + 0x140FB8,
                        VIEW + 0x18E24C, VIEW + 0x18DFE0, VIEW + 0x18AAA8,
                        VIEW + 0x88C622, LIBOBJ + 0x11673E, LIBOBJ + 0x116574, VIEW + 0x186DB0,
                        VIEW + 0x18DA6C, VIEW + 0x8620E0, VIEW + 0x301D4E,
                        VIEW + 0x18BE58, VIEW + 0x1861A0,
                        VIEW + 0x861BB4, VIEW + 0x860E70, VIEW + 0x861218,
                        VIEW + 0x861084, VIEW + 0x861668, VIEW + 0x8625CA,
                        VIEW + 0x188CC8, VIEW + 0x18E16C, VIEW + 0x187D90,
                        VIEW + 0x1867AC, VIEW + 0x1A4680,
                        VIEW + 0x862320, VIEW + 0x862868, VIEW + 0x2FF98C,
                        LIBOBJ + 0x1161F0, VIEW + 0x18BB1C, VIEW + 0x190C24,
                        VIEW + 0x2F67D2, VIEW + 0x2FB3E8, VIEW + 0x18BED4,
                        VIEW + 0x2FFD74,
                        NATIVE_MENU, NATIVE_OK, NATIVE_LEFT, NATIVE_RIGHT):
            self.u.hook_add(UC_HOOK_CODE, self.native, begin=address, end=address)

        self.ctx = CAVE + CFG["DA_OFF_CTX"]
        self.assert_binding()
        # Exercise the C menu graph used by the actual SetRoot hook.
        self.root, vtable, children = 0x70028000, 0x70028100, 0x70028300
        methods = {4: "count", 9: "child", 10: "selected", 12: "index", 17: "serial",
                   23: "int_property", 40: "disabled", 43: "has_children",
                   47: "select_index", 48: "set_index"}
        self.native_right = False
        self.node_methods = {}
        for slot, name in methods.items():
            addr = 0x70028C00 + slot * 4
            self.node_methods[addr] = name
            put32(self.u, vtable + slot * 4, addr | 1)
            self.u.hook_add(UC_HOOK_CODE, self.native, begin=addr, end=addr)
        self.u.mem_write(self.root, struct.pack("<10I", vtable, children, 6, 0, 0, 1, 7, 0, 0, 1))
        for index in range(6):
            # Keep synthetic nodes outside the menu row widget storage.
            base = 0x70090000 + index * 0x100
            put32(self.u, children + index * 4, base)
            for depth in (2, 3, 4):
                address = base + (depth - 2) * 40
                self.u.mem_write(address, struct.pack("<10I", vtable, address + 0x80, int(depth != 4),
                                                      0, 0, depth, 1, 1, 1, 1))
                put32(self.u, address + 0x80, address + 40)
        put32(self.u, OBJECT + 0x1E0, 2)
        put32(self.u, SETTING_VIEW + 0x1B8, self.root)
        put32(self.u, SETTING_VIEW + 0x164, 1)
        if node_setup:
            node_setup(self, vtable)
        self.reopen_view()
        self.tab = self.child(self.root, 6)
        self.page = self.child(self.tab, 0)
        self.root_rows = self.word(self.page + 4)
        self.stock_row = self.child(self.page, 0)
        assert self.word(self.page + 8) == 5
        self.manage = self.child(self.page, 1)
        self.row = self.child(self.page, 2)
        self.shortcut_row = self.child(self.page, 3)
        assert self.manage == self.ctx + CFG["DA_MANAGE_ROW"]
        assert self.shortcut_row == self.ctx + CFG["DA_SHORTCUT_ROW"]
        assert self.row == self.ctx + CFG["DA_SD_ROW"]
        for k in range(6):
            label = FIRST_LABEL + k * LABEL_STRIDE
            self.u.mem_write(label + 0x4C, struct.pack("<f", 15))
            self.u.mem_write(label + 0x164, struct.pack("<ff", 390, 34))
            self.u.mem_write(label + 0x398 + 0x4C, struct.pack("<f", 420))
            self.u.mem_write(label + 0x398 + 0x164, struct.pack("<ff", 220, 34))

    def storage(self):
        return {path: data for path, data in self.files.items()
                if path.startswith(PACKS) or path in (ACTIVE, MEMORY, PACK_SELECTIONS)}

    def child(self, node, number):
        children, count = struct.unpack("<II", self.u.mem_read(node + 4, 8))
        assert number < count
        return struct.unpack("<I", self.u.mem_read(children + 4 * number, 4))[0]

    def assert_binding(self):
        def word(addr):
            return struct.unpack("<I", self.u.mem_read(addr, 4))[0]
        assert word(self.ctx + CFG["DA_SD_ENABLED"]) == 1
        assert word(LV + CFG["LV_OFF_FN_ACT"]) == PRELOAD + CFG["LV_SO_ON_ACTION"]
        assert word(self.ctx + CFG["DA_SHORTCUT_INIT"]) == PRELOAD + CFG["SD_SO_SHORTCUT_INIT"]
        assert word(CAVE + CFG["DA_OFF_POPUP_RENDERER"]) == PRELOAD + CFG["SD_SO_DRAW"]
        assert word(CAVE + CFG["DA_OFF_POPUP_CONFIRMER"]) == PRELOAD + CFG["SD_SO_CONFIRM"]
        assert word(PRELOAD + CFG["UI_SO_BINDING"] + 4) == VIEW
        assert word(PRELOAD + CFG["UI_SO_BINDING"] + 32) == self.ctx + CFG["DA_MANAGE_ROW"]

    def native(self, u, addr, _size, _user):
        a, b = (u.reg_read(reg) for reg in (UC_ARM_REG_R0, UC_ARM_REG_R1))
        result = 0
        if addr in (LIBOBJ + 0x140FB8, VIEW + 0x1861A0):
            self.open_requests.append((a, b))
        elif addr == VIEW + 0x18BB1C:
            assert a == SETTING_VIEW
            result = self.event_id
        elif addr == VIEW + 0x190C24:
            assert a == SETTING_VIEW
            result = 1  # The native ViewSettingMenu event-map branch.
        elif addr in self.node_methods:
            method = self.node_methods[addr]
            count = self.word(a + 8)
            selected = self.word(a + 0x18)
            if method == "count":
                put32(u, b, count)
            elif method == "index":
                put32(u, b, selected)
            elif method == "serial":
                put32(u, b, self.word(a + 0x1C))
            elif method == "selected":
                if not 1 <= selected <= count:
                    put32(u, b, 0)
                    u.reg_write(UC_ARM_REG_R0, 0)
                    u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))
                    return
                put32(u, b, self.child(a, selected - 1))
            elif method == "child":
                put32(u, u.reg_read(UC_ARM_REG_R2), self.child(a, b - 1))
            elif method == "select_index" or (method == "set_index" and self.native_right and a == self.root):
                self.select_index(a, b)
            elif method == "set_index":
                assert 1 <= b <= count, (hex(a), b, count, hex(u.reg_read(UC_ARM_REG_LR)),
                                         struct.unpack("<6I", u.mem_read(OBJECT + 0x1E4, 24)))
                put32(u, a + 0x18, b)
            result = int(method not in ("disabled", "int_property") and
                         (method != "has_children" or count != 0))
        elif addr == VIEW + 0x862320:
            self.events.append(("native-draw", self.word(OBJECT + 0x1EC), self.cursor()))
        elif addr == VIEW + 0x8625CA:
            # Resume at the native pager after skipping tab icons and title drawing.
            u.reg_write(UC_ARM_REG_PC, VIEW + 0x862733)
            return
        elif addr == VIEW + 0x861218:
            # The stock header positions the arrows and sets their modes.
            current, count = self.word(a + 0x1F4), self.word(a + 0x1E8)
            self.arrow_modes.update({a + 0x7F18: 2 if current > 1 else 3,
                                     a + 0x8138: 2 if current < count else 3})
        elif addr == VIEW + 0x18E24C and a in (LEFT_ARROW, RIGHT_ARROW):
            self.arrow_modes[a] = b
        elif addr == VIEW + 0x18DFE0 and a in (PAGE_NUMBER, PAGE_COUNT):
            self.page_resources[a] = b
        elif addr == VIEW + 0x188CC8:
            self.numbers[a] = None
        elif addr == VIEW + 0x18E16C:
            assert a in self.numbers and self.text(b) == "v1"
            self.numbers[a] = u.reg_read(UC_ARM_REG_R2)
        elif addr == VIEW + 0x1A4680:
            self.numbers[a] = self.numbers[b]
        elif addr == VIEW + 0x187D90:
            assert self.page_resources[a] == {PAGE_NUMBER: 0x021BB56B, PAGE_COUNT: 0x021BB56F}[a]
            self.texts[a] = str(self.numbers[b])
            stock = VIEW + 0x862732 <= u.reg_read(UC_ARM_REG_LR) < VIEW + 0x8627FA
            self.events.append(("page-number", stock, a, self.texts[a]))
        elif addr == VIEW + 0x1867AC:
            del self.numbers[a]
        elif addr == VIEW + 0x2FFD74:
            self.page_updates.append((a, b, u.reg_read(UC_ARM_REG_R2)))
        elif addr in (NATIVE_MENU, NATIVE_OK, NATIVE_LEFT, NATIVE_RIGHT):
            assert a == SETTING_VIEW
            if addr == NATIVE_RIGHT and self.native_right:
                return
            if addr == NATIVE_OK and self.native_radio:
                return  # Run the firmware's open-and-focus routine.
            self.events.append(({NATIVE_MENU: "stock-menu", NATIVE_OK: "stock-ok",
                                 NATIVE_LEFT: "stock-left", NATIVE_RIGHT: "stock-right"}[addr],))
        elif addr == OPEN_POPUP_PLT:
            self.u.reg_write(UC_ARM_REG_PC, VIEW + 0x86292D)
            return
        elif addr == HIGHLIGHT_POS_PLT:
            assert a == OBJECT
            result = self.cursor()
        elif addr in (LCD_MODEL_INIT, LCD_MODEL_FREE):
            pass
        elif addr == LCD_MODEL_QUERY:
            assert a == 6 and b in (10, 31)
            result = not self.reject_global_brightness
        elif addr == LCD_MODEL_VIEW_QUERY:
            assert (a, b) == (SETTING_VIEW, 6) and u.reg_read(UC_ARM_REG_R2) in (10, 31)
            result = 1
        elif addr == LCD_MODEL_GET:
            assert b in (0x12006010, 0x12006011)
            result = SCRATCH + 0x100
            value = int(self.brightness_level == 5) if b == 0x12006010 else self.brightness_level
            put32(u, result + 16, value)
        elif addr == VIEW + 0x2FF98C:
            assert a == SETTING_VIEW
            self.events.append(("native-exit",))
            # Undo the replayed native Exit frame at the emulator boundary.
            u.reg_write(UC_ARM_REG_SP, u.reg_read(UC_ARM_REG_SP) + 40)
        elif addr == LIBOBJ + 0x1161F0:
            put32(u, a + 0x164, b)
            put32(u, a + 0x168, u.reg_read(UC_ARM_REG_R2))
        elif addr == VIEW + 0x862934:
            assert (a, b) == (OBJECT, self.popup_row)
            assert u.reg_read(UC_ARM_REG_R3) == OBJECT + 0x186B0
            assert self.word(self.popup_row + 8) >= 2
            self.events.append(("native-open",))
            put32(u, POPUP + 0x6490, b)
            self.is_open = True
            result = 1
        elif addr == VIEW + 0x18BE58:
            u.mem_write(a, bytes(8))
        elif addr == VIEW + 0x88CDC4:
            resource = self.word(u.reg_read(UC_ARM_REG_R2))
            self.events.append(("native-label", b, resource))
        elif addr == LIBOBJ + 0x11573E:
            self.texts[a] = self.text(b)
        elif addr == VIEW + 0x186DB0:
            result = OBJECT
            if a == SETTING_VIEW:
                assert b == 0xA056F604
        elif addr == VIEW + 0x18DA6C:
            assert a == OBJECT
            result = a
        elif addr == VIEW + 0x8620E0:
            assert self.is_open
            put32(u, POPUP + 0x6490, 0)
            self.is_open = False
        elif addr == VIEW + 0x301D4E:
            self.events.append(("stock-confirm", a, b))
            result = 1
        elif addr == LIBOBJ + 0x116574:
            self.texts[a] = f"res:0x{b:08x}"
        elif addr in (VIEW + 0x2F67D2, VIEW + 0x2FB3E8, VIEW + 0x18BED4,
                      VIEW + 0x18E24C, VIEW + 0x18DFE0, VIEW + 0x18AAA8,
                      VIEW + 0x88C622, LIBOBJ + 0x11673E,
                      VIEW + 0x861BB4, VIEW + 0x860E70,
                      VIEW + 0x861084, VIEW + 0x861668, VIEW + 0x862868):
            pass
        else:
            raise AssertionError(hex(addr))
        u.reg_write(UC_ARM_REG_R0, result)
        u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))

    def dispatch(self, call, a, b, c, e):
        if call == 5 and self.text(a) == RAW:
            assert b == 0
        if call == 192:
            address = self.next_mmap
            size = (b + 4095) & ~4095
            self.u.mem_map(address, size)
            self.next_mmap += size
            return address
        if call == 91:
            self.u.mem_unmap(a, (b + 4095) & ~4095)
            return 0
        if call == 140:
            path = self.fds[a][0]
            offset = b << 32 | c
            if e == 2:
                offset += len(self.files[path])
            self.fds[a][1] = offset
            self.u.mem_write(self.u.reg_read(UC_ARM_REG_R3), struct.pack("<Q", offset))
            return 0
        if call == 3 and self.fds[a][0] == RAW:
            pos = self.fds[a][1]
            self.raw_offsets.append(pos)
            self.u.mem_write(b, self.raw.read(pos, c))
            self.fds[a][1] += c
            return c
        if call == 322:
            path = self.fds[a][0] + "/" + self.text(b)
            assert not c & (3 | 0x40 | 0x200) and c & 0x40000, (path, c)
            path = path.replace("/tmp/zvc-sd", "/card")
            return self.open_path(path)
        if call == 5 and self.text(a) in ("/tmp/zvc-sd", "/card"):
            assert not b & 3 and b & 0x40000
            return self.open_path("/card")
        if call == 39 and self.text(a) == "/tmp/zvc-sd":
            assert self.temporary_mount
            return -17 if self.stale_mount_dir else 0
        if call == 40:
            assert not self.mounted
            self.stale_mount_dir = False
            return 0
        if call == 21:
            assert self.temporary_mount and self.text(a) == "/dev/mmca1"
            assert self.text(b) == "/tmp/zvc-sd" and self.text(c) == "vfat"
            assert self.u.reg_read(UC_ARM_REG_R3) & 1
            self.mounted = True
            return 0
        if call == 52:
            assert self.mounted
            self.mounted = False
            return 0
        if call == 125:
            return 0
        if call == 373:
            assert self.fds[a][0] == DATA[:-1]
            self.events.append(("sync",))
            return 0
        if call == 118 and self.fds[a][0] == DATA + "zvc.cfg.new" and self.fail_config_sync:
            return -5
        if call == 118 and self.fds[a][0] == TMP:
            self.events.append(("fsync", TMP))
        if call == 38:
            source, target = self.text(a), self.text(b)
            assert target.startswith(DATA)
            self.events.append(("rename", source, target))
            if target == DEST and self.fail_rename:
                return -5
        if call == 5 and b & 0x40 and self.text(a) == TMP:
            assert b & 0x80 and TMP not in self.files
            self.files[TMP] = b""
        if call == 4 and a in self.fds:
            assert not self.fds[a][0].startswith("/card") and self.fds[a][0] != RAW
        return super().dispatch(call, a, b, c, e)

    def open_path(self, path):
        if path not in self.files and path not in self.dirs:
            return -2
        fd = next(x for x in range(3, 100) if x not in self.fds)
        self.fds[fd] = [path, 0]
        return fd

    def call(self, addr, *args, stop=RETURN_PC):
        self.u.reg_write(UC_ARM_REG_SP, 0x700FFFF0)
        self.u.reg_write(UC_ARM_REG_LR, RETURN_PC)
        for reg, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
            self.u.reg_write(reg, value)
        self.u.emu_start(addr, stop, count=100000000)
        pc = self.u.reg_read(UC_ARM_REG_PC)
        assert pc == stop, f"did not return from {addr:#x} (pc={pc:#x})"

        return self.u.reg_read(UC_ARM_REG_R0)

    def word(self, address):
        return struct.unpack("<I", self.u.mem_read(address, 4))[0]

    def select_index(self, parent, index):
        # Stock setItemSelected returns success without updating the parent
        # if the requested node is already marked selected.
        target = self.child(parent, index - 1)
        if self.word(target + 36) in (2, 4, 6):
            return
        old = self.child(parent, self.word(parent + 24) - 1)
        put32(self.u, old + 36, 1)
        put32(self.u, target + 36, 2)
        put32(self.u, parent + 24, index)

    def vcall(self, node, slot, *args):
        return self.call(self.word(self.word(node) + 4 * slot), node, *args)

    @property
    def full_screen(self):
        return self.word(self.page + 4) != self.root_rows

    def cursor(self):
        return self.word(OBJECT + 0x1F8)

    def redraw(self):
        self.call(VIEW + 0x8629F9, OBJECT, 1)

    def reopen_view(self):
        self.call(VIEW + 0x861EE7, OBJECT, self.root)

    def map_key(self, event):
        self.event_id = event
        put32(self.u, SCRATCH, 0)
        put32(self.u, SCRATCH + 4, 0)
        self.call(VIEW + 0x2FCCC1, SETTING_VIEW, SCRATCH, SCRATCH + 4)
        assert self.word(SCRATCH) == 0
        return self.word(SCRATCH + 4)

    def press(self, event, expected_action):
        assert self.map_key(event) == expected_action
        self.call(ACTION, SETTING_VIEW, expected_action)
        self.event_id = 0

    def menu_key(self):
        self.press(6, 15)

    def left(self):
        self.press(4, 5)

    def right(self):
        self.press(3, 4)

    def set_cursor(self, index):
        row_page = self.child(self.child(self.root, self.word(self.root + 0x18) - 1), 0)
        self.vcall(row_page, 48, index + 1)
        self.redraw()
        assert self.cursor() == index, (self.cursor(), index, self.word(row_page + 0x18),
                                        self.word(OBJECT + 0x1E0), self.events[-3:])

    def enter(self, row=None):
        row = self.row if row is None else row
        for _ in range(4):
            if not self.full_screen:
                break
            self.cancel()
        assert not self.full_screen and not self.is_open
        if row == self.shortcut_row:
            self.popup_row = row
            before = len(self.open_requests)
            assert self.call(VIEW + 0x86292D, OBJECT, row) == 1
            assert len(self.open_requests) == before and self.is_open
        else:
            self.set_cursor(1 if row == self.manage else 2)
            self.press(5, 1)
            assert self.full_screen and not self.is_open

    def label(self, index, *, heading=None):
        assert self.full_screen and index < self.word(self.page + 8)
        if heading:
            assert self.texts[TOP_TITLE] == heading
        return self.texts[FIRST_LABEL + index * LABEL_STRIDE]

    def labels(self):
        return [self.label(i) for i in range(self.word(self.page + 8))]

    def value(self, index):
        assert self.full_screen and index < self.word(self.page + 8)
        return self.texts.get(OBJECT + 0x9350 + index * LABEL_STRIDE + 0xB60, "")

    def values(self):
        return [self.value(i) for i in range(self.word(self.page + 8))]

    def page_indicator(self):
        return f"{self.texts[PAGE_NUMBER]}/{self.texts[PAGE_COUNT]}"

    def pick(self, label):
        self.select(self.labels().index(label))

    def draw(self, resid):
        put32(self.u, SCRATCH, resid)
        self.call(VIEW + 0x88D99D, POPUP, LABEL, SCRATCH, stop=VIEW + 0x88D9A0)

    def select(self, index):
        if self.full_screen:
            assert index < self.word(self.page + 8)
            self.set_cursor(index)
            self.press(5, 1)
            assert not self.is_open
            assert self.word(SETTING_VIEW + 0x164) == 1
            return
        self.confirm_popup(index)

    def confirm_popup(self, index):
        assert self.is_open
        row = self.popup_row
        view = SETTING_VIEW if self.native_radio else OBJECT
        if not self.native_radio:
            put32(self.u, view + 0x164, 2)
        assert self.word(view + 0x164) == 2
        result = self.call(VIEW + 0x3038EF, view, row, self.child(row, index),
                           stop=VIEW + 0x3038F2)
        assert result == 0 and not self.is_open and self.word(view + 0x164) == 1

    def select_radio(self, row_index, option_index):
        self.set_cursor(row_index)
        self.popup_row = self.child(self.page, row_index)
        self.native_radio = True
        try:
            self.press(5, 1)
            self.confirm_popup(option_index)
        finally:
            self.native_radio = False

    def cancel(self):
        if self.full_screen:
            self.menu_key()
            return
        # The original MENU close routine still handles the shortcut popup.
        assert self.is_open and self.call(VIEW + 0x88C631, POPUP) == 1
        assert self.word(POPUP + 0x6490) == 0
        self.is_open = False

    def save_look(self, slot, adjustment, sharpness):
        put32(self.u, self.state + 4, 1)  # LV_ACTIVE
        put32(self.u, self.state + 16, slot)
        self.u.mem_write(self.state + 416 + 114, bytes(self.u.mem_read(self.state + 416, 114)))
        self.u.mem_write(self.state + 1896 + 19, bytes(self.u.mem_read(self.state + 1896, 19)))
        self.u.mem_write(self.state + 416 + slot * 6, struct.pack("<4b2B", *adjustment))
        self.u.mem_write(self.state + 1896 + slot, struct.pack("<b", sharpness))
        self.call(PRELOAD + CFG["LV_SO_ON_EXIT"], OBJECT)  # Shutter half-press save
        assert self.word(self.state + 12) == slot and self.word(self.state + 32) == 0

    def adjustment(self, slot):
        return (struct.unpack("<4b2B", self.u.mem_read(self.state + 416 + slot * 6, 6)),
                struct.unpack("<b", self.u.mem_read(self.state + 1896 + slot, 1))[0])

    def lut_menu_value(self):
        self.vcall(self.stock_row, 10, SCRATCH)
        self.vcall(self.word(SCRATCH), 32, 0, SCRATCH)
        self.call(PRELOAD + CFG["LV_SO_SETTINGS_VALUE"], OBJECT, self.word(SCRATCH), LIBOBJ + 0x116575)
        return self.texts.get(OBJECT + 0xB60)


class ExfatImage:
    """Sparse, 128 GB logical volume with directory/file data beyond 4 GiB."""
    HEAP = 0x01000000 * 512
    FAT = 24 * 512

    def __init__(self, files):
        self.sectors = {0: bytearray(512)}
        vbr = self.sectors[0]
        vbr[3:11] = b"EXFAT   "
        struct.pack_into("<Q", vbr, 72, 128_000_000_000 // 512)
        struct.pack_into("<5I", vbr, 80, 24, 2048, self.HEAP // 512, 50000, 2)
        vbr[108:111] = bytes((9, 0, 1))
        directory = bytearray()
        cluster = 32
        for name, data in files.items():
            directory += self.record(name, cluster, len(data))
            for i in range(0, len(data), 512):
                self.put_cluster(cluster, data[i:i + 512])
                self.link(cluster, cluster + 2 if i + 512 < len(data) else 0xFFFFFFFF)
                cluster += 2
        directory += bytes(32)
        self.put_cluster(2, self.record("ZVC", 3, (len(directory) + 511) & ~511, directory=True))
        self.link(2, 0xFFFFFFFF)
        for i in range(0, len(directory), 512):
            self.put_cluster(3 + i // 512, directory[i:i + 512])

    def put_cluster(self, cluster, data):
        self.sectors[self.HEAP + (cluster - 2) * 512] = bytes(data).ljust(512, b"\0")

    def link(self, cluster, value):
        offset = self.FAT + 4 * cluster
        sector = self.sectors.setdefault(offset & ~511, bytearray(512))
        struct.pack_into("<I", sector, offset & 511, value)

    @staticmethod
    def record(name, cluster, size, directory=False):
        units = name.encode("utf-16le")
        count = (len(units) + 29) // 30
        primary, stream = bytearray(32), bytearray(32)
        primary[:2] = bytes((0x85, count + 1))
        primary[4] = 0x10 if directory else 0x20
        stream[:4] = bytes((0xC0, 3 if directory else 1, 0, len(units) // 2))
        struct.pack_into("<Q", stream, 8, size)
        struct.pack_into("<IQ", stream, 20, cluster, size)
        names = b"".join(b"\xc1\0" + units[i:i + 30].ljust(30, b"\0")
                         for i in range(0, len(units), 30))
        return bytes(primary + stream) + names

    def read(self, offset, size):
        out = bytearray()
        while len(out) < size:
            sector = self.sectors.get(offset & ~511, bytes(512))
            index = offset & 511
            chunk = sector[index:index + size - len(out)]
            out.extend(chunk)
            offset += len(chunk)
        return bytes(out)


def reseal(data):
    return bytes(data[:-4]) + struct.pack("<I", zlib.crc32(data[:-4]))


class SdUpdateTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.recipes = fixture_recipes()
        cls.old = pack_bundle(cls.recipes)
        first = cls.recipes[0]
        cfg = bytearray(pack_config(first["id"], first["id"], (2, -1, 3, -2, 4, 5))[:724])
        struct.pack_into("<I", cfg, 4, 5)
        cfg += bytes((3,)) + bytes((127,)) * 17 + bytes(6)
        cls.config = reseal(cfg)
        cls.reordered = list(reversed(cls.recipes))
        cls.long_name = "A" * 23 + "\U0001f305" + "B" * 19 + "\U0001f305" + "C" * 13
        cls.reordered[0] = {
            **cls.reordered[0], "name": cls.long_name,
            "defaults": {"contrast": -3, "highlights": 2, "shadows": -4, "fade": 5,
                         "saturation": 6, "strength10": 7},
        }
        matrix = first["matrix"].copy()
        matrix[0] -= 11
        grid = first["grid_1620"].copy()
        grid[0] ^= 1
        cls.reordered[-1] = {**first, "matrix": matrix, "grid_1620": grid}
        cls.new = pack_bundle(cls.reordered)

    def verify_untouched(self, cam):
        self.assertEqual(cam.files[DEST], self.old)
        self.assertEqual(cam.files[DATA + "zvc.cfg"], self.config)
        self.assertNotIn(TMP, cam.files)
        self.assertFalse(any(e[0] in ("rename", "bridge", "fsync", "sync") for e in cam.events))

    def test_absent_file(self):
        cam = Camera(self.old, self.config, temporary_mount=True)
        cam.enter()
        self.assertEqual(cam.labels(), ["未找到可导入的 24 项滤镜包"])
        cam.select(0)
        self.assertFalse(cam.full_screen)
        self.assertEqual(cam.cursor(), 2)
        self.verify_untouched(cam)
        self.assertFalse(cam.mounted)

    def test_one_file_cancel_and_stock_label(self):
        cam = Camera(self.old, self.config, {"Update.bin": self.new})
        cam.enter()
        self.assertEqual(cam.word(cam.page + 8), 2)
        self.assertEqual(cam.label(0), "全部导入 (1个)")
        self.assertEqual(cam.label(1), "Update.bin")
        cam.cancel()
        self.verify_untouched(cam)

        # The stock layout can use a different origin or an image column.
        stock_x, stock_resid = 0x431A0000, 0x0204E970
        put32(cam.u, LABEL + 0x4C, stock_x)
        cam.texts.clear()
        cam.draw(stock_resid)
        self.assertEqual(cam.word(LABEL + 0x4C), stock_x)
        self.assertEqual(cam.events[-1], ("native-label", LABEL, stock_resid))
        self.assertFalse(cam.texts)

    def test_scan_all_and_cancel(self):
        files = {"bad.bin": b"x" * len(self.new), "oversize.bin": self.new + b"x",
                 "ignored.txt": self.new}
        names = [f"Look-{index:02}.BIN" for index in range(15)]
        files.update({name: self.new for name in reversed(names)})
        cam = Camera(self.old, self.config, files, temporary_mount=True)
        cam.enter()
        self.assertEqual(cam.labels(), ["全部导入 (15个)", *names[:5]])
        cam.right()
        self.assertEqual(cam.labels(), names[5:11])
        # Value renderer still sees the fixed SD left-label marker.
        cam.vcall(cam.row, 10, SCRATCH)
        cam.vcall(cam.word(SCRATCH), 32, 0, SCRATCH)
        self.assertEqual(cam.word(SCRATCH), 0x0204E959)
        # Redrawing and moving the stock cursor do not import a pack.
        cam.set_cursor(2)
        cam.cancel()
        self.verify_untouched(cam)
        self.assertFalse(cam.mounted)
        result = cam.call(VIEW + 0x3038EF, OBJECT, cam.stock_row, cam.child(cam.stock_row, 0),
                          stop=VIEW + 0x3038F2)
        self.assertEqual(result, 1)
        self.assertIn(("stock-confirm", OBJECT, cam.stock_row), cam.events)

    def test_reject_modified_or_invalid_selection(self):
        crc = bytearray(self.new)
        crc[-1] ^= 1
        entry = bytearray(self.new)
        start = 20 + 17 * 2204
        entry[start + 112] ^= 1
        invalid = bytearray(self.new)
        struct.pack_into("<h", invalid, start + 112, 4097)
        invalid[start:start + 2204] = reseal(invalid[start:start + 2204])
        for bad in (bytes(crc), reseal(entry), reseal(invalid), self.new[:-1], b"", None):
            with self.subTest(length=len(bad) if bad is not None else -1):
                cam = Camera(self.old, self.config, {"Update.bin": self.new})
                cam.enter()
                self.assertEqual(cam.label(1), "Update.bin")
                if bad is None:
                    del cam.files[SD + "Update.bin"]
                else:
                    cam.files[SD + "Update.bin"] = bad
                cam.select(1)
                self.assertEqual(cam.label(0), "滤镜包操作失败")
                self.verify_untouched(cam)

    def test_ok_hot_reload_and_restart(self):
        cam = Camera(self.old, self.config, {"Old.bin": self.old, "New.bin": self.new})
        self.assertEqual(cam.kernel.call("test_selected"), 1)
        grid_address = cam.kernel.symbols["boot_grids"]
        old_grid_bank = bytes(cam.kernel.u.mem_read(grid_address, 1620 * 10))
        cam.enter()
        self.assertEqual(cam.label(1), "New.bin")
        cam.select(1)
        self.assertEqual(cam.files[DEST], self.new)
        self.assertNotIn(TMP, cam.files)
        rename = cam.events.index(("rename", TMP, DEST))
        self.assertLess(cam.events.index(("fsync", TMP)), rename)
        sync = cam.events.index(("sync",))
        load = cam.events.index(("bridge", 0x7E5C, 2096))
        self.assertLess(load, rename)
        self.assertLess(rename, sync)
        self.assertLess(load, cam.events.index(("bridge", 0x7E5E, 0x260)))
        self.assertEqual(struct.unpack("<3I", cam.u.mem_read(cam.state + 12, 12)), (0, 0, 19))
        self.assertEqual((cam.word(cam.ctx + 0x260), cam.word(cam.ctx + 0x70)), (0, 1))
        self.assertLess(cam.events.index(("bridge", 0x7E5E, 0x240)),
                        cam.events.index(("rename", DATA + "zvc.cfg.new", DATA + "zvc.cfg")))
        self.assertEqual(cam.kernel.call("test_selected"), 0)
        cfg = cam.files[DATA + "zvc.cfg"]
        self.assertEqual(cfg[8:40], bytes(32))
        self.assertEqual(cfg[724:742], bytes(18))
        for offset in range(40, 724, 38):
            self.assertEqual(cfg[offset+32:offset+38], bytes((0, 0, 0, 0, 0, 10)))
        self.assertEqual(cam.text(cam.state + 1252 + 32 * 18), self.reordered[-1]["name"])
        self.assertEqual(bytes(cam.kernel.u.mem_read(grid_address, len(old_grid_bank))), old_grid_bank)
        restarted = Boot(cam.files[DEST], cfg)
        replay = KernelReplay(restarted, dynamic_chroma=True)
        self.assertEqual(restarted.run(), 0)
        self.assertEqual(replay.call("test_selected"), 0)
        state = restarted.u.mem_read(restarted.state, 1980)
        self.assertEqual(struct.unpack_from("<3I", state, 12), (0, 0, 19))
        self.assertEqual(state[1897:1915], bytes(18))
        for slot in range(1, 19):
            offset = 36 + 19 * 20 + slot * 6
            self.assertEqual(state[offset:offset+6], bytes((0, 0, 0, 0, 0, 10)))
        # Turning a Look on after reboot still selects the imported recipe.
        neutral_adjust = (10 << 24) | sum(9 << shift for shift in (0, 5, 10, 15))
        self.assertEqual(replay.call("zvc_write_hook", 0x7E5D, neutral_adjust, 18), 0)
        self.assertEqual(replay.outputs()["matrix"], struct.pack("<9h", *self.reordered[-1]["matrix"]))

    def test_full_hot_reload_and_restore(self):
        first, second = self.recipes[:2]
        coef24 = list(range(-12, 12))
        bundle = pack_bundle([{**first, "coef24": coef24}, second])
        cam = Camera(self.old, self.config, {"Full.bin": bundle})
        cam.enter()
        cam.select(1)
        self.assertEqual(cam.files[DEST], bundle)
        self.assertEqual(cam.events.count(("bridge", 0x7E5C, 2096)), 2)
        cam.files[SD + "Full.bin"] = self.old
        cam.enter()
        cam.select(1)
        self.assertEqual(cam.files[DEST], self.old)

    def test_old_and_mixed_hidden_and_last_successful_file_remembered(self):
        from zve10_look_schema import SCHEMA, pack_recipe_entry
        legacy = dict(self.recipes[0], schema=SCHEMA, coef=[0] * 4 + [128] * 4)
        del legacy["coef24"]
        old_format = reseal(struct.pack("<8sIII", b"ZVLOOK01", 1, 1, 2156) +
                            pack_recipe_entry(legacy, version=1) + bytes(4))
        mixed = bytearray(self.old)
        struct.pack_into("<I", mixed, 20 + 2204 + 100, 1)
        mixed[20 + 2204:20 + 2 * 2204] = reseal(mixed[20 + 2204:20 + 2 * 2204])
        mixed = reseal(mixed)
        cam = Camera(self.old, self.config, {"Old.bin": old_format, "Mixed.bin": mixed,
                                            "First.bin": self.old, "Second.bin": self.new})
        cam.enter()
        self.assertEqual([cam.label(i) for i in range(3)],
                         ["全部导入 (2个)", "First.bin", "Second.bin"])
        cam.select(2)
        self.assertEqual(cam.files[ACTIVE], b"Second.bin")
        self.assertEqual(cam.files[DEST], self.new)
        restarted = Camera(self.new, cam.files[DATA + "zvc.cfg"], storage=cam.storage())
        restarted.enter(restarted.manage)
        self.assertEqual(restarted.label(1, heading="管理机内滤镜包"), "Second.bin")
        self.assertEqual(restarted.value(1), "●")
        self.assertEqual(restarted.value(0), "")
        restarted.cancel()
        # The two bundles have the same outer CRC but different contents.
        self.assertNotEqual(self.old, self.new)
        self.assertEqual(self.old[-4:], self.new[-4:])
        restarted.enter(restarted.manage)
        restarted.select(0)
        self.assertEqual(restarted.files[DEST], self.old)

    def test_failed_reset_keeps_previous_bundle_and_settings(self):
        for fault in ("fail_config_sync", "fail_hot_commit"):
            with self.subTest(fault=fault):
                cam = Camera(self.old, self.config, {"Update.bin": self.new})
                setattr(cam, fault, True)
                cam.enter()
                cam.select(1)
                self.assertNotIn(PACKS + "Update.bin", cam.files)
                self.assertEqual(cam.files[DEST], self.old)
                self.assertEqual(cam.files[DATA + "zvc.cfg"], self.config)
                self.assertEqual(cam.kernel.call("test_selected"), 1)
                self.assertEqual(struct.unpack("<2I", cam.u.mem_read(cam.state + 12, 8)), (1, 1))
                self.assertNotIn(TMP, cam.files)
                self.assertNotIn(DATA + "zvc.cfg.new", cam.files)

    def test_readonly_exfat_sdxc_with_fragmented_unicode_pack(self):
        name = "\u8c03\u8272-\U0001f305-LongFilename.bin"
        raw = ExfatImage({"Base.bin": self.old, "Invalid.bin": b"x" * 2300, name: self.new})
        cam = Camera(self.old, self.config, raw=raw)
        cam.enter()
        self.assertEqual([cam.label(i + 1) for i in range(2)], ["Base.bin", name])
        self.assertTrue(any(offset > 2**32 for offset in cam.raw_offsets))
        cam.select(2)
        self.assertEqual(cam.files[DEST], self.new)
        self.assertFalse(cam.mounted)

    def test_full_scan_natural_sort_on_both_backends(self):
        names = ["!first.bin", "0.bin", "000.bin", "1.bin", "01.bin", "2.bin", "10.BIN",
                 "100000000000000000000.bin", "9999999999999999999999.bin",
                 "a8.bin", "A11.bin", "\u4e2d.bin", "\u8868.bin", "\U0001f305.bin"]
        bundle = pack_bundle(self.recipes[:1])
        files = dict.fromkeys(reversed(names), bundle)
        files["!corrupt.bin"] = bundle[:-1] + bytes([bundle[-1] ^ 1])
        for raw in (False, True):
            with self.subTest(raw=raw):
                cam = Camera(self.old, self.config, files=None if raw else files,
                             raw=ExfatImage(files) if raw else None)
                cam.enter()
                self.assertEqual(cam.label(0), "全部导入 (14个)")
                actual = cam.labels()[1:]
                for _ in range(2):
                    cam.right()
                    actual.extend(cam.labels())
                self.assertEqual(actual, names)

    def test_reload_failure_restores_disk_and_live_catalog(self):
        cam = Camera(self.old, self.config, {"Update.bin": self.new})
        old_output = cam.kernel.outputs()
        cam.fail_hot_load = True
        cam.enter()
        cam.select(1)
        self.assertEqual(cam.events.count(("rename", TMP, DEST)), 0)
        self.assertEqual(cam.files[DEST], self.old)
        self.assertEqual(cam.files[DATA + "zvc.cfg"], self.config)
        self.assertEqual(cam.kernel.outputs(), old_output)
        self.assertIn(("bridge", 0x7E5E, 0x261), cam.events)
        self.assertNotIn(TMP, cam.files)

    def test_rename_failure_and_removed_id(self):
        smaller = pack_bundle(self.reordered[:1])
        cam = Camera(self.old, self.config, {"Reduced.bin": smaller})
        cam.fail_rename = True
        cam.enter()
        cam.select(1)
        cam.cancel()
        self.assertEqual(cam.files[DEST], self.old)
        self.assertNotIn(TMP, cam.files)
        cam.fail_rename = False
        cam.enter()
        cam.select(1)
        self.assertEqual(cam.files[DEST], smaller)
        self.assertEqual(struct.unpack("<3I", cam.u.mem_read(cam.state + 12, 12)), (0, 0, 2))
        self.assertEqual(cam.files[DATA + "zvc.cfg"][8:40], bytes(32))

    def test_migrate_empty_or_missing_directory_and_keep_legacy_adjustment(self):
        small = pack_bundle(self.recipes[:1])
        for storage, name in ((None, "Default.bin"), ({}, "Default.bin"),
                              ({ACTIVE: b"Legacy.bin"}, "Legacy.bin")):
            with self.subTest(storage=storage):
                cam = Camera(small, self.config, storage=storage)
                self.assertEqual(cam.files[PACKS + name], small)
                self.assertEqual(cam.files[ACTIVE], name.encode())
                self.assertEqual(cam.adjustment(1), ((2, -1, 3, -2, 4, 5), 3))
                self.assertIn(MEMORY, cam.files)
                cam.enter(cam.manage)
                self.assertEqual(cam.labels(), [name])
                self.assertEqual(cam.values(), ["●"])
                cam.cancel()

    def test_codec_import_switch_cold_boot_delete(self):
        from urllib.parse import quote
        a, b = "调色2.bin", "調色10.bin"
        cam = Camera(self.old, self.config, {a: self.new, b: self.old})
        cam.enter()
        cam.pick(a)
        self.assertEqual(cam.files[PACKS + quote(a)], self.new)
        cam.enter()
        cam.pick(b)
        self.assertEqual(cam.files[ACTIVE], b.encode())
        self.assertEqual(cam.files[PACKS + quote(b)], self.old)
        cam.enter(cam.manage)
        cam.pick(a)
        self.assertEqual(cam.files[ACTIVE], a.encode())
        cam = Camera(self.old, None, storage=cam.storage())
        self.assertEqual(cam.files[DEST], self.new)
        self.assertEqual(cam.files[ACTIVE], a.encode())
        cam.enter(cam.manage)
        self.assertIn(a, cam.labels())
        self.assertEqual(cam.value(cam.labels().index(a)), "●")
        cam.pick("删除机内滤镜包")
        cam.pick(b)
        cam.select(1)
        self.assertNotIn(PACKS + quote(b), cam.files)
        self.assertEqual(cam.files[PACKS + quote(a)], self.new)

    def test_codec_sd_percent_and_sort(self):
        from urllib.parse import quote
        names = ["100%.bin", "%E4%B8%AD.bin", "中.bin", "日本2.bin", "日本10.bin", "한글.bin"]
        cam = Camera(self.old, None, {n: self.new if n == "中.bin" else self.old for n in names})
        cam.enter()
        cam.select(0)
        for name in names:
            self.assertEqual(cam.files[PACKS + quote(name)], self.new if name == "中.bin" else self.old)
        cam.enter(cam.manage)
        labels = cam.labels()
        cam.right()
        labels += cam.labels()
        self.assertLess(labels.index("日本2.bin"), labels.index("日本10.bin"))
        self.assertEqual(sum(label.endswith("%E4%B8%AD.bin") for label in labels), 1)

    def test_codec_legacy_percent_and_shadow(self):
        legacy = "50%.bin"
        stored = {PACKS + legacy: self.old, ACTIVE: legacy.encode()}
        cam = Camera(self.new, None, storage=stored)
        self.assertEqual(cam.files[DEST], self.old)
        stored[PACKS + "50%25.bin"] = self.new
        cam = Camera(self.old, None, storage=stored)
        self.assertEqual(cam.files[DEST], self.new)
        cam.enter(cam.manage)
        self.assertEqual(cam.labels(), [legacy])
        self.assertEqual(cam.values(), ["●"])

    def test_codec_length_limit(self):
        from urllib.parse import quote
        exact = "中" * 27 + "12345678.bin"
        self.assertEqual(len(quote(exact)), 255)
        cam = Camera(self.old, None, {exact: self.new})
        cam.enter()
        cam.select(1)
        self.assertEqual(cam.files[PACKS + quote(exact)], self.new)
        for name in ("中" * 28 + ".bin", "中" * 27 + "123456789.bin"):
            cam = Camera(self.old, None, {name: self.new})
            before = cam.storage()
            cam.enter()
            cam.select(1)
            self.assertEqual(cam.storage(), before)
            self.assertEqual(cam.files[DEST], self.old)

    def test_cold_boot_repairs_active_copy_from_named_pack(self):
        active = pack_bundle(self.recipes[:1])
        other = pack_bundle(self.recipes[1:2])
        stored = {PACKS + "Look2.bin": other, PACKS + "Look10.bin": active,
                  ACTIVE: b"Look10.bin"}
        cam = Camera(other, self.config, storage=stored)
        self.assertEqual(cam.files[DEST], active)
        self.assertEqual(cam.files[DATA + "zvc.cfg"][8:40], bytes(32))
        self.assertEqual(cam.word(cam.state + 12), 0)
        for language, title in ((7, "管理机内滤镜包"), (8, "管理機內濾鏡包"), (0, "Manage LUT Packs")):
            addr = LIBOBJ + 0x15ED0C
            put32(cam.u, addr, 0x47702000 | language)
            cam.u.ctl_remove_cache(addr, addr + 4)
            cam.vcall(cam.manage, 10, SCRATCH)
            cam.vcall(cam.word(SCRATCH), 32, 0, SCRATCH)
            cam.call(PRELOAD + CFG["LV_SO_SETTINGS_VALUE"], OBJECT, cam.word(SCRATCH),
                     LIBOBJ + 0x116575)
            self.assertEqual(cam.texts[OBJECT + 0x7C8], title)
            self.assertEqual(cam.texts[OBJECT + 0xB60], "Look10.bin")

    def test_failed_same_name_overwrite_restores_stored_and_active_copies(self):
        active = pack_bundle(self.recipes[:1])
        other = pack_bundle(self.recipes[1:2])
        cam = Camera(active, self.config, {"Default.bin": other})
        memory = cam.files[MEMORY]
        cam.fail_hot_commit = True
        cam.enter()
        cam.select(1)
        self.assertEqual(cam.label(0), "滤镜包操作失败")
        self.assertEqual(cam.files[PACKS + "Default.bin"], active)
        self.assertEqual(cam.files[DEST], active)
        self.assertEqual(cam.files[ACTIVE], b"Default.bin")
        self.assertEqual(cam.files[MEMORY], memory)

    def test_delete_only_inactive_requires_confirmation_and_preserves_shared_memory(self):
        first = pack_bundle(self.recipes[:1])
        second = pack_bundle(self.recipes[1:2])
        cam = Camera(first, self.config, {"Look2.bin": second})
        cam.enter()
        cam.select(1)
        self.assertEqual(cam.labels(), ["已导入 1 个滤镜包"])
        cam.save_look(1, (1, -2, 3, -4, 5, 6), -3)
        cam.enter(cam.manage)
        self.assertEqual(cam.labels(), ["Default.bin", "Look2.bin", "删除机内滤镜包"])
        self.assertEqual(cam.values(), ["", "●", ""])
        cam.select(0)
        self.assertEqual(cam.files[ACTIVE], b"Default.bin")
        self.assertEqual(cam.label(0), "Default.bin")
        self.assertEqual(cam.values(), ["●", "", ""])

        cam.pick("删除机内滤镜包")
        self.assertEqual(cam.labels(), ["Look2.bin"])
        cam.select(0)
        self.assertEqual(cam.label(0, heading="Look2.bin"), "取消")
        self.assertEqual(cam.label(1), "确认删除")
        self.assertEqual(cam.cursor(), 0)
        cam.select(0)
        self.assertIn(PACKS + "Look2.bin", cam.files)

        cam.select(0)
        memory = cam.files[MEMORY]
        # The on-disk active name can change after the list is prepared.
        cam.files[ACTIVE] = b"Look2.bin"
        cam.select(1)
        self.assertEqual(cam.label(0), "滤镜包操作失败")
        self.assertIn(PACKS + "Look2.bin", cam.files)
        cam.select(0)
        cam.files[ACTIVE] = b"Default.bin"

        cam.select(1)
        self.assertNotIn(PACKS + "Look2.bin", cam.files)
        self.assertEqual(cam.files[MEMORY], memory)
        self.assertEqual(cam.labels(), ["Default.bin"])
        self.assertEqual(cam.values(), ["●"])
        cam.enter()
        cam.select(1)
        self.assertEqual(cam.adjustment(1), ((1, -2, 3, -4, 5, 6), -3))

    def test_batch_overwrites_active_and_stops_at_capacity(self):
        first = pack_bundle(self.recipes[:1])
        second = pack_bundle(self.recipes[1:2])
        storage = {PACKS + f"Pack{i}.bin": first for i in range(1, 18)}
        storage[ACTIVE] = b"Pack1.bin"
        files = {"Pack20.bin": second, "Pack19.bin": second, "Pack1.bin": second,
                 "Pack18.bin": second}
        cam = Camera(first, None, files, storage=storage)
        cam.enter()
        self.assertEqual([cam.label(i) for i in range(5)],
                         ["全部导入 (4个)", "Pack1.bin", "Pack18.bin", "Pack19.bin", "Pack20.bin"])
        cam.select(0)
        self.assertEqual(cam.label(0), "已导入 2 个，机内已满18个")
        self.assertEqual(cam.files[DEST], second)
        self.assertEqual(cam.files[ACTIVE], b"Pack1.bin")
        self.assertEqual(cam.files[PACKS + "Pack1.bin"], second)
        self.assertEqual(cam.files[PACKS + "Pack18.bin"], second)
        self.assertNotIn(PACKS + "Pack19.bin", cam.files)
        self.assertNotIn(PACKS + "Pack20.bin", cam.files)
        cam.select(0)
        self.assertEqual(cam.cursor(), 0)
        cam.select(3)
        self.assertEqual(cam.label(0), "机内已满18个包，请先删除旧包")
        cam.cancel()
        self.assertEqual(cam.cursor(), 3)
        cam.files[SD + "Pack18.bin"] = first
        cam.enter()
        cam.select(2)
        self.assertEqual(cam.files[PACKS + "Pack18.bin"], first)
        self.assertEqual(cam.files[ACTIVE], b"Pack18.bin")
        self.assertEqual(cam.files[DEST], first)

    def test_batch_complete_and_all_sd_options_remain_selectable(self):
        small = pack_bundle(self.recipes[:1])
        # Cover multiple getdents64 buffers and the dynamically allocated SD list.
        names = [f"Pack{n}-abcdefghijklmnop.bin" for n in range(1, 35)]
        files = dict.fromkeys(reversed(names), small)
        cam = Camera(small, None, files)
        cam.enter()
        self.assertEqual(cam.labels(), ["全部导入 (34个)", *names[:5]])
        cam.right()
        self.assertEqual(cam.labels(), names[5:11])
        cam.left()
        self.assertEqual(cam.label(1), names[0])
        for page in range(1, 6):
            cam.right()
            self.assertEqual(cam.labels(), names[page * 6 - 1:page * 6 + 5])
        self.assertEqual(cam.label(4), names[-1])
        cam.select(4)
        self.assertEqual(cam.label(0), "已导入 1 个滤镜包")
        cam.cancel()
        self.assertEqual(cam.cursor(), 4)
        self.assertEqual(cam.labels(), names[-5:])
        cam.files = {k: v for k, v in cam.files.items() if not k.startswith(SD)}
        cam.files.update({SD + "Pack2.bin": small, SD + "Pack10.bin": small})
        cam.enter()
        cam.select(0)
        self.assertEqual(cam.label(0), "已导入 2 个滤镜包")
        self.assertEqual(cam.files[ACTIVE], names[-1].encode())
        self.assertEqual(cam.files[PACKS + "Pack2.bin"], small)
        self.assertEqual(cam.files[PACKS + "Pack10.bin"], small)

    def test_menu_unwinds_each_level_and_only_consumes_inside_custom_tab(self):
        small = pack_bundle(self.recipes[:1])
        storage = {PACKS + name: small for name in ("A.bin", "B.bin", "C.bin")}
        storage[ACTIVE] = b"A.bin"
        cam = Camera(small, None, storage=storage)
        for tab in (*range(1, 7), 7):
            put32(cam.u, cam.root + 0x18, tab)
            cam.redraw()
            if tab < 7:
                cam.left()
                cam.right()
                self.assertEqual(cam.events[-2:], [("stock-left",), ("stock-right",)])
            before = len([e for e in cam.events if e == ("stock-menu",)])
            cam.menu_key()
            self.assertEqual(len([e for e in cam.events if e == ("stock-menu",)]), before + 1)
        cam.enter(cam.manage)
        cam.left()
        cam.right()
        self.assertEqual(cam.events[-2:], [("stock-left",), ("stock-right",)])
        cam.select(3)
        cam.select(1)
        self.assertEqual(cam.cursor(), 0)
        self.assertEqual(cam.label(0, heading="C.bin"), "取消")
        before = cam.events.count(("stock-menu",))
        cam.menu_key()
        self.assertEqual(cam.labels(), ["B.bin", "C.bin"])
        self.assertEqual(cam.cursor(), 1)
        cam.menu_key()
        self.assertEqual(cam.label(3), "删除机内滤镜包")
        self.assertEqual(cam.cursor(), 3)
        cam.menu_key()
        self.assertFalse(cam.full_screen)
        self.assertEqual(cam.cursor(), 1)
        self.assertEqual(cam.events.count(("stock-menu",)), before)
        cam.menu_key()
        self.assertEqual(cam.events.count(("stock-menu",)), before + 1)
        self.assertFalse(any(e == ("native-open",) for e in cam.events))

    def test_exit_set_root_and_tab_switch_discard_subpage_and_restore_layout(self):
        small = pack_bundle(self.recipes[:1])
        cam = Camera(small, None, {"A.bin": small})
        def width():
            return struct.unpack("<f", cam.u.mem_read(FIRST_LABEL + 0x164, 4))[0]

        for kind in ("exit", "reopen", "tab"):
            with self.subTest(kind=kind):
                cam.enter()
                self.assertEqual(width(), 625)
                if kind == "exit":
                    # The stock lifecycle callback also runs when S1 closes the view.
                    cam.call(VIEW + 0x2FF989, SETTING_VIEW)
                    self.assertIn(("native-exit",), cam.events)
                elif kind == "reopen":
                    cam.reopen_view()
                else:
                    cam.vcall(cam.root, 48, 6)
                    cam.redraw()
                    self.assertFalse(cam.full_screen)
                    self.assertEqual(width(), 390)
                    cam.menu_key()
                    self.assertEqual(cam.events[-1], ("stock-menu",))
                    cam.vcall(cam.root, 48, 7)
                    cam.redraw()
                self.assertFalse(cam.full_screen)
                self.assertEqual(width(), 390)
                cam.menu_key()
                self.assertEqual(cam.events[-1], ("stock-menu",))

    def test_eighteen_internal_packs_flip_in_place_and_keep_active_marker(self):
        bundle = pack_bundle(self.recipes[:1])
        storage = {PACKS + f"Pack{i}.bin": bundle for i in range(1, 19)}
        storage[ACTIVE] = b"Pack18.bin"
        cam = Camera(bundle, None, storage=storage)
        cam.enter(cam.manage)
        self.assertEqual(cam.label(5), "Pack18.bin")
        self.assertEqual(cam.value(5), "●")
        self.assertEqual(cam.cursor(), 5)
        cam.right()
        cam.right()
        self.assertEqual(cam.labels(), [f"Pack{i}.bin" for i in range(1, 7)])
        self.assertEqual(cam.values(), [""] * 6)
        cam.left()
        self.assertEqual(cam.labels(), ["删除机内滤镜包"])
        cam.right()
        self.assertEqual(cam.label(0), "Pack1.bin")
        for first in (7, 13):
            cam.right()
            self.assertIn(("native-draw", 6, 0), cam.events)
            self.assertEqual(cam.labels(), [f"Pack{i}.bin" for i in range(first, first + 6)])
            self.assertEqual(cam.values(), ["●" if i == 18 else "" for i in range(first, first + 6)])
        self.assertEqual(cam.label(2), "Pack15.bin")
        cam.select(2)
        self.assertEqual(cam.label(2), "Pack15.bin")
        self.assertEqual(cam.value(2), "●")
        self.assertEqual(cam.value(5), "")
        self.assertEqual(cam.cursor(), 2)
        cam.right()
        cam.select(0)
        remaining = [f"Pack{i}.bin" for i in range(1, 19) if i != 15]
        for offset in (0, 6, 12):
            self.assertEqual(cam.labels(), remaining[offset:offset + 6])
            cam.right()
        cam.cancel()
        self.assertEqual(cam.label(cam.cursor()), "删除机内滤镜包")
        cam.left()
        self.assertEqual(cam.label(2), "Pack15.bin")
        self.assertEqual(cam.value(2), "●")

    def test_native_page_indicator_tracks_subpages_and_stock_tabs(self):
        bundle = pack_bundle(self.recipes[:1])
        storage = {PACKS + f"Pack{i}.bin": bundle for i in range(1, 9)}
        storage[ACTIVE] = b"Pack1.bin"
        cam = Camera(bundle, None, {f"Card{i}.bin": bundle for i in range(1, 7)}, storage=storage)

        def check(text, arrows, *, stock=False):
            self.assertEqual(cam.page_indicator(), text)
            self.assertEqual((cam.arrow_modes[LEFT_ARROW], cam.arrow_modes[RIGHT_ARROW]), arrows)
            number_events = [e for e in cam.events if e[0] == "page-number"]
            self.assertEqual([e[1] for e in number_events[-2:]], [stock, stock])
            self.assertFalse(cam.numbers)

        cam.enter(cam.manage)
        check("1/2", (3, 2))
        cam.right()
        check("2/2", (2, 3))
        cam.select(2)
        check("1/2", (3, 2))
        cam.right()
        check("2/2", (2, 3))
        cam.select(0)
        check("1/1", (3, 3))
        cam.menu_key()
        check("2/2", (2, 3))
        cam.menu_key()
        check("2/2", (2, 3))
        cam.menu_key()
        check("1/5", (3, 2))

        cam.enter()
        check("1/2", (3, 2))
        cam.right()
        check("2/2", (2, 3))
        cam.left()
        check("1/2", (3, 2))
        cam.select(0)
        check("1/1", (3, 3))
        cam.menu_key()
        check("1/2", (3, 2))
        cam.menu_key()
        check("1/5", (3, 2))
        cam.right()
        check("2/5", (2, 2))
        cam.right()
        check("3/5", (2, 2))
        cam.right()
        check("4/5", (2, 2))
        cam.right()
        check("5/5", (2, 3))
        cam.left()
        check("4/5", (2, 2))
        cam.left()
        check("3/5", (2, 2))
        cam.left()
        check("2/5", (2, 2))
        cam.left()
        check("1/5", (3, 2))

        for tab in range(1, 7):
            put32(cam.u, cam.root + 0x18, tab)
            cam.redraw()
            check("1/1", (3, 3), stock=True)
        # A genuine multi-page graph lets native code supply a value other than 1/1.
        stock_tab = cam.child(cam.root, 5)
        stock_page = cam.child(stock_tab, 0)
        children, second = 0x7002B000, 0x7002B020
        cam.u.mem_write(second, bytes(cam.u.mem_read(stock_page, 40)))
        cam.u.mem_write(children, struct.pack("<II", stock_page, second))
        put32(cam.u, stock_tab + 4, children)
        put32(cam.u, stock_tab + 8, 2)
        put32(cam.u, stock_tab + 0x18, 2)
        cam.redraw()
        check("2/2", (2, 3), stock=True)

    def test_manage_opens_on_active_pack_on_second_and_third_pages(self):
        bundle = pack_bundle(self.recipes[:1])
        stored = {PACKS + f"Pack{i}.bin": bundle for i in range(1, 16)}
        for active, page, row, right in (("Pack9.bin", "2/3", 2, 2), ("Pack14.bin", "3/3", 1, 3)):
            with self.subTest(active=active):
                cam = Camera(bundle, None, storage={**stored, ACTIVE: active.encode()})
                for _ in range(2):
                    cam.enter(cam.manage)
                    self.assertEqual(cam.page_indicator(), page)
                    self.assertEqual((cam.arrow_modes[LEFT_ARROW], cam.arrow_modes[RIGHT_ARROW]), (2, right))
                    self.assertEqual(cam.cursor(), row)
                    self.assertEqual(cam.label(row), active)
                    self.assertEqual(cam.value(row), "●")
                    cam.menu_key()
                    self.assertEqual(cam.cursor(), 1)
                    self.assertEqual(cam.page_indicator(), "1/5")

    def test_lcd_menu_presets_all_levels_and_reset(self):
        config = "/setting/zvc/lcd_cal.bin"
        av_cam = (Path(os.environ["ZVC_ARM_FIXTURES"]) / "av-cam.bin").read_bytes()
        physical = {pa: av_cam[pa - 0x035c6000:pa - 0x035c6000 + 4096]
                    for pa in (0x03a5e000, 0x03a73000, 0x03a8a000)}
        physical.update({0x0441b000: bytearray(0x5000), 0x044b9000: bytearray(0x9000),
                         0x04522000: bytearray(0x1000)})
        physical[0x04522000][0xf80] = physical[0x04522000][0x87c] = 1
        matrix = struct.pack("<9H", 512, 0, 0, 0, 512, 0, 0, 0, 512)
        curve = struct.pack("<33H", *range(0, 2048, 64), 2047)
        tables = physical[0x044b9000]
        for matrix_offset, curve_offset in ((0x575c, 0x7eec), (0x3a1e, 0x3c0)):
            tables[matrix_offset:matrix_offset + len(matrix)] = matrix
            for channel in range(3):
                start = curve_offset + 0x50 * channel
                tables[start:start + len(curve)] = curve
        posted = []
        preload = (BOOT_BUILD / "libzvc_preload.so").read_bytes()
        readonly = b"/setting/zvc/lcd_diag.log\0" in preload
        write_trace = b"/setting/zvc/lcd_write.log\0" in preload

        class CalibrationCamera(Camera):
            def dispatch(self, call, a, b, c, e):
                if call == 162:
                    _, ns = struct.unpack("<2I", self.u.mem_read(a, 8))
                    if ns == (160000000 if write_trace else 80000000):
                        for address, (pa, prot) in self.lcd_maps.items():
                            if pa == 0x0441b000 and prot & 2 and self.u.mem_read(address + 0xb68, 1)[0]:
                                posted.append(self.word(address + 0xb6c))
                                self.u.mem_write(address + 0xb68, b"\x00")
                if call == 192:
                    address = super().dispatch(call, a, b, c, e)
                    pa = self.u.reg_read(UC_ARM_REG_R5) << 12
                    if pa in physical:
                        self.u.mem_write(address, bytes(physical[pa]))
                        self.lcd_maps[address] = (pa, c)
                    return address
                if call == 91 and a in self.lcd_maps:
                    pa, prot = self.lcd_maps.pop(a)
                    if prot & 2:
                        physical[pa][:] = self.u.mem_read(a, b)
                    if pa == 0x0441b000 and physical[pa][0xb68]:
                        posted.append(struct.unpack_from("<I", physical[pa], 0xb6c)[0])
                        physical[pa][0xb68] = 0
                return super().dispatch(call, a, b, c, e)

            def __init__(self, bundle):
                self.lcd_maps = {}
                super().__init__(bundle, None, storage={"/dev/mem": b""})

        cam = CalibrationCamera(pack_bundle(self.recipes[:1]))
        cam.redraw()
        cam.set_cursor(1)
        cam.right()
        self.assertEqual(cam.page_indicator(), "2/5")
        self.assertEqual(cam.word(cam.tab + 8), 1)
        self.assertEqual(cam.labels(), ["屏幕校色", "自定义校色", "应用预设", "重置校色", "菜单触控"])
        log = "/setting/zvc/lcd_write.log" if write_trace else "/setting/zvc/lcd_diag.log"
        source_before = bytes(tables[0x3c0:0x4c0]), bytes(tables[0x3a1e:0x3a30])
        value_label = OBJECT + 0x9350 + 0xB60

        def reset_popup(confirm):
            cam.popup_row = cam.child(cam.page, 3)
            cam.set_cursor(3)
            cam.native_radio = True
            cam.press(5, 1)
            self.assertEqual(cam.word(SETTING_VIEW + 0x164), 2)
            self.assertEqual(cam.word(cam.popup_row + 0x18), 1)
            cam.draw(0x0204E071)
            self.assertEqual(cam.texts[POPUP + 0x60D8], "重置校色")
            self.assertEqual(cam.texts[LABEL], "取消")
            cam.draw(0x0204E070)
            self.assertEqual(cam.texts[LABEL], "确认")
            cam.confirm_popup(int(confirm))
            self.assertEqual(cam.page_indicator(), "2/5")
            self.assertEqual(cam.cursor(), 3)
            cam.native_radio = False

        cam.popup_row = cam.child(cam.page, 0)
        cam.set_cursor(0)
        cam.native_radio = True
        cam.press(5, 1)
        self.assertTrue(cam.is_open)
        self.assertEqual(cam.word(SETTING_VIEW + 0x164), 2)
        self.assertEqual(cam.word(cam.child(cam.popup_row, 0) + 0x24), 2)
        self.assertEqual(cam.word(cam.child(cam.popup_row, 1) + 0x24), 1)
        self.assertEqual(cam.word(cam.popup_row + 0x18), 1)
        cam.draw(0x0204E070)
        self.assertEqual(cam.texts[POPUP + 0x60D8], cam.labels()[0])
        cam.draw(0x0204E071)
        off = cam.texts[LABEL]
        self.assertEqual(cam.texts[value_label], off)
        cam.call(ACTION, SETTING_VIEW, 6)
        self.assertFalse(cam.is_open)
        self.assertEqual(cam.word(SETTING_VIEW + 0x164), 1)
        self.assertEqual(cam.page_indicator(), "2/5")
        self.assertNotIn(config, cam.files)
        self.assertNotIn(log, cam.files)

        cam.press(5, 1)
        cam.draw(0x0204E070)
        on = cam.texts[LABEL]
        cam.confirm_popup(1)
        self.assertNotEqual(on, off)
        self.assertEqual(cam.texts[value_label], on)
        self.assertEqual(cam.page_indicator(), "2/5")
        if readonly or write_trace:
            self.assertIn(b"enabled/level 00000001", cam.files[log])
            if readonly:
                self.assertNotIn(config, cam.files)
            else:
                self.assertEqual(cam.files[config][5], 1)
        else:
            self.assertEqual(cam.files[config][5], 1)
        cam.press(5, 1)
        self.assertEqual(cam.word(cam.popup_row + 0x18), 2)
        cam.confirm_popup(0)
        cam.native_radio = False
        self.assertEqual(cam.texts[value_label], off)
        if readonly or write_trace:
            self.assertIn(b"enabled/level 00000000", cam.files[log])
            cam.select(2)
            cam.select(3)
            cam.reject_global_brightness = True
            cam.set_cursor(cam.brightness_level)
            put32(cam.u, OBJECT + 0x1D8, 1)  # Stale focus from the native tab strip.
            cam.press(5, 1)
            cam.reject_global_brightness = False
            self.assertIn(b"enabled/level 00000001", cam.files[log])
            if readonly:
                self.assertIn(b"readonly complete", cam.files[log])
                self.assertFalse(posted)
            else:
                self.assertIn(b"Slot0 readback OK", cam.files[log])
                self.assertIn(b"DIRTY stored", cam.files[log])
                self.assertIn(b"write test result 00000000", cam.files[log])
                self.assertIn(b"target confirmed preset/target 00000003 00000002",
                              cam.files["/setting/zvc/lcd_preset.log"])
                self.assertIn(b"00000003 00000002 00000002 00000002 00000000",
                              cam.files["/setting/zvc/lcd_preset.log"])
                self.assertEqual(posted, [0])
                raw = cam.files[config][8:56]
                self.assertNotEqual(raw[16:24], bytes(8))
                self.assertEqual(raw[:16] + raw[24:], bytes(40))
                self.assertNotEqual(tables[0x575c:0x575c + len(matrix)], matrix)
                self.assertNotEqual((bytes(tables[0x3c0:0x4c0]), bytes(tables[0x3a1e:0x3a30])), source_before)
                self.assertEqual(physical[0x04522000][0xbc2], 0)
            self.assertEqual(cam.texts[value_label], on)
            previous_log = cam.files[log]
            reset_popup(False)
            self.assertEqual(cam.files[log], previous_log)
            reset_popup(True)
            if write_trace:
                self.assertEqual(posted, [0, 0])
                self.assertEqual(tables[0x575c:0x575c + len(matrix)], matrix)
                self.assertEqual((bytes(tables[0x3c0:0x4c0]), bytes(tables[0x3a1e:0x3a30])), source_before)
            self.assertEqual(cam.texts[value_label], on)
            if readonly:
                self.assertNotIn(config, cam.files)
            else:
                self.assertEqual(cam.files[config][5], 1)
                self.assertEqual(cam.files[config][8:56], bytes(48))
            return
        self.assertEqual(cam.files[config][5], 0)
        cam.select(2)
        self.assertEqual(cam.labels(), ["原厂", "去绿清透", "暖润通透", "户外高对比"])
        cam.select(1)
        self.assertEqual(cam.page_indicator(), "1/2")
        cam.select(0)
        raw = cam.files[config]
        self.assertNotEqual(raw[8:16], bytes(8))
        self.assertEqual(raw[16:56], bytes(40))
        self.assertEqual(cam.labels(), ["\u5df2\u5e94\u7528\u5230\u4eae\u5ea6 -2"])
        cam.select(0)
        cam.select(2)
        cam.select(2)
        cam.right()
        self.assertEqual(cam.page_indicator(), "2/2")
        self.assertEqual(cam.labels(), ["全部亮度"])
        cam.select(0)
        self.assertEqual(cam.labels(), ["\u5df2\u5e94\u7528\u5230\u5168\u90e8\u4eae\u5ea6"])
        cam.select(0)
        all_warm = cam.files[config]
        self.assertEqual(all_warm[5], 1)
        self.assertNotEqual(all_warm[8:16], bytes(8))
        self.assertEqual(all_warm[8:56], all_warm[8:16] * 6)
        self.assertEqual(posted, [0])
        self.assertNotEqual(tables[0x575c:0x575c + len(matrix)], matrix)
        cam.select(2)
        cam.select(3)
        cam.select(2)
        self.assertEqual(cam.labels(), ["\u5df2\u5e94\u7528\u5230\u4eae\u5ea6 0"])
        cam.select(0)
        selected = cam.files[config][24:32]
        self.assertNotEqual(selected, all_warm[8:16])
        self.assertEqual(cam.files[config][8:24], all_warm[8:24])
        self.assertEqual(cam.files[config][32:56], all_warm[32:56])
        before_reset = cam.files[config]
        reset_popup(False)
        self.assertEqual(cam.files[config], before_reset)
        reset_popup(True)
        self.assertEqual(cam.files[config][8:56], bytes(48))
        cam.left()
        self.assertEqual(cam.page_indicator(), "1/5")
        self.assertEqual(cam.cursor(), 1)
        self.assertEqual(cam.word(cam.page + 4), cam.root_rows)

    def test_tab_change_before_redraw_releases_browser_and_preserves_new_rows(self):
        cam = Camera(pack_bundle(self.recipes[:1]), None)
        cam.enter()
        cam.vcall(cam.root, 48, 6)
        cam.right()
        self.assertEqual(cam.events[-1], ("stock-right",))
        self.assertFalse(cam.full_screen)
        cam.vcall(cam.root, 48, 7)
        cam.redraw()
        cam.right()
        self.assertTrue(cam.full_screen)
        # Simulate an independent rebuild replacing the virtual row array.
        put32(cam.u, cam.page + 4, cam.root_rows)
        put32(cam.u, cam.page + 8, 4)
        put32(cam.u, cam.page + 24, 3)
        cam.right()
        self.assertEqual(cam.events[-1], ("stock-right",))
        self.assertEqual(cam.word(cam.page + 24), 3)
        self.assertFalse(cam.full_screen)

    def test_virtual_pager_never_restores_invalid_physical_selection(self):
        cam = Camera(pack_bundle(self.recipes[:1]), None)
        for stale in (0, 2):
            put32(cam.u, cam.tab + 24, stale)
            cam.redraw()
            self.assertEqual(cam.word(cam.tab + 24), 1)
            self.assertEqual(cam.page_indicator(), "1/5")
            cam.right()
            cam.set_cursor(4)
            put32(cam.u, cam.tab + 24, stale)
            cam.redraw()
            self.assertEqual((cam.word(cam.tab + 24), cam.word(cam.tab + 8)), (1, 1))
            self.assertEqual((cam.word(OBJECT + 0x1f4), cam.word(OBJECT + 0x1ec)), (2, 5))
            self.assertEqual(cam.cursor(), 4)
            cam.left()
            self.assertEqual(cam.word(cam.page + 4), cam.root_rows)

    def test_stock_reentry_cancels_pending_lcd_restore(self):
        cam = Camera(pack_bundle(self.recipes[:1]), None)
        cam.right()
        cam.menu_key()
        cam.vcall(cam.root, 48, 1)
        cam.reopen_view()
        cam.redraw()
        cam.vcall(cam.root, 48, 7)
        cam.redraw()
        self.assertFalse(cam.full_screen)
        self.assertEqual(cam.page_indicator(), "1/5")

    def test_lcd_page_resumes_after_menu_and_shutter_exit(self):
        cam = Camera(pack_bundle(self.recipes[:1]), None)
        cam.set_cursor(1)
        cam.right()
        self.assertEqual(cam.page_indicator(), "2/5")
        cam.set_cursor(3)
        cam.menu_key()
        self.assertEqual(cam.events[-1], ("stock-menu",))
        self.assertFalse(cam.full_screen)
        cam.redraw()  # Exit redraw must not restore the overlay early.
        self.assertFalse(cam.full_screen)
        cam.reopen_view()
        cam.redraw()
        self.assertEqual(cam.page_indicator(), "2/5")
        self.assertEqual(cam.cursor(), 3)

        # S1 exits before any key binds the newly recreated overlay to its view.
        cam.call(VIEW + 0x2FF989, SETTING_VIEW)
        self.assertEqual(cam.events[-1], ("native-exit",))
        self.assertFalse(cam.full_screen)
        cam.reopen_view()
        cam.redraw()
        self.assertEqual(cam.page_indicator(), "2/5")
        self.assertEqual(cam.cursor(), 3)
        cam.left()
        self.assertEqual(cam.page_indicator(), "1/5")
        cam.menu_key()
        cam.reopen_view()
        cam.redraw()
        self.assertEqual(cam.page_indicator(), "1/5")

    def test_raw_ok_reproduces_stock_gate_rejection_on_leaf(self):
        first = pack_bundle(self.recipes[:1])
        second = pack_bundle(self.recipes[1:2])
        cam = Camera(first, None, storage={
            PACKS + "First.bin": first, PACKS + "Second.bin": second, ACTIVE: b"First.bin"
        })
        gate = VIEW + OK_GATE
        patch = bytes(cam.u.mem_read(gate, 4))

        def replace_gate(data):
            cam.u.mem_write(gate, data)
            cam.u.ctl_remove_cache(gate, gate + 4)

        replace_gate(ORIGINAL[OK_GATE:OK_GATE + 4])
        cam.enter(cam.manage)  # Native root row has property 12 and two options.
        cam.press(1, 2)  # Raw DOWN executes stock widget navigation and updates the node.
        self.assertEqual(cam.cursor(), 1)
        self.assertEqual(cam.map_key(5), 0)  # Native mapper drops the synthetic leaf.
        self.assertEqual(cam.files[ACTIVE], b"First.bin")
        replace_gate(patch)
        put32(cam.u, OBJECT + 0x1D8, 1)
        self.assertEqual(cam.map_key(5), 0)  # The row is inactive with the tab bar focused.
        put32(cam.u, OBJECT + 0x1D8, 0)
        cam.press(5, 1)
        self.assertEqual(cam.files[ACTIVE], b"Second.bin")
        self.assertEqual(cam.files[DEST], second)
        self.assertEqual(cam.label(1), "Second.bin")
        self.assertEqual(cam.value(1), "●")
        self.assertEqual(cam.value(0), "")

    def test_crc_memory_for_changed_recipe_and_corruption(self):
        first, second = self.recipes[:2]
        common = pack_bundle([first, second])
        reordered = pack_bundle([second, first])
        changed = pack_bundle([{**first, "matrix": [1000] + first["matrix"][1:]}, second])
        cam = Camera(common, None, {"Reordered.bin": reordered})
        tuning = ((-1, 2, -3, 4, 5, 6), -4)
        cam.save_look(1, *tuning)
        cam.enter()
        cam.select(1)
        self.assertEqual(cam.adjustment(2), tuning)
        cam.files[SD + "Reordered.bin"] = changed
        cam.enter()
        cam.select(1)
        self.assertEqual(cam.adjustment(1), ((0, 0, 0, 0, 0, 10), 0))
        cam.enter(cam.manage)
        cam.select(0)
        self.assertEqual(cam.adjustment(1), tuning)
        restarted = Camera(common, cam.files[DATA + "zvc.cfg"], storage=cam.storage())
        self.assertEqual(restarted.adjustment(1), tuning)
        restarted.files[MEMORY] = b"broken"
        restarted.enter(restarted.manage)
        restarted.select(1)
        self.assertEqual(restarted.adjustment(1), ((0, 0, 0, 0, 0, 10), 0))
        restarted.save_look(1, *tuning)
        memory = restarted.files[MEMORY]
        self.assertEqual(struct.unpack_from("<II", memory), (0x31414C5A, 1))
        self.assertEqual(len(memory), 3084)
        self.assertEqual(memory, reseal(memory))

    def test_pack_selection_recalled_with_adjustments_on_switch_and_import(self):
        first, second, third = self.recipes[:3]
        pack_a = pack_bundle([first, second])
        pack_b = pack_bundle([first, third])
        fresh = pack_bundle([second, third])
        # The existing outer checksums match for packs with the same entry count.
        self.assertEqual(pack_a[-4:], pack_b[-4:])
        cam = Camera(pack_a, None, {"Alias.bin": pack_a, "Fresh.bin": fresh}, storage={
            PACKS + "A.bin": pack_a, PACKS + "B.bin": pack_b, ACTIVE: b"A.bin",
        })
        tuning_a = ((-1, 2, -3, 4, 5, 6), -4)
        tuning_b = ((2, -4, 3, -2, 1, 7), 3)

        def check_selected(slot, tuning=None, name=None):
            self.assertEqual(cam.kernel.call("test_selected"), slot)
            self.assertEqual((cam.word(cam.state + 12), cam.word(cam.state + 16)), (slot, slot))
            self.assertEqual(cam.word(cam.ctx + 0x260), slot)
            if tuning:
                self.assertEqual(cam.adjustment(slot), tuning)
            if name:
                self.assertEqual(cam.lut_menu_value(), name)

        cam.save_look(1, *tuning_a)
        self.assertEqual(struct.unpack_from("<II", cam.files[PACK_SELECTIONS]), (0x3153505A, 1))
        cam.enter(cam.manage)
        cam.pick("B.bin")
        check_selected(0)
        cam.menu_key()
        cam.save_look(2, *tuning_b)
        cam.enter(cam.manage)
        cam.pick("A.bin")
        cam.menu_key()
        check_selected(1, tuning_a, first["name"])
        contrast, saturation, highlights, shadows, fade, strength = tuning_a[0]
        mask = ((contrast + 9) | (saturation + 9) << 5 | (highlights + 9) << 10 |
                (shadows + 9) << 15 | fade << 20 | strength << 24)
        self.assertIn(("hot-selection", 1, mask), cam.events)
        cam.enter(cam.manage)
        cam.pick("B.bin")
        check_selected(2, tuning_b)
        cam.enter()
        cam.pick("Fresh.bin")
        check_selected(0)
        cam.enter()
        cam.pick("Alias.bin")
        check_selected(1, tuning_a, first["name"])
        config = cam.files[DATA + "zvc.cfg"]
        cam = Camera(pack_a, config, storage=cam.storage())
        check_selected(1, tuning_a)
        cam.save_look(0, (0, 0, 0, 0, 0, 10), 127)
        cam.enter(cam.manage)
        cam.pick("B.bin")
        check_selected(2, tuning_b)
        cam.enter(cam.manage)
        cam.pick("Alias.bin")
        check_selected(0)
        cam.files[ACTIVE] = b"B.bin"
        cam = Camera(pack_a, cam.files[DATA + "zvc.cfg"], storage=cam.storage())
        self.assertEqual(cam.files[DEST], pack_b)
        self.assertEqual(cam.files[DATA + "zvc.cfg"][8:40].split(b"\0")[0].decode(), third["id"])
        check_selected(2, tuning_b)

    def test_pack_selection_lru_out_of_range_and_corrupt_file(self):
        first, second = self.recipes[:2]
        source, target = pack_bundle([first]), pack_bundle([second])
        crc = zlib.crc32(target[:20] + target[20:-8])
        others = [i for i in range(33) if i != crc][:31]

        def history(slot):
            items = b"".join(struct.pack("<II", key, 0) for key in others)
            return reseal(struct.pack("<IIII", 0x3153505A, 32, crc, slot) + items + bytes(4))

        for raw, expected in ((history(1), 1), (history(2), 0), (history(1)[:-1] + b"x", 0)):
            with self.subTest(expected=expected, crc_valid=raw == reseal(raw)):
                cam = Camera(source, None, {"Target.bin": target}, storage={PACK_SELECTIONS: raw})
                cam.enter()
                cam.select(1)
                self.assertEqual(cam.kernel.call("test_selected"), expected)
                updated = cam.files[PACK_SELECTIONS]
                self.assertEqual(updated, reseal(updated))
                keys = list(struct.iter_unpack("<II", updated[8:-4]))
                self.assertEqual(keys[struct.unpack_from("<I", updated, 4)[0] - 1], (crc, expected))
                if expected:
                    self.assertEqual(len(updated), 268)
                    self.assertEqual(struct.unpack_from("<I", updated, 4)[0], 32)
                    self.assertEqual([key for key, _ in keys[:30]], others[1:])

    def test_pack_key_adjustment_migrates_to_recipe_crc(self):
        bundle = pack_bundle(self.recipes[:1])
        cam = Camera(bundle, None)
        tuning = ((1, -2, 3, -4, 5, 6), -3)
        cam.save_look(1, *tuning)
        data = bytearray(cam.files[MEMORY])
        crc, = struct.unpack_from("<I", bundle, 20 + 2204 - 4)
        self.assertEqual(struct.unpack_from("<I", data, 8)[0], crc)
        struct.pack_into("<I", data, 8, cam.word(cam.state + 2056) ^ crc)
        reopened = Camera(bundle, None, storage={**cam.storage(), MEMORY: reseal(data)})
        self.assertEqual(reopened.adjustment(1), tuning)
        self.assertEqual(struct.unpack_from("<I", reopened.files[MEMORY], 8)[0], crc)

    def test_legacy_128_adjustments_upgrade_without_losing_records(self):
        bundle = pack_bundle(self.recipes[:1])
        crc, = struct.unpack_from("<I", bundle, 20 + 2204 - 4)
        keys = [key for key in range(128) if key != crc][:127] + [crc]
        entries = b"".join(struct.pack("<I4b2BbB", key, 2, 1, -2, -1, 3, 4, -5, 0)
                           for key in keys)
        old = reseal(struct.pack("<II", 0x31414C5A, 128) + entries + bytes(4))
        store = {PACKS + "Default.bin": bundle, ACTIVE: b"Default.bin", MEMORY: old}
        cam = Camera(bundle, None, storage=store)
        self.assertEqual(cam.adjustment(1), ((2, 1, -2, -1, 3, 4), -5))
        upgraded = cam.files[MEMORY]
        self.assertEqual(upgraded, reseal(old[:-4] + bytes(3084 - len(old) + 4)))
        reopened = Camera(bundle, None, storage=cam.storage())
        self.assertEqual(reopened.adjustment(1), cam.adjustment(1))
        damaged = Camera(bundle, None, storage={**store, MEMORY: old[:-1] + bytes([old[-1] ^ 1])})
        self.assertEqual(damaged.adjustment(1), ((0, 0, 0, 0, 0, 10), 0))

    def test_crc_memory_uses_lru_instead_of_insertion_order(self):
        first, second = self.recipes[:2]
        source = pack_bundle([first])
        target = pack_bundle([first, second])
        first_crc, = struct.unpack_from("<I", target, 20 + 2204 - 4)
        second_crc, = struct.unpack_from("<I", target, 20 + 2 * 2204 - 4)
        others = [n for n in range(257) if n not in (first_crc, second_crc)][:255]
        keys = [first_crc, *others]
        entries = b"".join(struct.pack("<I4b2BbB", key, 2, 1, -2, -1, 3, 4, -5, 0)
                           for key in keys)
        cam = Camera(source, None, {"Target.bin": target}, storage={
            PACKS + "Default.bin": source, ACTIVE: b"Default.bin",
            MEMORY: reseal(struct.pack("<II", 0x31414C5A, 256) + entries + bytes(4)),
        })
        cam.enter()
        cam.select(1)
        self.assertEqual(cam.adjustment(1), ((2, 1, -2, -1, 3, 4), -5))
        cam.save_look(2, (1, 2, 3, 4, 5, 7), 2)
        memory = cam.files[MEMORY]
        self.assertEqual(struct.unpack_from("<II", memory), (0x31414C5A, 256))
        self.assertEqual(len(memory), 3084)
        self.assertEqual(memory, reseal(memory))
        actual = [struct.unpack_from("<I", memory, 8 + i * 12)[0] for i in range(256)]
        self.assertEqual(actual, others[1:] + [first_crc, second_crc])

    def test_zoom_lever_page3_picker_and_restore(self):
        cam = Camera(pack_bundle(self.recipes[:1]), None)
        cam.redraw()
        self.assertEqual(cam.page_indicator(), "1/5")
        self.assertEqual(cam.texts[FIRST_LABEL + 4 * LABEL_STRIDE], "LUT 写入照片 EXIF")
        cam.right()
        self.assertEqual(cam.page_indicator(), "2/5")
        cam.right()
        self.assertEqual(cam.page_indicator(), "3/5")
        self.assertEqual(cam.labels(), ["开始双重曝光", "混合模式", "连续拍摄"])
        cam.right()
        self.assertEqual(cam.page_indicator(), "4/5")
        self.assertEqual(cam.labels(), ["包围模式", "设定对焦区间", "步进宽度", "高级设置"])
        cam.right()
        self.assertEqual(cam.page_indicator(), "5/5")
        self.assertEqual(cam.labels(), ["变焦拨杆 W", "变焦拨杆 T", "水平仪叠加直方图", "插件版本"])
        self.assertEqual(cam.value(3), "v0.7.0")
        cam.select(3)
        self.assertEqual(cam.page_indicator(), "5/5")
        cam.set_cursor(0)
        # Virtual 5/5 page resets cached page index (0x1F4=5 -> 1) before Up/Down so Down never jumps to tab bar.
        put32(cam.u, OBJECT + 0x1F4, 5)
        cam.press(1, 2)
        self.assertEqual(cam.word(OBJECT + 0x1D8), 0)
        self.assertEqual(cam.cursor(), 1)
        cam.set_cursor(0)
        self.assertEqual(cam.texts[OBJECT + 0x9350 + 0xB60], "原厂变焦")
        self.assertEqual(cam.texts[OBJECT + 0x9350 + 0x1118 + 0xB60], "原厂变焦")
        # Open W picker: 60 options across 10 pages (6 per page); official Sony options
        # use native GEN_Label::setText(res_id) for all camera languages, active row shows '●' on value label.
        def row_width():
            return struct.unpack("<f", cam.u.mem_read(FIRST_LABEL + 0x164, 4))[0]

        self.assertEqual(row_width(), 390)
        cam.select(0)
        self.assertEqual(row_width(), 589)
        self.assertEqual(cam.page_indicator(), "1/10")
        self.assertEqual(cam.labels()[0], "原厂变焦")
        self.assertEqual(cam.value(0), "●")
        self.assertEqual(cam.value(1), "")
        self.assertEqual(cam.labels()[1], "禁用(仅拍摄)")
        self.assertEqual(cam.labels()[2], "res:0x0204e292")
        self.assertEqual(cam.labels()[3], "res:0x0204e0e7")
        for pg in range(2, 11):
            cam.right()
            self.assertEqual(cam.page_indicator(), f"{pg}/10")
        self.assertEqual(len(cam.labels()), 6)
        cam.menu_key()
        self.assertEqual(cam.page_indicator(), "5/5")
        self.assertEqual(row_width(), 390)
        # Menu exit and reopen remembers Page 5 and cursor 1 (T row).
        cam.set_cursor(1)
        cam.menu_key()
        cam.reopen_view()
        cam.redraw()
        self.assertEqual(cam.page_indicator(), "5/5")
        self.assertEqual(cam.cursor(), 1)
        # Left walks back 4/5 -> 3/5 -> 2/5 -> 1/5.
        cam.left()
        self.assertEqual(cam.page_indicator(), "4/5")
        cam.left()
        self.assertEqual(cam.page_indicator(), "3/5")
        cam.left()
        self.assertEqual(cam.page_indicator(), "2/5")
        cam.left()
        self.assertEqual(cam.page_indicator(), "1/5")

    def test_dexp_persistence_reboot_and_corrupt_fallback(self):
        cam = Camera(pack_bundle(self.recipes[:1]), None)
        cam.redraw()
        cam.right()  # 2/5 LCD
        cam.right()  # 3/5 DEXP
        self.assertEqual(cam.page_indicator(), "3/5")
        self.assertEqual(cam.value(1), "平均")
        self.assertEqual(cam.value(2), "关")
        # Change blend mode to Screen (index 4 in dexp_mode_order -> DE24_MODE_SCREEN = 4).
        cam.events.clear()
        cam.select(1)
        self.assertEqual(cam.labels()[4], "滤色")
        cam.select(4)
        self.assertEqual(cam.page_indicator(), "3/5")
        self.assertEqual(cam.de24_mode, 4)
        self.assertEqual(cam.value(1), "滤色")
        self.assertEqual(cam.files.get(DATA + "dexp.cfg"), b"m=4\nc=0\n")
        self.assertIn(("rename", DATA + "dexp.cfg.tmp", DATA + "dexp.cfg"), cam.events)
        # Toggle Continuous Shooting ON via native radio popup.
        cam.events.clear()
        cam.select_radio(2, 1)
        self.assertEqual(cam.de24_cont, 1)
        self.assertEqual(cam.value(2), "开")
        self.assertEqual(cam.files.get(DATA + "dexp.cfg"), b"m=4\nc=1\n")
        self.assertIn(("rename", DATA + "dexp.cfg.tmp", DATA + "dexp.cfg"), cam.events)

        # Simulated cold reboot: fresh kernel defaults (mode=Mean, cont=Off), saved dexp.cfg on disk before boot.
        saved_cfg = cam.files[DATA + "dexp.cfg"]
        cam2 = Camera(pack_bundle(self.recipes[:1]), None, storage={DATA + "dexp.cfg": saved_cfg})
        self.assertEqual((cam2.de24_mode, cam2.de24_cont), (1, 0))
        cam2.redraw()
        cam2.right()  # 2/5
        cam2.right()  # 3/5 DEXP -> auto-syncs dexp.cfg to zvc_fl4.ko
        self.assertEqual((cam2.de24_mode, cam2.de24_cont), (4, 1))
        self.assertEqual(cam2.value(1), "滤色")
        self.assertEqual(cam2.value(2), "开")

        # Corrupt / out-of-range dexp.cfg falls back safely to defaults (Mean / Off).
        for bad in (b"m=9\nc=7\n", b"corrupt", b""):
            cam3 = Camera(pack_bundle(self.recipes[:1]), None, storage={DATA + "dexp.cfg": bad})
            cam3.redraw()
            cam3.right()
            cam3.right()
            self.assertEqual((cam3.de24_mode, cam3.de24_cont), (1, 0))
            self.assertEqual(cam3.value(1), "平均")
            self.assertEqual(cam3.value(2), "关")

    def test_fb_and_exif_atomic_persistence_and_reboot(self):
        exif_val = OBJECT + 0x9350 + 4 * 0x1118 + 0xB60
        cam = Camera(pack_bundle(self.recipes[:1]), None)
        cam.redraw()
        self.assertEqual(cam.texts[exif_val], "开")
        # Toggle EXIF OFF on Page 1 -> atomic write to exif.cfg.
        cam.events.clear()
        cam.select_radio(4, 0)
        self.assertEqual(cam.files.get(DATA + "exif.cfg"), b"0")
        self.assertIn(("rename", DATA + "exif.cfg.tmp", DATA + "exif.cfg"), cam.events)
        self.assertEqual(cam.texts[exif_val], "关")

        # Navigate to Page 4 (FB) and change mode, step width, AEL, Return-to-Origin.
        cam.right()  # 2/5
        cam.right()  # 3/5
        cam.right()  # 4/5 FB
        self.assertEqual(cam.page_indicator(), "4/5")
        cam.events.clear()
        cam.select(0)  # FB_OPEN_MODE
        cam.select(2)  # ZVC_FB_MODE_MANUAL
        self.assertIn(("rename", DATA + "fb.cfg.tmp", DATA + "fb.cfg"), cam.events)
        self.assertEqual(cam.value(0), "标准包围 (拍至 ∞)")
        # Step width -> 7 (slice 1, row 0).
        cam.select(2)  # FB_OPEN_STEP (row 2 in Manual mode: Mode, Start, Step, Shots, Order, Adv)
        cam.right()
        cam.select(0)  # step 7
        self.assertEqual(cam.value(2), "7")
        # Advanced settings: AEL -> Off, Return -> On.
        cam.select(5)  # FB_OPEN_ADV
        cam.select_radio(0, 0)  # FB_AEL = Off
        cam.select_radio(2, 1)  # FB_RETURN = On
        self.assertEqual(cam.value(0), "关")
        self.assertEqual(cam.value(2), "开")
        saved_fb = cam.files[DATA + "fb.cfg"]
        saved_exif = cam.files[DATA + "exif.cfg"]

        # Simulated cold reboot: verify both exif.cfg and fb.cfg restore cleanly from pre-boot storage.
        cam2 = Camera(pack_bundle(self.recipes[:1]), None,
                      storage={DATA + "exif.cfg": saved_exif, DATA + "fb.cfg": saved_fb})
        cam2.redraw()
        self.assertEqual(cam2.texts[exif_val], "关")
        cam2.right()  # 2/5
        cam2.right()  # 3/5
        cam2.right()  # 4/5 FB
        self.assertEqual(cam2.value(0), "标准包围 (拍至 ∞)")
        self.assertEqual(cam2.value(2), "7")
        cam2.select(5)  # FB_OPEN_ADV
        self.assertEqual(cam2.value(0), "关")
        self.assertEqual(cam2.value(2), "开")

    def test_dual_hud_toggle_atomic_persistence_and_reboot(self):
        cam = Camera(pack_bundle(self.recipes[:1]), None)
        cam.redraw()
        for _ in range(4):
            cam.right()  # 5/5 Extra Tools (Zoom Lever + Dual HUD)
        self.assertEqual(cam.page_indicator(), "5/5")
        self.assertEqual(cam.labels()[2], "水平仪叠加直方图")
        self.assertEqual(cam.value(2), "关")
        # Toggle ON via native radio popup -> atomic write to dual_hud.cfg.
        cam.events.clear()
        cam.select_radio(2, 1)
        self.assertEqual(cam.files.get(DATA + "dual_hud.cfg"), b"dual_hud=1\n")
        self.assertIn(("rename", DATA + "dual_hud.cfg.tmp", DATA + "dual_hud.cfg"), cam.events)
        self.assertEqual(cam.value(2), "开")

        # Simulated cold reboot: verify dual_hud.cfg restores ON cleanly.
        saved_cfg = cam.files[DATA + "dual_hud.cfg"]
        cam2 = Camera(pack_bundle(self.recipes[:1]), None, storage={DATA + "dual_hud.cfg": saved_cfg})
        cam2.redraw()
        for _ in range(4):
            cam2.right()
        self.assertEqual(cam2.value(2), "开")
        # Toggle back OFF.
        cam2.select_radio(2, 0)
        self.assertEqual(cam2.files.get(DATA + "dual_hud.cfg"), b"dual_hud=0\n")
        self.assertEqual(cam2.value(2), "关")


if __name__ == "__main__":
    unittest.main(verbosity=2)
