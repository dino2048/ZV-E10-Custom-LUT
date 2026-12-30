#!/usr/bin/env python3
"""One-command reproducible release builder for ZV-E10-Custom-LUT (9-file set)."""
import argparse
import hashlib
import json
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD_OUT = ROOT / "src/zvc_boot/build/lcd-ui-icons-release/manual-install"
DIAG_OUT = ROOT / "src/zvc_boot/build/lcd-ui-icons-release/flight-diag/manual-install"
PREBUILT = ROOT / "prebuilt"
PREBUILT_DIAG = ROOT / "prebuilt-diag"
DIAG_FILES = ("zvc_boot.elf", "libzvc_preload.so", "zvc_menu_touch.bin")
FL4_HEADER = ROOT / "src/fl4_kmod/fl4_data.h"
STUB_FL4 = ROOT / "src/fl4_kmod/stub_fl4.c"
if str(ROOT / "training") not in sys.path:
    sys.path.insert(0, str(ROOT / "training"))
import pipeline_model as _PM


def run(cmd: list[str]) -> None:
    print("+", " ".join(str(c) for c in cmd))
    subprocess.run(cmd, cwd=ROOT, check=True)


def extract_elf32_symbol_bytes(elf: bytes, sym_name: str, *, allow_static_suffix: bool = False) -> bytes:
    """Extract raw bytes of a uniquely matched defined symbol from a 32-bit ARM ET_REL ELF (.ko)."""
    if len(elf) < 52 or elf[:4] != b"\x7fELF" or elf[4] != 1 or elf[5] != 1:
        raise ValueError("expected 32-bit little-endian ELF")
    e_type, e_machine = struct.unpack_from("<HH", elf, 16)
    if e_type != 1 or e_machine != 40:  # ET_REL=1, EM_ARM=40
        raise ValueError(f"expected ARM ET_REL ELF (got e_type={e_type}, e_machine={e_machine})")
    e_shoff, = struct.unpack_from("<I", elf, 32)
    e_shentsize, e_shnum, _ = struct.unpack_from("<HHH", elf, 46)
    if e_shentsize < 40 or e_shnum == 0 or e_shoff + e_shnum * e_shentsize > len(elf):
        raise ValueError("corrupt ELF section header table bounds")
    sections = [
        struct.unpack_from("<10I", elf, e_shoff + idx * e_shentsize)
        for idx in range(e_shnum)
    ]
    for idx, sh in enumerate(sections):
        if sh[1] != 8 and sh[4] + sh[5] > len(elf):  # SHT_NOBITS=8
            raise ValueError(f"ELF section {idx} exceeds file size ({sh[4] + sh[5]} > {len(elf)})")
    target_b = sym_name.encode("ascii")
    prefix_b = target_b + b"."
    matches: list[tuple[str, bytes]] = []
    for sh in sections:
        sh_type, _, _, sh_offset, sh_size, sh_link, _, _, sh_entsize = (
            sh[1], sh[2], sh[3], sh[4], sh[5], sh[6], sh[7], sh[8], sh[9]
        )
        if sh_type != 2 or sh_entsize < 16 or sh_link >= len(sections):  # SHT_SYMTAB
            continue
        str_sh = sections[sh_link]
        strtab = elf[str_sh[4]:str_sh[4] + str_sh[5]]
        for off in range(sh_offset, sh_offset + sh_size, sh_entsize):
            st_name, st_value, st_size, _, _, st_shndx = struct.unpack_from("<IIIBBH", elf, off)
            end = strtab.find(b"\x00", st_name)
            name = strtab[st_name:end if end != -1 else len(strtab)]
            if (name == target_b or (allow_static_suffix and name.startswith(prefix_b))) and 0 < st_shndx < len(sections):
                target_sh = sections[st_shndx]
                if st_value + st_size > target_sh[5]:
                    raise ValueError(f"symbol {name.decode('ascii', 'replace')!r} exceeds containing section bounds")
                sec_off = target_sh[4] + st_value
                matches.append((name.decode("ascii", "replace"), elf[sec_off:sec_off + st_size]))
    if not matches:
        raise ValueError(f"ELF symbol {sym_name!r} not found")
    if len(matches) > 1:
        raise ValueError(f"ELF symbol {sym_name!r} matched multiple symbols: {[m[0] for m in matches]}")
    return matches[0][1]


