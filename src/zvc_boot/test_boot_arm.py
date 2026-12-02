"""Execute the published boot ELF with matching 2.02 fixtures in Unicorn.

Set ZVC_ARM_FIXTURES to the directory containing the verified 2.02 UI libraries. Set ZVC_ARM_BUILD to the matching build tree (defaults to src/).
The published prebuilt/ files are verified before use.
"""
import json
import os
import struct
import sys
import zlib
from pathlib import Path

PUBLISHED = Path(__file__).resolve().parents[2]
BASE = Path(os.environ.get("ZVC_ARM_FIXTURES", str(PUBLISHED / "src"))).resolve()
BUILD = Path(os.environ.get("ZVC_ARM_BUILD", str(PUBLISHED / "src"))).resolve()
HERE = BUILD / "zvc_boot"
sys.path.insert(0, str(PUBLISHED / "tools"))

from unicorn import Uc, UcError, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_INTR, UC_HOOK_CODE, UC_ERR_READ_UNMAPPED
from unicorn.arm_const import (
    UC_ARM_REG_C1_C0_2, UC_ARM_REG_FPEXC,
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4,
    UC_ARM_REG_R7, UC_ARM_REG_R10, UC_ARM_REG_SP, UC_ARM_REG_PC, UC_ARM_REG_LR,
)
from zve10_look_schema import SCHEMA_V2, pack_bundle, static_coef24
from build_boot import install_generation
from camera_install import read_payloads


