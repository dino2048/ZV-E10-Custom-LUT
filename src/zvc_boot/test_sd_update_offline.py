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
        cfg = fixtures / "zvc_boot/build/boot_cfg.h"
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
        self.assertLessEqual(len(self.files["lut_view.bin"]), 6880)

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
        self.check_image("SD_TEXT", data[:executable[4]])
        for suffix in ("ENTER", "DRAW", "CONFIRM", "LANG_TEXT"):
            self.assertLess(self.constant("SD_OFF_" + suffix), executable[5])
        binding = self.constant("SD_OFF_BINDING")
        self.assertGreaterEqual(binding, writable[2])
        self.assertLess(binding, writable[2] + writable[4])

    def test_factory_pack_crcs(self):
        data = (ROOT / "prebuilt/zve10_looks.bin").read_bytes()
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
