#!/usr/bin/env python3
"""Verify cross-OS bit-for-bit reproducible builds for ZV-E10-Custom-LUT."""
import argparse
import hashlib
import json
import platform
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "src"))
from arm_toolchain import (
    EXPECTED_GCC_VENDOR,
    EXPECTED_GCC_VERSION,
    arm_gcc_version_line,
    arm_tool,
)

LOCK_PATH = ROOT / "tools/repro_hashes.json"
BUILD_DIRS = (
    ROOT / "src/style_menu/build_DA",
    ROOT / "src/lut_view/build",
    ROOT / "src/zoom_lever/build",
    ROOT / "src/zvc_boot/build/lcd-ui-icons-release",
)
FORBIDDEN_BYTES = (
    b"GCC: (",
    b"x86_64",
    b"aarch64",
    b"arm64",
    b"C:\\Users",
    b"/Users/",
    b"/home/",
    b"AppData",
)
SELF_BUILT_BINS = (
    "style_menu.bin",
    "lut_view.bin",
    "zvc_boot.elf",
    "libzvc_preload.so",
    "zvc_lcd_ui.bin",
    "zvc_lcd_icons.bin",
    "zvc_menu_touch.bin",
    "zvc_zoom_lever.bin",
)
ELF_FILES = ("zvc_boot.elf", "libzvc_preload.so")

PROFILES = {
    "stable-release": (
        [],
        "src/zvc_boot/build/lcd-ui-icons-release/manual-install",
    ),
    "zoom-probe-203": (
        ["--zoom-probe"],
        "src/zvc_boot/build/lcd-ui-icons-release/zoom-probe-203/manual-install",
    ),
    "zoom-passthrough-203": (
        ["--zoom-passthrough"],
        "src/zvc_boot/build/lcd-ui-icons-release/zoom-passthrough-203/manual-install",
    ),
    "zoom-dial-dryrun-203": (
        ["--zoom-dial-dryrun"],
        "src/zvc_boot/build/lcd-ui-icons-release/zoom-dial-dryrun-203/manual-install",
    ),
    "zoom-lever-203": (
        ["--experimental-zoom-lever"],
        "src/zvc_boot/build/lcd-ui-icons-release/zoom-lever-203/manual-install",
    ),
    "zoom-lever-203-diag": (
        ["--experimental-zoom-lever", "--flight-diag"],
        "src/zvc_boot/build/lcd-ui-icons-release/zoom-lever-203/flight-diag/manual-install",
    ),
}


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def clean_build_dirs() -> None:
    for d in BUILD_DIRS:
        if d.exists():
            shutil.rmtree(d)


def run_build(profile: str) -> Path:
    flags, rel_out = PROFILES[profile]
    cmd = [sys.executable, "-B", str(ROOT / "tools/build_release.py"), *flags]
    subprocess.run(cmd, cwd=ROOT, check=True)
    return ROOT / rel_out


def collect_snapshot(install_dir: Path) -> dict:
    mf_path = install_dir / "manifest.json"
    mf_bytes = mf_path.read_bytes()
    if b"\r\n" in mf_bytes:
        raise SystemExit(f"FAIL: CRLF found in {mf_path}")
    mf = json.loads(mf_bytes.decode("utf-8"))
    files = {}
    for name, meta in mf["files"].items():
        data = (install_dir / name).read_bytes()
        digest = sha256_bytes(data)
        if len(data) != meta["bytes"] or digest != meta["sha256"]:
            raise SystemExit(f"FAIL: manifest mismatch for {name}")
        files[name] = {"bytes": len(data), "sha256": digest}
    snap = {
        "generation": mf["generation"],
        "manifest_sha256": sha256_bytes(mf_bytes),
        "files": files,
    }
    if "target_firmware" in mf:
        snap["target_firmware"] = mf["target_firmware"]
    return snap