ALLOWED_KMOD_UNDEF = frozenset({
    "__aeabi_uidiv",
    "kallsyms_lookup_name",
    "memcpy",
    "on_each_cpu",
    "printk",
    "stop_machine",
})


def extract_elf32_undefined_symbols(elf: bytes) -> set[str]:
    """Return all undefined external symbol names (SHN_UNDEF with non-empty name) in a 32-bit ARM ELF."""
    if len(elf) < 52 or elf[:4] != b"\x7fELF" or elf[4] != 1 or elf[5] != 1:
        raise ValueError("expected 32-bit little-endian ELF")
    e_shoff, = struct.unpack_from("<I", elf, 32)
    e_shentsize, e_shnum, _ = struct.unpack_from("<HHH", elf, 46)
    sections = [
        struct.unpack_from("<10I", elf, e_shoff + idx * e_shentsize)
        for idx in range(e_shnum)
    ]
    undef: set[str] = set()
    for sh in sections:
        sh_type, sh_offset, sh_size, sh_link, sh_entsize = sh[1], sh[4], sh[5], sh[6], sh[9]
        if sh_type != 2 or sh_entsize < 16 or sh_link >= len(sections):
            continue
        str_sh = sections[sh_link]
        strtab = elf[str_sh[4]:str_sh[4] + str_sh[5]]
        for off in range(sh_offset, sh_offset + sh_size, sh_entsize):
            st_name, _, _, _, _, st_shndx = struct.unpack_from("<IIIBBH", elf, off)
            if st_shndx == 0 and st_name != 0:
                end = strtab.find(b"\x00", st_name)
                name = strtab[st_name:end if end != -1 else len(strtab)].decode("ascii", "replace")
                if name:
                    undef.add(name)
    return undef


def verify_ko_stock_gamma(ko_path: Path) -> None:
    """Hard release gate: verify ARM ELF STOCK_GAMMA, FL_SEG & G0S1_SEG inside zvc_fl4.ko match C & Python model."""
    hdr_text = FL4_HEADER.read_text(encoding="utf-8")
    expected_gamma = [int(x) for x in re.findall(r"(\d+)u", hdr_text.split("STOCK_GAMMA[96]")[1].split("};")[0])]
    if len(expected_gamma) != 96:
        raise SystemExit(f"failed to parse 96 STOCK_GAMMA entries from {FL4_HEADER}")
    if expected_gamma != _PM.STOCK_GAMMA.tolist():
        raise SystemExit("fl4_data.h STOCK_GAMMA diverges from training/pipeline_model.py STOCK_GAMMA")
    expected_fl_seg = [int(x) for x in re.findall(r"(\d+)u", hdr_text.split("FL_SEG[9]")[1].split("};")[0])]
    if expected_fl_seg != [2, 2, 4, 3, 4, 4, 3, 4, 3]:
        raise SystemExit(f"unexpected FL_SEG in {FL4_HEADER}: {expected_fl_seg}")
    stub_text = STUB_FL4.read_text(encoding="utf-8")
    expected_g0s1_seg = [int(x) for x in re.findall(r"(\d+)u", stub_text.split("G0S1_SEG[9]")[1].split("};")[0])]
    if expected_g0s1_seg != [2, 2, 4, 3, 4, 4, 3, 3, 4]:
        raise SystemExit(f"unexpected G0S1_SEG in {STUB_FL4}: {expected_g0s1_seg}")

    try:
        elf = ko_path.read_bytes()
        if len(elf) > 65536:
            raise SystemExit(f"{ko_path}: kernel module exceeds 64 KiB cap ({len(elf)} B)")
        sym_bytes = extract_elf32_symbol_bytes(elf, "STOCK_GAMMA")
        seg_bytes = extract_elf32_symbol_bytes(elf, "FL_SEG")
        g0s1_bytes = extract_elf32_symbol_bytes(elf, "G0S1_SEG", allow_static_suffix=True)
        undef_syms = extract_elf32_undefined_symbols(elf)
    except ValueError as exc:
        raise SystemExit(f"{ko_path}: ELF verification failed: {exc}") from exc

    bad_undef = sorted(s for s in undef_syms if s not in ALLOWED_KMOD_UNDEF)
    if bad_undef:
        raise SystemExit(
            f"{ko_path}: unexpected undefined kernel symbols {bad_undef} "
            f"(no __atomic_*/__sync_* allowed; whitelist={sorted(ALLOWED_KMOD_UNDEF)})"
        )

    if len(sym_bytes) != 384:
        raise SystemExit(f"{ko_path}: STOCK_GAMMA size {len(sym_bytes)} != 384")
    actual_gamma = list(struct.unpack("<96I", sym_bytes))
    if actual_gamma != expected_gamma:
        diffs = [(i, actual_gamma[i], expected_gamma[i]) for i in range(96) if actual_gamma[i] != expected_gamma[i]]
        raise SystemExit(
            f"{ko_path}: ELF STOCK_GAMMA diverges from fl4_data.h at {len(diffs)} nodes (first: {diffs[0]})"
        )
    if len(seg_bytes) != 36:
        raise SystemExit(f"{ko_path}: FL_SEG size {len(seg_bytes)} != 36")
    actual_seg = list(struct.unpack("<9I", seg_bytes))
    if actual_seg != expected_fl_seg:
        raise SystemExit(f"{ko_path}: ELF FL_SEG {actual_seg} != expected {expected_fl_seg}")
    if len(g0s1_bytes) != 36:
        raise SystemExit(f"{ko_path}: G0S1_SEG size {len(g0s1_bytes)} != 36")
    actual_g0s1 = list(struct.unpack("<9I", g0s1_bytes))
    if actual_g0s1 != expected_g0s1_seg:
        raise SystemExit(f"{ko_path}: ELF G0S1_SEG {actual_g0s1} != expected {expected_g0s1_seg}")
    # Verify decoded node counts on both sub0 (FL_SEG) and still_sub1 (G0S1_SEG) axes equal 96
    perm = (0, 1, 3, 2, 5, 4, 7, 6, 8)
    sub0_exps = [actual_seg[i] for i in perm]
    sub1_exps = [actual_g0s1[i] for i in perm]
    if sub0_exps != [2, 2, 3, 4, 4, 4, 4, 3, 3] or sum(1 << e for e in sub0_exps) != 96:
        raise SystemExit(f"{ko_path}: FL_SEG decoded node count != 96 ({sub0_exps})")
    if sub1_exps != [2, 2, 3, 4, 4, 4, 3, 3, 4] or sum(1 << e for e in sub1_exps) != 96:
        raise SystemExit(f"{ko_path}: G0S1_SEG decoded node count != 96 ({sub1_exps})")
    print(f"Verified ARM ELF STOCK_GAMMA (96/96), FL_SEG & G0S1_SEG (9/9 -> 96 pts) in {ko_path}")


