"""Run the freestanding LCD calibration core on ARM and check native LCD ABI."""
import math
import os
import random
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

from unicorn import UC_HOOK_CODE, UC_HOOK_INTR, UC_HOOK_MEM_WRITE
from unicorn.arm_const import (
    UC_ARM_REG_C1_C0_2, UC_ARM_REG_FPEXC, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_CPSR,
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4,
    UC_ARM_REG_R5, UC_ARM_REG_R7, UC_ARM_REG_SP,
)

from test_boot_arm import BOOT_BUILD, load_elf

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from arm_toolchain import arm_tool

BASE = 0x635C6000
RETURN = 0x71000000
PROFILE, TABLES, SETTINGS = 0x70001000, 0x70002000, 0x70003000
CONFIG = "/setting/zvc/lcd_cal.bin"
DIAGNOSTIC = "/setting/zvc/lcd_diag.log"
BOOT_LOG = "/setting/zvc/lcd_boot_restore.log"
WRITE_LOG = "/setting/zvc/lcd_write.log"
READY = SETTINGS + 0x100


class LcdCalibrationTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.runtime = cls.build_runtime(["-DZVC_FLIGHT_DIAG"] if BOOT_BUILD.name == "flight-diag" else [])
        cls.readonly_runtime = cls.build_runtime(["-DZVC_LCD_READONLY"])
        cls.write_trace_runtime = cls.build_runtime(["-DZVC_LCD_WRITE_TRACE"])

    @staticmethod
    def build_runtime(flags):
        with tempfile.TemporaryDirectory() as tmp:
            elf = Path(tmp) / "lcd-cal.elf"
            subprocess.run([str(arm_tool("gcc")), "-march=armv7-a", "-marm", "-Os",
                            "-mfpu=vfpv3", "-mfloat-abi=softfp", "-ffreestanding", "-fno-builtin",
                            "-nostdlib", "-static", "-Wl,-e,zvc_lcd_render", "-DZVC_SHARED_CRC",
                            "-ffunction-sections", "-fdata-sections", *flags,
                            str(HERE / "lcd_cal.c"), str(HERE / "lcd_cal_store.c"),
                            str(HERE / "lcd_cal_runtime.c"),
                            str(HERE / "pack_store.c"), "-o", str(elf)], check=True)
            nm = str(arm_tool("nm"))
            assert not subprocess.check_output([nm, "-u", str(elf)]).strip()
            symbols = {line.split()[-1]: int(line.split()[0], 16)
                           for line in subprocess.check_output([nm, str(elf)], text=True).splitlines()
                           if len(line.split()) == 3}
            # nm strips the Thumb bit. ELF function values preserve the
            # actual ARM/Thumb interworking used by the shipping preload.
            table = subprocess.check_output([str(arm_tool("readelf")), "-Ws", str(elf)], text=True)
            for line in table.splitlines():
                fields = line.split()
                if len(fields) == 8 and fields[3] == "FUNC":
                    symbols[fields[7]] = int(fields[1], 16)
            return elf.read_bytes(), symbols

    def setUp(self):
        self.load_runtime(self.runtime)

    def load_runtime(self, runtime):
        elf, self.symbols = runtime
        self.u, _ = load_elf(elf)
        self.u.mem_map(RETURN, 4096)
        self.u.reg_write(UC_ARM_REG_C1_C0_2, 0x00F00000)
        self.u.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
        self.files = {}
        self.fds = {}
        self.reject_rename = False
        self.phys = {}
        self.maps = {}
        self.devmem_flags = []
        self.map_protections = []
        self.synced_log = b""
        self.now_ms = 9900  # Exercise a deadline crossing a whole second.
        self.delays = []
        self.on_delay = None
        self.on_wait = None
        self.next_map = 0x72000000
        self.u.hook_add(UC_HOOK_INTR, self.syscall)

    def call(self, name, *args):
        self.u.reg_write(UC_ARM_REG_SP, 0x700FFFF0)
        self.u.reg_write(UC_ARM_REG_LR, RETURN)
        for reg, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2), args):
            self.u.reg_write(reg, value)
        self.u.emu_start(self.symbols.get(name, name), RETURN, count=1000000)
        self.assertEqual(self.u.reg_read(UC_ARM_REG_PC), RETURN)
        return self.u.reg_read(UC_ARM_REG_R0)

    def syscall(self, u, _number, _user):
        num, a, b, c = (u.reg_read(reg) for reg in
                        (UC_ARM_REG_R7, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2))

        def path(address):
            return bytes(u.mem_read(address, 80)).split(b"\0", 1)[0].decode()

        rc = 0
        if num == 263:
            self.assertEqual(a, 1)
            u.mem_write(b, struct.pack("<II", self.now_ms // 1000, self.now_ms % 1000 * 1000000))
        elif num == 5:
            name = path(a)
            if name == "/dev/mem":
                self.devmem_flags.append(b)
            if b & 0x200 or (b & 0x40 and name not in self.files):
                self.files[name] = b""
            if name in self.files or name in ("/setting/zvc", "/dev/mem"):
                rc = max(self.fds, default=2) + 1
                self.fds[rc] = (name, len(self.files.get(name, b"")) if b & 0x400 else 0)
            else:
                rc = -2
        elif num == 6:
            del self.fds[a]
        elif num == 3:
            name, offset = self.fds[a]
            data = self.files[name][offset:offset + c]
            if data:
                u.mem_write(b, data)
            rc = len(data)
            self.fds[a] = (name, offset + rc)
        elif num == 4:
            name, offset = self.fds[a]
            self.files[name] = self.files[name][:offset] + bytes(u.mem_read(b, c))
            self.fds[a] = (name, offset + c)
            rc = c
        elif num == 10:
            rc = 0 if self.files.pop(path(a), None) is not None else -2
        elif num == 38:
            if self.reject_rename:
                rc = -5
            else:
                self.files[path(b)] = self.files.pop(path(a))
        elif num == 192:
            fd = u.reg_read(UC_ARM_REG_R4)
            self.assertEqual(self.fds[fd][0], "/dev/mem")
            self.assertEqual(u.reg_read(UC_ARM_REG_R3), 1)
            self.map_protections.append(c)
            base = u.reg_read(UC_ARM_REG_R5) << 12
            rc = self.next_map
            self.next_map += 0x10000
            data = self.phys.get(base, bytes(b))
            u.mem_map(rc, b)
            u.mem_write(rc, data)
            self.maps[rc] = (base, c, data)
        elif num == 91:
            base, prot, prior = self.maps.pop(a)
            data = bytes(u.mem_read(a, b))
            if prot & 2:
                self.phys[base] = data
            else:
                self.assertEqual(data, prior)
            u.mem_unmap(a, b)
        elif num == 240:
            if b == 128:
                ns = struct.unpack("<II", u.mem_read(u.reg_read(UC_ARM_REG_R3), 8))[1]
                self.assertEqual(struct.unpack("<I", u.mem_read(a, 4))[0], c)
                if getattr(self, "on_wait", None):
                    rc = self.on_wait(ns // 1000000)
                else:
                    if ns == 500000000:
                        self.on_delay((0, ns))
                    else:
                        self.now_ms += ns // 1000000
                    rc = -110
            else:
                self.assertEqual((b, c), (129, 1))
        elif num == 162:
            delay = struct.unpack("<2I", u.mem_read(a, 8))
            self.delays.append(delay)
            if self.on_delay:
                self.on_delay(delay)
        else:
            self.assertEqual(num, 118)
            if self.fds[a][0] in (DIAGNOSTIC, BOOT_LOG):
                self.synced_log = self.files[self.fds[a][0]]
        u.reg_write(UC_ARM_REG_R0, rc & 0xFFFFFFFF)

    def render(self, profile):
        self.u.mem_write(PROFILE, struct.pack("8b", *profile))
        self.assertEqual(self.call("zvc_lcd_render", PROFILE, TABLES), 0)
        matrix = struct.unpack("<9h", self.u.mem_read(TABLES, 18))
        curve = struct.unpack("<99H", self.u.mem_read(TABLES + 18, 198))
        return matrix, [curve[i:i + 33] for i in (0, 33, 66)]

    def test_identity_and_extremes(self):
        matrix, curves = self.render([0] * 8)
        self.assertEqual(matrix, (512, 0, 0, 0, 512, 0, 0, 0, 512))
        self.assertEqual(curves, [tuple(range(0, 2048, 64)) + (2047,)] * 3)
        for flags in range(256):
            matrix, curves = self.render([30 if flags & (1 << i) else -30 for i in range(8)])
            self.assertTrue(all(-1024 <= value <= 1023 for value in matrix))
            self.assertEqual([sum(matrix[i:i + 3]) for i in (0, 3, 6)], [512] * 3)
            self.assertEqual([2 * matrix[i] + 5 * matrix[3 + i] + matrix[6 + i] for i in range(3)],
                             [1024, 2560, 512])
            for curve in curves:
                self.assertEqual((curve[0], curve[-1]), (0, 2047))
                self.assertEqual(tuple(sorted(curve)), curve)

    def test_gamma_matches_double_reference(self):
        self.u.reg_write(UC_ARM_REG_FPEXC, 0)
        self.u.reg_write(UC_ARM_REG_C1_C0_2, 0)
        rng = random.Random(40832)
        for step in range(-30, 31):
            p = [rng.randint(-30, 30) for _ in range(8)]
            p[4] = step
            _, curve = self.render(p)
            channels = (p[0] + p[1] + p[5], -p[1] + p[6], -2 * p[0] + 3 * p[1] + p[7])
            for point in range(33):
                x = min(point * 64, 2047) / 2047
                contrast = x + p[3] / 40 * x * (1 - x) * (2 * x - 1)
                gamma = math.pow(contrast, 1 + p[4] / 80)
                for c, gain in enumerate(channels):
                    expected = gamma + gain / 240 * gamma * (1 - gamma)
                    self.assertLessEqual(abs(curve[c][point] - expected * 2047), 0.50001)

    def test_independent_presets_sync_and_reset(self):
        original = b"\x01" + b"".join(bytes([i]) * 8 for i in range(6))
        self.u.mem_write(SETTINGS, original)
        self.assertEqual(self.call("zvc_lcd_preset", SETTINGS, 1, 3), 0)
        after = bytes(self.u.mem_read(SETTINGS, 49))
        self.assertEqual(after[:25] + after[33:], original[:25] + original[33:])
        self.assertEqual(self.call("zvc_lcd_sync", SETTINGS, 3), 0)
        self.assertEqual(self.u.mem_read(SETTINGS, 49), b"\x01" + after[25:33] * 6)
        self.assertEqual(self.call("zvc_lcd_preset", SETTINGS, 3, 6), 0)
        applied = bytes(self.u.mem_read(SETTINGS + 1, 48))
        self.assertEqual(applied, applied[:8] * 6)
        self.call("zvc_lcd_reset", SETTINGS)
        self.assertEqual(self.u.mem_read(SETTINGS, 49), b"\x01" + bytes(48))

    def test_file_roundtrip_and_recovery(self):
        saved = b"\x01" + b"".join(bytes([i]) * 8 for i in range(6)) + b"\x04"
        self.u.mem_write(SETTINGS, saved)
        self.assertEqual(self.call("zvc_lcd_save_file", SETTINGS), 0)
        raw = self.files[CONFIG]
        self.assertEqual(len(raw), 60)
        self.assertEqual(raw[:8], b"ZLCD\x02\x01\x04\x00")
        self.assertEqual(raw[-4:], struct.pack("<I", zlib.crc32(raw[:-4])))
        self.assertEqual(self.call("zvc_lcd_load_file", SETTINGS + 128), 0)
        self.assertEqual(self.u.mem_read(SETTINGS + 128, 50), saved)
        legacy = raw[:4] + b"\x01\x01\x00" + raw[7:-4]
        self.files[CONFIG] = legacy + struct.pack("<I", zlib.crc32(legacy))
        self.assertEqual(self.call("zvc_lcd_load_file", SETTINGS + 128), 0)
        self.assertEqual(self.u.mem_read(SETTINGS + 128, 50), saved[:-1] + b"\x02")
        self.files[CONFIG] = raw
        self.reject_rename = True
        self.call("zvc_lcd_reset", SETTINGS)
        self.assertNotEqual(self.call("zvc_lcd_save_file", SETTINGS), 0)
        self.assertEqual(self.files, {CONFIG: raw})
        invalid_param = raw[:8] + b"\x1f" + raw[9:-4]
        invalid_param += struct.pack("<I", zlib.crc32(invalid_param))
        for malformed in (raw[:-1], raw + b"x", raw[:-1] + bytes([raw[-1] ^ 1]), invalid_param, None):
            self.files = {CONFIG: malformed} if malformed is not None else {}
            self.u.mem_write(SETTINGS, saved)
            self.assertNotEqual(self.call("zvc_lcd_load_file", SETTINGS), 0)
            self.assertEqual(self.u.mem_read(SETTINGS, 50), bytes(49) + b"\x02")

    def prepare_lcd_memory(self):
        fixture = (Path(os.environ["ZVC_ARM_FIXTURES"]) / "av-cam.bin").read_bytes()
        for va in (0x63A5E000, 0x63A73000, 0x63A8A000):
            self.phys[va - 0x60000000] = fixture[va - BASE:va - BASE + 4096]
        ctrl = bytearray(0x5000)
        bank = bytearray([0xCD]) * 0x9000
        gates = bytearray(4096)
        gates[0xBC2] = 1
        matrix = struct.pack("<9H", 500, 12, 0, 0, 500, 12, 12, 0, 500)
        curve = struct.pack("<33H", *tuple(range(0, 2048, 64)), 2047)
        for matrix_addr, curve_addr in ((0x044BE75C, 0x044C0EEC), (0x044BCA1E, 0x044B93C0)):
            offset = matrix_addr - 0x044B9000
            bank[offset:offset + 18] = matrix
            for c in range(3):
                offset = curve_addr - 0x044B9000 + c * 0x50
                bank[offset:offset + 66] = curve
        self.phys.update({0x0441B000: bytes(ctrl), 0x044B9000: bytes(bank), 0x04522000: bytes(gates)})
        settings = b"\x01" + bytes(16) + struct.pack("8b", -10, 12, 3, 4, 5, 6, 7, 8) + bytes(24) + b"\x02"
        self.u.mem_write(SETTINGS, settings)
        return ctrl, bank, gates, settings

    def test_readonly_diagnostic_records_signatures_and_never_applies(self):
        self.load_runtime(self.readonly_runtime)
        self.prepare_lcd_memory()
        snapshot = self.phys.copy()
        self.assertEqual(self.call("zvc_lcd_refresh"), 0)
        self.assertEqual(self.call("zvc_lcd_preview", SETTINGS), 0)
        self.assertFalse(self.devmem_flags)
        self.assertEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        self.assertEqual(self.devmem_flags, [0x8000])
        self.assertEqual(self.map_protections, [1] * 7)
        self.assertEqual(self.phys, snapshot)
        self.assertEqual(set(self.files), {DIAGNOSTIC})
        self.assertEqual(self.files[DIAGNOSTIC], self.synced_log)
        self.assertEqual(self.synced_log.count(b"signature actual/expected"), 4)
        self.assertIn(b"CALIB_EN/SUB_EN/MTXA_OVR/045221C5 00000000 00000000 00000001", self.synced_log)
        self.assertIn(b"template ready/matrixR/LUT R0/R32 00000001", self.synced_log)
        self.assertTrue(self.synced_log.endswith(b"readonly complete\n"))
        self.assertFalse(self.maps or self.fds)

        self.phys[0x03A5E000] = bytes(4096)
        self.map_protections.clear()
        self.assertNotEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        self.assertEqual(self.map_protections, [1])
        self.assertIn(b"signature verification stopped", self.synced_log)
        self.assertNotIn(b"read control", self.synced_log)

    def test_dirty_transaction_writes_only_a_and_lut_and_restores_stock(self):
        self.u.reg_write(UC_ARM_REG_FPEXC, 0)
        self.u.reg_write(UC_ARM_REG_C1_C0_2, 0)
        ctrl, bank, gates, settings = self.prepare_lcd_memory()
        mode = 0x0441FD54 - 0x0441B000
        ctrl[mode] = 5
        self.phys[0x0441B000] = bytes(ctrl)
        self.assertNotEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        self.assertEqual(self.phys[0x044B9000], bank)
        self.assertEqual(self.phys[0x0441B000], ctrl)
        self.assertNotIn(CONFIG, self.files)
        ctrl[mode] = 3
        self.phys[0x0441B000] = bytes(ctrl)
        self.assertEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        self.assertEqual(self.phys[0x044B9000], bank)
        self.assertEqual(self.phys[0x0441B000], ctrl)
        self.assertIn(CONFIG, self.files)
        ctrl[mode] = 0
        self.phys[0x0441B000] = bytes(ctrl)
        self.assertEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        expected = bytearray(bank)
        m, curves = self.render((-10, 12, 3, 4, 5, 6, 7, 8))
        factory = struct.unpack_from("<9H", bank, 0x575c)
        matrix = tuple((factory[col * 3 + row] + m[3 * row + col] - (512 if row == col else 0)) & 2047
                       for col in range(3) for row in range(3))
        for matrix_addr, curve_addr in ((0x044BE75C, 0x044C0EEC), (0x044BCA1E, 0x044B93C0)):
            offset = matrix_addr - 0x044B9000
            expected[offset:offset + 18] = struct.pack("<9H", *matrix)
            for c in range(3):
                offset = curve_addr - 0x044B9000 + c * 0x50
                expected[offset:offset + 66] = struct.pack("<33H", *curves[c])
        self.assertEqual(self.phys[0x044B9000], expected)
        ctrl[0xB68] = 1
        self.assertEqual(self.phys[0x0441B000], ctrl)
        self.assertEqual([self.phys[0x04522000][offset] for offset in (0xF80, 0x87C, 0xBC2)],
                         [1, 1, 0])
        self.u.mem_write(SETTINGS, b"\x00" + settings[1:])
        self.assertNotEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        ctrl[0xB68] = 0
        self.phys[0x0441B000] = bytes(ctrl)
        self.on_delay = lambda delay: self.consume_lcd_dirty()
        self.assertEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        self.assertEqual(self.phys[0x044B9000], bank)
        self.assertEqual(self.phys[0x04522000], gates)
        self.assertFalse(self.maps)

    def consume_lcd_dirty(self):
        mm = next(address for address, (base, _, _) in self.maps.items() if base == 0x0441b000)
        self.assertEqual(self.u.mem_read(mm + 0xb68, 1), b"\x01")
        self.u.mem_write(mm + 0xb68, b"\x00")

    def test_boot_restore_reloads_saved_profile_and_waits_for_activation_and_idle(self):
        self.load_runtime(self.write_trace_runtime)
        ctrl, bank, gates, settings = self.prepare_lcd_memory()
        gates[0xf80], gates[0x87c], gates[0xbc2] = 1, 1, 0
        self.phys[0x04522000] = bytes(gates)

        def consume_display_request(delay):
            self.assertIn(delay, ((0, 80000000), (0, 160000000)))
            self.consume_lcd_dirty()

        self.on_delay = consume_display_request
        self.assertEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        self.assertIn(b"settle: repeated DIRTY stored", self.files[WRITE_LOG])
        self.assertIn(b"settle ms/flag/slot/mode/index/C5/match 000000f0 00000000", self.files[WRITE_LOG])
        saved = self.files[CONFIG]
        self.assertEqual(saved[5], 1)
        applied = self.phys[0x044B9000]
        self.assertNotEqual(applied, bank)
        self.assertNotIn(BOOT_LOG, self.files)

        self.load_runtime(self.write_trace_runtime)
        self.prepare_lcd_memory()
        self.files[CONFIG] = saved
        self.phys[0x04522000] = bytes(gates)
        ctrl[0xb68] = 1
        self.phys[0x0441b000] = bytes(ctrl)
        self.assertEqual(self.call("zvc_lcd_wants_boot_restore"), 1)

        watchdog_ticks = 0

        def panel_start(delay):
            nonlocal watchdog_ticks
            if delay == (0, 250000000):
                self.assertFalse(self.devmem_flags)
                self.u.mem_write(READY, struct.pack("<I", 1))
            elif delay == (1, 500000000):
                self.assertFalse(self.devmem_flags)
            elif delay == (0, 500000000):
                ctrl[0xb68] = 0
                self.phys[0x0441b000] = bytes(ctrl)
            elif delay in ((4, 0), (8, 0)):
                ctrl[0xb68] = 0
                self.phys[0x0441b000] = bytes(ctrl)
                self.phys[0x044B9000] = bytes(bank)
            elif delay == (2, 0):
                watchdog_ticks += 1
                if watchdog_ticks == 1:
                    self.assertEqual(self.phys[0x044B9000], applied)
                    ctrl[0xb68] = 0
                    self.phys[0x0441b000] = bytes(ctrl)
                    self.phys[0x044B9000] = bytes(bank)
                elif watchdog_ticks == 3:
                    self.u.emu_stop()

        self.on_delay = panel_start
        self.u.reg_write(UC_ARM_REG_SP, 0x700FFFF0)
        self.u.reg_write(UC_ARM_REG_R0, READY)
        self.u.emu_start(self.symbols["zvc_lcd_boot_restore"], RETURN, count=1000000)
        self.assertEqual(self.delays, [(0, 250000000), (1, 500000000),
                                       *((0, 80000000),) * 3, (0, 500000000),
                                       (0, 80000000), (0, 160000000), (4, 0),
                                       (0, 80000000), (0, 160000000), (8, 0),
                                       (0, 80000000), (0, 160000000), (2, 0), (2, 0), (2, 0)])
        self.assertEqual(self.phys[0x044B9000], applied)
        self.assertEqual(self.files[CONFIG], saved)
        boot_log = self.files[BOOT_LOG]
        self.assertIn(b"skip: control gate", boot_log)
        self.assertIn(b"settle ms/flag/slot/mode/index/C5/match 000000f0 00000001", boot_log)
        self.assertNotIn(b"repeat DIRTY", boot_log)
        self.assertTrue(boot_log.endswith(b"boot restore result 00000000\n"))
        monitor_log = self.files["/setting/zvc/lcd_monitor.log"]
        self.assertIn(b"display ready: syscall panel watchdog started", monitor_log)
        self.assertIn(b"panel overwrite repaired at brightness 00000002", monitor_log)

        self.u.mem_write(SETTINGS, b"\x00" + settings[1:])
        self.on_delay = None
        self.on_wait = None
        self.assertNotEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        self.assertIn(b"disable: wait for previous DIRTY", self.files[WRITE_LOG])
        self.assertEqual(self.files[CONFIG], saved)

        def consume_only_previous(delay):
            self.assertEqual(delay, (0, 80000000))
            self.consume_lcd_dirty()
            self.on_delay = None
        self.on_wait = None

        self.on_delay = consume_only_previous
        self.assertNotEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        self.assertIn(b"disable pending: keeping the previous switch state", self.files[WRITE_LOG])
        self.assertEqual(self.files[CONFIG], saved)

        self.on_delay = consume_display_request
        self.assertEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        self.assertEqual(self.files[CONFIG][5], 0)
        self.assertEqual(self.phys[0x044B9000], bank)

    def test_boot_restore_inactive_profile_or_missing_activation_never_maps(self):
        self.load_runtime(self.write_trace_runtime)
        self.assertEqual(self.call("zvc_lcd_wants_boot_restore"), 0)
        self.call("zvc_lcd_boot_restore", READY)
        self.assertEqual(len(self.delays), 120)
        self.assertFalse(self.devmem_flags or self.maps)
        self.assertNotIn(BOOT_LOG, self.files)
        self.assertIn(b"display binding timeout", self.files["/setting/zvc/lcd_monitor.log"])

    def test_write_trace_realtime_preview_and_cancel_without_saving(self):
        self.load_runtime(self.write_trace_runtime)
        _, stock, gates, _ = self.prepare_lcd_memory()
        gates[0xf80], gates[0x87c], gates[0xbc2] = 1, 1, 0
        self.phys[0x04522000] = bytes(gates)
        self.assertEqual(self.call("zvc_lcd_preview", SETTINGS), 0)
        self.assertNotEqual(self.phys[0x044B9000], stock)
        self.assertEqual(self.delays, [])
        self.assertEqual(self.files, {})
        self.on_delay = lambda delay: self.consume_lcd_dirty()
        self.assertEqual(self.call("zvc_lcd_refresh"), 0)
        self.assertEqual(self.phys[0x044B9000], stock)
        self.assertEqual(self.files, {})

        self.assertEqual(self.call("zvc_lcd_preview", SETTINGS), 0)
        control = bytearray(self.phys[0x0441B000])
        control[0xb68] = 0
        self.phys[0x0441B000] = bytes(control)
        self.u.mem_write(READY, struct.pack("<I", 1))

        def abandoned_preview(delay):
            if self.maps:
                self.consume_lcd_dirty()
            elif self.phys[0x044B9000] == stock:
                self.u.emu_stop()

        self.on_delay = abandoned_preview
        self.u.reg_write(UC_ARM_REG_SP, 0x700FFFF0)
        self.u.reg_write(UC_ARM_REG_R0, READY)
        self.u.emu_start(self.symbols["zvc_lcd_boot_restore"], RETURN, count=1000000)
        self.assertEqual(self.phys[0x044B9000], stock)
        self.assertNotIn(CONFIG, self.files)
        self.assertIn(b"abandoned preview restored", self.files["/setting/zvc/lcd_monitor.log"])

    def test_template_reload_does_not_compound_and_disable_restores_factory(self):
        self.load_runtime(self.write_trace_runtime)
        _, bank, gates, _ = self.prepare_lcd_memory()
        gates[0xf80], gates[0x87c], gates[0xbc2] = 1, 1, 0
        self.phys[0x04522000] = bytes(gates)
        source_matrix, slot_matrix = 0x3a1e, 0x575c
        source_curve, slot_curve = 0x3c0, 0x7eec
        struct.pack_into("<H", bank, source_matrix, 480)
        self.phys[0x044B9000] = bytes(bank)
        self.on_delay = lambda delay: self.consume_lcd_dirty()
        self.assertEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        applied = bytearray(self.phys[0x044B9000])
        self.assertNotEqual(applied[source_matrix:source_matrix + 18], bank[source_matrix:source_matrix + 18])
        self.assertNotEqual(applied[source_matrix:source_matrix + 18], applied[slot_matrix:slot_matrix + 18])
        applied[slot_matrix:slot_matrix + 18] = applied[source_matrix:source_matrix + 18]
        for channel in range(3):
            src, dst = source_curve + channel * 0x50, slot_curve + channel * 0x50
            applied[dst:dst + 66] = applied[src:src + 66]
        self.phys[0x044B9000] = bytes(applied)
        self.assertEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        self.assertEqual(self.phys[0x044B9000], applied)
        self.u.mem_write(SETTINGS, b"\0")
        self.assertEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        bank[slot_matrix:slot_matrix + 18] = bank[source_matrix:source_matrix + 18]
        self.assertEqual(self.phys[0x044B9000], bank)

    def test_observed_brightness_selects_profile_without_opening_calibration(self):
        self.load_runtime(self.write_trace_runtime)
        _, stock, gates, _ = self.prepare_lcd_memory()
        gates[0xf80], gates[0x87c], gates[0xbc2] = 1, 1, 0
        self.phys[0x04522000] = bytes(gates)
        self.assertEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        adjusted = self.phys[0x044B9000]
        self.assertNotEqual(adjusted, stock)

        self.on_delay = lambda delay: self.consume_lcd_dirty()
        self.call("zvc_lcd_observe_level", 1)
        self.assertEqual(self.phys[0x044B9000], stock)
        self.assertEqual(self.files[CONFIG][6], 1)
        self.call("zvc_lcd_observe_level", 2)
        self.assertEqual(self.phys[0x044B9000], adjusted)
        self.assertEqual(self.files[CONFIG][6], 2)

    def test_native_monitor_uses_live_brightness_at_boot_and_after_settings_change(self):
        self.load_runtime(self.write_trace_runtime)
        _, stock, gates, _ = self.prepare_lcd_memory()
        gates[0xf80], gates[0x87c], gates[0xbc2] = 1, 1, 0
        self.phys[0x04522000] = bytes(gates)
        self.assertEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        adjusted = self.phys[0x044B9000]
        saved = bytearray(self.files[CONFIG])
        saved[6] = 1  # The saved hint disagrees with the camera's current level.
        saved[56:] = struct.pack("<I", zlib.crc32(saved[:56]))

        self.load_runtime(self.write_trace_runtime)
        self.prepare_lcd_memory()
        self.files[CONFIG] = bytes(saved)
        self.phys[0x04522000] = bytes(gates)
        self.u.mem_write(READY, struct.pack("<I", 1))
        reader = READY + 4
        self.u.mem_write(reader, bytes.fromhex("1eff2fe1"))  # bx lr
        live_level = -22  # Model reply missing its requested parameter on the first poll.
        samples = []

        def native_level(u, address, size, data):
            u.reg_write(UC_ARM_REG_R0, live_level & 0xffffffff)

        def display_cycle(delay):
            nonlocal live_level
            if self.maps:
                mm = next(address for address, (base, _, _) in self.maps.items() if base == 0x0441b000)
                self.u.mem_write(mm + 0xb68, b"\x00")
            if delay == (0, 500000000) and not self.maps:
                if live_level < 0:
                    live_level = 2
                    return
                samples.append(self.phys[0x044B9000])
                live_level = 1 if len(samples) == 1 else 2
                if len(samples) == 3:
                    self.u.emu_stop()

        self.u.hook_add(UC_HOOK_CODE, native_level, begin=reader, end=reader)
        self.on_delay = display_cycle
        self.u.reg_write(UC_ARM_REG_SP, 0x700FFFF0)
        self.u.reg_write(UC_ARM_REG_R0, READY)
        self.u.reg_write(UC_ARM_REG_R1, reader)
        self.u.emu_start(self.symbols["zvc_lcd_monitor"], RETURN, count=1000000)
        self.assertEqual(samples, [adjusted, stock, adjusted])
        self.assertEqual(self.files[CONFIG][6], 2)
        log = self.files["/setting/zvc/lcd_monitor.log"]
        self.assertIn(b"brightness reader parameter missing ffffffea", log)
        self.assertIn(b"brightness reader recovered at level 00000002", log)
        self.assertIn(b"level changed old -> new 00000002 00000001", log)
        self.assertIn(b"level changed old -> new 00000001 00000002", log)

    def prepare_switch(self, observe=True):
        ctrl, bank, gates, _ = self.prepare_lcd_memory()
        # Match the reported selector state and template 6, with a distinct factory matrix.
        ctrl[0x4d50] = 6
        gates[0xf80], gates[0x87c], gates[0xbc2] = 1, 1, 0
        bank[0x6d24:0x6d36] = bank[0x3a1e:0x3a30]
        struct.pack_into("<H", bank, 0x6d24, 480)
        bank[0x724a:0x732c] = bank[0x3c0:0x4a2]
        self.phys.update({0x0441B000: bytes(ctrl), 0x044B9000: bytes(bank), 0x04522000: bytes(gates)})
        self.stock = self.panel = bytes(bank)
        self.pulses = []
        self.drop_next = False
        self.wake_during_pulse = False
        self.defer_panel = False
        self.in_flight = None
        self.writes = []

        def record_write(u, access, address, size, value, data):
            page = address & ~0xffff
            if page not in self.maps:
                return
            physical = self.maps[page][0] + address - page
            self.writes.append(physical)
            if physical == 0x0441BB68 and value == 1:
                tables = next(a for a, (base, _, _) in self.maps.items() if base == 0x044B9000)
                self.pulses.append(bytes(u.mem_read(tables, 0x9000)))
                if self.wake_during_pulse:
                    # Interleave the release store from a concurrent wake callback.
                    self.wake_during_pulse = False
                    u.mem_write(self.symbols["wake_refresh"], struct.pack("<I", 2))
                if self.defer_panel:
                    self.assertIsNone(self.in_flight, "new pulse before panel consumption")
                    self.in_flight = self.pulses[-1]
                elif not self.drop_next:
                    self.panel = self.pulses[-1]
                self.drop_next = False

        self.u.hook_add(UC_HOOK_MEM_WRITE, record_write, begin=0x72000000, end=0x7fffffff)
        self.u.mem_write(READY, struct.pack("<I", 1))
        self.u.mem_write(READY + 4, bytes.fromhex("0200a0e31eff2fe1"))  # mov r0,#2; bx lr
        if observe:
            self.call("zvc_lcd_observe_level", 2)

    def drain_dirty(self):
        ctrl = bytearray(self.phys[0x0441B000])
        ctrl[0xb68] = 0
        self.phys[0x0441B000] = bytes(ctrl)

    def switch(self, enabled, drop=False):
        self.u.mem_write(SETTINGS, bytes([enabled]))
        self.drop_next = drop
        self.delays.clear()
        self.on_delay = lambda delay: self.consume_lcd_dirty()
        before = len(self.pulses)
        self.assertEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        self.assertEqual(self.files[CONFIG][5], enabled)
        self.assertEqual(len(self.pulses), before + 1)
        # Only the pre-existing disable acknowledgement wait is allowed.
        self.assertEqual(self.delays, [] if enabled else [(0, 80000000)])
        self.drain_dirty()

    def monitor_ticks(self, count, advance=500):
        # First poll can fall anywhere relative to the commit. Startup sleep
        # is a harness boundary, not time spent after the simulated commit.
        self.now_ms += advance
        self.writes.clear()
        self.pulses.clear()

        def cycle(delay):
            nonlocal count
            if delay == (0, 500000000):
                self.assertFalse(self.maps)
                self.drain_dirty()
                count -= 1
                if count:
                    self.now_ms += 500
                if not count:
                    self.u.emu_stop()
            else:
                self.assertEqual(delay, (1, 500000000))  # monitor startup

        self.on_delay = cycle
        self.u.reg_write(UC_ARM_REG_SP, 0x700FFFF0)
        self.u.reg_write(UC_ARM_REG_R0, READY)
        self.u.reg_write(UC_ARM_REG_R1, READY + 4)
        self.u.emu_start(self.symbols["zvc_lcd_monitor"], RETURN, count=1000000)
        self.assertEqual(count, 0)

    def assert_repeat(self, expected):
        self.monitor_ticks(3)
        self.assertEqual(self.writes, [0x0441BB68])
        self.assertTrue(self.pulses == [expected] and self.panel == expected)

    def test_cancel_disabled_preview_lost_or_partial_first_restore(self):
        for matrix_only in (False, True):
            with self.subTest(matrix_only=matrix_only):
                self.load_runtime(self.runtime)
                self.prepare_switch()
                self.switch(1)
                self.switch(0)
                self.assert_repeat(self.stock)
                saved = self.files[CONFIG]
                self.call("zvc_lcd_set_editing", 1)
                self.u.mem_write(SETTINGS, bytes([1]))
                self.assertEqual(self.call("zvc_lcd_preview", SETTINGS), 0)
                self.drain_dirty()
                preview = self.panel
                self.assertNotEqual(preview[0x575c:0x576e], self.stock[0x575c:0x576e])
                self.assertNotEqual(preview[0x7eec:0x7f2e], self.stock[0x7eec:0x7f2e])
                self.monitor_ticks(2)
                self.assertEqual(self.writes, [0x0441BB68])
                self.assertTrue(self.pulses == [preview])
                self.on_delay = lambda delay: self.consume_lcd_dirty()
                self.drop_next = True
                self.assertEqual(self.call("zvc_lcd_refresh"), 0)
                if matrix_only:
                    mixed = bytearray(preview)
                    mixed[0x575c:0x576e] = self.stock[0x575c:0x576e]
                    self.panel = bytes(mixed)
                self.assertEqual(self.phys[0x044B9000], self.stock)
                # CANCEL precedes LV_EXT; the worker must not consume the
                # ticket while the view still owns the editing flag.
                self.monitor_ticks(1, advance=199)
                self.call("zvc_lcd_set_editing", 0)
                self.monitor_ticks(1, advance=0)
                self.assertFalse(self.writes)
                self.assertNotEqual(self.panel[0x7eec:0x7f2e], self.stock[0x7eec:0x7f2e])
                self.assert_repeat(self.stock)
                self.assertEqual(self.files[CONFIG], saved)
                if BOOT_BUILD.name == "flight-diag":
                    log = self.files["/setting/zvc/flight.log"]
                    self.assertIn(b" LCD_AP 00000005 00000000 00000004 ", log)
                    self.assertEqual(log.count(b" LCD_RPT 00000004 "), 1)
                    self.assertNotIn(b" LCD_RPT 00000003 ", log)

    def test_cancel_after_slider_already_reached_neutral(self):
        self.prepare_switch()
        self.call("zvc_lcd_set_editing", 1)
        self.assertEqual(self.call("zvc_lcd_preview", SETTINGS), 0)
        self.drain_dirty()
        self.u.mem_write(SETTINGS + 17, bytes(8))
        self.drop_next = True
        self.on_delay = lambda delay: self.consume_lcd_dirty()
        self.assertEqual(self.call("zvc_lcd_preview", SETTINGS), 0)
        self.monitor_ticks(2)
        self.assertFalse(self.writes)
        self.assertEqual(self.call("zvc_lcd_refresh"), 0)
        self.monitor_ticks(1)
        self.assertFalse(self.writes)
        self.call("zvc_lcd_set_editing", 0)
        self.assert_repeat(self.stock)

    def test_level_neutral_then_custom_repeats(self):
        self.prepare_switch()
        self.switch(1)
        adjusted = self.panel
        for level, expected in ((1, self.stock), (2, adjusted)):
            self.u.mem_write(READY + 4, bytes([level]))
            self.u.ctl_remove_cache(READY + 4, READY + 12)
            self.drop_next = True
            self.on_delay = lambda delay: self.consume_lcd_dirty()
            self.call("zvc_lcd_observe_level", level)
            self.drain_dirty()
            self.assertEqual(self.files[CONFIG][5:7], bytes([1, level]))
            self.assertTrue(self.phys[0x044B9000] == expected and self.panel != expected)
            self.assert_repeat(expected)

    def test_boot_restore_ticket_survives_monitor_handoff(self):
        self.prepare_switch()
        self.switch(1)
        saved, adjusted = self.files[CONFIG], self.panel
        self.load_runtime(self.runtime)
        self.prepare_switch(observe=False)
        self.files[CONFIG] = saved
        self.drop_next = True

        def boot_cycle(delay):
            if delay == (4, 0):
                self.drain_dirty()
                self.u.emu_stop()
            else:
                self.assertEqual(delay, (1, 500000000))

        self.on_delay = boot_cycle
        self.u.reg_write(UC_ARM_REG_SP, 0x700FFFF0)
        self.u.reg_write(UC_ARM_REG_R0, READY)
        self.u.emu_start(self.symbols["zvc_lcd_boot_restore"], RETURN, count=1000000)
        self.assertTrue(self.pulses == [adjusted] and self.panel == self.stock)
        self.assert_repeat(adjusted)

    def test_watchdog_repair_repeats_only_dirty(self):
        self.prepare_switch()
        self.switch(1)
        adjusted = self.panel
        self.assert_repeat(adjusted)
        self.panel = self.phys[0x044B9000] = self.stock
        self.drop_next = True
        self.monitor_ticks(8)
        self.assertTrue(self.pulses == [adjusted] and self.panel == self.stock)
        self.assert_repeat(adjusted)
        if BOOT_BUILD.name == "flight-diag":
            self.assertIn(b" LCD_AP 00000007 ", self.files["/setting/zvc/flight.log"])

    def test_failed_save_repeats_rollback_only(self):
        self.prepare_switch()
        self.switch(1)
        adjusted = self.panel
        self.reject_rename = True
        self.u.mem_write(SETTINGS, bytes([0]))
        self.assertNotEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        self.drain_dirty()
        self.assertEqual(self.files[CONFIG][5], 1)
        self.panel = self.stock
        self.assert_repeat(adjusted)
        if BOOT_BUILD.name == "flight-diag":
            self.assertIn(b" LCD_AP 00000009 ", self.files["/setting/zvc/flight.log"])

    def live(self, level):
        self.u.mem_write(READY + 4, bytes([level]))
        self.u.ctl_remove_cache(READY + 4, READY + 12)

    def preview(self, level, value):
        self.u.mem_write(SETTINGS + 49, bytes([level]))
        self.u.mem_write(SETTINGS + 1 + level * 8, struct.pack("8b", *value))
        self.assertEqual(self.call("zvc_lcd_preview", SETTINGS), 0)
        self.drain_dirty()

    def window(self, event=None, duration=620):
        # Advance a real monitor invocation through relative FUTEX waits.
        start = self.now_ms
        self.writes.clear()
        self.pulses.clear()
        self.waits = []
        self.on_delay = lambda d: self.assertEqual(d, (1, 500000000))

        def wait(ms):
            now = self.now_ms - start
            self.waits.append((now, ms))
            self.assertFalse(self.maps)
            self.drain_dirty()
            if now + ms > duration:
                self.u.emu_stop()
                return -110
            if event:
                event(now, now + ms)
            self.now_ms += ms
            return -110

        self.on_wait = wait
        self.u.reg_write(UC_ARM_REG_SP, 0x700efff0)
        self.u.reg_write(UC_ARM_REG_R0, READY)
        self.u.reg_write(UC_ARM_REG_R1, READY + 4)
        self.u.emu_start(self.symbols["zvc_lcd_monitor"], RETURN, count=3000000)
        self.assertTrue(self.waits and sum(d for _, d in self.waits) > duration)
        self.on_wait = None

    def test_delayed_native_preview_overwrites(self):
        for delay in (30, 80, 150, 300):
            for part in ("work", "source", "index", "mixed", "half_source"):
                with self.subTest(delay=delay, part=part):
                    self.load_runtime(self.runtime)
                    self.prepare_switch()
                    self.call("zvc_lcd_set_editing", 1)
                    self.live(3)
                    self.preview(3, (22, -16, 10, 4, -2, 2, -2, -2))
                    expected = self.panel

                    def replace(begin, end):
                        if not begin < delay <= end:
                            return
                        bank = bytearray(self.phys[0x044B9000])
                        if part == "index":
                            ctrl = bytearray(self.phys[0x0441B000])
                            ctrl[0x4d50] = 0
                            self.phys[0x0441B000] = bytes(ctrl)
                        elif part in ("source", "half_source"):
                            bank[0x6d24:0x6d36] = self.stock[0x6d24:0x6d36]
                            if part == "source":
                                bank[0x724a:0x732c] = self.stock[0x724a:0x732c]
                        else:
                            bank[0x575c:0x576e] = self.stock[0x575c:0x576e]
                            if part == "work":
                                bank[0x7eec:0x7fce] = self.stock[0x7eec:0x7fce]
                        self.phys[0x044B9000] = self.panel = bytes(bank)

                    self.window(replace)
                    self.assertEqual(self.waits[0], (0, 100))
                    self.assertEqual(self.writes.count(0x044BE75C), 1)
                    self.assertEqual(self.writes.count(0x0441BB68), 2)
                    # The panel consumes Slot 0. The retired template is
                    # restored in DDR after publishing the new index.
                    bank = self.phys[0x044B9000]
                    self.assertEqual(self.panel[0x575c:0x576e], bank[0x575c:0x576e])
                    self.assertEqual(self.panel[0x7eec:0x7fce], bank[0x7eec:0x7fce])
                    if part != "index":
                        self.assertTrue(self.panel == expected)
                        self.assertTrue(bank == expected)
                    else:
                        self.assertEqual(bank[0x6d24:0x6d36], self.stock[0x6d24:0x6d36])
                        self.assertEqual(self.panel[0x3a1e:0x3a30], self.panel[0x575c:0x576e])
                    if BOOT_BUILD.name == "flight-diag":
                        log = self.files["/setting/zvc/flight.log"]
                        for tag in (b" LCD_SEL ", b" LCD_DIFF ", b" LCD_FIX "):
                            self.assertIn(tag, log)

    def test_partial_panel_and_same_level_slider_coalesce(self):
        self.prepare_switch()
        self.call("zvc_lcd_set_editing", 1)
        for value in range(5, 20):
            self.preview(2, (value, -12, 3, 4, -2, 2, -2, -2))
            self.now_ms += 12
        target = self.panel
        mixed = bytearray(target)
        mixed[0x7eec:0x7fce] = self.stock[0x7eec:0x7fce]
        self.panel = bytes(mixed)
        self.assertTrue(self.panel != target)
        self.window()
        self.assertEqual(self.writes, [0x0441BB68])
        self.assertTrue(self.panel == target)

    def test_latest_preview_while_locked_and_live_model_lags(self):
        self.prepare_switch()
        self.call("zvc_lcd_set_editing", 1)
        for level in (2, 1, 2, 3):
            self.preview(level, (10+level, 9, 5, 2, 1, 1, 1, 1))
            self.now_ms += 30
        self.live(3)
        self.u.mem_write(self.symbols["apply_lock"], struct.pack("<I", 1))
        self.u.mem_write(SETTINGS + 49, bytes([2]))
        self.u.mem_write(SETTINGS + 17, bytes([28]))
        self.assertEqual(self.call("zvc_lcd_preview", SETTINGS), 0xfffffff0)
        self.u.mem_write(self.symbols["apply_lock"], bytes(4))
        old = self.panel

        def model(begin, end):
            if begin < 150 <= end:
                self.assertFalse(self.writes)
                self.live(2)

        self.window(model)
        self.assertTrue(old != self.panel)
        self.assertEqual(self.writes.count(0x044BE75C), 1)
        self.assertEqual(self.writes.count(0x0441BB68), 2)
        target = self.panel
        self.preview(2, (28, 9, 5, 2, 1, 1, 1, 1))
        self.assertTrue(self.panel == target)

    def test_exit_backlight_finishes_after_cancel(self):
        self.prepare_switch()
        self.switch(1)
        target = self.panel
        self.call("zvc_lcd_set_editing", 1)
        self.live(3)
        self.preview(3, (22, 8, 5, -7, 2, 2, 2, 2))
        self.assertEqual(self.call("zvc_lcd_refresh"), 0)
        self.drain_dirty()
        self.call("zvc_lcd_set_editing", 0)
        self.panel = self.phys[0x044B9000] = self.stock
        self.monitor_ticks(1)
        self.assertFalse(self.writes)
        self.assertEqual(self.files[CONFIG][6], 2)
        self.live(2)
        self.monitor_ticks(3)
        self.assertTrue(self.panel == target)
        self.assertEqual(self.writes.count(0x044BE75C), 1)
        self.assertEqual(self.writes.count(0x0441BB68), 2)

    def test_preview_wakes_sleeping_monitor_and_supersedes_inflight_repair(self):
        self.prepare_switch()
        self.call("zvc_lcd_set_editing", 1)
        u = self.u
        self.on_delay = lambda d: self.assertEqual(d, (1, 500000000))
        waits = []
        def wait(ms):
            waits.append(ms)
            if len(waits) == 1:
                u.emu_stop()
                return 0
            self.drain_dirty()
            if self.now_ms >= 10600:
                u.emu_stop()
            self.now_ms += ms
            return -110

        self.on_wait = wait
        u.reg_write(UC_ARM_REG_SP, 0x700efff0)
        u.reg_write(UC_ARM_REG_R0, READY)
        u.reg_write(UC_ARM_REG_R1, READY + 4)
        u.emu_start(self.symbols["zvc_lcd_monitor"], RETURN, count=1000000)
        self.assertEqual(waits, [500])
        def resume(context):
            u.context_restore(context)
            pc = u.reg_read(UC_ARM_REG_PC)
            u.emu_start(pc | ((u.reg_read(UC_ARM_REG_CPSR) >> 5) & 1), RETURN, count=3000000)

        sleeping = u.context_save()
        self.now_ms += 20
        self.preview(2, (15, 2, 3, 4, 5, 6, 7, 8))
        self.phys[0x044B9000] = self.stock
        # Preempt the monitor with the UI while it owns apply_lock and is
        # halfway through staging the old repair. No old DIRTY may escape.
        def interrupt(uc, access, addr, size, val, user):
            if (addr & 0xffff) == 0x575e:
                uc.emu_stop()
        h = u.hook_add(UC_HOOK_MEM_WRITE, interrupt, begin=0x72000000, end=0x7fffffff)
        resume(sleeping)
        u.hook_del(h)
        self.assertEqual(waits, [500, 100])
        repairing = u.context_save()
        old = self.panel
        self.u.mem_write(SETTINGS + 17, bytes([25]))
        self.assertEqual(self.call("zvc_lcd_preview", SETTINGS), 0xfffffff0)
        self.pulses.clear()
        resume(repairing)
        self.assertEqual(len(self.pulses), 2)
        self.assertTrue(self.pulses[0] == self.pulses[1] != old)
        self.assertFalse(self.maps)
        self.assertIn(10400, [9920 + sum(waits[1:i]) for i in range(2, len(waits)+1)])

    def test_zero_profile_then_cancel_other_level(self):
        self.prepare_switch()
        self.call("zvc_lcd_set_editing", 1)
        self.preview(2, (22, 9, 5, 2, 1, 1, 1, 1))
        self.live(1)
        self.preview(1, (0,) * 8)
        self.assertTrue(self.panel == self.stock)
        self.window()
        self.assertEqual(self.writes, [0x0441BB68])
        self.live(3)
        self.preview(3, (19, 8, 5, 2, 1, 1, 1, 1))
        self.assertTrue(self.panel != self.stock)
        self.call("zvc_lcd_stop_preview")
        self.live(2)
        self.on_delay = lambda d: self.consume_lcd_dirty()
        self.assertEqual(self.call("zvc_lcd_refresh"), 0)
        self.call("zvc_lcd_set_editing", 0)
        self.assert_repeat(self.stock)

    def test_switch_monotonic_gate_and_delayed_panel(self):
        self.prepare_switch()
        for enabled in (1, 0):
            self.defer_panel = True
            self.switch(enabled)
            start = self.now_ms
            expected = self.phys[0x044B9000]
            self.assertEqual(self.in_flight, expected)
            self.assertNotEqual(self.panel, expected)
            self.assertEqual(self.phys[0x0441B000][0xb68], 0)
            # DDR and DIRTY have settled. The panel still has the old colors.
            for elapsed in (1, 10, 199):
                self.now_ms = start + elapsed
                self.monitor_ticks(1, advance=0)
                self.assertFalse(self.writes)
                self.assertNotEqual(self.panel, expected)
            # Simulate a lost first request. Only the repeated pulse reaches the panel.
            self.in_flight = None
            self.defer_panel = False
            self.now_ms = start + 200
            self.monitor_ticks(3, advance=0)
            self.assertEqual(self.writes, [0x0441BB68])
            self.assertEqual(self.panel, expected)
            self.assertEqual(self.pulses, [expected])
        if BOOT_BUILD.name == "flight-diag":
            log = self.files["/setting/zvc/flight.log"]
            self.assertEqual(log.count(b" LCD_RPT "), 2)
            self.assertEqual(log.count(b" LCD_SKIP 00000001 "), 6)
            self.assertIn(b" LCD_AP 00000001 ", log)

    def test_switch_wraparound_and_controller_identity(self):
        self.prepare_switch()
        self.now_ms = (1 << 32) - 100
        self.switch(1)
        self.monitor_ticks(1, advance=199)
        self.assertFalse(self.writes)
        self.monitor_ticks(1, advance=1)
        self.assertEqual(self.writes, [0x0441BB68])
        for base, offset in ((0x0441B000, 0x4d50), (0x04522000, 0x87c)):
            self.switch(0)
            original = self.phys[base]
            changed = bytearray(original)
            changed[offset] ^= 1
            self.phys[base] = bytes(changed)
            self.monitor_ticks(1)
            self.assertFalse(self.writes)
            self.phys[base] = original
            self.monitor_ticks(2)
            self.assertEqual(self.writes, [0x0441BB68])
            self.switch(1)

    def test_switch_page_reentry_and_native_replacements(self):
        self.prepare_switch()
        self.switch(1)
        adjusted = self.panel
        self.writes.clear()
        for _ in range(3):
            self.assertEqual(self.call("zvc_lcd_refresh"), 0)
        self.assertFalse(self.writes)
        self.monitor_ticks(2)
        self.assertEqual(self.writes, [0x0441BB68])
        for offsets in ((0x575c, 0x7eec), (0x6d24, 0x724a)):
            bank = bytearray(adjusted)
            for offset, length in zip(offsets, (18, 226)):
                bank[offset:offset + length] = self.stock[offset:offset + length]
            self.phys[0x044B9000] = bytes(bank)
            self.writes.clear()
            self.assertEqual(self.call("zvc_lcd_refresh"), 0)
            self.assertIn(0x0441BB68, self.writes)
            self.assertEqual(self.phys[0x044B9000], adjusted)
            self.drain_dirty()
            self.assert_repeat(adjusted)
        self.call("zvc_lcd_set_editing", 1)
        self.u.mem_write(SETTINGS + 17, bytes([3]))
        self.assertEqual(self.call("zvc_lcd_preview", SETTINGS), 0)
        self.assertNotEqual(self.panel, adjusted)
        self.drain_dirty()
        self.assertEqual(self.call("zvc_lcd_refresh"), 0)
        self.assertEqual(self.panel, adjusted)

    def test_switch_replacement_restarts_deadline_and_checks_live_level(self):
        self.prepare_switch()
        self.switch(1)
        self.now_ms += 120
        self.switch(0)
        self.now_ms += 70
        self.switch(1, drop=True)
        self.monitor_ticks(1, advance=10)
        self.assertFalse(self.writes)
        self.monitor_ticks(2)
        self.assertEqual(self.writes, [0x0441BB68])
        self.switch(0)
        self.u.mem_write(READY + 4, bytes.fromhex("0100a0e31eff2fe1"))
        self.u.ctl_remove_cache(READY + 4, READY + 12)
        self.monitor_ticks(2)
        self.assertFalse(self.writes)

    def test_switch_lost_disable_repeats_only_dirty(self):
        self.prepare_switch()
        self.switch(1)
        adjusted = self.panel
        self.assertNotEqual(adjusted, self.stock)
        self.switch(0)
        self.switch(1)
        self.assertEqual(self.panel, adjusted)
        self.switch(0, drop=True)
        self.assertEqual(self.panel, adjusted)
        self.assertEqual(self.phys[0x044B9000], self.stock)
        saved = self.files[CONFIG]
        self.monitor_ticks(5)
        self.assertEqual(self.writes, [0x0441BB68])
        self.assertEqual(self.pulses, [self.stock])
        self.assertEqual(self.panel, self.stock)
        self.assertEqual(self.files[CONFIG], saved)
        self.switch(1)
        self.assertEqual(self.panel, adjusted)
        self.switch(0)
        self.assertEqual(self.panel, self.stock)

    def test_switch_latest_commit_wins_over_wake_and_pending_refresh(self):
        self.prepare_switch()
        self.switch(1)
        adjusted = self.panel
        self.switch(0)
        self.switch(1, drop=True)
        self.monitor_ticks(3)
        self.assertEqual(self.pulses, [adjusted])
        self.assertEqual(self.panel, adjusted)
        self.call("zvc_lcd_note_view_open", 0xA0)
        self.call("zvc_lcd_note_view_open", 0xC3)
        self.switch(0, drop=True)
        self.monitor_ticks(3)
        self.assertEqual(self.pulses, [self.stock])
        self.assertEqual(self.writes, [0x0441BB68])
        self.assertEqual(self.panel, self.stock)

    def test_switch_busy_then_idle_and_stale_slot(self):
        self.prepare_switch()
        self.switch(1)
        self.switch(0, drop=True)
        ctrl = bytearray(self.phys[0x0441B000])
        ctrl[0xb68] = 1
        self.phys[0x0441B000] = bytes(ctrl)
        self.monitor_ticks(1)
        self.assertFalse(self.writes)
        self.monitor_ticks(2)
        self.assertEqual(self.writes, [0x0441BB68])
        self.switch(1)
        self.switch(0)
        foreign = bytearray(self.stock)
        foreign[0x575c] ^= 1
        self.phys[0x044B9000] = bytes(foreign)
        self.monitor_ticks(5)
        self.assertFalse(self.writes)
        self.assertEqual(self.phys[0x044B9000], foreign)

    def test_switch_preview_and_expired_retry_do_not_publish(self):
        self.prepare_switch()
        self.switch(1)
        self.switch(0)
        self.call("zvc_lcd_set_editing", 1)
        self.monitor_ticks(1)
        self.assertFalse(self.writes)
        self.u.mem_write(SETTINGS, bytes([1]))
        self.assertEqual(self.call("zvc_lcd_preview", SETTINGS), 0)
        self.drain_dirty()
        adjusted = self.panel
        self.monitor_ticks(3)
        self.assertEqual(self.writes, [0x0441BB68])
        self.assertTrue(self.pulses == [adjusted] and adjusted != self.stock)
        self.call("zvc_lcd_set_editing", 0)
        self.switch(1)
        self.switch(0)
        ctrl = bytearray(self.phys[0x0441B000])
        ctrl[0xb6c] = 1  # A different slot is pending.
        self.phys[0x0441B000] = bytes(ctrl)
        self.monitor_ticks(5)
        self.assertFalse(self.writes)
        ctrl[0xb6c] = 0
        self.phys[0x0441B000] = bytes(ctrl)
        self.monitor_ticks(2)
        self.assertFalse(self.writes)

    def test_switch_wake_during_refresh_preserves_new_pair(self):
        self.prepare_switch()
        self.switch(1)
        adjusted = self.panel
        self.call("zvc_lcd_note_view_open", 0xA0)
        self.call("zvc_lcd_note_view_open", 0xC3)
        self.wake_during_pulse = True
        self.monitor_ticks(5)
        # Interrupted first wake, two full restores for the new wake, one
        # guarded pulse for the final generation only.
        self.assertEqual(len(self.pulses), 4)
        self.assertEqual(self.writes[-2:], [0x0441BB68, 0x0441BB68])
        self.assertTrue(all(table == adjusted for table in self.pulses))

    def test_switch_source_replaced_after_copy_to_slot(self):
        self.prepare_switch()
        self.switch(1)
        # Native code copied our source to Slot 0, then restored the source alone.
        bank = bytearray(self.stock)
        bank[0x575c:0x576e] = self.panel[0x6d24:0x6d36]
        for c in range(3):
            dst, src = 0x7eec + c * 0x50, 0x724a + c * 0x50
            bank[dst:dst + 66] = self.panel[src:src + 66]
        self.phys[0x044B9000] = bytes(bank)
        self.switch(0)
        expected = bytearray(self.stock)
        expected[0x575c:0x576e] = self.stock[0x6d24:0x6d36]
        self.assertTrue(self.panel == expected, "calibrated source became the factory baseline")

    def test_wake_from_sleep_reapplies_calibration(self):
        self.load_runtime(self.write_trace_runtime)
        _, _, gates, _ = self.prepare_lcd_memory()
        gates[0xf80], gates[0x87c], gates[0xbc2] = 1, 1, 0
        self.phys[0x04522000] = bytes(gates)
        self.assertEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        # Clear DIRTY while leaving DDR tables intact (simulates panel reset across 0xA0 sleep).
        ctrl = bytearray(self.phys[0x0441B000])
        ctrl[0xb68] = 0
        self.phys[0x0441B000] = bytes(ctrl)
        self.call("zvc_lcd_note_view_open", 0xA0)
        self.call("zvc_lcd_note_view_open", 0xC3)

        self.u.mem_write(READY, struct.pack("<I", 1))
        reader = READY + 4
        self.u.mem_write(reader, bytes.fromhex("1eff2fe1"))  # bx lr
        ticks = 0

        def native_level(u, address, size, data):
            u.reg_write(UC_ARM_REG_R0, 2)

        def display_cycle(delay):
            nonlocal ticks
            self.assertFalse(self.maps)
            if delay == (0, 500000000):
                ticks += 1
                # Keep the first wake request busy for a poll, then consume it.
                if ticks >= 2:
                    self.drain_dirty()
                if ticks == 4:
                    self.u.emu_stop()

        self.u.hook_add(UC_HOOK_CODE, native_level, begin=reader, end=reader)
        self.on_delay = display_cycle
        self.u.reg_write(UC_ARM_REG_SP, 0x700FFFF0)
        self.u.reg_write(UC_ARM_REG_R0, READY)
        self.u.reg_write(UC_ARM_REG_R1, reader)
        self.u.emu_start(self.symbols["zvc_lcd_monitor"], RETURN, count=1000000)
        log = self.files["/setting/zvc/lcd_monitor.log"]
        self.assertEqual(log.count(b"wake display refresh applied at brightness 00000002"), 2)

    def test_stock_lut_writer_reads_packed_channels(self):
        fixture = Path(os.environ["ZVC_ARM_FIXTURES"]) / "av-cam.bin"
        writer = 0x63DCE062
        start = writer - BASE
        image = fixture.read_bytes()
        self.u.mem_map(writer & ~4095, 4096)
        self.u.mem_write(writer, image[start:start + 44])
        calls = {address: [] for address in (0x63A5ADF0, 0x63A5AE24, 0x63A5AE5C)}
        self.u.mem_map(0x63A5A000, 4096)

        def record(u, address, _size, _user):
            calls[address].append((u.reg_read(UC_ARM_REG_R0), u.reg_read(UC_ARM_REG_R1)))
            u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))

        for addr in calls:
            self.u.hook_add(UC_HOOK_CODE, record, begin=addr, end=addr)
        self.u.mem_write(TABLES, struct.pack("<99H", *range(99)))
        self.call(writer | 1, TABLES)
        for c, values in enumerate(calls.values()):
            self.assertEqual(values, [(point, c * 33 + point) for point in range(33)])

    def test_stock_slot_zero_readers_use_the_runtime_table_addresses(self):
        image = (Path(os.environ["ZVC_ARM_FIXTURES"]) / "av-cam.bin").read_bytes()
        page = 0x63A73000
        self.u.mem_map(page, 4096)
        self.u.mem_write(page, image[page - BASE:page - BASE + 4096])
        self.u.mem_map(0x644BE000, 0x1000)
        self.u.mem_map(0x644C0000, 0x2000)
        self.u.mem_map(0x64522000, 0x1000)
        for gate in (0x64522F80, 0x6452287C):
            self.u.mem_write(gate, b"\x01")
        matrix = struct.pack("<9H", *range(501, 510))
        self.u.mem_write(0x644BE75C, matrix)
        for c in range(3):
            self.u.mem_write(0x644C0EEC + c * 0x50,
                             struct.pack("<33H", *range(100 + c * 33, 133 + c * 33)))
        self.call(0x63A73015, TABLES)
        self.assertEqual(self.u.mem_read(TABLES, 18), matrix)
        self.call(0x63A73475, TABLES)
        self.assertEqual(self.u.mem_read(TABLES, 198), struct.pack("<99H", *range(100, 199)))

    def test_stock_dirty_dispatch_rewrites_matrix_and_all_curve_registers(self):
        # Execute the actual slot dispatch, readers and register writers. Stub
        # only the unrelated display parameters and the two follow-up calls.
        image = (Path(os.environ["ZVC_ARM_FIXTURES"]) / "av-cam.bin").read_bytes()
        for page in (0x63A5A000, 0x63A5E000, 0x63A73000, 0x63A89000, 0x63A8A000,
                     0x63DCB000, 0x63DCC000, 0x63DCD000, 0x63DCE000):
            self.u.mem_map(page, 4096)
            self.u.mem_write(page, image[page - BASE:page - BASE + 4096])
        for page, size in ((0x6441B000, 0x5000), (0x644BE000, 4096), (0x644C0000, 8192),
                           (0x64522000, 4096), (0xF3445000, 4096)):
            self.u.mem_map(page, size)
        for gate in (0x64522F80, 0x6452287C):
            self.u.mem_write(gate, bytes([1]))
        self.u.mem_write(0x644BE75C, struct.pack("<9H", *range(501, 510)))
        for c in range(3):
            self.u.mem_write(0x644C0EEC + c * 0x50,
                             struct.pack("<33H", *range(100 + c * 33, 133 + c * 33)))

        def skip_call(u, address, size, data):
            u.reg_write(UC_ARM_REG_PC, address + 5)

        for pc in (0x63DCC004, 0x63DCC010, 0x63DCC01E, 0x63DCC028, 0x63DCC030,
                   0x63DCC036, 0x63DCC03E, 0x63DCC046, 0x63DCC04A, 0x63DCC056,
                   0x63DCC064, 0x63DCC070, 0x63DCC078, 0x63DCC07E, 0x63DCC086,
                   0x63A8A73E, 0x63A8A742):
            self.u.hook_add(UC_HOOK_CODE, skip_call, begin=pc, end=pc)
        writes = []
        self.u.hook_add(UC_HOOK_MEM_WRITE, lambda u, a, addr, n, v, d: writes.append(addr),
                        begin=0xF3445300, end=0xF34454FF)
        for attempt in range(2):
            writes.clear()
            self.u.mem_write(0x6441BB68, struct.pack("<II", 1, 0))
            self.u.reg_write(UC_ARM_REG_SP, 0x700FFFF0)
            self.u.emu_start(0x63A5E297, 0x63A5E2AC, count=10000)
            self.assertEqual(self.u.reg_read(UC_ARM_REG_PC), 0x63A5E2AC)
            self.assertEqual(len(writes), 9 + 99)
            self.assertTrue(all(addr < 0xF3445400 for addr in writes[:9]))
            self.assertTrue(all(addr >= 0xF3445400 for addr in writes[9:]))
            for c in range(3):
                packed = self.u.mem_read(0xF3445400 + c * 80, 66)
                self.assertEqual(struct.unpack("<33H", packed), tuple(range(100+c*33, 133+c*33)))
            # Model lost LUT state alone, leaving selectors and DDR untouched.
            if not attempt:
                self.u.mem_write(0xF3445400, bytes(240))

    def test_stock_dirty_consumer_dispatches_the_published_slot(self):
        image = (Path(os.environ["ZVC_ARM_FIXTURES"]) / "av-cam.bin").read_bytes()
        for page in (0x63A5E000, 0x63A89000, 0x63A8A000, 0x63DCB000):
            self.u.mem_map(page, 4096)
            self.u.mem_write(page, image[page - BASE:page - BASE + 4096])
        control, mode = 0x6441BB68, 0x6441FD54
        self.u.mem_map(0x6441B000, 0x5000)
        dispatched = []

        def native_boundary(u, address, _size, _user):
            if address == 0x63DCBECC:
                dispatched.append(struct.unpack("<I", u.mem_read(mode, 4))[0])
            u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))

        for addr in (0x63DCBECC, 0x63A89B34, 0x63A89DF0):
            self.u.hook_add(UC_HOOK_CODE, native_boundary, begin=addr, end=addr)
        self.u.reg_write(UC_ARM_REG_SP, 0x700FFFF0)
        for flag in (2, 1):
            self.u.mem_write(control, struct.pack("<II", flag, 0))
            self.u.mem_write(mode, struct.pack("<I", 3))
            self.u.emu_start(0x63A5E297, 0x63A5E2AC, count=100)
            self.assertEqual(self.u.reg_read(UC_ARM_REG_PC), 0x63A5E2AC)
            self.assertEqual(dispatched, [0] if flag == 1 else [])
            self.assertEqual(self.u.mem_read(control, 1), bytes([flag]))


if __name__ == "__main__":
    unittest.main(verbosity=2)
