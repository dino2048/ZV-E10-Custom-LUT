#!/usr/bin/env python3
"""Collect read-only diagnostic status for ZV-E10 Custom LUT (2.02 / 2.03)."""
import json
from pathlib import Path
import sys

from camera_install import (
    Camera, CameraError, DEVICE_DIR, DISABLED, FILES, LOCK, OPTIONAL_IMAGES,
    PRELOAD, SUPPORTED_SESSIONS, UnknownResult, parser,
)


def _safe_shell(camera, command):
    try:
        return {"ok": True, "output": camera.shell(command)}
    except (CameraError, UnknownResult) as exc:
        return {"ok": False, "error": str(exc)}


def collect_diagnostics(camera):
    if not camera.args.toolkit_client.is_file():
        raise ValueError("toolkit client does not exist")
    state = json.loads((camera.args.session_dir / "state.json").read_text(encoding="utf-8"))
    expected_version = SUPPORTED_SESSIONS.get((state.get("backend"), state.get("firmware")))
    if state.get("state") != "ready" or expected_version is None:
        raise ValueError("a ready ZV-E10 2.02 (terminal) or 2.03 (jiritsu) session is required")

    version = _safe_shell(camera, "cat /version.txt")
    modules = _safe_shell(camera, "cat /proc/modules")
    if modules.get("ok"):
        zvc_lines = [line for line in modules["output"].splitlines() if "zvc" in line]
        lsmod_zvc = {"ok": True, "loaded": bool(zvc_lines), "output": "\n".join(zvc_lines)}
    else:
        lsmod_zvc = modules

    report = {
        "session": {
            "state": state.get("state"),
            "backend": state.get("backend"),
            "firmware": state.get("firmware"),
            "write_mode": state.get("write_mode"),
        },
        "expected_version": expected_version,
        "version_txt": version,
        "version_match": version.get("ok") and version.get("output") == expected_version,
        "preload": _safe_shell(camera, f"cat {PRELOAD}"),
        "device_dir": _safe_shell(camera, f"ls -la {DEVICE_DIR}"),
        "md5": {},
        "flags": {
            "disabled": _safe_shell(camera, f"ls -la {DISABLED}"),
            "maintenance_lock": _safe_shell(camera, f"ls -ld {LOCK}"),
            "boot_guard": _safe_shell(camera, f"ls -la {DEVICE_DIR}/boot.guard"),
        },
        "lsmod_zvc": lsmod_zvc,
        "boot_log": _safe_shell(camera, "cat /tmp/zvc_boot.log"),
        "flight_log": _safe_shell(camera, f"busybox tail -n 120 {DEVICE_DIR}/flight.log"),
        "crash_log": _safe_shell(camera, f"busybox tail -n 120 {DEVICE_DIR}/crash.log"),
        "touch_diag_log": _safe_shell(camera, f"busybox tail -n 120 {DEVICE_DIR}/touch_diag.log"),
        "menu_touch_cfg": _safe_shell(camera, f"cat {DEVICE_DIR}/menu_touch.cfg"),
        "warmboot_dmesg": _safe_shell(camera, "busybox dmesg | busybox grep -i -E 'WARMBOOT|liro resume' || true"),
    }
    for name in (*FILES, *OPTIONAL_IMAGES, "zvc.cfg"):
        path = f"{DEVICE_DIR}/{name}"
        report["md5"][name] = _safe_shell(camera, f"busybox md5sum {path}")
    return report


def main():
    p = parser(__doc__)
    p.add_argument("--output", type=Path, help="Optional JSON file path to save the diagnostic report")
    args = p.parse_args()
    try:
        report = collect_diagnostics(Camera(args))
    except (CameraError, UnknownResult, OSError, ValueError) as exc:
        p.exit(1, f"{exc}\n")
    text = json.dumps(report, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(text, encoding="utf-8")
        print(f"Diagnostics saved to {args.output}")
    else:
        sys.stdout.write(text)


if __name__ == "__main__":
    main()
