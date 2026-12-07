"""Run the boot installer, actual preload UI actions, and the ARM FL4 bridge."""
import struct
import unittest
import zlib

from test_boot_arm import (
    DATA, ORIGINAL, PRELOAD, VIEW, Boot, build_constants, fixture_recipes, pack_bundle, pack_config,
)
from test_fl4_arm import KernelReplay, RETURN_PC
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import (
    UC_ARM_REG_C1_C0_2, UC_ARM_REG_FPEXC, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
    UC_ARM_REG_R3, UC_ARM_REG_SP,
)

SD = "/card/ZVC/"
RAW = "/dev/mmca1"
DEST = DATA + "zve10_looks.bin"
TMP = DEST + ".tmp"
LIBOBJ = 0x30000000
CAVE = VIEW + 0xA6EA30
LV = CAVE + 0x1400
OBJECT = 0x70020000
POPUP = OBJECT + 0x20000
LABEL = OBJECT + 0x2000
SCRATCH = OBJECT + 0x4000
CFG = build_constants()


def put32(u, addr, value):
    u.mem_write(addr, struct.pack("<I", value))



class Camera(Boot):
    def __init__(self, old, config, files=None, temporary_mount=False, raw=None, dynamic_chroma=True):
        super().__init__(old, config)
        self.files["/proc/mounts"] = (
            b"/dev/mmca1 /card vfat rw 0 0\n" if not temporary_mount and raw is None else b""
        )
        self.dirs["/card"] = self.dirs["/card/ZVC"] = b""
        self.files.update({SD + name: value for name, value in (files or {}).items()})
        self.raw = raw
        if raw is not None:
            self.files[RAW] = b""
        self.raw_offsets = []
        self.events = []
        self.open_requests = []
        self.texts = {}
        self.fail_rename = False
        self.fail_hot_load = False
        self.fail_hot_commit = False
        self.fail_config_sync = False
        self.temporary_mount = temporary_mount
        self.mounted = False
        self.stale_mount_dir = temporary_mount
        self.kernel = KernelReplay(self, dynamic_chroma=dynamic_chroma)
        kernel_dispatch = self.dispatch

        def record(call, a, b, c, e):
            if call == 4 and a in (0x7E5C, 0x7E5E):
                self.events.append(("bridge", a, c))
            if call == 4 and a == 0x7E5C and self.fail_hot_load:
                return -22
            if call == 4 and a == 0x7E5E and c == 0x260 and self.fail_hot_commit:
                return -22
            return kernel_dispatch(call, a, b, c, e)

        self.dispatch = record
        assert self.run() == 0, self.logs
        self.events.clear()
        self.u.mem_map(VIEW, 0xE00000)
        self.u.mem_map(LIBOBJ, 0x620000)
        # LkmLanguageIF::GetMode stub: movs r0,#7 (Simplified Chinese); bx lr.
        self.u.mem_write(LIBOBJ + 0x15ED0C, struct.pack("<I", 0x47702007))
        for off, size in ((0xA6EA30, 12000), (0x86292C, 8), (0x88D99C, 4), (0x3038EE, 4)):
            self.u.mem_write(VIEW + off, bytes(self.memory[off:off + size]))
        # Native text/icon property lookups and pure-text position helper.
        for start, end in ((0x88D36C, 0x88D3A6), (0x88D54C, 0x88D582),
                           (0x88C75A, 0x88C776), (0x88C844, 0x88C86C),
                           (0x88C8FC, 0x88C914), (0x88C968, 0x88C970),
                           (0x88CC84, 0x88CD2C), (0xA98374, 0xA9840C)):
            self.u.mem_write(VIEW + start, ORIGINAL[start:end])
        self.u.reg_write(UC_ARM_REG_C1_C0_2, self.u.reg_read(UC_ARM_REG_C1_C0_2) | 0x00F00000)
        self.u.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
        self.u.mem_write(VIEW + 0x88C630, ORIGINAL[0x88C630:0x88C72C])
        self.u.mem_write(VIEW + 0x2F43F4, ORIGINAL[0x2F43F4:0x2F4420])
        widget_vtable = OBJECT + 0x9000
        for i in range(6):
            put32(self.u, POPUP + 0x1070 + 920*i, widget_vtable)
            put32(self.u, POPUP + 0x36A8 + 544*i, widget_vtable)
        put32(self.u, widget_vtable + 0x110, LIBOBJ + 0x11573F + 0x1000)
        put32(self.u, widget_vtable + 0x108, LIBOBJ + 0x11573F + 0x1000)
        for address in (VIEW + 0x862934, VIEW + 0x88CDC4, LIBOBJ + 0x11573E, LIBOBJ + 0x140FB8,
                        VIEW + 0x18E24C, VIEW + 0x18DFE0, VIEW + 0x18AAA8,
                        VIEW + 0x88C622, LIBOBJ + 0x11673E, VIEW + 0x186DB0,
                        VIEW + 0x18DA6C, VIEW + 0x8620E0, VIEW + 0x301D4E,
                        VIEW + 0x18BE58, VIEW + 0x1861A0):
            self.u.hook_add(UC_HOOK_CODE, self.native, begin=address, end=address)

        self.ctx = CAVE + CFG["DA_OFF_CTX"]
        self.assert_binding()
        # Exercise the C menu graph used by the actual SetRoot hook.
        root, vtable, children = 0x70028000, 0x70028100, 0x70028300
        self.u.mem_write(root, struct.pack("<3I", vtable, children, 6))
        self.call(CAVE + CFG["DA_OFF_PAY_SET"] + 1, OBJECT, root, self.ctx)
        tab = struct.unpack("<I", self.u.mem_read(root + 4, 4))[0]
        tab = struct.unpack("<I", self.u.mem_read(tab + 6 * 4, 4))[0]
        page = self.child(tab, 0)
        self.stock_row = self.child(page, 0)
        self.row = self.child(page, 1)
        self.shortcut_row = self.child(page, 2)
        assert self.shortcut_row == self.ctx + CFG["DA_SHORTCUT_ROW"]
        assert self.row == self.ctx + CFG["DA_SD_ROW"]
        assert self.word(self.row + 8) == 2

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

    def native(self, u, addr, _size, _user):
        a, b = (u.reg_read(reg) for reg in (UC_ARM_REG_R0, UC_ARM_REG_R1))
        result = 0
        if addr in (LIBOBJ + 0x140FB8, VIEW + 0x1861A0):
            self.open_requests.append((a, b))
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
        elif addr in (VIEW + 0x186DB0, VIEW + 0x18DA6C):
            result = OBJECT
        elif addr == VIEW + 0x8620E0:
            assert self.is_open
            put32(u, POPUP + 0x6490, 0)
            self.is_open = False
        elif addr == VIEW + 0x301D4E:
            self.events.append(("stock-confirm", a, b))
            result = 1
        elif addr in (VIEW + 0x18E24C, VIEW + 0x18DFE0, VIEW + 0x18AAA8,
                      VIEW + 0x88C622, LIBOBJ + 0x11673E):
            pass
        else:
            raise AssertionError(hex(addr))
        u.reg_write(UC_ARM_REG_R0, result)
        u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))

    def dispatch(self, call, a, b, c, e):
        if call == 5 and self.text(a) == RAW:
            assert b == 0
        if call == 217 and self.fds[a][0] == SD.rstrip("/"):
            if self.fds[a][1]:
                return 0
            records = bytearray()
            for name in self.files:
                if not name.startswith(SD):
                    continue
                leaf = name[len(SD):].encode()
                size = (20 + len(leaf) + 7) & ~7
                records.extend((struct.pack("<QqHB", 1, 0, size, 8) + leaf).ljust(size, b"\0"))
            assert len(records) <= c
            self.u.mem_write(b, bytes(records))
            self.fds[a][1] = 1
            return len(records)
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
        if call == 39:
            assert self.temporary_mount and self.text(a) == "/tmp/zvc-sd"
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
        assert self.u.reg_read(UC_ARM_REG_PC) == stop, f"did not return from {addr:#x}"

        return self.u.reg_read(UC_ARM_REG_R0)

    def word(self, address):
        return struct.unpack("<I", self.u.mem_read(address, 4))[0]

    def vcall(self, node, slot, *args):
        return self.call(self.word(self.word(node) + 4 * slot), node, *args)

    def enter(self, row=None):
        self.is_open = False
        self.popup_row = self.row if row is None else row
        before = len(self.open_requests)
        assert self.call(VIEW + 0x86292D, OBJECT, self.popup_row) == 1
        assert len(self.open_requests) == before
        assert self.is_open

    def label(self, index, *, needs_24=False, total=0):
        assert self.is_open
        # The native scan must see no child icon even when a label exists.
        assert self.call(VIEW + 0x88D54D, POPUP, index) == 0xFFFFFFFF
        self.call(VIEW + 0x88CC85, SCRATCH, POPUP, index)
        x = self.word(SCRATCH)
        assert x == 0x42780000  # Native 62.0f for mode 0.
        put32(self.u, LABEL + 0x4C, x)
        put32(self.u, POPUP + 0x6494, 1)  # Use native text property 35.
        marker = self.call(VIEW + 0x88D36D, POPUP, index)
        self.draw(marker)
        assert self.word(LABEL + 0x4C) == x
        expected = "LUT 格式过旧，需 24 项系数" if needs_24 else "从SD卡导入LUT"
        if total > 12:
            expected += f" (12/{total})"
        assert self.texts[POPUP + 0x60D8] == expected
        return self.texts[LABEL]

    def draw(self, resid):
        put32(self.u, SCRATCH, resid)
        self.call(VIEW + 0x88D99D, POPUP, LABEL, SCRATCH, stop=VIEW + 0x88D9A0)

    def select(self, index):
        assert self.is_open
        put32(self.u, OBJECT + 0x164, 2)
        row = self.popup_row
        result = self.call(VIEW + 0x3038EF, OBJECT, row, self.child(row, index),
                           stop=VIEW + 0x3038F2)
        assert result == 0 and not self.is_open and self.word(OBJECT + 0x164) == 1

    def cancel(self):
        # Run the real native close routine with widget calls stubbed.
        assert self.call(VIEW + 0x88C631, POPUP) == 1
        assert self.word(POPUP + 0x6490) == 0
        self.is_open = False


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
        self.assertEqual(cam.word(cam.row + 8), 2)
        self.assertEqual(cam.label(0), "未找到可导入的 24 项滤镜包")
        self.assertEqual(cam.label(1), "\u53d6\u6d88")
        cam.select(1)
        self.verify_untouched(cam)
        self.assertFalse(cam.mounted)

    def test_one_file_cancel_and_stock_label(self):
        cam = Camera(self.old, self.config, {"Update.bin": self.new})
        cam.enter()
        self.assertEqual(cam.word(cam.row + 8), 2)
        self.assertEqual(cam.label(0), "Update.bin")
        self.assertEqual(cam.label(1), "\u53d6\u6d88")
        cam.select(1)
        self.verify_untouched(cam)

        # The stock layout can use a different origin or an image column.
        stock_x, stock_resid = 0x431A0000, 0x0204E970
        put32(cam.u, LABEL + 0x4C, stock_x)
        cam.texts.clear()
        cam.draw(stock_resid)
        self.assertEqual(cam.word(LABEL + 0x4C), stock_x)
        self.assertEqual(cam.events[-1], ("native-label", LABEL, stock_resid))
        self.assertFalse(cam.texts)

    def test_scan_twelve_and_cancel(self):
        files = {"bad.bin": b"x" * len(self.new), "oversize.bin": self.new + b"x",
                 "ignored.txt": self.new}
        names = [f"Look-{index:02}.BIN" for index in range(15)]
        files.update({name: self.new for name in reversed(names)})
        cam = Camera(self.old, self.config, files, temporary_mount=True)
        cam.enter()
        self.assertEqual(cam.word(cam.row + 8), 12)
        self.assertEqual([cam.label(i, total=len(names)) for i in range(12)], names[:12])
        # Value renderer still sees the fixed SD left-label marker.
        cam.vcall(cam.row, 10, SCRATCH)
        cam.vcall(cam.word(SCRATCH), 32, 0, SCRATCH)
        self.assertEqual(cam.word(SCRATCH), 0x0204E959)
        # An ordinary setter invocation is insufficient to import.
        cam.vcall(cam.row, 47, 2)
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
                self.assertEqual(cam.label(0), "Update.bin")
                if bad is None:
                    del cam.files[SD + "Update.bin"]
                else:
                    cam.files[SD + "Update.bin"] = bad
                cam.select(0)
                self.verify_untouched(cam)

    def test_ok_hot_reload_and_restart(self):
        cam = Camera(self.old, self.config, {"Old.bin": self.old, "New.bin": self.new})
        self.assertEqual(cam.kernel.call("test_selected"), 1)
        grid_address = cam.kernel.symbols["boot_grids"]
        old_grid_bank = bytes(cam.kernel.u.mem_read(grid_address, 1620 * 10))
        cam.enter()
        self.assertEqual(cam.label(0), "New.bin")
        cam.select(0)
        self.assertEqual(cam.files[DEST], self.new)
        self.assertNotIn(TMP, cam.files)
        rename = cam.events.index(("rename", TMP, DEST))
        self.assertLess(cam.events.index(("fsync", TMP)), rename)
        sync = cam.events.index(("sync",))
        load = cam.events.index(("bridge", 0x7E5C, 2096))
        self.assertLess(rename, sync)
        self.assertLess(sync, load)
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
        cam.select(0)
        self.assertEqual(cam.files[DEST], bundle)
        self.assertEqual(cam.events.count(("bridge", 0x7E5C, 2096)), 2)
        cam.files[SD + "Full.bin"] = self.old
        cam.enter()
        cam.select(0)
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
        path = DATA + "last-sd-lut"
        cam = Camera(self.old, self.config, {"Old.bin": old_format, "Mixed.bin": mixed,
                                            "First.bin": self.old, "Second.bin": self.new})
        cam.enter()
        self.assertEqual([cam.label(i) for i in range(2)], ["First.bin", "Second.bin"])
        cam.select(1)
        self.assertEqual(cam.files[path], b"Second.bin")
        cam.enter()
        self.assertEqual([cam.label(i) for i in range(2)], ["First.bin", "Second.bin"])
        self.assertEqual(cam.word(cam.row + 0x18), 2)
        del cam.files[SD + "First.bin"]
        cam.select(0)
        self.assertEqual(cam.files[path], b"Second.bin")
        self.assertEqual(cam.files[DEST], self.new)
        restarted = Camera(self.new, cam.files[DATA + "zvc.cfg"],
                           {"First.bin": self.old, "Second.bin": self.new})
        restarted.files[path] = cam.files[path]
        restarted.enter()
        self.assertEqual(restarted.label(1), "Second.bin")
        self.assertEqual(restarted.word(restarted.row + 0x18), 2)
        item = restarted.child(restarted.row, 1)
        self.assertEqual(restarted.word(item + 0x24), 2)
        restarted.cancel()
        # Per-entry CRCs can give distinct content the same outer CRC.
        self.assertNotEqual(self.old, self.new)
        self.assertEqual(self.old[-4:], self.new[-4:])
        restarted.files[SD + "Second.bin"] = self.old
        restarted.enter()
        self.assertEqual(restarted.label(1), "Second.bin")
        self.assertEqual(restarted.word(restarted.child(restarted.row, 1) + 0x24), 1)

    def test_failed_reset_keeps_previous_bundle_and_settings(self):
        for fault in ("fail_config_sync", "fail_hot_commit"):
            with self.subTest(fault=fault):
                cam = Camera(self.old, self.config, {"Update.bin": self.new})
                setattr(cam, fault, True)
                cam.enter()
                cam.select(0)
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
        self.assertEqual([cam.label(i) for i in range(2)], ["Base.bin", name])
        self.assertTrue(any(offset > 2**32 for offset in cam.raw_offsets))
        cam.select(1)
        self.assertEqual(cam.files[DEST], self.new)
        self.assertFalse(cam.mounted)

    def test_full_scan_natural_top_twelve_on_both_backends(self):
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
                self.assertEqual(cam.word(cam.row + 8), 12)
                self.assertEqual([cam.label(i, total=len(names)) for i in range(12)], names[:12])

    def test_reload_failure_restores_disk_and_live_catalog(self):
        cam = Camera(self.old, self.config, {"Update.bin": self.new})
        old_output = cam.kernel.outputs()
        cam.fail_hot_load = True
        cam.enter()
        cam.select(0)
        self.assertEqual(cam.events.count(("rename", TMP, DEST)), 2)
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
        cam.select(0)
        self.assertEqual(cam.files[DEST], self.old)
        self.assertNotIn(TMP, cam.files)
        cam.fail_rename = False
        cam.enter()
        cam.select(0)
        self.assertEqual(cam.files[DEST], smaller)
        self.assertEqual(struct.unpack("<3I", cam.u.mem_read(cam.state + 12, 12)), (0, 0, 2))
        self.assertEqual(cam.files[DATA + "zvc.cfg"][8:40], bytes(32))


if __name__ == "__main__":
    unittest.main(verbosity=2)