FORBIDDEN_RELEASE_LOG_TOKENS = (
    b".log\x00",
    b"/tmp/zvc_boot.log",
    b"flight.log",
    b"crash.log",
    b"de24.log",
    b"fb.log",
    b"touch_diag.log",
    b"kmsg.log",
)


def verify_release_zero_log(directory: Path) -> None:
    """Hard release gate: ensure 0-log release binaries carry zero file-logging paths."""
    checked = (
        "zvc_fl4.ko",
        "libzvc_preload.so",
        "zvc_boot.elf",
        "zvc_menu_touch.bin",
        "style_menu.bin",
        "lut_view.bin",
        "zvc_lcd_ui.bin",
        "zvc_lcd_icons.bin",
    )
    for name in checked:
        path = directory / name
        if not path.is_file():
            raise SystemExit(f"missing expected release binary for 0-log gate: {path}")
        blob = path.read_bytes()
        for tok in FORBIDDEN_RELEASE_LOG_TOKENS:
            if tok in blob:
                raise SystemExit(f"{path}: 0-log release gate failed (found {tok!r})")
    print(f"Verified 0-log release gate across {len(checked)} binaries in {directory}")


def sync_verified_prebuilt() -> None:
    verify_ko_stock_gamma(BUILD_OUT / "zvc_fl4.ko")
    verify_release_zero_log(BUILD_OUT)
    mf_path = BUILD_OUT / "manifest.json"
    mf = json.loads(mf_path.read_text(encoding="utf-8"))
    files = mf["files"]
    for name, meta in files.items():
        src = BUILD_OUT / name
        data = src.read_bytes()
        if len(data) != meta["bytes"] or hashlib.sha256(data).hexdigest() != meta["sha256"]:
            raise SystemExit(f"manifest mismatch before sync: {name}")
    for name in files:
        shutil.copy2(BUILD_OUT / name, PREBUILT / name)
    shutil.copy2(mf_path, PREBUILT / "manifest.json")
    verify_ko_stock_gamma(PREBUILT / "zvc_fl4.ko")
    verify_release_zero_log(PREBUILT)
    print(f"Verified and synced {len(files)} payloads + manifest.json to {PREBUILT}")


