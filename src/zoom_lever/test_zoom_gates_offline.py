#!/usr/bin/env python3
"""Offline structural & encoding verification for FW 2.03 zoom_lever_gates.S and Phase 2 builds."""
import json
import re
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "src"))
sys.path.insert(0, str(ROOT / "tools"))
from arm_toolchain import arm_tool
from camera_install import read_payloads

# Exact Phase 1 FW 2.03 libObj.so captures from real hardware (zoom_probe.log)
PHASE1_SITES = [
    ("INP[0] snd",        0x11C62C,  8, "f0b583b000af0446ebf706efc8b907f1"),
    ("INP[1] panel",      0x11FAE0,  8, "2de9f0470d462c4e00af2c4c7e44d1f8"),
    ("INP[2] direct",     0x11FD46, 10, "80b5002200affff736ffbde88040ebf7"),
    ("INP[3] convert",    0x11FE50,  8, "80b500affff780ffbde88040ebf758bf"),
    ("INP[4] direct_nu",  0x11FCF4, 10, "80b5002200afbde88040fff75dbf"),
    ("INP[5] cap",        0x11F32C,  8, "2de9f0470e4600af3c4cecf7eeecb068"),
    ("INP[6] fmag",       0x11E650,  8, "2de9f041084600af204d0c46d1f80080"),
    ("INP[7] create",     0x11C89A, 10, "f8b5102000af0e461546ecf7b2ea3146"),
]


def is_thumb32_first_hw(hw: int) -> bool:
    top = hw >> 11
    return top in (0x1D, 0x1E, 0x1F)


def check_instruction_boundary(raw: bytes, patch_len: int, name: str) -> None:
    pos = 0
    while pos < patch_len:
        hw, = struct.unpack_from("<H", raw, pos)
        step = 4 if is_thumb32_first_hw(hw) else 2
        pos += step
    assert pos == patch_len, f"{name}: patch_len={patch_len} splits a Thumb instruction (landed at {pos})"


def check_jump_encoding(rva: int, patch_len: int, target: int) -> None:
    if (rva & 2) == 0:
        assert patch_len >= 8
        buf = bytearray(b"\xdf\xf8\x00\xf0" + struct.pack("<I", target | 1))
        ldr_pc = rva + 4
        lit_addr = (ldr_pc & ~3) + 0
        assert lit_addr == rva + 4, f"aligned ldr.w pc mismatch at {rva:#x}"
    else:
        assert patch_len >= 10
        buf = bytearray(b"\x00\xbf\xdf\xf8\x00\xf0" + struct.pack("<I", target | 1))
        ldr_addr = rva + 2
        assert (ldr_addr & 3) == 0
        ldr_pc = ldr_addr + 4
        lit_addr = (ldr_pc & ~3) + 0
        assert lit_addr == rva + 6, f"unaligned ldr.w pc mismatch at {rva:#x}"
    assert len(buf) <= patch_len


def main() -> None:
    for name, rva, plen, hx in PHASE1_SITES:
        raw = bytes.fromhex(hx)
        check_instruction_boundary(raw, plen, name)
        check_jump_encoding(rva, plen, 0x20A71130)
    print(f"[PASS] all {len(PHASE1_SITES)} FW 2.03 sites verified for Thumb boundaries & ldr.w pc alignment")

    checked = 0
    for variant in ("zoom-passthrough-203", "zoom-dial-dryrun-203", "zoom-lever-203"):
        build_dir = ROOT / "src/zvc_boot/build/lcd-ui-icons-release" / variant
        gates_elf = build_dir / "zoom_gates.elf"
        gates_bin = build_dir / "zoom_gates.bin"
        install_dir = build_dir / "manual-install"
        if not install_dir.is_dir():
            continue
        checked += 1
        assert gates_elf.is_file() and gates_bin.is_file(), f"Missing gates in {build_dir}"
        gbytes = gates_bin.read_bytes()
        assert 0 < len(gbytes) <= 1024 and 0x1300 + len(gbytes) <= 6880
        relocs = subprocess.check_output([str(arm_tool("readelf")), "-Wr", str(gates_elf)], text=True)
        assert "R_ARM_" not in relocs, f"Unexpected relocations in zoom_gates.elf:\n{relocs}"
        nm = subprocess.check_output([str(arm_tool("nm")), str(gates_elf)], text=True)
        syms = {n: int(a, 16) for a, n in re.findall(r"^([0-9a-fA-F]+)\s+\w\s+(zvl_\w+)$", nm, re.M)}
        for k in (
            "zvl_gate_snd", "zvl_gate_cb_panel", "zvl_gate_cb_direct", "zvl_gate_cb_convert",
            "zvl_gate_cb_direct_nu", "zvl_gate_cb_cap", "zvl_gate_cb_fmag", "zvl_gate_create",
            "zvl_orig_snd", "zvl_orig_cb_panel", "zvl_orig_cb_direct", "zvl_orig_cb_convert",
            "zvl_orig_cb_direct_nu", "zvl_orig_cb_cap", "zvl_orig_cb_fmag", "zvl_orig_create",
            "zvl_bridge_ptr", "zvl_resume_snd", "zvl_resume_panel", "zvl_lit_panel",
            "zvl_target_direct", "zvl_resume_direct", "zvl_target_convert", "zvl_resume_convert",
            "zvl_resume_cap", "zvl_resume_fmag", "zvl_resume_create",
        ):
            assert k in syms, f"missing symbol {k}"
            assert (syms[k] & 3) == 0, f"symbol {k} not 4-byte aligned: {syms[k]:#x}"

        payloads = read_payloads(install_dir)
        mf = json.loads((install_dir / "manifest.json").read_text(encoding="utf-8"))
        assert mf.get("target_firmware") == "2.03"
        assert len(payloads) == 10 and "zvc_zoom_lever.bin" in payloads
        preload = payloads["libzvc_preload.so"]
        assert len(preload) <= 65536
        # The menu lookup walks 19 function pairs followed by IDs 100..112.
        start = preload.index("原厂默认(变焦)".encode() + b"\0Stock (Zoom)\0")
        labels = preload[start:].split(b"\0", 64)
        assert len(labels) == 65 and all(labels[:64])
        assert labels[4:6] == ["禁用变焦拨杆".encode(), b"Disable Lever"]
        menu = [s.decode("utf-8") for s in labels[38:64]]
        assert menu[::2] == ["拨杆功能: ", "旧版分向设置", "拨盘转向: ", "默认(W逆/T顺)", "反转(W顺/T逆)",
                             "确认速度: ", "中 (600 ms)", "快 (300 ms)",
                             "慢 (900 ms)", "旋转速度: ", "中", "快", "慢"]
        assert menu[1::2] == ["Function: ", "Legacy W/T", "Dial Dir: ", "Normal (W-/T+)", "Rev (W+/T-)",
                              "Confirm Speed: ", "Normal (600 ms)",
                              "Fast (300 ms)", "Slow (900 ms)", "Rotation Speed: ", "Normal", "Fast", "Slow"]
        dynsym = subprocess.check_output([str(arm_tool("readelf")), "--dyn-syms", "-W", str(install_dir / "libzvc_preload.so")], text=True)
        assert "snd_InfraInputEvent_to_InputServant" not in dynsym and "InputService" not in dynsym
        print(f"[PASS] {variant} verified (gates={len(gbytes)} B, preload={len(payloads['libzvc_preload.so'])} B, zl={len(payloads['zvc_zoom_lever.bin'])} B, 0 Sony input exports)")
    assert checked > 0, "Build --zoom-passthrough or --zoom-dial-dryrun first"


if __name__ == "__main__":
    main()
