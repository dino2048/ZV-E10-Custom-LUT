"""Host-side checks for the install set shipped with the SD updater."""
import os
from pathlib import Path
import re
import sys
import struct
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from camera_install import read_payloads


class ReleaseTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files = read_payloads(Path(os.environ.get("ZVC_TEST_INSTALL_SET", ROOT / "prebuilt")))
        fixtures = Path(os.environ.get("ZVC_ARM_BUILD", str(ROOT / "src")))
        cfg = Path(os.environ.get("ZVC_ARM_BOOT_BUILD", fixtures / "zvc_boot/build")) / "boot_cfg.h"
        cls.constants = cfg.read_text() if cfg.is_file() else None

    def constant(self, name):
        if self.constants is None:
            self.skipTest("boot_cfg.h is required for comparisons with the build")
        value = re.search(rf"(?m)^#define {name}\s+(0x[0-9a-f]+|[0-9]+)u$", self.constants)
        self.assertIsNotNone(value, name)
        return int(value[1], 0)

    def check_image(self, name, data):
        self.assertEqual(self.constant(name + "_SIZE"), len(data))
        self.assertEqual(self.constant(name + "_CRC"), zlib.crc32(data))

    def test_cave_limit(self):
        cave = self.files["lut_view.bin"]
        self.assertLessEqual(len(cave), 512)
        self.assertLessEqual(len(self.files["style_menu.bin"]), 0x1000)
        for suffix in ("FN_ACT", "FN_EXT", "FN_CUR", "FN_VALUE", "FN_CS_KEY",
                       "FN_OPEN_VB_IN", "RES_ACT", "RES_EXT", "RES_CUR", "RES_VALUE", "RES_OPEN_VB"):
            offset = self.constant("LV_OFF_" + suffix)
            self.assertEqual(offset % 4, 0)
            self.assertLessEqual(offset + 4, len(cave))
            self.assertEqual(cave[offset:offset + 4], bytes(4))

    def test_installer_crcs(self):
        for prefix, filename in (
            ("DA", "style_menu.bin"), ("LV", "lut_view.bin"),
            ("KMOD", "zvc_fl4.ko"), ("SD_SO", "libzvc_preload.so"),
        ):
            with self.subTest(file=filename):
                self.check_image(prefix, self.files[filename])

    def test_preload_executable_gate_and_separate_storage(self):
        data = self.files["libzvc_preload.so"]
        headers = struct.unpack_from("<16sHHIIIIIHHHHHH", data)
        segments = [struct.unpack_from("<8I", data, headers[5] + i * headers[9])
                    for i in range(headers[10])]
        executable = next(ph for ph in segments if ph[0] == 1 and ph[6] & 1)
        writable = next(ph for ph in segments if ph[0] == 1 and ph[6] & 2)
        self.assertEqual(executable[1:3], (0, 0))
        self.assertEqual(executable[6] & 7, 5)
        self.assertEqual(writable[6] & 7, 6)
        self.check_image("SD_TEXT", data[:executable[4]])
        for symbol in ("SD_SO_ENTER", "SD_SO_DRAW", "SD_SO_CONFIRM", "SD_SO_LANG_TEXT", "SD_SO_SHORTCUT_INIT",
                       "SD_SO_SET_ROOT", "SD_SO_MENU_ACTION", "SD_SO_MENU_OK", "SD_SO_MENU_EXIT", "SD_SO_MENU_REDRAW",
                       "LV_SO_BEFORE_ENTER", "LV_SO_ON_ACTION", "LV_SO_ON_EXIT", "LV_SO_ON_CURSOR",
                       "LV_SO_SETTINGS_VALUE", "LV_SO_ON_CS_CUSTOM_KEY"):
            entry = self.constant(symbol)
            self.assertEqual(entry % 4, 0)
            self.assertLessEqual(entry + 4, executable[4], symbol)
        binding = self.constant("UI_SO_BINDING")
        self.assertGreaterEqual(binding, writable[2])
        self.assertLessEqual(binding + 48, writable[2] + writable[4])
        offset = writable[1] + binding - writable[2]
        self.assertEqual(data[offset:offset + 48], struct.pack("<I", 0x5a55493a) + bytes(44))
        state = self.constant("UI_SO_STATE")
        self.assertEqual(state % 4, 0)
        self.assertGreaterEqual(state, writable[2] + writable[4])
        self.assertLessEqual(state + 2060, writable[2] + writable[5])

    def test_factory_pack_crcs(self):
        data = self.files["zve10_looks.bin"]
        self.assertEqual(data, (ROOT / "looks/bundles/default-18-film.bin").read_bytes())
        magic, version, count, stride = struct.unpack_from("<8sIII", data)
        self.assertEqual((magic, version, count, stride), (b"ZVLOOK01", 2, 18, 2204))
        self.assertEqual(len(data), 20 + count * stride + 4)
        self.assertEqual(zlib.crc32(data[:-4]), struct.unpack_from("<I", data, len(data) - 4)[0])
        for offset in range(20, len(data) - 4, stride):
            end = offset + stride - 4
            self.assertIn(struct.unpack_from("<I", data, offset + 100)[0], (2, 3))
            self.assertEqual(zlib.crc32(data[offset:end]), struct.unpack_from("<I", data, end)[0])


if __name__ == "__main__":
    unittest.main(verbosity=2)
