"""Execute the published boot ELF with matching 2.02 fixtures in Unicorn.

Set ZVC_ARM_FIXTURES to the directory containing verified 2.02 UI libraries and av-cam.bin.
Set ZVC_ARM_BUILD to the matching build tree (defaults to src/).
Set ZVC_ARM_BOOT_BUILD to use a separate boot payload build directory.
The published prebuilt/ files are verified before use.
"""
import hashlib
import json
import os
import re
import struct
import sys
import zlib
from pathlib import Path

PUBLISHED = Path(__file__).resolve().parents[2]
BASE = Path(os.environ.get("ZVC_ARM_FIXTURES", str(PUBLISHED / "src"))).resolve()
BUILD = Path(os.environ.get("ZVC_ARM_BUILD", str(PUBLISHED / "src"))).resolve()
BOOT_BUILD = Path(os.environ.get("ZVC_ARM_BOOT_BUILD", BUILD / "zvc_boot/build"))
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
LIBOBJ = 0x30000000
PRELOAD = 0x40000000
LCD_UI_MMAP = 0x41000000
LCD_UI_FILE = "/setting/zvc/zvc_lcd_ui.bin"
LCD_ICONS_FILE = "/setting/zvc/zvc_lcd_icons.bin"
PID = 123
DATA = "/setting/zvc/"
PACKS = DATA + "packs/"
MEMORY = DATA + "look_adj.bin"
PACK_SELECTIONS = DATA + "pack_sel.bin"
ACTIVE = DATA + "last-sd-lut"
try:
    ORIGINAL = (BASE / "ui/viewUnified2.so").read_bytes()
    LIBOBJ_ORIGINAL = (BASE / "ui/libObj.so").read_bytes()
except FileNotFoundError as exc:
    raise SystemExit(f"Set ZVC_ARM_FIXTURES to the verified 2.02 fixture directory: {exc.filename}") from exc
IMAGES = {
    "zvc_fl4.ko": BUILD / "fl4_kmod/build/zvc_fl4.ko",
    "style_menu.bin": BUILD / "style_menu/build_DA/style_menu.bin",
    "lut_view.bin": BUILD / "lut_view/build/lut_view.bin",
}
CS_EXEC_PLAIN = 0x73B0EE
OPEN_VB = 0x1394B0
OPEN_VB_ORIGINAL = bytes.fromhex("80b500afcff70ae9bde88040cff70cbe")
GATES = (0x861EE8, 0x86292C, 0x8CE9A4, 0x8CD3F0, 0x8CD4F0, 0x8CC110, 0x862284,
         0x30412A, 0x2FB2A0, 0x2FF988, 0x8629F8, 0xA8AFD8, 0xA8B278, 0xA8B2F8)
SELECT = 0x7E5D
CATALOG = 0x7E5E
LOAD = 0x7E5C


def build_constants():
    return {name: int(value, 0) for name, value in re.findall(
        r"#define (\w+)\s+(0x[0-9a-f]+|[0-9]+)u", (BOOT_BUILD / "boot_cfg.h").read_text())}


def map_preload(u, contents):
    h = struct.unpack_from("<16sHHIIIIIHHHHHH", contents)
    segments = [struct.unpack_from("<8I", contents, h[5] + i * h[9]) for i in range(h[10])]
    span = max(va + mem for typ, _, va, _, _, mem, _, _ in segments if typ == 1)
    u.mem_map(PRELOAD, (span + 4095) & ~4095)
    dynamic = {}
    for typ, offset, va, _, size, _, _, _ in segments:
        if typ == 1:
            u.mem_write(PRELOAD + va, contents[offset:offset + size])
        if typ == 2:
            dynamic = dict(struct.iter_unpack("<II", contents[offset:offset + size]))
    for off in range(dynamic.get(17, 0), dynamic.get(17, 0) + dynamic.get(18, 0), 8):
        addr, tag = struct.unpack("<II", u.mem_read(PRELOAD + off, 8))
        assert tag == 23  # R_ARM_RELATIVE
        addend, = struct.unpack("<I", u.mem_read(PRELOAD + addr, 4))
        u.mem_write(PRELOAD + addr, struct.pack("<I", PRELOAD + addend))
    return PRELOAD + span


def dirent(name, kind=4):
    leaf = name.encode()
    size = (20 + len(leaf) + 7) & ~7
    return (struct.pack("<QqHB", 1, 0, size, kind) + leaf).ljust(size, b"\0")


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
    def __init__(self, bundle, config=None, fail_write=None, fail_load=None, fail_guard=None,
                 *, storage=None):
        self.files = {DATA + k: p.read_bytes() for k, p in IMAGES.items()}
        self.files[DATA + "zve10_looks.bin"] = bundle
        if config is not None:
            self.files[DATA + "zvc.cfg"] = config
        self.files[f"/proc/{PID}/comm"] = b"im.elf\n"
        self.files[f"/proc/{PID}/maps"] = (
            b"20000000-21a00000 r-xp 00000000 00:00 1 /lib/viewUnified2.so\n"
            b"30000000-31200000 r-xp 00000000 00:00 2 /lib/libObj.so\n"
        )
        self.cfg = build_constants()
        self.state = PRELOAD + self.cfg["UI_SO_STATE"]
        self.binding = PRELOAD + self.cfg["UI_SO_BINDING"]
        preload_path = DATA + "libzvc_preload.so"
        preload = (BOOT_BUILD / "libzvc_preload.so").read_bytes()
        self.files[preload_path] = preload
        text_end = PRELOAD + ((self.cfg["SD_TEXT_SIZE"] + 4095) & ~4095)
        self.files[f"/proc/{PID}/maps"] += (
            f"{PRELOAD:08x}-{text_end:08x} r-xp 00000000 00:01 3 {preload_path}\n".encode()
        )
        self.dirs = {"/proc": dirent(str(PID)), f"/proc/{PID}/task": dirent(str(PID)) + dirent("124")}
        if storage is not None:
            self.dirs[PACKS.rstrip("/")] = b""
            self.files.update(storage)
        self.fds = {}
        self.stopped = False
        self.kmod = False
        self.sealed = None
        self.working = []
        self.applied = []
        self.memory = bytearray(ORIGINAL)
        self.libobj_memory = bytearray(LIBOBJ_ORIGINAL)
        self.writes = 0
        self.fail_write = fail_write
        self.fail_load = fail_load
        self.fail_guard = fail_guard
        self.guard_syncs = 0
        self.ui_maps = {}
        self.ui_cacheflushes = []
        self.ui_next_map = LCD_UI_MMAP
        self.ui_fail_flush = False
        self.ui_icon_inode = 1
        self.result = None
        self.logs = bytearray()
        self.u, self.entry = load_elf((BOOT_BUILD / "zvc_boot.elf").read_bytes())
        self.preload_end = map_preload(self.u, preload)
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
        self.u.emu_start(self.entry, 0, count=100000000)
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
        if call == 263:
            assert a == 1
            u.mem_write(b, struct.pack("<II", 1, 0))
            return 0
        if call == 1:
            self.result = a
            u.emu_stop()
            return 0
        if call == 5:
            path = self.text(a)
            if b & 0x40:
                self.files[path] = b"" if b & 0x200 else self.files.get(path, b"")
            if path not in self.files and path not in self.dirs and path not in (
                "/setting/zvc", "/proc/self/mem", f"/proc/{PID}/mem", f"/proc/{PID}/status", "/proc/124/status"
            ):
                return -2
            fd = next(x for x in range(3, 100) if x not in self.fds)
            self.fds[fd] = [path, 0]
            return fd
        if call == 39 and self.text(a) == PACKS.rstrip("/"):
            path = self.text(a)
            if path in self.dirs:
                return -17
            self.dirs[path] = b""
            return 0
        if call == 322 and self.fds[a][0] == PACKS.rstrip("/"):
            path = PACKS + self.text(b)
            if path not in self.files:
                return -2
            fd = next(x for x in range(3, 100) if x not in self.fds)
            self.fds[fd] = [path, 0]
            return fd
        if call == 6:
            del self.fds[a]
            return 0
        if call in (3, 217):
            path, pos = self.fds[a]
            if call == 217 and path in (PACKS.rstrip("/"), "/card/ZVC"):
                prefix = path + "/"
                records = [dirent(name[len(prefix):], 8) for name in self.files
                           if name.startswith(prefix) and "/" not in name[len(prefix):]]
                piece = bytearray()
                for record in records[pos:]:
                    if len(piece) + len(record) > c:
                        break
                    piece.extend(record)
                    self.fds[a][1] += 1
                if piece:
                    u.mem_write(b, bytes(piece))
                return len(piece)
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
            if a == 0x7E59 and c == 1:
                return 0
            path = self.fds[a][0]
            self.files[path] += bytes(u.mem_read(b, c))
            return c
        if call == 19:
            path = self.fds[a][0]
            assert b == 0 and c == 2
            return len(self.files.get(path, b""))
        if call == 93:
            path = self.fds[a][0]
            assert b == 0
            self.files[path] = b""
            return 0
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
        if call in (195, 197):
            path = self.text(a) if call == 195 else self.fds[a][0]
            if call == 197:
                assert path in (LCD_UI_FILE, LCD_ICONS_FILE, DATA + "libzvc_preload.so",
                                DATA + "zvc_menu_touch.bin")
            if path not in self.files:
                return -2
            stamp = bytearray(104)
            struct.pack_into("<I", stamp, 16, 0o100600)
            struct.pack_into("<Q", stamp, 48, len(self.files[path]))
            struct.pack_into("<4I", stamp, 80, 123, 456, 123, 456)
            if path == LCD_ICONS_FILE:
                struct.pack_into("<Q", stamp, 96, self.ui_icon_inode)
            u.mem_write(b, bytes(stamp))
            return 0
        if call == 192:
            assert (a, c, u.reg_read(UC_ARM_REG_R3), e) == (0, 3, 0x22, 0xffffffff)
            address = self.ui_next_map
            allocation = (b + 4095) & ~4095
            self.ui_next_map += allocation
            u.mem_map(address, allocation, 3)
            self.ui_maps[address] = (allocation, b, 3)
            return address
        if call == 125:
            if a in self.ui_maps:
                allocation, size, prot = self.ui_maps[a]
                assert (b, c, prot) == (size, 5, 3)
                u.mem_protect(a, allocation, c)
                self.ui_maps[a] = (allocation, size, c)
            return 0
        if call == 0x0f0002:
            _, size, prot = self.ui_maps[a]
            assert (b, c, prot) == (a + size, 0, 5)
            self.ui_cacheflushes.append(a)
            return -5 if self.ui_fail_flush else 0
        if call == 91 and a in self.ui_maps:
            allocation, size, _ = self.ui_maps.pop(a)
            assert b == size
            u.mem_unmap(a, allocation)
            return 0
        if call == 118:
            if self.fds[a][0].endswith("boot.guard.new"):
                self.guard_syncs += 1
                if self.guard_syncs == self.fail_guard:
                    return -5
            return 0
        if call == 240:
            assert (b, c) == (129, 1)
            return 0
        if call in (143, 162):
            return 0
        if call == 128:
            assert bytes(u.mem_read(a, b)) == IMAGES["zvc_fl4.ko"].read_bytes()
            self.kmod = True
            return 0
        if call == 180 and self.fds[a][0] == "/proc/self/mem":
            try:
                u.mem_write(b, bytes(u.mem_read(e, c)))
                return c
            except UcError:
                return -5
        if call in (180, 181):
            assert self.stopped or call == 180
            if call == 181:
                self.writes += 1
                if self.writes == self.fail_write:
                    c //= 2
            if PRELOAD <= e < self.preload_end:
                if call == 180:
                    u.mem_write(b, bytes(u.mem_read(e, c)))
                else:
                    u.mem_write(e, bytes(u.mem_read(b, c)))
                return c
            if LIBOBJ <= e < LIBOBJ + len(self.libobj_memory):
                off = e - LIBOBJ
                assert off + c <= len(self.libobj_memory), hex(e)
                if call == 180:
                    u.mem_write(b, bytes(self.libobj_memory[off:off + c]))
                else:
                    self.libobj_memory[off:off + c] = bytes(u.mem_read(b, c))
                return c
            off = e - VIEW
            assert 0 <= off and off + c <= len(self.memory), hex(e)
            if call == 180:
                u.mem_write(b, bytes(self.memory[off:off + c]))
            else:
                self.memory[off:off + c] = bytes(u.mem_read(b, c))
            return c
        raise AssertionError(f"unexpected syscall {call} {a:#x} {b:#x} {c:#x}")