def scan_leaks(install_dir: Path) -> None:
    readelf = str(arm_tool("readelf"))
    for elf_name in ELF_FILES:
        elf = install_dir / elf_name
        sec = subprocess.check_output([readelf, "-SW", str(elf)], text=True)
        for bad_sec in (".comment", ".ARM.attributes"):
            if bad_sec in sec:
                raise SystemExit(f"FAIL: {elf_name} still contains host-dependent section {bad_sec}")
    # Verify libzvc_preload.so NEVER exports Sony input interposition symbols.
    dyn_syms = subprocess.check_output([readelf, "--dyn-syms", "-W", str(install_dir / "libzvc_preload.so")], text=True)
    for forbidden in ("snd_InfraInputEvent_to_InputServant", "InputService"):
        if forbidden in dyn_syms:
            raise SystemExit(f"FAIL: libzvc_preload.so exports forbidden input symbol {forbidden}")
    for bin_name in SELF_BUILT_BINS:
        path = install_dir / bin_name
        if not path.is_file():
            continue
        data = path.read_bytes()
        for needle in FORBIDDEN_BYTES:
            if needle in data:
                raise SystemExit(f"FAIL: {bin_name} contains host-leak pattern {needle!r}")


def verify_profile(profile: str, update_lock: bool) -> dict:
    print(f"\n=== Verifying reproducible build profile: {profile} ===")
    clean_build_dirs()
    out1 = run_build(profile)
    snap1 = collect_snapshot(out1)
    scan_leaks(out1)

    clean_build_dirs()
    out2 = run_build(profile)
    snap2 = collect_snapshot(out2)
    scan_leaks(out2)

    if snap1 != snap2:
        raise SystemExit(f"FAIL: two consecutive clean {profile} builds differed!")
    print(f"PASS: two consecutive clean {profile} builds are 100% byte-identical and leak-free.")

    if not update_lock and LOCK_PATH.is_file():
        lock = json.loads(LOCK_PATH.read_text(encoding="utf-8"))
        expected = lock.get("profiles", {}).get(profile)
        if expected is not None:
            mismatches = []
            for name, meta in expected["files"].items():
                got = snap1["files"].get(name)
                if got != meta:
                    mismatches.append((name, meta, got))
            if snap1["manifest_sha256"] != expected["manifest_sha256"]:
                mismatches.append(("manifest.json", expected["manifest_sha256"], snap1["manifest_sha256"]))
            if mismatches:
                for name, exp, got in mismatches:
                    print(f"MISMATCH {name}:\n  expected: {exp}\n  actual:   {got}", file=sys.stderr)
                raise SystemExit(f"FAIL: {profile} build does not match pinned hashes in {LOCK_PATH}")
            print(f"PASS: all {len(snap1['files'])} files + manifest.json match {LOCK_PATH} ({profile}).")
    return snap1


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--profile", choices=tuple(PROFILES), default="zoom-probe-203",
                   help="Single profile to verify (default: zoom-probe-203)")
    p.add_argument("--all", action="store_true", help="Verify all profiles (stable + zoom probe/full/diag)")
    p.add_argument("--update-lock", action="store_true", help="Update tools/repro_hashes.json after verification")
    p.add_argument("--allow-other-gcc", action="store_true", help="Do not fail if GCC is not xPack 15.2.1")
    args = p.parse_args()

    ver = arm_gcc_version_line()
    print(f"Host: {platform.system()} {platform.machine()} | Python {platform.python_version()}")
    print(f"ARM GCC: {ver}")
    if not args.allow_other_gcc and (EXPECTED_GCC_VENDOR not in ver or EXPECTED_GCC_VERSION not in ver):
        raise SystemExit(
            f"FAIL: expected {EXPECTED_GCC_VENDOR} {EXPECTED_GCC_VERSION}-1.1 "
            f"(pass --allow-other-gcc to override)."
        )

    targets = list(PROFILES) if args.all else [args.profile]
    results = {}
    for prof in targets:
        results[prof] = verify_profile(prof, update_lock=args.update_lock)

    if args.update_lock:
        lock = {
            "toolchain": f"{EXPECTED_GCC_VENDOR} {EXPECTED_GCC_VERSION}-1.1",
            "profiles": results if args.all else {
                **(json.loads(LOCK_PATH.read_text(encoding="utf-8")).get("profiles", {}) if LOCK_PATH.is_file() else {}),
                **results,
            },
        }
        LOCK_PATH.write_text(json.dumps(lock, indent=2) + "\n", encoding="utf-8", newline="\n")
        print(f"Updated pinned cross-OS hashes in {LOCK_PATH}")


if __name__ == "__main__":
    main()
