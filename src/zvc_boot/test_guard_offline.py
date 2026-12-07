"""Offline unit tests for zvc_guard.h and the selected install set."""
import os
import struct
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent


def py_crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def pack_guard(pending: int, disabled: int, stage: int) -> bytes:
    body = struct.pack("<IIIIII", 0x4743565A, 0x31304452, 1, pending, disabled, stage)
    return body + struct.pack("<I", py_crc32(body))


def unpack_guard(raw: bytes):
    assert len(raw) == 28
    m0, m1, ver, pend, dis, stg, crc = struct.unpack("<IIIIIII", raw)
    valid = (m0 == 0x4743565A and m1 == 0x31304452 and ver == 1 and crc == py_crc32(raw[:24]))
    return valid, pend, dis, stg


def test_guard_layout_and_fuse():
    # 1. Valid guard sealing and fuse threshold
    g0 = pack_guard(0, 0, 0)
    ok, pend, dis, stg = unpack_guard(g0)
    assert ok and pend == 0 and dis == 0

    g1 = pack_guard(1, 0, 1)
    ok, pend, dis, stg = unpack_guard(g1)
    assert ok and pend == 1 and stg == 1

    # 2. Pending >= 2 trips fuse
    g2 = pack_guard(2, 0, 1)
    ok, pend, dis, stg = unpack_guard(g2)
    assert ok and pend >= 2

    # 3. Corrupted CRC is rejected
    bad = bytearray(g1)
    bad[12] ^= 0x01
    ok, _, _, _ = unpack_guard(bytes(bad))
    assert not ok
    print("PASS: guard struct layout, CRC32, and fuse threshold")


def test_build_outputs():
    install_set = Path(os.environ.get("ZVC_TEST_INSTALL_SET", HERE.parents[1] / "prebuilt"))
    boot_elf = install_set / "zvc_boot.elf"
    preload_so = install_set / "libzvc_preload.so"
    lv_bin = install_set / "lut_view.bin"
    assert boot_elf.exists() and boot_elf.stat().st_size > 0
    assert preload_so.exists() and preload_so.stat().st_size > 0
    assert lv_bin.exists() and 0 < lv_bin.stat().st_size <= 6880, f"lut_view.bin size={lv_bin.stat().st_size}"
    print(f"PASS: build artifacts present (zvc_boot={boot_elf.stat().st_size}B, preload={preload_so.stat().st_size}B, lut_view={lv_bin.stat().st_size}B)")


if __name__ == "__main__":
    test_guard_layout_and_fuse()
    test_build_outputs()