def verify_ui(boot, manifest, kernel=None, *, cold_shortcut=False):
    u = boot.u
    state = boot.state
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
    icon_calls = []
    icon_packs = []
    icon_entry_prefix = None
    icon_sequence = []
    widgets = {widget_id: 0x71000000 + i * 0x2000 for i, widget_id in enumerate((
        0x6C1AE279, 0xCE1DDAAF, 0x278A4743, 0xA52216B1, 0xBF331BAA, 0xC25939DA,
        0x01AB1A80, 0xB93B403B, 0xF317DD02, 0xF3F34818,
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
    transition_site = 0x8CD4F0
    transition_end = 0x8CD638
    transition_ev = 0
    transition_state = 1
    refresh_site = 0x5C0468
    native_start = 0x5C0282
    refresh_end = 0x5C04C4
    preview_device, preview_vtable = stack - 0xA000, stack - 0xA800
    preview_msg = VIEW + 0x190D20
    read_stock_msg = VIEW + 0x190D00
    preview_accepted = True
    refresh_requests = []
    refreshed = []
    lcd_requests = []
    open_requests = []
    if kernel is not None:
        u.mem_map(0x71000000, 0x20000)
        u.mem_write(strength + 0x4C, struct.pack("<ff", 10, 20))
        u.mem_write(name + 0x4C, struct.pack("<ff", 30, 40))
        u.mem_write(VIEW + action_site, bytes(boot.memory[action_site:action_site + 8]))
        u.mem_write(VIEW + exit_site, bytes(boot.memory[exit_site:exit_site + 10]))
        u.mem_write(exit_resume, bytes.fromhex("b0bd"))  # return through the stock saved registers
        u.mem_write(VIEW + transition_site, ORIGINAL[transition_site:transition_end])
        u.mem_write(VIEW + transition_site, bytes(boot.memory[transition_site:transition_site + 8]))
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
        if icon_entry_prefix and address in boot.ui_cacheflushes and uc.mem_read(address, 16) == icon_entry_prefix:
            view = uc.reg_read(UC_ARM_REG_R2)
            host = uc.reg_read(UC_ARM_REG_R0)
            abi, host_size, view_base, lib_base = struct.unpack("<4I", uc.mem_read(host, 16))
            assert (abi, host_size, view_base, lib_base) == (1, 40, VIEW, LIBOBJ)
            assert uc.reg_read(UC_ARM_REG_R3) == PRELOAD + boot.cfg["ICON_BRIDGE_SO"]
            icon_calls.append(view)
            pack, = struct.unpack("<I", uc.mem_read(uc.reg_read(UC_ARM_REG_SP), 4))
            if pack:
                fp, slots, ids = struct.unpack("<III", uc.mem_read(pack, 12))
                icon_packs.append((fp, slots, boot.text(ids + 32)))
            if not view & 1:
                icon_sequence.append("activate")
        if address == VIEW + 0x18DEE0:
            assert uc.reg_read(UC_ARM_REG_R1) not in (0, 0x62a, 0x0c676b00, 0x7101c000)
        if address == VIEW + 0x59C66E and "ICON_BRIDGE_SO" in boot.cfg:
            util, belt = (uc.reg_read(reg) for reg in (UC_ARM_REG_R0, UC_ARM_REG_R1))
            assert util == owner
            if icon_sequence and icon_sequence[-1] == "activate":
                bridge = PRELOAD + boot.cfg["ICON_BRIDGE_SO"]
                context, = struct.unpack("<I", uc.mem_read(bridge, 4))
                scope, = struct.unpack("<I", uc.mem_read(context + 12, 4))
                assert scope & ~3 == belt + 0x410
                assert uc.mem_read(button + 0x19c, 1) == bytes(1)
                icon_sequence.append("rebind")
            else:
                icon_sequence.append("unvalidated-bind")
        if address == VIEW + 0x8CC474 and icon_sequence and icon_sequence[-1] == "rebind":
            assert (uc.reg_read(UC_ARM_REG_R0), uc.reg_read(UC_ARM_REG_R1)) == (button, 0)
            icon_sequence.append("caption")
        if (address < VIEW or PRELOAD <= address < PRELOAD + boot.cfg["SD_TEXT_SIZE"]
                or LCD_UI_MMAP <= address < boot.ui_next_map
                or VIEW + cave_offset <= address < VIEW + cave_offset + 12000
                or any(libobj + start <= address < libobj + end for start, end in stock_scan)):
            return
        pc = address - VIEW
        if kernel is not None and (
            action_site <= pc < action_site + 8 or exit_site <= pc <= exit_site + 10
            or transition_site <= pc < transition_end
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
            if address == VIEW + 0x186CA8:
                result = 0x71010000
            elif address == VIEW + 0x18BB1C:
                result = transition_ev
            elif address == VIEW + 0x190C24:
                result = transition_state
            elif address == VIEW + 0x18A4DC:
                lcd_requests.append(uc.reg_read(UC_ARM_REG_R2))
            elif address == VIEW + 0x186DB0:
                result = widgets.get(b, 0)
            elif address == VIEW + 0x18DED4:
                result = belt_selection
            elif address in (VIEW + 0x8BFE3C, VIEW + 0x18DB58):
                result = a
            elif address == 0x30613710:
                uc.mem_write(a + 0x4C, bytes(uc.mem_read(b, 8)))
            elif address == 0x30613764:
                uc.mem_write(a + 0x54, bytes(uc.mem_read(b, 8)))
            elif address in (0x301157D2, 0x301157F8, 0x3011581E):
                offset = {0x301157D2: 0x2bc, 0x301157F8: 0x2b8, 0x3011581E: 0x2b4}[address]
                uc.mem_write(a + offset, struct.pack("<I", b))
            elif address == 0x301158D0:
                flags, = struct.unpack("<H", uc.mem_read(a + 0x2ac, 2))
                uc.mem_write(a + 0x2ac, struct.pack("<H", flags | 4))
                uc.mem_write(a + 0x2b2, bytes([b]))
            elif address == 0x3061359C:
                x, y = struct.unpack("<ff", uc.mem_read(uc.reg_read(UC_ARM_REG_R2), 8))
                px, py, sx, sy = struct.unpack("<4f", uc.mem_read(b + 0x4c, 16))
                uc.mem_write(a, struct.pack("<ff", px + x * sx, py + y * sy))
            elif address == VIEW + 0x18963C:
                uc.mem_write(a + 0x88, struct.pack("<II", b, uc.reg_read(UC_ARM_REG_R2)))
            elif address == 0x301161F0:
                dims = struct.pack("<II", b, uc.reg_read(UC_ARM_REG_R2))
                uc.mem_write(a + 0x88, dims)
                uc.mem_write(a + 0x164, dims)
            elif address in (0x301157AC, 0x30115D68, 0x30115D80):
                offset = {0x301157AC: 0x2c0, 0x30115D68: 0x2d0, 0x30115D80: 0x2cc}[address]
                uc.mem_write(a + offset, struct.pack("<I", b))
            elif native_start <= pc < refresh_end:
                if pc == refresh_site:
                    c, d = (uc.reg_read(reg) for reg in (UC_ARM_REG_R2, UC_ARM_REG_R3))
                    tail = struct.unpack("<iii", uc.mem_read(uc.reg_read(UC_ARM_REG_SP), 12))
                    refresh_requests.append((a, b, c, d, *tail))
                return
            elif address == VIEW + 0x190C80:
                result = preview_device
            elif address == libobj + 0x140FB8:
                open_requests.append((a, b))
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
        if not symbol.startswith("lv_tramp_"):
            return PRELOAD + boot.cfg["LV_SO_" + symbol.removeprefix("lv_").upper()]
        return lv_base + int(manifest["symbols"][symbol], 16) - base | 1

    def invoke(symbol, r0=0, r1=0, r2=0, r3=0):
        u.reg_write(UC_ARM_REG_LR, returned | 1)
        u.reg_write(UC_ARM_REG_SP, stack)
        u.reg_write(UC_ARM_REG_R0, r0)
        u.reg_write(UC_ARM_REG_R1, r1)
        u.reg_write(UC_ARM_REG_R2, r2)
        u.reg_write(UC_ARM_REG_R3, r3)
        target = function(symbol) if isinstance(symbol, str) else symbol
        u.emu_start(target, returned, count=12000000 if target == (VIEW + action_site | 1) and r1 == 0
                    else 2000000)
        assert u.reg_read(UC_ARM_REG_PC) == returned, hex(u.reg_read(UC_ARM_REG_PC))

    owner, table, button = stack - 0x1200, stack - 0x800, stack - 0x4000
    if kernel is not None:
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

        def run_transition(ev, cur_state=1, init_next=1, init_action=0xFFFFFFFF):
            nonlocal transition_ev, transition_state
            transition_ev = ev
            transition_state = cur_state
            out_next, out_act = stack - 0x5000, stack - 0x5004
            u.mem_write(out_next, struct.pack("<I", init_next))
            u.mem_write(out_act, struct.pack("<I", init_action))
            invoke((VIEW + transition_site) | 1, button, out_next, out_act)
            return (struct.unpack("<I", u.mem_read(out_next, 4))[0],
                    struct.unpack("<I", u.mem_read(out_act, 4))[0])

        def setup_grid():
            u.mem_map(VIEW + 0xC16000, 0x1000)
            u.mem_write(VIEW + 0xC16E38 + 0x1b4, struct.pack("<II", VIEW + 0x8B7239, VIEW + 0x8B7C29))
            belt = 0x7101e000
            # Layout belongs to the native view, not the bind callback.
            u.mem_write(belt + 0x410, struct.pack("<I", VIEW + 0xC16E38))
            u.mem_write(button + 0x160, struct.pack("<I", belt))
            boot.files["/version.txt"] = (b"30110_06.2026060501\n" if hashlib.sha256(LIBOBJ_ORIGINAL).hexdigest() ==
                                           "cfdc59b94fa56116e9d99154ca03a2c1aaf6039dd272679b78b0b76e21c722ac"
                                           else b"30110_05.2025031501\n")
            return belt

        if cold_shortcut:
            icon_entry_prefix = boot.files[LCD_ICONS_FILE][16:32]
            u.mem_write(state + 4, bytes(4))
            u.mem_write(state + 1979, b"\1")
            invoke("lv_on_cs_custom_key", button, 0x21)
            assert u.mem_read(state + 4, 4) == struct.pack("<I", 2)
            u.mem_write(button + 0x160, struct.pack("<I", 0x0c676b00))
            action(0)
            assert icon_sequence == ["activate"] and icon_calls == [button]
            assert u.mem_read(PRELOAD + boot.cfg["ICON_BRIDGE_SO"], 4) == bytes(4)
            icon_sequence.clear()
            setup_grid()
            action(16)
            assert icon_sequence == ["activate", "rebind", "caption"]
            action(13)
            manager_exit()
            assert u.mem_read(state + 4, 4) == bytes(4)
            print("PASS: cold C1 without menu, stale belt rejected before first native bind")
            return

        def focus():
            return struct.unpack("<I", u.mem_read(state + 28, 4))[0]

        adjust_offset = state + 36 + 19 * 20

        def adjust(slot=selected):
            return struct.unpack("<4b2B", u.mem_read(adjust_offset + slot * 6, 6))

        def request_selector():
            da_ctx = VIEW + cave_offset + boot.cfg["DA_OFF_CTX"]
            leaf = stack - 0x1100
            u.mem_write(leaf + 0x0C, struct.pack("<III", da_ctx, 0, 4))
            invoke("lv_before_enter", button, leaf, da_ctx)

        def open_selector():
            assert bytes(u.mem_read(row_table, len(stock_rows))) == stock_rows
            previous = len(open_requests)
            request_selector()
            assert struct.unpack("<I", u.mem_read(state + 4, 4))[0] == 2
            request_selector()
            assert len(open_requests) == previous + 1 and open_requests[-1] == (0x21, 0)
            invoke("lv_on_cursor", button)
            request_selector()
            assert struct.unpack("<I", u.mem_read(state + 4, 4))[0] == 1
            assert len(open_requests) == previous + 1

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
        assert (0x3061372C, strength, 255) in called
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
        assert (0x3061372C, strength, 255) in called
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
        for pp, pe in ((1, 0), (0, 1), (1, 1)):
            kernel.u.mem_write(0x6448E5CC, struct.pack("<I", pp))
            kernel.u.mem_write(0x6448E528, struct.pack("<I", pe))
            old_state = bytes(u.mem_read(state, 1980))
            previous = len(open_requests)
            request_selector()
            assert len(open_requests) == previous + 1 and open_requests[-1] == (0x21, 0)
            assert bytes(u.mem_read(state, 1980)) == old_state
            assert bytes(u.mem_read(row_table, len(stock_rows))) == stock_rows
            kernel.u.mem_write(0x6448E5CC, bytes(4))
            kernel.u.mem_write(0x6448E528, bytes(4))
            # Jump from the warning straight back to shooting, then use Fn.
            # The seventh-tab renderer has not been called in between.
            invoke("lv_on_cursor", button)
            assert u.reg_read(UC_ARM_REG_R0) == 0xffffffff
            invoke("lv_on_action", button, 0)
            assert u.reg_read(UC_ARM_REG_R0) == 0
            assert bytes(u.mem_read(state, 1980)) == old_state
        print("PASS: PP/PE native warnings leave Fn Creative Style stock without a seventh-tab redraw")

        lang_addr = libobj + 0x15ED0C
        saved_sel = bytes(u.mem_read(state + 12, 4))
        assert int.from_bytes(saved_sel, "little") != 0
        for lang in (7, 8, 0):
            u.mem_write(lang_addr, struct.pack("<HH", 0x2000 | lang, 0x4770))
            u.ctl_remove_cache(lang_addr, lang_addr + 4)
            for pp, pe in ((1, 0), (0, 1), (1, 1)):
                kernel.u.mem_write(0x6448E5CC, struct.pack("<I", pp))
                kernel.u.mem_write(0x6448E528, struct.pack("<I", pe))
                first = len(called)
                invoke("lv_settings_value", button, 0x0204E95B, native | 1)
                assert called[first] == (native, button, 0x0204E970)
                assert len(called) == first + 2  # Only native Off and the left-hand menu label.
        u.mem_write(state + 12, bytes(4))
        invoke("lv_settings_value", button, 0x0204E95B, native | 1)
        assert called[-2] == (native, button, 0x0204E970)
        u.mem_write(state + 12, saved_sel)
        kernel.u.mem_write(0x6448E5CC, bytes(4))
        kernel.u.mem_write(0x6448E528, bytes(4))
        u.mem_write(lang_addr, struct.pack("<I", 0x47702007))
        u.ctl_remove_cache(lang_addr, lang_addr + 4)
        invoke("lv_settings_value", button, 0x0204E95B, native | 1)
        assert called[-1][:2] == (0x3011573e, button + 0xB60) and called[-1][2].startswith("Fixture ")
        print("PASS: PP/PE uses the native Off resource in all languages; releasing it restores the saved Look name")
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
        assert refreshed[-1][-2] == 0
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
        assert struct.unpack_from("<b", persisted, 724 + 17 - 1)[0] == 2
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

        # Regression: Delete / ? (event 7 in ViewCreativeStyle::Transition State 1) tries
        # to transition State 1 -> State 2 (blank In-Camera Guide), destroying State 1's
        # widgets without calling Exit and crashing on OK. Verify our real Transition hook
        # at 0x8CD4F0 blocks State 2 and converts it to Action 1 (Save & Exit) in Custom LUT,
        # while preserving native State 1 -> State 2 in Stock Creative Style.
        open_selector()
        belt_selection = 17
        action(16)
        assert run_transition(12) == (1, 13)
        assert run_transition(7, cur_state=1, init_next=0xFFFFFFFF, init_action=0xFFFFFFFF) == (0xFFFFFFFF, 1)
        next_st, act_id = run_transition(7, cur_state=1, init_next=1, init_action=0xFFFFFFFF)
        assert (next_st, act_id) == (1, 1)
        called.clear()
        action(act_id)
        assert (close, button, 0x21) in called
        assert struct.unpack("<II", u.mem_read(state + 8, 8)) == (1, 17)
        manager_exit()
        # Stock Creative Style (g_lv.active == LV_IDLE) must still enter State 2 on Delete / ?.
        assert run_transition(7, cur_state=1, init_next=1, init_action=0xFFFFFFFF) == (2, 0xFFFFFFFF)
        # Defense-in-depth: actions 18/14 in lv_on_action also save & exit in Custom LUT.
        for guide_action in (18, 14):
            open_selector()
            belt_selection = 17
            action(16)
            called.clear()
            action(guide_action)
            assert (close, button, 0x21) in called
            assert struct.unpack("<II", u.mem_read(state + 8, 8)) == (1, 17)
            manager_exit()
        invoke("lv_on_action", button, 18)
        assert u.reg_read(UC_ARM_REG_R0) == 0
        print("PASS: Transition 0x8CD4F0 blocks State 2 in Custom LUT (saves & exits) and preserves Stock HelpGuide")

        if (BOOT_BUILD / "icons" / "zvc_lcd_icons.bin").exists():
            icon_sequence.clear()
            def lcd_frame():
                invoke("lv_open_lcd")
                invoke("lv_on_cursor", button)
                called.clear()
                action(0)

            def leave_lcd():
                action(13)
                manager_exit()

            def with_icon_padding(image, padding):
                body = image[16:] + padding
                return image[:8] + struct.pack("<II", len(body), zlib.crc32(body)) + body

            boot.files[LCD_UI_FILE] = (BOOT_BUILD / "zvc_lcd_ui.bin").read_bytes()
            base_image = (BOOT_BUILD / "icons" / "zvc_lcd_icons.bin").read_bytes()
            icon_image = with_icon_padding(base_image, b"\0")
            boot.files[LCD_ICONS_FILE] = icon_image[:-1] + bytes([icon_image[-1] ^ 1])
            lcd_frame()
            assert any(op == 0x3011573e and value == "TMP +00" for op, _, value in called)
            assert not icon_calls and not icon_sequence and len(boot.ui_cacheflushes) == 1
            leave_lcd()

            belt = setup_grid()
            boot.files[LCD_ICONS_FILE] = icon_image
            icon_entry_prefix = icon_image[16:32]
            icon_sequence.clear()
            lcd_frame()
            assert icon_calls == [button] and len(boot.ui_cacheflushes) == 2, (icon_calls, boot.ui_cacheflushes)
            assert icon_sequence == ["activate", "rebind", "caption"]
            if b"lcd icon checked belt" in icon_image:
                trace = boot.files[DATA + "lcd_view.log"]
                assert b"lcd icon checked belt" in trace and b"lcd icon bank first address" in trace, trace
            runtime, = struct.unpack("<I", u.mem_read(PRELOAD + boot.cfg["ICON_BRIDGE_SO"], 4))
            assert boot.ui_maps[runtime][2] == 3
            bank = runtime + boot.ui_maps[runtime][1] - 61636
            assert struct.unpack("<I", u.mem_read(bank, 4))[0] == 0x0205FF70
            sys.path.insert(0, str(PUBLISHED / "src/lcd_icons"))
            from build_icons import badge, LABELS
            for index in range(12):
                record = bank + 4 + index * 5136
                header = struct.unpack("<4I", u.mem_read(record, 16))
                assert header == (0x1205FF70 + index, 0x80000000, 0x280040, 5120)
                pixels = struct.unpack("<2560H", u.mem_read(record + 16, 5120))
                assert pixels == badge(LABELS[index % 6], index >= 6), index
            for _ in range(5):
                action(5)
            called.clear()
            action(5)
            values = [value for op, _, value in called if op == 0x3011573e]
            assert all(value in values for value in ("R +00", "G +00", "B +00"))
            lcd_requests.clear()
            belt_selection = 3
            action(16)
            assert lcd_requests == [18, 44, 17], lcd_requests
            action(5)
            assert lcd_requests == [18, 44, 17]  # Pure focus/layout.
            # Delete / ? (event 7 in Transition + actions 18 & 14) inside Custom LCD Calibration
            # must block State 2 and stay inside LCD Calibration without closing.
            assert run_transition(7, cur_state=1, init_next=1, init_action=0xFFFFFFFF) == (1, 0xFFFFFFFF)
            called.clear()
            for guide_action in (18, 14):
                action(guide_action)
            assert (close, button, 0x21) not in called
            assert lcd_requests == [18, 44, 17]
            action(13)
            assert lcd_requests == [18, 44, 17] * 2  # Restore before Exit.
            manager_exit()
            assert lcd_requests == [18, 44, 17] * 2
            assert icon_calls[-1] == button | 1

            # C1 immediately after leaving calibration. Reproduce the observed
            # stale belt, a mapped non-belt, and the not-yet-created state.
            u.mem_write(state + 1979, b"\1")
            for dirty in (0x0c676b00, 0x7101c000, 0, 0x62a):
                icon_sequence.clear()
                invoke("lv_on_cs_custom_key", button, 0x21)
                assert u.mem_read(state + 4, 4) == struct.pack("<I", 2)
                u.mem_write(button + 0x160, struct.pack("<I", dirty))
                u.mem_write(button + 0x19c, b"\1")
                action(0)
                assert icon_sequence == (["activate"] if dirty >= 0x10000 else []), icon_sequence
                assert u.mem_read(button + 0x19c, 1) == b"\1"
                assert not struct.unpack("<I", u.mem_read(runtime + 12, 4))[0]
                icon_sequence.clear()
                action(16)  # Still unready. Do not invoke a native cursor update.
                assert not icon_sequence
                icon_sequence.clear()
                u.mem_write(button + 0x160, struct.pack("<I", belt))
                action(16)
                assert icon_sequence == ["activate", "rebind", "caption"], icon_sequence
                action(13)
                manager_exit()
            print("PASS: C1 stale/unready belt never bound, valid retry after LCD exit")
            icon_packs.clear()
            u.mem_write(state + 1979, b"\0")

            def lut_frame():
                icon_sequence.clear()
                open_selector()
                action(0)
                assert icon_sequence == ["activate", "rebind", "caption"]
                assert struct.unpack("<I", u.mem_read(runtime + 12, 4))[0] & 3 == 2

            first_fp, = struct.unpack("<I", u.mem_read(state + 2056, 4))
            lut_frame()
            assert icon_packs == [(first_fp, 19, "fixture-01")]
            action(13)
            manager_exit()

            # Apply the committed selector fields supplied by the pack-store path.
            second_fp = first_fp ^ 0xA1234567
            u.mem_write(state + 2056, struct.pack("<I", second_fp))
            u.mem_write(state + 644 + 32, b"fuji-velvia".ljust(32, b"\0"))
            lut_frame()
            assert icon_packs[-1] == (second_fp, 19, "fuji-velvia")
            assert len(boot.ui_cacheflushes) == 2
            action(13)
            manager_exit()

            icon_sequence.clear()
            open_selector()
            u.mem_write(button + 0x160, bytes(4))
            action(0)
            assert icon_sequence == []
            u.mem_write(button + 0x160, struct.pack("<I", belt))
            action(16)
            assert icon_sequence == ["activate", "rebind", "caption"]
            assert icon_packs[-1] == (second_fp, 19, "fuji-velvia")
            action(13)
            manager_exit()

            bridge = PRELOAD + boot.cfg["ICON_BRIDGE_SO"]
            old_callbacks = bytes(u.mem_read(bridge + 4, 12))
            old_code = boot.ui_cacheflushes[-1]
            # Atomic file replacement can preserve size and mtime.
            boot.ui_icon_inode += 1
            boot.files[LCD_ICONS_FILE] = with_icon_padding(base_image, b"\1")
            icon_sequence.clear()
            lcd_frame()
            assert icon_calls[-1] == button and len(boot.ui_cacheflushes) == 3
            assert icon_sequence == ["activate", "rebind", "caption"]
            assert bytes(u.mem_read(bridge + 4, 12)) != old_callbacks
            assert bytes(u.mem_read(old_code, 16)) == icon_entry_prefix
            assert struct.unpack("<I", u.mem_read(bridge, 4))[0] == runtime
            leave_lcd()

            replacement = boot.files[LCD_ICONS_FILE]
            active_callbacks = bytes(u.mem_read(bridge + 4, 12))
            for candidate in (replacement[:-1] + b"\2",
                              replacement[:4] + struct.pack("<I", 3) + replacement[8:], None):
                boot.ui_icon_inode += 1
                if candidate is None:
                    del boot.files[LCD_ICONS_FILE]
                else:
                    boot.files[LCD_ICONS_FILE] = candidate
                icon_sequence.clear()
                lcd_frame()
                assert icon_sequence == ["activate", "rebind", "caption"]
                assert bytes(u.mem_read(bridge + 4, 12)) == active_callbacks
                assert len(boot.ui_cacheflushes) == 3
                leave_lcd()
            print("PASS: LCD/LUT entry ABI, pack change and pinned icon hot replacement with CRC/ABI fallback")
            return

        if b"lcd combo masks raw cast bound" in boot.files[DATA + "libzvc_preload.so"]:
            invoke("lv_open_lcd")
            invoke("lv_on_cursor", button)
            called.clear()
            action(0)
            assert any(op == 0x3011573e and value == "TMP +00" for op, _, value in called)
            for _ in range(6):
                action(5)
            assert any(op == 0x3011573e and value == "R +00" for op, _, value in called)
            action(13)
            manager_exit()
            print("PASS: current built-in LCD renderer pages")
            return

        tile_addr = [widgets[key] for key in (0xCE1DDAAF, 0x278A4743, 0xBF331BAA,
                                             0x6C1AE279, 0xA52216B1, 0xC25939DA,
                                             0xF317DD02, 0x01AB1A80)]
        label_addr = [widget + (0x878 if i < 6 else 0x1d8) for i, widget in enumerate(tile_addr)]
        old_positions = [bytes(u.mem_read(widget + 0x4c, 8)) for widget in tile_addr]
        u.mem_write(label_addr[5] + 0x2ac, struct.pack("<H", 4))
        u.mem_write(label_addr[5] + 0x2b2, bytes([52]))
        u.mem_write(label_addr[5] + 0x2b4, struct.pack("<II", 0x02076000, 0x0207A02D))
        for widget in tile_addr[:6]:
            u.mem_write(widget + 0x658 + 0x6f, b"\xff")
        invoke("lv_open_lcd")
        invoke("lv_on_cursor", button)
        called.clear()
        action(0)
        assert [(label, value) for op, label, value in called if op == 0x3011573e and label in label_addr] == [
            (label, "+00\n" + tag) for label, tag in zip(label_addr, ("TMP", "TNT", "SAT", "CON", "GAM", "R", "G", "B"))
        ]
        assert all((0x3061372C, widget + 0x658, 0) in called for widget in tile_addr[:6])
        assert (0x3011573e, widgets[0xF3F34818] + 0x1d8, "\u81ea\u5b9a\u4e49\u6821\u8272") in called
        view_log = boot.files.get(DATA + "lcd_view.log")
        if view_log is not None:
            assert all(name in view_log for name in (b"WID_BOX2", b"WID_ADJ_LBL", b"strength_label"))
        action(5)
        called.clear()
        action(7)
        assert called == [(0x3011573e, label_addr[0], "+01\nTMP")]
        for _ in range(29):
            action(7)
        assert called[-1] == (0x3011573e, label_addr[0], "+30\nTMP")
        called.clear()
        action(7)
        assert not called
        def text_x(tile):
            outer = struct.unpack("<f", u.mem_read(tile_addr[tile] + 0x4c, 4))[0]
            inset = struct.unpack("<f", u.mem_read(label_addr[tile] + 0x4c, 4))[0]
            return outer + inset * 0.75

        for _ in range(5):
            action(5)
        assert [text_x(i) for i in (5, 6, 7)] == [449.0, 510.0, 571.0]
        action(5)
        assert (0x3011573e, label_addr[5], "+00\nG") in called
        assert [text_x(i) for i in (6, 5, 7)] == [449.0, 510.0, 571.0]
        action(5)
        assert (0x3011573e, label_addr[5], "+00\nB") in called
        assert [text_x(i) for i in (7, 6, 5)] == [449.0, 510.0, 571.0]
        called.clear()
        action(8)
        assert called == [(0x3011573e, label_addr[5], "-01\nB")]
        boot.files[DATA + "lcd_layout.cfg"] = b"value_y=10\r\nwidth=72\nheight=42\ng_dx=-4\nrgb_align=1\n"
        action(6)  # G becomes the Combo, then returns to the passive label.
        action(5)
        assert text_x(6) == 507.0
        assert struct.unpack("<f", u.mem_read(label_addr[6] + 0x50, 4))[0] == 10.0
        assert struct.unpack("<ff", u.mem_read(label_addr[6] + 0x164, 8)) == (72.0, 42.0)
        assert struct.unpack("<I", u.mem_read(label_addr[6] + 0x2c0, 4))[0] == 0x0207a001
        del boot.files[DATA + "lcd_layout.cfg"]
        action(13)
        manager_exit()
        assert bytes(u.mem_read(row_table, len(stock_rows))) == stock_rows
        assert [bytes(u.mem_read(widget + 0x4c, 8)) for widget in tile_addr] == old_positions
        assert u.mem_read(label_addr[5] + 0x2b2, 1) == bytes([52])
        assert struct.unpack("<H", u.mem_read(label_addr[6] + 0x2ac, 2))[0] & 4 == 0
        print("PASS: LCD title and eight fixed-width values; cancel restores geometry")
        module_path = BOOT_BUILD / "zvc_lcd_ui.bin"
        if module_path.exists():
            module = module_path.read_bytes()
            code = module[16:]
            assert struct.unpack_from("<4sIII", module) == (b"ZVUI", 1, len(code), zlib.crc32(code))
            assert code.count(b"TMP\0TNT\0SAT\0") == 1

            def changed_tag(tag):
                image = code.replace(b"TMP\0TNT\0SAT\0", tag + b"\0TNT\0SAT\0")
                return module[:12] + struct.pack("<I", zlib.crc32(image)) + image

            def lcd_frame():
                invoke("lv_open_lcd")
                invoke("lv_on_cursor", button)
                called.clear()
                action(0)

            def close_lcd():
                action(13)
                manager_exit()

            boot.files[LCD_UI_FILE] = module
            lcd_frame()
            assert (0x3011573e, label_addr[0], "+00\nTMP") in called
            assert len(boot.ui_cacheflushes) == 1
            assert list(boot.ui_maps) == boot.ui_cacheflushes
            assert all(struct.unpack("<I", u.mem_read(label + 0x2bc, 4))[0] == 0x02066026
                       for label in label_addr)
            assert all(struct.unpack("<I", u.mem_read(label + 0x2c0, 4))[0] == 0x0207a000
                       for label in label_addr[6:])
            assert all(u.mem_read(label + 0x2b2, 1) == bytes([3]) for label in label_addr)
            assert all(struct.unpack("<II", u.mem_read(label + 0x2b4, 8)) == (0x02076000, 0x0207A02D)
                       for label in label_addr[6:])
            replacement = changed_tag(b"NEW")
            boot.files[LCD_UI_FILE] = replacement
            invoke("lv_open_lcd")  # Refuses to reload during an active editor.
            action(5)
            assert (0x3011573e, label_addr[0], "+00\nTMP") in called
            assert len(boot.ui_cacheflushes) == 1
            close_lcd()
            lcd_frame()
            assert (0x3011573e, label_addr[0], "+00\nNEW") in called
            assert len(boot.ui_cacheflushes) == 2
            assert list(boot.ui_maps) == boot.ui_cacheflushes[-1:]
            close_lcd()

            for invalid in (b"BAD!" + module[4:], module[:4] + bytes(4) + module[8:],
                            module[:-1], module[:-1] + bytes([module[-1] ^ 1]), replacement):
                boot.files[LCD_UI_FILE] = invalid
                lcd_frame()
                assert (0x3011573e, label_addr[0], "+00\nNEW") in called
                assert len(boot.ui_cacheflushes) == 2
                assert list(boot.ui_maps) == boot.ui_cacheflushes[-1:]
                close_lcd()
            boot.ui_fail_flush = True
            boot.files[LCD_UI_FILE] = module
            lcd_frame()
            assert len(boot.ui_cacheflushes) == 3
            assert list(boot.ui_maps) == boot.ui_cacheflushes[1:2]
            assert (0x3011573e, label_addr[0], "+00\nNEW") in called
            close_lcd()
            del boot.files[LCD_UI_FILE]
            lcd_frame()
            assert (0x3011573e, label_addr[0], "+00\nNEW") in called
            close_lcd()
            print("PASS: View 32 module A/B activation, RX/cacheflush, active-view pinning and invalid/missing fallback")
        return
    u.mem_write(owner, struct.pack("<I", table))
    u.mem_write(table + 444, struct.pack("<I", native | 1))
    u.reg_write(UC_ARM_REG_R4, button)
    u.reg_write(UC_ARM_REG_R7, stack)
    u.reg_write(UC_ARM_REG_R10, owner)
    u.mem_write(stack + 84, struct.pack("<I", 0x0204E95B))
    u.emu_start(function("lv_tramp_settings_value"), VIEW + 0x862292, count=100000)
    assert called[-1] == (0x3011573e, button + 0xB60, "\u98ce" * 9 + "\U0001f305")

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
    if "ICON_BRIDGE_SO" in boot.cfg:
        boot.files[LCD_ICONS_FILE] = (BOOT_BUILD / "icons" / "zvc_lcd_icons.bin").read_bytes()
    kernel = KernelReplay(boot, dynamic_chroma=True)
    assert boot.run() == 0, boot.logs
    boot.files.pop(LCD_ICONS_FILE, None)
    manifest = json.loads((BUILD / "lut_view/build/manifest.json").read_text())
    if "ICON_BRIDGE_SO" in boot.cfg:
        cold = Boot(bundle, cfg)
        cold.files[LCD_ICONS_FILE] = (BOOT_BUILD / "icons" / "zvc_lcd_icons.bin").read_bytes()
        cold_kernel = KernelReplay(cold, dynamic_chroma=True)
        assert cold.run() == 0, cold.logs
        verify_ui(cold, manifest, cold_kernel, cold_shortcut=True)
    verify_ui(boot, manifest, kernel)
    # Swap the records and their sharpness bytes to prove boot matches by ID.
    persisted = bytearray(boot.files[DATA + "zvc.cfg"])
    a, b, end = (40 + index * 38 for index in (16, 17, 18))
    persisted[a:b], persisted[b:end] = persisted[b:end], persisted[a:b]
    persisted[740], persisted[741] = persisted[741], persisted[740]
    struct.pack_into("<I", persisted, 744, zlib.crc32(persisted[:744]))
    restarted = Boot(bundle, bytes(persisted), storage={
        PACKS + "Default.bin": bundle, ACTIVE: b"Default.bin", MEMORY: boot.files[MEMORY],
    })
    restored_kernel = KernelReplay(restarted, dynamic_chroma=True)
    assert restarted.run() == 0, restarted.logs
    assert restored_kernel.outputs() == kernel.outputs()
    state = restarted.u.mem_read(restarted.state, 1980)
    assert struct.unpack_from("<II", state, 12) == (17, 17)
    assert struct.unpack_from("<b", state, 1896 + 17)[0] == 2
    adjustments = 36 + 19 * 20
    assert struct.unpack_from("<4b2B", state, adjustments + 17 * 6) == (1, 0, 0, 0, 0, 9)
    assert struct.unpack_from("<4b2B", state, adjustments + 18 * 6) == (1, -1, 1, -1, 1, 1)
    assert struct.unpack_from("<b", state, 1896 + 18)[0] == -3
    print("PASS: ARM boot migrates v4, restores committed selection and recalls both edited looks by CRC32")


def test_creative_style_shortcut():
    from test_sd_update_arm import Camera, LABEL, LIBOBJ, OBJECT, POPUP, SCRATCH, SD

    recipe = fixture_recipes()[0]
    look_id = recipe["id"]
    bundle = pack_bundle([recipe])
    settings = (3, -2, 1, -1, 2, 7)
    cfg_v4 = pack_config(look_id, look_id, settings)

    def seal(body):
        return bytes(body) + struct.pack("<I", zlib.crc32(body))

    body = bytearray(cfg_v4[:724] + bytes(20))
    struct.pack_into("<I", body, 4, 5)
    struct.pack_into("<b", body, 724, -3)
    struct.pack_into("<Bb", body, 742, 1, -4)
    cfg_v5 = seal(body)
    cfg_path = DATA + "zvc.cfg"
    shortcut_offset = 1979
    row_table = VIEW + 0xDA62DC
    row_table_size = 19 * 40
    adjustment = 36 + 19 * 20 + 6

    def saved_controls(boot, sharpness):
        state = boot.u.mem_read(boot.state, 1980)
        assert struct.unpack_from("<I", state, 12)[0] == 1
        assert struct.unpack_from("<4b2B", state, adjustment) == settings
        assert struct.unpack_from("<b", state, 1897)[0] == sharpness

    legacy = Boot(bundle, cfg_v4)
    assert legacy.run() == 0
    saved_controls(legacy, 127)
    assert legacy.u.mem_read(legacy.state + shortcut_offset, 1) == b"\0"

    cam = Camera(bundle, cfg_v5)
    table_offset = row_table - VIEW - 0x8000
    table = bytearray(ORIGINAL[table_offset:table_offset + row_table_size])
    for offset in range(0, len(table), 40):
        ptr, = struct.unpack_from("<I", table, offset)
        if ptr:
            struct.pack_into("<I", table, offset, VIEW + ptr)
    cam.u.mem_write(row_table, bytes(table))
    saved_controls(cam, -3)
    assert cam.u.mem_read(cam.state + shortcut_offset, 1) == b"\0"
    assert cam.word(cam.shortcut_row + 0x18) == 1
    assert cam.word(cam.child(cam.shortcut_row, 0) + 0x24) == 2
    assert cam.word(cam.child(cam.shortcut_row, 1) + 0x24) == 1

    # Exercise the Sony popup's resource and draw paths in all three languages.
    lang_addr = LIBOBJ + 0x15ED0C
    for mode, title, on in (
        (7, "\u81ea\u5b9a\u4e49\u952e\u542f\u52a8LUT", "\u5f00 (\u7ed1\u5b9a\u521b\u610f\u98ce\u683c)"),
        (8, "\u81ea\u8a02\u9375\u555f\u52d5LUT", "\u958b (\u7d81\u5b9a\u5275\u610f\u98a8\u683c)"),
        (0, "Custom Key LUT", "On (Creative Style key)"),
    ):
        cam.u.mem_write(lang_addr, struct.pack("<HH", 0x2000 | mode, 0x4770))
        cam.u.ctl_remove_cache(lang_addr, lang_addr + 4)
        cam.enter(cam.shortcut_row)
        cam.u.mem_write(POPUP + 0x6494, struct.pack("<I", 1))
        for index, resource in enumerate((0x0204E071, 0x0204E070)):
            assert cam.call(VIEW + 0x88D54D, POPUP, index) == 0xFFFFFFFF
            assert cam.call(VIEW + 0x88D36D, POPUP, index) == resource
            cam.texts.pop(LABEL, None)
            cam.draw(resource)
            assert cam.events[-1] == ("native-label", LABEL, resource)
            assert cam.texts[POPUP + 0x60D8] == title
            assert cam.texts.get(LABEL) == (on if index else None)
        cam.cancel()
        assert cam.files[cfg_path] == cfg_v5
    cam.u.mem_write(lang_addr, struct.pack("<I", 0x47702007))
    cam.u.ctl_remove_cache(lang_addr, lang_addr + 4)

    # The main menu uses the DA row's current child and vtable to identify the value.
    assert cam.vcall(cam.shortcut_row, 10, SCRATCH) == 1
    assert cam.vcall(cam.word(SCRATCH), 32, 0, SCRATCH + 4) == 1
    marker = cam.word(SCRATCH + 4)
    assert marker == 0x7F5A0001
    value_calls = []
    renderer = VIEW + 0x1000

    def render_value(u, address, size, _):
        value_calls.append((u.reg_read(UC_ARM_REG_R0), u.reg_read(UC_ARM_REG_R1)))
        u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))

    cam.u.hook_add(UC_HOOK_CODE, render_value, begin=renderer, end=renderer)

    def assert_tab_value(resource):
        entry = PRELOAD + cam.cfg["LV_SO_SETTINGS_VALUE"]
        cam.call(entry, OBJECT, marker, renderer | 1)
        assert value_calls[-1] == (OBJECT, resource)
        assert cam.texts[OBJECT + 0x7C8] == "\u81ea\u5b9a\u4e49\u952e\u542f\u52a8LUT"
        assert OBJECT + 0xB60 not in cam.texts

    assert_tab_value(0x0204E071)

    # The preceding conditional entry is the stock Fn OK function.
    conditional = CS_EXEC_PLAIN - 14
    assert cam.memory[conditional:CS_EXEC_PLAIN] == ORIGINAL[conditional:CS_EXEC_PLAIN]
    cam.u.mem_write(VIEW + conditional, bytes(cam.memory[conditional:CS_EXEC_PLAIN]))

    def assert_native():
        before = bytes(cam.u.mem_read(cam.state, 1980))
        names = bytes(cam.u.mem_read(row_table, row_table_size))
        n = len(cam.open_requests)
        assert cam.call((VIEW + conditional) | 1, OBJECT, 3) == 1
        assert cam.open_requests[n:] == [(0x21, 3)]
        assert bytes(cam.u.mem_read(cam.state, 1980)) == before
        assert bytes(cam.u.mem_read(row_table, row_table_size)) == names

    assert_native()
    cam.fail_config_sync = True
    cam.enter(cam.shortcut_row)
    cam.select(1)
    assert cam.files[cfg_path] == cfg_v5 and cfg_path + ".new" not in cam.files
    assert_tab_value(0x0204E071)
    assert_native()

    cam.fail_config_sync = False
    cam.enter(cam.shortcut_row)
    cam.select(1)
    assert_tab_value(0x0204E070)
    enabled = cam.files[cfg_path]
    assert len(enabled) == 748 and enabled[742:744] == bytes([3, 252])
    assert enabled[8:40] == cfg_v5[8:40] and enabled[72:78] == cfg_v5[72:78]
    assert enabled == seal(enabled[:-4])
    assert cam.word(cam.shortcut_row + 0x18) == 2
    assert cam.word(cam.child(cam.shortcut_row, 1) + 0x24) == 2

    restarted = Camera(bundle, enabled)
    saved_controls(restarted, -3)
    assert restarted.u.mem_read(restarted.state + shortcut_offset, 1) == b"\x01"
    assert restarted.word(restarted.shortcut_row + 0x18) == 2
    assert struct.unpack("<i", restarted.u.mem_read(restarted.state + 1956, 4))[0] == -4

    assert_native()  # Fn OK stays stock with the custom key switch on.

    cam.enter(cam.shortcut_row)
    cam.select(0)
    assert_tab_value(0x0204E071)
    assert_native()
    disabled = cam.files[cfg_path]
    assert disabled[:742] == enabled[:742] and disabled[742] == 1
    assert disabled == seal(disabled[:-4])
    off_restart = Boot(bundle, disabled)
    assert off_restart.run() == 0
    saved_controls(off_restart, -3)
    assert off_restart.u.mem_read(off_restart.state + shortcut_offset, 1) == b"\0"

    another = pack_bundle([fixture_recipes()[1]])
    restarted.files[SD + "New.bin"] = another
    restarted.enter()
    restarted.select(1)
    assert restarted.u.mem_read(restarted.state + shortcut_offset, 1) == b"\x01"
    assert restarted.word(restarted.state + 12) == 0
    assert restarted.files[cfg_path][742] == 2
    print("PASS: native Custom Key LUT row, radio popup, failed save rollback, v4/v5 compatibility, restart and SD swap")
    print("PASS: stock Fn OK retains condition and return with the custom key switch both off and on")


def test_creative_style_plain_exec():
    from test_sd_update_arm import Camera, OBJECT

    bundle = pack_bundle(fixture_recipes()[:1])
    cam = Camera(bundle, None)
    u = cam.u
    site = LIBOBJ + OPEN_VB
    inner = LIBOBJ + 0x139428
    unset_mute = LIBOBJ + 0x1394BC
    u.mem_write(site, bytes(cam.libobj_memory[OPEN_VB:OPEN_VB + 16]))
    u.ctl_remove_cache(site, site + 16)

    calls = []

    def stub_inner(uc, address, size, _):
        calls.append((uc.reg_read(UC_ARM_REG_R0), uc.reg_read(UC_ARM_REG_R1),
                      uc.reg_read(UC_ARM_REG_R2), uc.reg_read(UC_ARM_REG_R3)))
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def stub_unset_mute(uc, address, size, _):
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    u.hook_add(UC_HOOK_CODE, stub_inner, begin=inner, end=inner)
    u.hook_add(UC_HOOK_CODE, stub_unset_mute, begin=unset_mute, end=unset_mute)

    state, row_table = cam.state, VIEW + 0xDA62DC
    table_offset = row_table - VIEW - 0x8000
    stock = bytearray(ORIGINAL[table_offset:table_offset + 19 * 40])
    for offset in range(0, len(stock), 40):
        ptr, = struct.unpack_from("<I", stock, offset)
        if ptr:
            struct.pack_into("<I", stock, offset, VIEW + ptr)
    u.mem_write(row_table, bytes(stock))

    def run_vb(view_id, cond=0, flag=1):
        n = len(calls)
        cam.call(site | 1, OBJECT, view_id, cond, flag)
        assert u.reg_read(UC_ARM_REG_SP) == 0x700FFFF0
        assert calls[n:] == [(OBJECT, view_id, cond, flag)]

    def run_native(view_id=0x21):
        before = bytes(u.mem_read(state, 1980))
        run_vb(view_id)
        assert u.mem_read(state, 1980) == before
        assert u.mem_read(row_table, len(stock)) == stock

    run_native(0x21)  # Default off.
    cam.enter(cam.shortcut_row)
    cam.select(1)
    assert cam.word(state + 12) == 0  # An off LUT can still open the selector.
    run_native(0x22)  # Unrelated view ID stays untouched.
    for pp, pe in ((1, 0), (0, 2), (1, 2)):
        cam.kernel.u.mem_write(0x6448E5CC, struct.pack("<I", pp))
        cam.kernel.u.mem_write(0x6448E528, struct.pack("<I", pe))
        run_native(0x21)
    cam.kernel.u.mem_write(0x6448E5CC, bytes(4))
    cam.kernel.u.mem_write(0x6448E528, bytes(4))
    for active in (1, 2, 3):
        u.mem_write(state + 4, struct.pack("<I", active))
        run_native(0x21)
    u.mem_write(state + 4, bytes(4))

    run_vb(0x21)
    assert cam.word(state + 4) == 2 and cam.word(state + 16) == 0
    assert u.mem_read(row_table, len(stock)) != stock
    print("PASS: real libObj+0x1394B0 preserves args/SP, ignores non-0x21/PP/PE, and arms LUT for custom keys")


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
    assert files["zvc_boot.elf"] == (BOOT_BUILD / "zvc_boot.elf").read_bytes()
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


def test_boot_preflight():
    files = read_install_set()
    paths = [DATA + "libzvc_preload.so"]
    for name in ("zvc_lcd_icons.bin", "zvc_menu_touch.bin"):
        if name in files:
            paths.append(DATA + name)
    active = DATA + "zve10_looks.bin"
    stored = PACKS + "active.bin"
    for count in (1, 2, 18):
        raw = pack_bundle(fixture_recipes()[:count])
        boot = Boot(raw, storage={ACTIVE: b"active.bin", stored: raw})
        for path in paths[1:]:
            boot.files[path] = files[Path(path).name]
        reads = {path: 0 for path in paths + [active, stored]}
        dispatch = boot.dispatch
        live_checks = []

        def audit(n, a, b, c, e):
            if n == 217:
                assert boot.fds[a][0] != PACKS.rstrip("/")
            if n == 3 and boot.fds[a][0] in reads:
                path = boot.fds[a][0]
                assert not boot.stopped, path
                size = dispatch(n, a, b, c, e)
                reads[path] += size
                return size
            if n == 180 and e == PRELOAD and c == boot.cfg["SD_TEXT_SIZE"]:
                assert boot.stopped
                live_checks.append(c)
            return dispatch(n, a, b, c, e)

        boot.dispatch = audit
        assert boot.run() == 0 and not boot.stopped, boot.logs
        assert live_checks == [boot.cfg["SD_TEXT_SIZE"]]
        assert reads == {path: len(boot.files[path]) for path in reads}, reads
        fp = zlib.crc32(raw[:20])
        for start in range(20, len(raw) - 4, 2204):
            fp = zlib.crc32(raw[start:start + 2200], fp)
        assert struct.unpack("<I", boot.u.mem_read(boot.state + 2056, 4))[0] == fp
        assert boot.sealed == fp

    # Keep outer CRC valid, reject the last recipe after populating earlier
    # slots. Recovery must not leak those slots into a smaller active pack.
    damaged = bytearray(raw)
    damaged[-5] ^= 1
    struct.pack_into("<I", damaged, len(damaged) - 4, zlib.crc32(damaged[:-4]))
    single = pack_bundle(fixture_recipes()[:1])
    for invalid in (True, False):
        storage = {ACTIVE: b"active.bin", PACKS + "backup.bin": single}
        if invalid:
            storage[stored] = bytes(damaged)
        boot = Boot(raw, storage=storage)
        assert boot.run() == 0 and boot.files[active] == single
        assert boot.files[ACTIVE] == b"backup.bin"
        assert boot.u.mem_read(boot.state + 1980 + 8, 17 * 4) == bytes(17 * 4)

    boot = Boot(raw)
    dispatch = boot.dispatch

    def replace_after_check(n, a, b, c, e):
        if n == 37 and b == 19:
            boot.files[paths[0]] += b"x"
        return dispatch(n, a, b, c, e)

    boot.dispatch = replace_after_check
    assert boot.run() != 0 and not boot.stopped and not boot.writes and not boot.applied
    assert b"preload changed after preflight" in boot.logs
    print("PASS: single-read boot, no stopped file payload reads, fingerprint and replacement gate")


def test_preload_gate():
    bundle = pack_bundle(fixture_recipes()[:1])
    path = DATA + "libzvc_preload.so"
    for variant, reason in (("missing", b"preload not mapped"),
                            ("file", b"preload file crc/size mismatch"),
                            ("mapped", b"preload text crc mismatch"),
                            ("binding", b"preload binding ABI or initial state mismatch"),
                            ("state", b"preload binding ABI or initial state mismatch")):
        boot = Boot(bundle)
        if variant == "missing":
            maps = f"/proc/{PID}/maps"
            boot.files[maps] = b"".join(line for line in boot.files[maps].splitlines(keepends=True)
                                        if not line.rstrip().endswith(b"/libzvc_preload.so"))
        elif variant == "file":
            data = boot.files[path]
            boot.files[path] = data[:-1] + bytes([data[-1] ^ 1])
        else:
            addr = {"mapped": PRELOAD + boot.cfg["LV_SO_BEFORE_ENTER"],
                    "binding": boot.binding, "state": boot.state}[variant]
            first = boot.u.mem_read(addr, 1)[0]
            boot.u.mem_write(addr, bytes([first ^ 1]))
        assert boot.run() != 0 and reason in boot.logs, (variant, boot.logs)
        assert not boot.writes and not boot.applied and bytes(boot.memory) == ORIGINAL
    print("PASS: preload mapping, file/text CRC, binding ABI and dirty state gate all native UI writes")


def test_preload_defers_native_lcd_monitor():
    preload = read_install_set()["libzvc_preload.so"]
    assert b"dlsym" not in preload and b"/proc/self/auxv" not in preload
    elf = struct.unpack_from("<16sHHIIIIIHHHHHH", preload)
    segments = [struct.unpack_from("<8I", preload, elf[5] + i * elf[9]) for i in range(elf[10])]
    dynamic = next(segment for segment in segments if segment[0] == 2)
    tags = dict(struct.iter_unpack("<II", preload[dynamic[1]:dynamic[1] + dynamic[4]]))
    u = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    map_preload(u, preload)
    obj, stack, returned = LIBOBJ, 0x7000F000, 0x71000000
    u.mem_map(obj, 0x110000)
    u.mem_map(0x70000000, 0x10000)
    u.mem_map(returned, 0x1000)
    create, detach = obj + 0x10C7C8, obj + 0x10A1B4
    for address in (create, detach):
        offset = address - obj
        u.mem_write(address, LIBOBJ_ORIGINAL[offset:offset + 12])
    cfg = build_constants()
    binding = PRELOAD + cfg["UI_SO_BINDING"]
    flight = b"/setting/zvc/flight.log" in preload
    assert flight == (b"/setting/zvc/crash.log" in preload)
    activity, startup_calls = [], []
    installed_signals = []
    in_init, display_ready = True, False
    monitor_log = bytearray()

    def syscall(uc, _number, _data):
        n, a, b, c = (uc.reg_read(reg) for reg in (UC_ARM_REG_R7, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2))
        if in_init:
            startup_calls.append(n)
        if flight and n == 174:
            assert in_init and b and not c
            installed_signals.append(a)
            rc = 0
        elif flight and n == 103:
            assert in_init and a == 3 and b and c == 4096
            rc = -1  # Kernel log unavailable.
        elif flight and n == 263:
            assert a == 1
            uc.mem_write(b, bytes(8))
            rc = 0
        elif flight and n == 5 and bytes(uc.mem_read(a, 24)) == b"/setting/zvc/flight.log\0":
            rc = -2  # Simulate unavailable diagnostics storage.
        elif n == 5:
            name = bytes(uc.mem_read(a, 64)).split(b"\0", 1)[0]
            if in_init:
                assert name in (b"/proc/self/comm", b"/setting/zvc/zvc.disable"), name
                rc = 200 if name == b"/proc/self/comm" else -2
            else:
                assert name in (b"/setting/zvc/lcd_monitor.log", b"/setting/zvc"), name
                rc = 201
        elif n == 3:
            assert in_init and a == 200
            uc.mem_write(b, b"im.elf\n")
            rc = 7
        elif n == 4:
            assert display_ready and a == 201
            monitor_log.extend(uc.mem_read(b, c))
            rc = c
        elif n in (6, 118):
            rc = 0
        elif n == 2:
            assert in_init
            rc = 123
        else:
            assert in_init and n == 120 and a == 0x50F00, (n, a)
            rc = 124
        uc.reg_write(UC_ARM_REG_R0, rc & 0xFFFFFFFF)

    def executable(uc, address, _size, _data):
        if in_init:
            assert PRELOAD <= address < PRELOAD + len(preload), hex(address)

    def native_thread(uc, address, _size, _data):
        assert display_ready and not in_init, "pthread was called before native UI readiness"
        a, b, c, d = (uc.reg_read(reg) for reg in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3))
        if address == create:
            assert not b and PRELOAD <= c < PRELOAD + len(preload)
            assert d == binding + 44
            uc.mem_write(a, struct.pack("<I", 0x1234))
        else:
            assert a == 0x1234
        activity.append(address)
        uc.reg_write(UC_ARM_REG_R0, 0)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def invoke(start):
        u.reg_write(UC_ARM_REG_SP, stack)
        u.reg_write(UC_ARM_REG_LR, returned)
        u.reg_write(UC_ARM_REG_R1, 0x22)
        u.emu_start(start, returned, count=100000)

    u.hook_add(UC_HOOK_INTR, syscall)
    u.hook_add(UC_HOOK_CODE, executable)
    for address in (create, detach):
        u.hook_add(UC_HOOK_CODE, native_thread, begin=address, end=address)
    u.mem_write(binding + 8, struct.pack("<I", obj))
    u.mem_write(binding + 44, struct.pack("<I", 1))
    invoke(PRELOAD + tags[12])
    # LTO may discard unused diagnostic strings even with the worker present.
    has_worker = cfg["ZVC_HAS_LCD_WORKER"]
    expected = [5, 3, 6, 5, 2] + ([120] if has_worker else [])
    if flight:
        assert installed_signals == [11, 7, 4, 6, 15]
        expected[4:4] = [174] * 5 + [103, 263, 5]
    assert startup_calls == expected, startup_calls
    assert not activity and not monitor_log
    in_init = False
    hook = PRELOAD + cfg["LV_SO_ON_CS_CUSTOM_KEY"]
    u.mem_write(binding + 44, struct.pack("<I", 0))
    invoke(hook)
    assert not activity and not monitor_log
    u.mem_write(binding + 44, struct.pack("<I", 1))
    display_ready = True
    invoke(hook)
    invoke(hook)
    assert activity == ([create, detach] if has_worker else [])
    if b"/setting/zvc/lcd_monitor.log" in preload:
        assert b"UI: native brightness monitor started" in monitor_log
    print("PASS: DT_INIT only uses syscalls; pthread is gated by native UI readiness")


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
    assert struct.unpack("<III", good.u.mem_read(good.state + 12, 12)) == (1, 1, 3)
    name = good.state + 1252 + 32
    assert bytes(good.u.mem_read(name, 32)).split(b"\0")[0].decode() == "\u98ce" * 9 + "\U0001f305"
    ctx = 0xA6EA30 + good.cfg["DA_OFF_CTX"]
    assert struct.unpack_from("<I", good.memory, ctx + 0x260)[0] == 1

    verify_ui(good, manifest)

    inverse = Boot(pack_bundle(records[::-1]), cfg)
    assert inverse.run() == 0 and inverse.applied[0][0] == 2
    missing = Boot(pack_bundle([first]), cfg)
    assert missing.run() == 0 and missing.applied[0][0] == 0
    print("PASS: cold boot injects the UI with only the startup modules mapped")
    print("PASS: real ARM boot restores IDs across reorder/removal, UI/DA agree, UTF-8 is complete")

    open_vb_end = OPEN_VB + len(OPEN_VB_ORIGINAL)
    assert LIBOBJ_ORIGINAL[OPEN_VB:open_vb_end] == OPEN_VB_ORIGINAL
    assert good.libobj_memory[OPEN_VB:OPEN_VB + 4] == b"\xdf\xf8\x00\xf0"
    assert good.libobj_memory[OPEN_VB + 8:open_vb_end] == LIBOBJ_ORIGINAL[OPEN_VB + 8:open_vb_end]
    assert good.memory[CS_EXEC_PLAIN:CS_EXEC_PLAIN + 12] == ORIGINAL[CS_EXEC_PLAIN:CS_EXEC_PLAIN + 12]
    assert good.memory[0x85720C:0x857210] == ORIGINAL[0x85720C:0x857210]
    assert good.writes == 23, good.writes  # Includes ProductEntry and ViewCreativeStyle::Transition.
    assert good.u.mem_read(good.binding + 44, 4) == b"\x01\0\0\0"
    for i in range(1, good.writes + 1):
        fault = Boot(bundle, cfg, fail_write=i)
        initial_ui = bytes(fault.u.mem_read(fault.binding, 48)), bytes(fault.u.mem_read(fault.state, 2060))
        assert fault.run() != 0 and not fault.stopped, (i, fault.logs)
        assert bytes(fault.memory) == ORIGINAL, i
        assert bytes(fault.libobj_memory) == LIBOBJ_ORIGINAL, i
        assert [sel for sel, _ in fault.applied] == ([1, 0] if i == good.writes else []), i
        assert (bytes(fault.u.mem_read(fault.binding, 48)), bytes(fault.u.mem_read(fault.state, 2060))) == initial_ui
    for offset in (0x86126A, 0xA8AFD4, 0xA8AFD8, 0x30412A, 0x2FB2A0, 0x2FF988, 0x8629F8, 0x8CD4F0):
        bad = Boot(bundle, cfg)
        bad.memory[offset] ^= 1
        assert bad.run() != 0 and not bad.kmod and not bad.writes, offset
    for offset in (OPEN_VB, OPEN_VB + 15, 0x1161F0):
        bad = Boot(bundle, cfg)
        bad.libobj_memory[offset] ^= 1
        assert bad.run() != 0 and not bad.kmod and not bad.writes, offset
    partial = Boot(bundle, cfg, fail_load=1)
    assert partial.run() != 0 and not partial.working and partial.sealed is None
    assert bytes(partial.memory) == ORIGINAL and bytes(partial.libobj_memory) == LIBOBJ_ORIGINAL and not partial.applied and not partial.stopped
    for ordinal in (1, 2):
        bad = Boot(bundle, cfg, fail_guard=ordinal)
        assert bad.run() != 0 and not bad.stopped and bytes(bad.memory) == ORIGINAL and bytes(bad.libobj_memory) == LIBOBJ_ORIGINAL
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
    print(f"PASS: libObj+0x1394B0 gate {OPEN_VB_ORIGINAL.hex(' ')}; all {good.writes} short writes roll back")


def bundle_fingerprint(raw):
    fp = zlib.crc32(raw[:20])
    for start in range(20, len(raw) - 4, 2204):
        fp = zlib.crc32(raw[start:start + 2200], fp)
    return fp


def test_same_slot_count_catalog_identity():
    from test_fl4_arm import KernelReplay

    recipes = fixture_recipes()
    pack_a = pack_bundle(recipes[:12])
    pack_b = pack_bundle(recipes[6:18])
    pack_c = pack_bundle([{**r, "matrix": [1001, 0, 0, 0, 1024, 0, 0, 0, 1001]} for r in recipes[:12]])
    outer_crc, = struct.unpack_from("<I", pack_a, len(pack_a) - 4)
    assert outer_crc == 0xF60DF19D
    assert pack_a[-4:] == pack_b[-4:] == pack_c[-4:]
    fp_a, fp_b, fp_c = (bundle_fingerprint(p) for p in (pack_a, pack_b, pack_c))
    assert len({fp_a, fp_b, fp_c, outer_crc}) == 4

    # Corrupt inner entry CRC (with resealed valid outer CRC) must still be rejected with -22.
    bad_inner = bytearray(pack_a)
    bad_inner[20 + 2200] ^= 1
    struct.pack_into("<I", bad_inner, len(bad_inner) - 4, zlib.crc32(bad_inner[:-4]))
    rejected = Boot(bytes(bad_inner))
    assert rejected.run() != 0 and not rejected.kmod and not rejected.writes

    cfg_a = pack_config("fixture-01", "fixture-01", (0, 0, 0, 0, 0, 10))
    boot1 = Boot(pack_a, cfg_a)
    kernel = KernelReplay(boot1, dynamic_chroma=True)
    assert boot1.run() == 0, boot1.logs
    assert kernel.call("zvc_write_hook", CATALOG, fp_a, 0x102) == 0
    assert kernel.call("zvc_write_hook", CATALOG, fp_b, 0x102) == 0xFFFFFFEA
    assert kernel.call("zvc_write_hook", CATALOG, outer_crc, 0x102) == 0xFFFFFFEA
    assert kernel.outputs()["matrix"] == struct.pack("<9h", *recipes[0]["matrix"])

    def attach_resident(instance):
        loads = []
        base_dispatch = instance.dispatch
        kernel.boot = instance
        kernel.dispatch = base_dispatch

        def resident_dispatch(call, a, b, c, e):
            if call == 128:
                assert bytes(instance.u.mem_read(a, b)) == IMAGES["zvc_fl4.ko"].read_bytes()
                instance.kmod = True
                return -17  # -EEXIST: module already resident
            if call == 4 and a == LOAD:
                loads.append(c)
            return kernel.forward(call, a, b, c, e)

        instance.dispatch = resident_dispatch
        return loads

    # Resident module + unchanged pack_a matches fp_a without reloading slots.
    boot_same = Boot(pack_a, cfg_a)
    loads_same = attach_resident(boot_same)
    assert boot_same.run() == 0 and not loads_same, boot_same.logs

    # Resident module + active pack recovery to same-slot-count pack_b does NOT collide on outer CRC;
    # hot-replaces resident catalog from fp_a to fp_b so UI and kernel ISP stay coherent.
    cfg_b = pack_config("fixture-07", "fixture-07", (0, 0, 0, 0, 0, 10))
    boot_swap = Boot(pack_a, cfg_b, storage={
        PACKS + "A.bin": pack_a, PACKS + "B.bin": pack_b, ACTIVE: b"B.bin",
    })
    loads_swap = attach_resident(boot_swap)
    assert boot_swap.run() == 0 and len(loads_swap) == 12, boot_swap.logs
    assert boot_swap.files[DATA + "zve10_looks.bin"] == pack_b
    assert kernel.call("zvc_write_hook", CATALOG, fp_b, 0x102) == 0
    assert kernel.call("zvc_write_hook", CATALOG, fp_a, 0x102) == 0xFFFFFFEA
    neutral = (10 << 24) | sum(9 << shift for shift in (0, 5, 10, 15))
    assert kernel.call("zvc_write_hook", SELECT, neutral, 1) == 0
    assert kernel.outputs()["matrix"] == struct.pack("<9h", *recipes[6]["matrix"])

    # Resident module + out-of-band disk swap to same-slot-count pack_c (unknown prior digest)
    # must reject mismatch (-16) instead of silently accepting colliding outer CRC.
    boot_oob = Boot(pack_c, cfg_a)
    loads_oob = attach_resident(boot_oob)
    assert boot_oob.run() != 0 and not loads_oob
    assert not boot_oob.stopped and not boot_oob.writes
    assert bytes(boot_oob.memory) == ORIGINAL and bytes(boot_oob.libobj_memory) == LIBOBJ_ORIGINAL
    assert kernel.call("zvc_write_hook", CATALOG, fp_b, 0x102) == 0
    print("PASS: same-slot-count bundles use collision-free fingerprint across cold/resident boot")


if __name__ == "__main__":
    test_install_paths()
    test_boot_preflight()
    test_preload_gate()
    test_preload_defers_native_lcd_monitor()
    test_full_packets()
    test()
    test_same_slot_count_catalog_identity()
    test_adjustments()
    test_creative_style_shortcut()
    test_creative_style_plain_exec()
    test_public_recipe_payload()
