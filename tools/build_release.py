#!/usr/bin/env python3
"""One-command reproducible release builder for ZV-E10-Custom-LUT.

Default build produces the stable 9-file release (FW 2.02 & 2.03).
Optional FW 2.03 10-file dial builds require explicit opt-in flags:
  --experimental-zoom-lever                Standard FW 2.03 dial build (logging disabled)
  --zoom-probe                             Phase 1 read-only diagnostic probe (zero hooks)
  --zoom-passthrough                       Phase 2 count-only input passthrough build
  --zoom-dial-dryrun                       Phase 3 display-only virtual mode dial build
  --flight-diag                            Enable diagnostic logs in a separate output dir
"""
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
from camera_install import read_payloads, reject_diagnostic_payloads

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
    if "zvc_zoom_lever.bin" in files or mf.get("target_firmware") == "2.03":
        raise SystemExit("Refusing to sync experimental FW 2.03 zoom lever build into prebuilt/")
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
    p = argparse.ArgumentParser(description="Build the ZV-E10-Custom-LUT release (9-file stable default)")
    p.add_argument("--bundle", type=Path, default=PREBUILT / "zve10_looks.bin")
    p.add_argument("--experimental-zoom-lever", action="store_true",
                   help="Opt into the experimental FW 2.03-only 10-file zoom lever build")
    p.add_argument("--zoom-probe", action="store_true",
                   help="Build Phase 1 zero-hook read-only probe (implies --experimental-zoom-lever)")
    p.add_argument("--zoom-passthrough", action="store_true",
                   help="Build Phase 2 count-only input passthrough build (implies --experimental-zoom-lever)")
    p.add_argument("--zoom-dial-dryrun", action="store_true",
                   help="Build Phase 3 display-only virtual mode dial build (implies --experimental-zoom-lever)")
    mode = p.add_mutually_exclusive_group()
    mode.add_argument("--flight-diag", action="store_true",
                      help="Build with flight/crash logging in a separate flight-diag directory")
    mode.add_argument("--sync-prebuilt", action="store_true",
                      help="Verify manifest and copy the stable 9-file release set into prebuilt/")
    args = p.parse_args()

    if sum(bool(x) for x in (args.zoom_probe, args.zoom_passthrough, args.zoom_dial_dryrun)) > 1:
        p.error("--zoom-probe, --zoom-passthrough, and --zoom-dial-dryrun are mutually exclusive")
    zoom = args.experimental_zoom_lever or args.zoom_probe or args.zoom_passthrough or args.zoom_dial_dryrun
    if args.sync_prebuilt and zoom:
        p.error("--sync-prebuilt cannot be combined with experimental zoom lever flags")

    check_toolchain()

    py = sys.executable
    run([py, "-B", "src/style_menu/build.py", "--variant", "DA"])
    run([py, "-B", "src/lut_view/build_lut_view.py"])
    boot_cmd = [
        py, "-B", "src/zvc_boot/build_boot.py",
        "--bundle", str(args.bundle),
        "--reuse-prebuilt-module",
        "--lcd-ui-icons",
        "--no-write-trace",
        "--menu-touch",
    ]
    if zoom:
        boot_cmd.append("--zoom-lever")
    if args.zoom_probe:
        boot_cmd.append("--zoom-probe")
    elif args.zoom_passthrough:
        boot_cmd.append("--zoom-passthrough")
    elif args.zoom_dial_dryrun:
        boot_cmd.append("--zoom-dial-dryrun")
    if args.flight_diag:
        boot_cmd.append("--flight-diag")
    run(boot_cmd)

    if not (args.flight_diag or args.zoom_probe or args.zoom_passthrough or args.zoom_dial_dryrun):
        directory = BUILD_OUT.parent / "zoom-lever-203" / "manual-install" if zoom else BUILD_OUT
        reject_diagnostic_payloads(read_payloads(directory))

    if args.sync_prebuilt:
        sync_verified_prebuilt()


if __name__ == "__main__":
    main()
