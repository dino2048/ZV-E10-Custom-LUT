#!/usr/bin/env python3
"""One-command reproducible release builder for ZV-E10-Custom-LUT (10-file set)."""
import argparse
import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "src"))
from arm_toolchain import EXPECTED_GCC_VENDOR, EXPECTED_GCC_VERSION, arm_gcc_version_line

BUILD_OUT = ROOT / "src/zvc_boot/build/lcd-ui-icons-release/manual-install"
PREBUILT = ROOT / "prebuilt"


def run(cmd: list[str]) -> None:
    print("+", " ".join(str(c) for c in cmd))
    subprocess.run(cmd, cwd=ROOT, check=True)


def check_toolchain() -> None:
    ver = arm_gcc_version_line()
    print(f"ARM GCC: {ver}")
    if EXPECTED_GCC_VENDOR not in ver or EXPECTED_GCC_VERSION not in ver:
        print(
            f"WARNING: Cross-OS bit-for-bit reproducible builds are pinned to "
            f"{EXPECTED_GCC_VENDOR} {EXPECTED_GCC_VERSION}-1.1. "
            f"Other toolchains may produce different hashes or exceed size caps.",
            file=sys.stderr,
        )


def sync_verified_prebuilt() -> None:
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
    print(f"Verified and synced {len(files)} payloads + manifest.json to {PREBUILT}")


def main() -> None:
    p = argparse.ArgumentParser(description="Build the full 10-file ZV-E10-Custom-LUT release")
    p.add_argument("--bundle", type=Path, default=PREBUILT / "zve10_looks.bin")
    mode = p.add_mutually_exclusive_group()
    mode.add_argument("--flight-diag", action="store_true",
                      help="Build with flight/crash logging in lcd-ui-icons-release/flight-diag")
    mode.add_argument("--sync-prebuilt", action="store_true",
                   help="Verify manifest and copy the 10-file release set into prebuilt/")
    args = p.parse_args()

    check_toolchain()

    py = sys.executable
    run([py, "-B", "src/style_menu/build.py", "--variant", "DA"])
    run([py, "-B", "src/lut_view/build_lut_view.py"])
    run([py, "-B", "src/zvc_boot/build_boot.py",
         "--bundle", str(args.bundle),
         "--reuse-prebuilt-module",
         "--lcd-ui-icons",
         "--no-write-trace",
         "--menu-touch",
         "--zoom-lever", *(["--flight-diag"] if args.flight_diag else [])])

    if args.sync_prebuilt:
        sync_verified_prebuilt()


if __name__ == "__main__":
    main()