def fixture_recipes():
    # Exercise sorting, maximum capacity and nonzero grid data with generated looks.
    return [
        {"schema": SCHEMA_V2, "id": f"fixture-{i:02}", "name": f"Fixture {i:02}",
         "matrix": [1024+i, -i, 0, 0, 1024, 0, 0, -i, 1024+i],
         "coef24": static_coef24([i, -i, i, -i, 128+i, 128-i, 128+i, 128-i]),
         "gamma96": [min(1023, j * 1023 // 95 + i) for j in range(96)],
         "grid_enabled": True, "grid_1620": [i] + [0] * 404}
        for i in range(1, 19)
    ]


def read_install_set():
    return read_payloads(Path(os.environ.get("ZVC_TEST_INSTALL_SET", PUBLISHED / "prebuilt")))

VIEW = 0x20000000
PID = 123
DATA = "/setting/zvc/"
try:
    ORIGINAL = (BASE / "ui/viewUnified2.so").read_bytes()
except FileNotFoundError as exc:
    raise SystemExit("Set ZVC_ARM_FIXTURES to the verified 2.02 fixture directory") from exc
IMAGES = {
    "zvc_fl4.ko": BUILD / "fl4_kmod/build/zvc_fl4.ko",
    "style_menu.bin": BUILD / "style_menu/build_DA/style_menu.bin",
    "lut_view.bin": BUILD / "lut_view/build/lut_view.bin",
}
GATES = (0x861EE8, 0x86292C, 0x8CE9A4, 0x8CD3F0, 0x8CC110, 0x862284,
         0xA8AFD8, 0xA8B278, 0xA8B2F8)
SELECT = 0x7E5D
CATALOG = 0x7E5E
LOAD = 0x7E5C


def dirent(name):
    size = (20 + len(name) + 7) & ~7
    return (struct.pack("<QqHB", 1, 0, size, 4) + name.encode()).ljust(size, b"\0")


def pack_config(selected, entry_id, adjustment):
    body = struct.pack("<II32s32s4b2B", 0x4343565A, 4, selected.encode(),
                       entry_id.encode(), *adjustment).ljust(724, b"\0")
    return body + struct.pack("<I", zlib.crc32(body))


def load_elf(data):
    u = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    h = struct.unpack_from("<16sHHIIIIIHHHHHH", data)
    segments = [struct.unpack_from("<8I", data, h[5] + i * h[9]) for i in range(h[10])]
    start = min(ph[2] for ph in segments if ph[0] == 1) & ~4095
    end = (max(ph[2] + ph[5] for ph in segments if ph[0] == 1) + 4095) & ~4095
    u.mem_map(start, end - start)
    for ty, off, va, _, size, _, _, _ in segments:
        if ty == 1 and size:
            u.mem_write(va, data[off:off + size])
    u.mem_map(0x70000000, 0x100000)
    u.reg_write(UC_ARM_REG_SP, 0x700FFFF0)
    return u, h[4]


class Boot:
    def __init__(self, bundle, config=None, fail_write=None, fail_load=None, fail_guard=None):
        self.files = {DATA + k: p.read_bytes() for k, p in IMAGES.items()}
        self.files[DATA + "zve10_looks.bin"] = bundle
        if config is not None:
            self.files[DATA + "zvc.cfg"] = config
        self.files[f"/proc/{PID}/comm"] = b"im.elf\n"
        self.files[f"/proc/{PID}/maps"] = (
            b"20000000-21a00000 r-xp 00000000 00:00 1 /lib/viewUnified2.so\n"
            b"30000000-31200000 r-xp 00000000 00:00 2 /lib/libObj.so\n"
        )
        self.dirs = {"/proc": dirent(str(PID)), f"/proc/{PID}/task": dirent(str(PID)) + dirent("124")}
        self.fds = {}
        self.stopped = False
        self.kmod = False
        self.sealed = None
        self.working = []
        self.applied = []
        self.memory = bytearray(ORIGINAL)
        self.writes = 0
        self.fail_write = fail_write
        self.fail_load = fail_load
        self.fail_guard = fail_guard
        self.guard_syncs = 0
        self.result = None
        self.logs = bytearray()
        self.u, self.entry = load_elf((HERE / "build/zvc_boot.elf").read_bytes())
        self.u.hook_add(UC_HOOK_INTR, self.syscall)

    def text(self, address):
        result = bytearray()
        while True:
            value = self.u.mem_read(address, 1)
            if value == b"\0":
                return result.decode()
            result.extend(value)
            address += 1

    def run(self):
        self.u.emu_start(self.entry, 0, count=15000000)
        assert self.result is not None, self.logs.decode()
        return self.result

    def syscall(self, u, interrupt, unused):
        assert interrupt == 2
        call = u.reg_read(UC_ARM_REG_R7)
        a, b, c, e = (u.reg_read(r) for r in (
            UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R4))
        result = self.dispatch(call, a, b, c, e)
        u.reg_write(UC_ARM_REG_R0, result & 0xFFFFFFFF)

    def dispatch(self, call, a, b, c, e):
        u = self.u
        if call == 1:
            self.result = a
            u.emu_stop()
            return 0
        if call == 5:
            path = self.text(a)
            if b & 0x40:
                self.files[path] = b"" if b & 0x200 else self.files.get(path, b"")
            if path not in self.files and path not in self.dirs and path not in (
                "/setting/zvc", f"/proc/{PID}/mem", f"/proc/{PID}/status", "/proc/124/status"
            ):
                return -2
            fd = next(x for x in range(3, 100) if x not in self.fds)
            self.fds[fd] = [path, 0]
            return fd
        if call == 6:
            del self.fds[a]
            return 0
        if call in (3, 217):
            path, pos = self.fds[a]
            if path.endswith("/status"):
                data = b"State:\tT (stopped)\n" if self.stopped else b"State:\tS (sleeping)\n"
            else:
                data = (self.dirs if call == 217 else self.files)[path]
            piece = data[pos:pos + c]
            if piece:
                u.mem_write(b, piece)
            self.fds[a][1] += len(piece)
            return len(piece)
        if call == 4:
            if a == 1:
                self.logs.extend(u.mem_read(b, c))
                return c
            if a == CATALOG:
                if c == 0x102:
                    return 0 if self.sealed == b else -22
                if c == 0x101:
                    self.working.clear()
                elif c == 0x100:
                    self.sealed = b
                else:
                    self.working.clear()
                return 0
            if a == LOAD:
                packet = bytes(u.mem_read(b, c))
                slot = struct.unpack_from("<I", packet)[0]
                if slot == self.fail_load:
                    return -14
                self.working.append(packet)
                return 0
            if a == SELECT:
                assert self.sealed is not None
                self.applied.append((c, b))
                return 0
            path = self.fds[a][0]
            self.files[path] += bytes(u.mem_read(b, c))
            return c
        if call == 10:
            self.files.pop(self.text(a), None)
            return 0
        if call == 38:
            self.files[self.text(b)] = self.files.pop(self.text(a))
            return 0
        if call == 37:
            assert a == PID and b in (18, 19)
            self.stopped = b == 19
            return 0
        if call == 125:  # UI pages are mapped writable in Unicorn.
            return 0
        if call == 118:
            if self.fds[a][0].endswith("boot.guard.new"):
                self.guard_syncs += 1
                if self.guard_syncs == self.fail_guard:
                    return -5
            return 0
        if call in (143, 162):
            return 0
        if call == 128:
            assert bytes(u.mem_read(a, b)) == IMAGES["zvc_fl4.ko"].read_bytes()
            self.kmod = True
            return 0
        if call in (180, 181):
            assert self.stopped or call == 180
            off = e - VIEW
            assert 0 <= off < len(self.memory) - c
            if call == 180:
                u.mem_write(b, bytes(self.memory[off:off + c]))
            else:
                self.writes += 1
                if self.writes == self.fail_write:
                    c //= 2
                self.memory[off:off + c] = bytes(u.mem_read(b, c))
            return c
        raise AssertionError(f"unexpected syscall {call} {a:#x} {b:#x} {c:#x}")



def verify_ui(boot, manifest, state, kernel=None):
    u = boot.u
    u.reg_write(UC_ARM_REG_C1_C0_2, u.reg_read(UC_ARM_REG_C1_C0_2) | 0x00F00000)
    u.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
    cave_offset = 0xA6EA30
    lv_base = VIEW + cave_offset + 0x1400
    u.mem_map(VIEW, 0xAC0000)
    u.mem_write(VIEW + cave_offset, bytes(boot.memory[cave_offset:cave_offset + 12000]))
    u.mem_map(VIEW + 0xDA6000, 0x1000)  # Native menu row table.
    row_table = VIEW + 0xDA62DC
    data_offset = 0xDA62DC - 0x8000  # ELF writable LOAD vaddr minus file offset.
    stock_rows = bytearray(ORIGINAL[data_offset:data_offset + 19 * 40])
    for offset in range(0, len(stock_rows), 40):
        pointer, = struct.unpack_from("<I", stock_rows, offset)
        if pointer:
            struct.pack_into("<I", stock_rows, offset, VIEW + pointer)
    u.mem_write(row_table, bytes(stock_rows))
    libobj = 0x30000000
    u.mem_map(libobj, 0x620000)
    stock_lib = (BASE / "ui/libObj.so").read_bytes()
    stock_scan = ((0x15BC4C, 0x15BD3A), (0x15C284, 0x15C2E2), (0x15ED0C, 0x15ED10))
    for start, end in stock_scan:
        u.mem_write(libobj + start, stock_lib[start:end])
    # LkmLanguageIF::GetMode stub: movs r0,#7 (Simplified Chinese); bx lr.
    u.mem_write(libobj + 0x15ED0C, struct.pack("<I", 0x47702007))
    stack = 0x700F0000
    native = 0x30114200
    close = VIEW + 0x188D48
    returned = 0x70001000
    called = []
    widgets = {widget_id: 0x71000000 + i * 0x2000 for i, widget_id in enumerate((
        0x6C1AE279, 0xCE1DDAAF, 0x278A4743, 0xA52216B1, 0xBF331BAA, 0xC25939DA,
        0x01AB1A80, 0xB93B403B, 0xF317DD02,
    ))}
    sharp = widgets[0xC25939DA]
    strength = widgets[0x01AB1A80]
    name = widgets[0xB93B403B]
    title = widgets[0xF317DD02]
    title_setter = VIEW + 0x190D40
    belt_selection = 18
    action_site = 0x8CE9A4
    exit_site = 0x8CD3F0
    exit_resume = VIEW + exit_site + 10
    refresh_site = 0x5C0468
    native_start = 0x5C0282
    refresh_end = 0x5C04C4
    preview_device, preview_vtable = stack - 0xA000, stack - 0xA800
    preview_msg = VIEW + 0x190D20
    read_stock_msg = VIEW + 0x190D00
    preview_accepted = True
    refresh_requests = []
    refreshed = []
    if kernel is not None:
        u.mem_map(0x71000000, 0x20000)
        u.mem_write(strength + 0x4C, struct.pack("<ff", 10, 20))
        u.mem_write(name + 0x4C, struct.pack("<ff", 30, 40))
        u.mem_write(VIEW + action_site, bytes(boot.memory[action_site:action_site + 8]))
        u.mem_write(VIEW + exit_site, bytes(boot.memory[exit_site:exit_site + 10]))
        u.mem_write(exit_resume, bytes.fromhex("b0bd"))  # return through the stock saved registers
        u.mem_write(VIEW + native_start, ORIGINAL[native_start:refresh_end])
        u.mem_write(preview_device, struct.pack("<I", preview_vtable))
        u.mem_write(preview_vtable + 24, struct.pack("<I", read_stock_msg | 1))
        u.mem_write(preview_vtable + 72, struct.pack("<I", preview_msg | 1))
        u.mem_write(title, struct.pack("<I", preview_vtable))
        u.mem_write(preview_vtable + 0x1B4, struct.pack("<I", title_setter | 1))
        for button_widget in list(widgets.values())[:6]:
            u.mem_write(button_widget + 0x878 + 0x2BC, struct.pack("<I", 3))
        for label in (strength, name):
            u.mem_write(label + 0x54, struct.pack("<ff", 1, 1))
            u.mem_write(label + 0x1D8 + 0x2BC, struct.pack("<I", 7))
            u.mem_write(label + 0x6F, b"\xff")

    def run_address(uc, address, size, data):
        if (address < VIEW or VIEW + cave_offset <= address < VIEW + cave_offset + 12000
                or any(libobj + start <= address < libobj + end for start, end in stock_scan)):
            return
        pc = address - VIEW
        if kernel is not None and (
            action_site <= pc < action_site + 8 or exit_site <= pc <= exit_site + 10
        ):
            return
        a = uc.reg_read(UC_ARM_REG_R0)
        b = uc.reg_read(UC_ARM_REG_R1)
        if address == 0x3011573e:
            called.append((address, a, boot.text(b)))
        elif address in (native, close, title_setter, 0x3016239c, 0x30116574, 0x301157D2, 0x3061372C):
            called.append((address, a, b))
        result = -1 if address == VIEW + 0x5C03F4 else 0
        if kernel is not None:
            if address == VIEW + 0x186DB0:
                result = widgets.get(b, 0)
            elif address == VIEW + 0x18DED4:
                result = belt_selection
            elif address in (VIEW + 0x8BFE3C, VIEW + 0x18DB58):
                result = a
            elif address == 0x30613710:
                uc.mem_write(a + 0x4C, bytes(uc.mem_read(b, 8)))
            elif address == 0x30613764:
                uc.mem_write(a + 0x54, bytes(uc.mem_read(b, 8)))
            elif address == 0x301161F0:
                uc.mem_write(a + 0x164, struct.pack("<II", b, uc.reg_read(UC_ARM_REG_R2)))
            elif native_start <= pc < refresh_end:
                if pc == refresh_site:
                    c, d = (uc.reg_read(reg) for reg in (UC_ARM_REG_R2, UC_ARM_REG_R3))
                    tail = struct.unpack("<iii", uc.mem_read(uc.reg_read(UC_ARM_REG_SP), 12))
                    refresh_requests.append((a, b, c, d, *tail))
                return
            elif address == VIEW + 0x190C80:
                result = preview_device
            elif address == read_stock_msg:
                assert (a, b) == (preview_device, 42)
                style_ptr, box_ptr = (uc.reg_read(reg) for reg in (UC_ARM_REG_R2, UC_ARM_REG_R3))
                contrast_ptr, sat_ptr, sharp_ptr, style, box = struct.unpack(
                    "<5I", uc.mem_read(uc.reg_read(UC_ARM_REG_SP), 20))
                assert (style, box) == (98, 0)
                for ptr, value in zip((style_ptr, box_ptr, contrast_ptr, sat_ptr, sharp_ptr),
                                      (2, 2, -2, 3, -4)):
                    uc.mem_write(ptr, struct.pack("<i", value))
                result = 1
            elif address == preview_msg:
                c, d = (uc.reg_read(reg) for reg in (UC_ARM_REG_R2, UC_ARM_REG_R3))
                tail = struct.unpack("<iii", uc.mem_read(uc.reg_read(UC_ARM_REG_SP), 12))
                refreshed.append((a, b, c, d, *tail, kernel.call("test_generation")))
                result = int(preview_accepted)
        uc.reg_write(UC_ARM_REG_R0, result & 0xFFFFFFFF)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    u.hook_add(UC_HOOK_CODE, run_address)
    base = int(manifest["link_base"], 16)

    def function(symbol):
        return lv_base + int(manifest["symbols"][symbol], 16) - base | 1

    def invoke(symbol, r0=0, r1=0, r2=0, r3=0):
        u.reg_write(UC_ARM_REG_LR, returned | 1)
        u.reg_write(UC_ARM_REG_SP, stack)
        u.reg_write(UC_ARM_REG_R0, r0)
        u.reg_write(UC_ARM_REG_R1, r1)
        u.reg_write(UC_ARM_REG_R2, r2)
        u.reg_write(UC_ARM_REG_R3, r3)
        target = function(symbol) if isinstance(symbol, str) else symbol
        u.emu_start(target, returned, count=500000)
        assert u.reg_read(UC_ARM_REG_PC) == returned

    owner, table, button = stack - 0x1200, stack - 0x800, stack - 0x4000
    if kernel is not None:
        state += VIEW
        for offset, value in ((0x154, owner), (0x15C, owner), (0x160, table),
                              (0x194, -1), (0x17c, 2), (0x184, -2), (0x188, 3), (0x18c, -4)):
            u.mem_write(button + offset, struct.pack("<i", value))
        selected, = struct.unpack("<I", u.mem_read(state + 12, 4))
        assert selected == 18
        u.mem_write(state + 4, struct.pack("<IIII", 1, 0, selected, selected))

        def action(number):
            invoke((VIEW + action_site) | 1, button, number)

        def manager_exit():
            # S1 closes through the view manager, with no explicit OK or MENU action.
            invoke((VIEW + exit_site) | 1, button)

        def focus():
            return struct.unpack("<I", u.mem_read(state + 28, 4))[0]

        adjust_offset = state + 36 + 19 * 20

        def adjust(slot=selected):
            return struct.unpack("<4b2B", u.mem_read(adjust_offset + slot * 6, 6))

        def open_selector():
            assert bytes(u.mem_read(row_table, len(stock_rows))) == stock_rows
            da_ctx = struct.unpack("<I", u.mem_read(function("lv_da_ctx_addr") & ~1, 4))[0]
            leaf = stack - 0x1100
            u.mem_write(leaf + 0x0C, struct.pack("<III", da_ctx, 0, 4))
            invoke("lv_before_enter", button, leaf, da_ctx)
            assert struct.unpack("<I", u.mem_read(state + 4, 4))[0] == 1

        def generation():
            return kernel.call("test_generation")

        u.mem_write(state + 1956, struct.pack("<i", 127))
        sharpness = -4
        sharpness_offset = 1896 + selected
        assert u.mem_read(state + sharpness_offset, 1) == b"\x7f"
        u.mem_write(state + sharpness_offset + 19, b"\x7f")
        expected = [0, 0, 0, 0, 0, 10]
        assert adjust() == tuple(expected)
        action(16)
        assert (0x3011573e, name + 0x1D8, "Fixture 18") in called
        assert (0x3011573e, strength + 0x1D8, "100%") in called
        assert (0x301157D2, strength + 0x1D8, 3) in called
        assert (0x3061372C, strength, 100) in called
        boxes = list(widgets.values())[:7]
        for index, widget in enumerate(boxes):
            scale_x, scale_y = struct.unpack("<ff", u.mem_read(widget + 0x54, 8))
            expected_scale = 0.96 if widget == strength else 0.84
            assert scale_x == scale_y and abs(scale_x - expected_scale) < 0.00001
            x, _ = struct.unpack("<ff", u.mem_read(widget + 0x4C, 8))
            inset = (29, 5, 5, 5, 29, 29, 0)[index]
            left = x + inset * scale_x
            assert abs(left - (142 + 69 * index)) < 0.001
            safe_right = 632 if widget == strength else 626
            assert 138 <= left < left + 78 * scale_x <= safe_right
        child_x, child_y = struct.unpack("<ff", u.mem_read(strength + 0x1D8 + 0x4C, 8))
        child_w, child_h = struct.unpack("<ff", u.mem_read(strength + 0x1D8 + 0x164, 8))
        assert child_y == 0 and child_y + child_h <= 56
        strength_y = struct.unpack("<f", u.mem_read(strength + 0x50, 4))[0]
        for widget in boxes[:6]:
            tile_y = struct.unpack("<f", u.mem_read(widget + 0x50, 4))[0]
            assert strength_y == tile_y + 18.0
            assert struct.unpack("<f", u.mem_read(widget + 0x878 + 0x50, 4))[0] == 16
        assert child_x + child_w <= 78
        assert (0x30116574, sharp + 0x878, 0x0204E6B3 - 4) in called
        assert all((0x3016239c, widget, 1) in called for widget in boxes)

        u.mem_write(button + 0x168, struct.pack("<I", 1))
        action(16)
        assert (0x3011573e, strength + 0x1D8, "Fixture 18") in called
        assert (0x3011573e, name + 0x1D8, "100%") in called
        assert struct.unpack("<ff", u.mem_read(strength + 0x4C, 8)) == (10, 20)

        u.mem_write(button + 0x168, struct.pack("<I", 0))
        belt_selection = 0
        action(16)
        assert all((0x3016239c, widget, 0) in called for widget in boxes)
        assert struct.unpack("<ff", u.mem_read(name + 0x4C, 8)) == (30, 40)
        belt_selection = selected
        action(16)
        sharp_offset = 1896 + selected
        adjust_offset = state + 36 + 19 * 20
        u.mem_write(adjust_offset + 19 * 6, bytes(u.mem_read(adjust_offset, 19 * 6)))
        u.mem_write(state + 1896 + 19, bytes(u.mem_read(state + 1896, 19)))
        for _ in range(6):
            action(5)
        action(11)
        assert refreshed[-1][-2] == -5
        refresh_count = len(refreshed)
        action(8)
        assert len(refreshed) == refresh_count
        action(13)
        assert (struct.unpack("<I", u.mem_read(state + 8, 4))[0], refreshed[-1][-2]) == (2, -4)
        assert u.mem_read(state + sharp_offset, 1) == b"\x7f"
        restored_generation = generation()
        cfg_before_exit = boot.files[DATA + "zvc.cfg"]
        manager_exit()
        assert generation() == restored_generation and boot.files[DATA + "zvc.cfg"] == cfg_before_exit
        u.mem_write(state + 4, struct.pack("<IIII", 1, 0, selected, selected))
        action(16)
        refreshed.clear()
        before = kernel.outputs()
        alternate = kernel.outputs(alternate_axis=True)
        assert alternate["gamma"] != before["gamma"]
        # UI order differs from the wire order for saturation.
        for slot, field, key, changed in (
            (1, 0, 7, {"gamma"}), (2, 2, 12, {"gamma"}),
            (3, 3, 8, {"gamma"}), (4, 4, 7, {"gamma"}),
            (5, 1, 11, {"matrix"}),
            (6, None, 7, set()),
            (7, 5, 8, {"matrix", "gamma", "grid"}),
        ):
            action(5)
            assert focus() == slot
            if slot == 7:
                assert called[-1] == (0x3016239c, title, 1)
                assert (0x3011573e, title + 0x1D8, "\u5f3a\u5ea6") in called
                assert (0x301157D2, strength + 0x1D8, 7) in called
                assert (0x3061372C, strength, 255) in called
            elif slot in (2, 4):
                label = "\u9ad8\u5149" if slot == 2 else "\u892a\u8272"
                assert called[-2] == (0x3011573e, title + 0x1D8, label)
            else:
                labels = {1: 0x0204E0EE, 3: 0x0204E0D9, 5: 0x0204E0EF, 6: 0x0204E0F0}
                assert called[-2] == (title_setter, title, labels[slot])
            old_generation = generation()
            action(key)
            if field is None:
                sharpness = -3
                assert u.mem_read(state + sharpness_offset, 1) == b"\xfd"
                assert (0x30116574, sharp + 0x878, 0x0204E6B3 - 3) in called
            else:
                expected[field] += 1 if key in (7, 12) else -1
            assert adjust() == tuple(expected)
            assert generation() == old_generation + (field is not None)
            assert refresh_requests[-1] == (owner, button, 3, 2, -2, 3, sharpness), refresh_requests[-1]
            assert refreshed[-1] == (preview_device, 42, 2, 2, -2, 3, sharpness, generation())
            after = kernel.outputs()
            observed = {name for name in before if before[name] != after[name]}
            assert observed == changed, (slot, observed, changed)
            before = after
        assert kernel.outputs(alternate_axis=True)["gamma"] != alternate["gamma"]
        assert len(refreshed) == 7
        # Rejected APPLY must neither alter the UI value nor submit a preview.
        current_dispatch = boot.dispatch
        def corrupt_apply(n, fd, b, c, e):
            if n == 4 and fd == SELECT:
                b |= 1 << 28
            return current_dispatch(n, fd, b, c, e)

        boot.dispatch = corrupt_apply
        old_generation = generation()
        action(8)
        assert generation() == old_generation and adjust()[-1] == 9 and len(refreshed) == 7
        assert struct.unpack("<i", u.mem_read(state + 32, 4))[0] == -22
        boot.dispatch = current_dispatch
        preview_accepted = False
        action(8)
        assert generation() == old_generation + 1 and adjust()[-1] == 8
        assert struct.unpack("<i", u.mem_read(state + 1952, 4))[0] == -1
        assert struct.unpack("<i", u.mem_read(state + 32, 4))[0] == 0
        assert called[-2] == (0x3011573e, title + 0x1D8, "\u5f3a\u5ea6")
        preview_accepted = True
        for _ in range(7):
            action(8)
        assert adjust()[-1] == 1 and len(refreshed) == 15
        assert (0x3011573e, strength + 0x1D8, "10%") in called
        old_generation = generation()
        action(8)
        action(5)
        assert generation() == old_generation and len(refreshed) == 15 and focus() == 7
        called.clear()
        action(6)
        assert focus() == 6
        assert (0x3061372C, strength, 100) in called
        assert (0x301157D2, strength + 0x1D8, 3) in called
        action(6)
        assert focus() == 5
        action(1)
        assert struct.unpack("<II", u.mem_read(state + 8, 8)) == (1, selected)
        persisted = boot.files[DATA + "zvc.cfg"]
        assert persisted[8:40].split(b"\0")[0] == b"fixture-18"
        record = 40 + (selected - 1) * 38
        assert struct.unpack_from("<4b2B", persisted, record + 32) == adjust()
        print("PASS: ARM UI -> SVC -> FL4 -> matrix, both Gamma paths and grid")
        accepted_generation = generation()
        manager_exit()
        assert generation() == accepted_generation and boot.files[DATA + "zvc.cfg"] == persisted
        assert struct.unpack("<ff", u.mem_read(strength + 0x4C, 8)) == (10, 20)
        assert struct.unpack("<ff", u.mem_read(strength + 0x54, 8)) == (1, 1)
        print("PASS: six adjustment tiles and finalized strength geometry, focus styles, native preview and rejected APPLY")

        # Regression from the phone-disconnect crash: row 13 originally has
        # 13 children, but all 19 custom rows must be leaves.
        open_selector()
        row_13 = row_table + 13 * 40
        cursor_scan = (libobj + 0x15C284) | 1
        assert bytes(u.mem_read(row_13, 5)) == bytes(5)
        invoke(cursor_scan, owner, row_13, 1)
        assert u.reg_read(UC_ARM_REG_R0) == 0

        # Negative control: reproduce the old zero pointer + stale count.
        u.mem_write(row_13 + 4, b"\x0d")
        try:
            invoke(cursor_scan, owner, row_13, 1)
        except UcError as exc:
            assert exc.errno == UC_ERR_READ_UNMAPPED
            assert u.reg_read(UC_ARM_REG_PC) == libobj + 0x15BC56
            assert u.reg_read(UC_ARM_REG_R1) == 0x28  # LDR [r1, #8] reads 0x30.
        else:
            raise AssertionError("stock cursor scan did not reproduce the saved crash")
        finally:
            u.mem_write(row_13 + 4, b"\x00")
        print("PASS: native cursor scan avoids the reproduced row-13 invalid read")

        # Choose a different Look and leave via S1.
        belt_selection = 17
        action(16)
        assert struct.unpack("<I", u.mem_read(state + 16, 4))[0] == 17
        assert adjust(17) == (0, 0, 0, 0, 0, 10)
        assert refreshed[-1][-2] == -4
        action(5)
        action(7)
        for _ in range(5):
            action(5)
        action(7)
        action(7)
        action(5)
        action(8)
        belt_selection = selected
        action(16)
        assert adjust() == (1, -1, 1, -1, 1, 1)
        assert refreshed[-1][-2] == -3
        belt_selection = 17
        action(16)
        assert adjust(17) == (1, 0, 0, 0, 0, 9)
        current = kernel.outputs()
        close_calls = called.count((close, button, 0x21))
        manager_exit()
        assert called.count((close, button, 0x21)) == close_calls
        assert kernel.outputs() == current
        exit_state = struct.unpack("<IIII", u.mem_read(state + 4, 16))
        assert exit_state == (0, 0, 17, 17), (exit_state, struct.unpack("<i", u.mem_read(state + 32, 4)))
        persisted = boot.files[DATA + "zvc.cfg"]
        assert persisted[8:40].split(b"\0")[0] == b"fixture-17"
        record = 40 + (17 - 1) * 38
        assert struct.unpack_from("<4b2B", persisted, record + 32) == (1, 0, 0, 0, 0, 9)
        assert struct.unpack_from("<b", persisted, 724 + 17 - 1)[0] == -2
        assert zlib.crc32(persisted[:-4]) == struct.unpack_from("<I", persisted, 744)[0]
        print("PASS: S1 commits each Look independently; switching recalls its own draft values")

        def fail_s1_save(call, a, b, c, e):
            if call == 118 and boot.fds[a][0].endswith("zvc.cfg.new"):
                return -5
            return current_dispatch(call, a, b, c, e)

        open_selector()
        belt_selection = selected
        action(16)
        action(5)
        action(7)
        assert adjust()[0] == 2
        boot.dispatch = fail_s1_save
        manager_exit()
        boot.dispatch = current_dispatch
        assert struct.unpack("<IIII", u.mem_read(state + 4, 16)) == (0, 0, 17, 17)
        assert struct.unpack("<i", u.mem_read(state + 32, 4))[0] == -5
        assert adjust() == (1, -1, 1, -1, 1, 1)
        assert boot.files[DATA + "zvc.cfg"] == persisted and kernel.outputs() == current
        print("PASS: failed S1 save restores the committed Look, adjustments and output")

        open_selector()
        for slot in (selected, 17):
            belt_selection = slot
            action(16)
            action(5)
            action(8)
            assert adjust(slot)[0] == 0
        action(13)
        manager_exit()
        assert adjust()[0] == adjust(17)[0] == 1
        assert boot.files[DATA + "zvc.cfg"] == persisted and kernel.outputs() == current
        print("PASS: MENU discards drafts for both Looks without saving")
        return
    u.mem_write(owner, struct.pack("<I", table))
    u.mem_write(table + 444, struct.pack("<I", native | 1))
    u.reg_write(UC_ARM_REG_R4, button)
    u.reg_write(UC_ARM_REG_R7, stack)
    u.reg_write(UC_ARM_REG_R10, owner)
    u.mem_write(stack + 84, struct.pack("<I", 0x0204E95B))
    u.emu_start(function("lv_tramp_settings_value"), VIEW + 0x862292, count=100000)
    assert called[-1] == (0x3011573e, button + 0xB60, "\u98ce" * 9 + "\U0001f305")

    state += VIEW
    boot.result = None
    u.mem_write(button + 0x154, struct.pack("<I", owner))
    adjust = state + 36 + 19 * 20
    old = bytes(u.mem_read(adjust + 6, 6))
    u.mem_write(adjust + 19 * 6 + 6, old)
    u.mem_write(adjust + 6, struct.pack("<4b2B", 2, 0, 0, 0, 0, 9))
    u.mem_write(state + 4, struct.pack("<IIII", 1, 0, 1, 1))
    invoke("lv_on_action", button, 13)
    assert called[-1][0] == close and bytes(u.mem_read(adjust + 6, 6)) == old

    u.mem_write(state + 4, struct.pack("<IIII", 1, 0, 1, 2))
    original_dispatch = boot.dispatch

    def fail_save(call, a, b, c, e):
        if call == 118 and boot.fds[a][0].endswith("zvc.cfg.new"):
            return -5
        return original_dispatch(call, a, b, c, e)

    previous = boot.files[DATA + "zvc.cfg"]
    boot.dispatch = fail_save
    invoke("lv_on_action", button, 1)
    assert struct.unpack("<II", u.mem_read(state + 8, 8)) == (0, 1)
    assert boot.files[DATA + "zvc.cfg"] == previous


    directory_syncs = 0

    def fail_commit_sync(call, a, b, c, e):
        nonlocal directory_syncs
        if call == 118 and boot.fds[a][0] == "/setting/zvc":
            directory_syncs += 1
            if directory_syncs == 2:
                return -5
        return original_dispatch(call, a, b, c, e)

    boot.dispatch = fail_commit_sync
    invoke("lv_on_action", button, 1)
    assert struct.unpack("<II", u.mem_read(state + 8, 8)) == (0, 1)
    assert boot.files[DATA + "zvc.cfg"] == previous

    boot.dispatch = original_dispatch
    # Simulate the installed DA context pointer and verify the cached model.
    invoke("lv_on_action", button, 1)
    assert struct.unpack("<II", u.mem_read(state + 8, 8)) == (1, 2)
    persisted = boot.files[DATA + "zvc.cfg"]
    assert persisted[8:40].split(b"\0")[0] == b"fixture-02"
    assert len(persisted) == 748 and struct.unpack_from("<I", persisted, 4)[0] == 5
    assert zlib.crc32(persisted[:-4]) == struct.unpack_from("<I", persisted, len(persisted) - 4)[0]
    print("PASS: real ARM value renderer, MENU rollback, failed and successful OK")




def test_adjustments():
    from test_fl4_arm import KernelReplay

    bundle = pack_bundle(fixture_recipes())
    cfg = pack_config("fixture-18", "fixture-18", (0, 0, 0, 0, 0, 10))
    boot = Boot(bundle, cfg)
    kernel = KernelReplay(boot, dynamic_chroma=True)
    assert boot.run() == 0, boot.logs
    manifest = json.loads((BUILD / "lut_view/build/manifest.json").read_text())
    state = 0xA6EA30 + 0x1400 + int(manifest["symbols"]["g_lv"], 16) - int(manifest["link_base"], 16)
    verify_ui(boot, manifest, state, kernel)
    # Swap the records and their sharpness bytes to prove boot matches by ID.
    persisted = bytearray(boot.files[DATA + "zvc.cfg"])
    a, b, end = (40 + index * 38 for index in (16, 17, 18))
    persisted[a:b], persisted[b:end] = persisted[b:end], persisted[a:b]
    persisted[740], persisted[741] = persisted[741], persisted[740]
    struct.pack_into("<I", persisted, 744, zlib.crc32(persisted[:744]))
    restarted = Boot(bundle, bytes(persisted))
    restored_kernel = KernelReplay(restarted, dynamic_chroma=True)
    assert restarted.run() == 0, restarted.logs
    assert restored_kernel.outputs() == kernel.outputs()
    assert struct.unpack_from("<II", restarted.memory, state + 12) == (17, 17)
    assert struct.unpack_from("<b", restarted.memory, state + 1896 + 17)[0] == -2
    adjustments = state + 36 + 19 * 20
    assert struct.unpack_from("<4b2B", restarted.memory, adjustments + 17 * 6) == (1, 0, 0, 0, 0, 9)
    assert struct.unpack_from("<4b2B", restarted.memory, adjustments + 18 * 6) == (1, -1, 1, -1, 1, 1)
    assert struct.unpack_from("<b", restarted.memory, state + 1896 + 18)[0] == -3
    print("PASS: ARM boot migrates v4 and restores all seven values by Look ID")


def test_public_recipe_payload():
    from test_fl4_arm import KernelReplay

    bundle = read_install_set()["zve10_looks.bin"]
    count, entry_size = struct.unpack_from("<II", bundle, 12)
    look_id = "fuji-nc"
    entries = [bundle[offset:offset + entry_size]
               for offset in range(20, 20 + count * entry_size, entry_size)]
    matches = [entry for entry in entries if entry[:32].split(b"\0", 1)[0] == look_id.encode()]
    assert len(matches) == 1, f"Expected one {look_id} entry in the default bundle"
    look = matches[0]
    cfg = pack_config(look_id, look_id, (0, 0, 0, 0, 0, 10))
    boot = Boot(bundle, cfg)
    kernel = KernelReplay(boot, dynamic_chroma=True)
    assert boot.run() == 0, boot.logs
    assert kernel.outputs() == {
        "matrix": look[112:130],
        "coef": look[132:148],
        "gamma": look[148:532],
        "grid": look[532:2152],
    }
    print("PASS: ARM boot selects fuji-nc and FL4 publishes its exact matrix, Gamma and grid")


def test_full_packets():
    first, second = fixture_recipes()[:2]
    dynamic = list(range(-12, 12))
    bundle = pack_bundle([first, {**second, "coef24": dynamic}])
    boot = Boot(bundle)
    assert boot.run() == 0, boot.logs
    assert [len(packet) for packet in boot.working] == [2096, 2096]
    assert struct.unpack_from("<24h", boot.working[1], 2048) == tuple(dynamic)
    assert struct.unpack_from("<24h", boot.working[0], 2048) == tuple(first["coef24"])
    print("PASS: ARM cold loader transports 24 coefficients in every slot")


def test_install_paths():
    files = read_install_set()
    full = files["zve10_looks.bin"]
    generation = DATA + "releases/" + install_generation(files) + "/"
    assert files["zvc_boot.elf"] == (BUILD / "zvc_boot/build/zvc_boot.elf").read_bytes()
    assert struct.unpack_from("<I", full, 12)[0] == 18

    flat = Boot(full)
    assert flat.run() == 0 and len(flat.working) == 18
    assert b"verified flat install" in flat.logs

    menu = files["style_menu.bin"]
    base_menu = menu[:-1] + bytes([menu[-1] ^ 1])
    mismatch = Boot(full)
    mismatch.files[DATA + "style_menu.bin"] = base_menu
    assert mismatch.run() != 0 and not mismatch.kmod and not mismatch.writes
    assert b"/setting/zvc/style_menu.bin: CRC" in mismatch.logs

    for corrupt_generation in (False, True):
        instance = Boot(full)
        for name in IMAGES:
            instance.files[generation + name] = files[name]
        if corrupt_generation:
            instance.files[generation + "style_menu.bin"] = base_menu
        else:
            for name in IMAGES:
                del instance.files[DATA + name]
        assert instance.run() == 0 and len(instance.working) == 18
        expected = b"verified flat install" if corrupt_generation else b"verified generation"
        assert expected in instance.logs

    split = Boot(full)
    split.files[generation + "zvc_fl4.ko"] = split.files.pop(DATA + "zvc_fl4.ko")
    assert split.run() != 0 and not split.kmod
    print("PASS: full flat install, generation install, fallback, wrong same-size menu and split set")



def test():
    recipes = fixture_recipes()
    first, second = recipes[1], recipes[-1]
    second["name"] = "\u98ce" * 9 + "\U0001f305" + "\u8272"
    records = [second, first]
    bundle = pack_bundle(records)
    cfg = pack_config(second["id"], second["id"], (-5, 4, 0, 1, 2, 3))

    good = Boot(bundle, cfg)
    assert good.run() == 0 and not good.stopped, good.logs
    assert good.applied == [(1, 4 | 13 << 5 | 9 << 10 | 10 << 15 | 2 << 20 | 3 << 24)]
    assert len(good.working) == 2
    assert all(good.memory[x:x + 4] != ORIGINAL[x:x + 4] for x in GATES)
    assert good.memory[0x86126A:0x86126C] == b"\x01\x23"
    assert good.memory[0xA8AFD4:0xA8AFDC] == struct.pack("<II", 0x020CC146, 0x020CC146)
    assert struct.unpack_from("<I", good.files[DATA + "boot.guard"], 12)[0] == 0

    manifest = json.loads((BUILD / "lut_view/build/manifest.json").read_text())
    lv = 0xA6EA30 + 0x1400
    state = lv + int(manifest["symbols"]["g_lv"], 16) - int(manifest["link_base"], 16)
    assert struct.unpack_from("<III", good.memory, state + 12) == (1, 1, 3)
    name = state + 1252 + 32
    assert bytes(good.memory[name:name + 32]).split(b"\0")[0].decode() == "\u98ce" * 9 + "\U0001f305"
    assert struct.unpack_from("<I", good.memory, 0xA6EA30 + 0x900 + 0x260)[0] == 1

    verify_ui(good, manifest, state)

    inverse = Boot(pack_bundle(records[::-1]), cfg)
    assert inverse.run() == 0 and inverse.applied[0][0] == 2
    missing = Boot(pack_bundle([first]), cfg)
    assert missing.run() == 0 and missing.applied[0][0] == 0
    print("PASS: real ARM boot restores IDs across reorder/removal, UI/DA agree, UTF-8 is complete")

    for i in range(1, 12):
        fault = Boot(bundle, cfg, fail_write=i)
        assert fault.run() != 0 and not fault.stopped, (i, fault.logs)
        assert bytes(fault.memory) == ORIGINAL and fault.applied == [], i
    for offset in (0x86126A, 0xA8AFD4, 0xA8AFD8):
        bad = Boot(bundle, cfg)
        bad.memory[offset] ^= 1
        assert bad.run() != 0 and not bad.kmod and not bad.writes, offset
    partial = Boot(bundle, cfg, fail_load=1)
    assert partial.run() != 0 and not partial.working and partial.sealed is None
    assert bytes(partial.memory) == ORIGINAL and not partial.applied and not partial.stopped
    for ordinal in (1, 2):
        bad = Boot(bundle, cfg, fail_guard=ordinal)
        assert bad.run() != 0 and not bad.stopped and bytes(bad.memory) == ORIGINAL
        if ordinal == 1:
            assert not bad.kmod and not bad.applied
        else:
            assert [sel for sel, _ in bad.applied] == [1, 0]
    for name in IMAGES:
        bad = Boot(bundle, cfg)
        bad.files[DATA + name] += b"\0"
        assert bad.run() != 0 and not bad.kmod and not bad.writes
    bad_crc = Boot(bundle[:-1] + bytes([bundle[-1] ^ 1]), cfg)
    assert bad_crc.run() != 0 and not bad_crc.kmod and not bad_crc.writes
    print("PASS: real ARM boot rolls back all 11 injected short writes, rejects malformed release/catalog and guard write failures")


if __name__ == "__main__":
    test_install_paths()
    test_full_packets()
    test()
    test_adjustments()
    test_public_recipe_payload()
