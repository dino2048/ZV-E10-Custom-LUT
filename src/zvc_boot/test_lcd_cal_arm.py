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

from unicorn import UC_HOOK_CODE, UC_HOOK_INTR
from unicorn.arm_const import (
    UC_ARM_REG_C1_C0_2, UC_ARM_REG_FPEXC, UC_ARM_REG_LR, UC_ARM_REG_PC,
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4,
    UC_ARM_REG_R5, UC_ARM_REG_R7, UC_ARM_REG_SP,
)

from test_boot_arm import load_elf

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
        cls.runtime = cls.build_runtime([])
        cls.readonly_runtime = cls.build_runtime(["-DZVC_LCD_READONLY"])
        cls.write_trace_runtime = cls.build_runtime(["-DZVC_LCD_WRITE_TRACE"])

    @staticmethod
    def build_runtime(flags):
        with tempfile.TemporaryDirectory() as tmp:
            elf = Path(tmp) / "lcd-cal.elf"
            subprocess.run([str(arm_tool("gcc")), "-march=armv7-a", "-marm", "-Os",
                            "-mfpu=vfpv3", "-mfloat-abi=softfp", "-ffreestanding", "-fno-builtin",
                            "-nostdlib", "-static", "-Wl,-e,zvc_lcd_render",
                            "-ffunction-sections", "-fdata-sections", *flags,
                            str(HERE / "lcd_cal.c"), str(HERE / "lcd_cal_store.c"),
                            str(HERE / "lcd_cal_runtime.c"),
                            str(HERE / "pack_store.c"), "-o", str(elf)], check=True)
            nm = str(arm_tool("nm"))
            assert not subprocess.check_output([nm, "-u", str(elf)]).strip()
            symbols = {line.split()[-1]: int(line.split()[0], 16)
                           for line in subprocess.check_output([nm, str(elf)], text=True).splitlines()
                           if len(line.split()) == 3}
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
        self.delays = []
        self.on_delay = None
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
        if num == 5:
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
        self.assertNotEqual(self.call("zvc_lcd_commit", SETTINGS), 0)
        self.assertIn(b"disable: wait for previous DIRTY", self.files[WRITE_LOG])
        self.assertEqual(self.files[CONFIG], saved)

        def consume_only_previous(delay):
            self.assertEqual(delay, (0, 80000000))
            self.consume_lcd_dirty()
            self.on_delay = None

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
            if self.maps:
                mm = next(address for address, (base, _, _) in self.maps.items() if base == 0x0441b000)
                self.u.mem_write(mm + 0xb68, b"\x00")
            if delay == (0, 500000000) and not self.maps:
                ticks += 1
                if ticks == 3:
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