def sync_verified_prebuilt_diag() -> None:
    verify_ko_stock_gamma(DIAG_OUT / "zvc_fl4.ko")
    base_mf = json.loads((PREBUILT / "manifest.json").read_text(encoding="utf-8"))
    diag_mf = json.loads((DIAG_OUT / "manifest.json").read_text(encoding="utf-8"))
    if diag_mf["generation"] != base_mf["generation"]:
        raise SystemExit("flight-diag generation diverges from prebuilt generation")
    overlay_files = {}
    for name in DIAG_FILES:
        meta = diag_mf["files"][name]
        src = DIAG_OUT / name
        data = src.read_bytes()
        if len(data) != meta["bytes"] or hashlib.sha256(data).hexdigest() != meta["sha256"]:
            raise SystemExit(f"flight-diag manifest mismatch before sync: {name}")
        overlay_files[name] = meta
    PREBUILT_DIAG.mkdir(exist_ok=True)
    for name in DIAG_FILES:
        shutil.copy2(DIAG_OUT / name, PREBUILT_DIAG / name)
    (PREBUILT_DIAG / "manifest.json").write_text(
        json.dumps({"generation": diag_mf["generation"], "files": overlay_files}, indent=2) + "\n",
        encoding="utf-8",
    )
    print(f"Verified and synced {len(DIAG_FILES)} diagnostic overlay payloads + manifest.json to {PREBUILT_DIAG}")


def main() -> None:
    p = argparse.ArgumentParser(description="Build the full 9-file ZV-E10-Custom-LUT release")
    p.add_argument("--bundle", type=Path, default=PREBUILT / "zve10_looks.bin")
    p.add_argument("--reuse-prebuilt-module", action="store_true",
                   help="Reuse prebuilt/zvc_fl4.ko instead of rebuilding src/fl4_kmod from source")
    mode = p.add_mutually_exclusive_group()
    mode.add_argument("--flight-diag", action="store_true",
                      help="Build with flight/crash logging in lcd-ui-icons-release/flight-diag")
    mode.add_argument("--sync-prebuilt", action="store_true",
                      help="Verify manifest and copy the 9-file release set into prebuilt/")
    args = p.parse_args()

    py = sys.executable
    if not args.reuse_prebuilt_module:
        run([py, "-B", "src/fl4_kmod/build_fl4.py", "--dynamic-chroma"])
        verify_ko_stock_gamma(ROOT / "src/fl4_kmod/build/zvc_fl4.ko")
    else:
        verify_ko_stock_gamma(PREBUILT / "zvc_fl4.ko")

    run([py, "-B", "src/style_menu/build.py", "--variant", "DA"])
    run([py, "-B", "src/lut_view/build_lut_view.py"])
    boot_cmd = [
        py, "-B", "src/zvc_boot/build_boot.py",
        "--bundle", str(args.bundle),
        *(["--reuse-prebuilt-module"] if args.reuse_prebuilt_module else []),
        "--lcd-ui-icons",
        "--no-write-trace",
        "--menu-touch",
        *(["--flight-diag"] if args.flight_diag else []),
    ]
    run(boot_cmd)
    out_ko = (DIAG_OUT / "zvc_fl4.ko") if args.flight_diag else (BUILD_OUT / "zvc_fl4.ko")
    if args.flight_diag and not out_ko.exists():
        diag_alt = ROOT / "src/zvc_boot/build/lcd-ui-icons-release/flight-diag/zvc_fl4.ko"
        if diag_alt.exists():
            out_ko = diag_alt
    if not out_ko.exists():
        raise SystemExit(f"missing expected built kernel module after build_boot: {out_ko}")
    verify_ko_stock_gamma(out_ko)
    if not args.flight_diag:
        verify_release_zero_log(BUILD_OUT)

    if args.sync_prebuilt:
        sync_verified_prebuilt()
        if PREBUILT_DIAG.is_dir():
            run([*boot_cmd, "--flight-diag"])
            sync_verified_prebuilt_diag()


if __name__ == "__main__":
    main()
