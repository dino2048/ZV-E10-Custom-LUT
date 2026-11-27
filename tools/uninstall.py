#!/usr/bin/env python3
"""Disable Custom LUT and optionally remove its preload entry, preserving user data."""
from secrets import token_hex

from camera_install import (
    Camera, CameraError, DEVICE_DIR, DISABLED, PRELOAD, PRELOAD_LINE, UnknownResult,
    maintenance_lock, md5, parser,
)


def disable(camera, remove_preload=False):
    camera.check()
    if camera.shell(f"if [ -d {DEVICE_DIR} ]; then echo yes; else echo no; fi") == "no":
        raise CameraError(f"{DEVICE_DIR} does not exist; Custom LUT is not installed")
    with maintenance_lock(camera):
        disable_locked(camera, remove_preload)


def disable_locked(camera, remove_preload):
    original = camera.digest(DISABLED)
    if original is None:
        camera.shell(f"(set -C; : > {DISABLED})")
    camera.verify(DISABLED, original if original is not None else md5(b""))
    camera.shell("sync")
    if remove_preload and (checksum := camera.digest(PRELOAD)) is not None:
        raw = camera.read(PRELOAD, checksum)
        kept = b"".join(line for line in raw.splitlines(keepends=True) if line.strip() != PRELOAD_LINE)
        if kept != raw:
            tx = token_hex(4)
            backup = f"{DEVICE_DIR}/preload-{tx}.bak"
            stage = f"/etc/.zvc-{tx}"
            camera.copy_verified(PRELOAD, backup, checksum)
            print(f"Preload backup: {backup}", flush=True)
            camera.write_stage(kept, stage)
            camera.shell(f"busybox chmod 644 {stage}")
            camera.verify(PRELOAD, checksum)
            camera.promote(stage, PRELOAD, md5(kept))
            camera.shell("sync")
    print("Custom LUT disabled for the next startup. Camera files and settings preserved.")


def main():
    p = parser(__doc__)
    p.add_argument("--remove-preload", action="store_true", help="Also remove the plugin's preload entry")
    args = p.parse_args()
    try:
        disable(Camera(args), args.remove_preload)
    except (UnknownResult, CameraError, OSError, ValueError) as exc:
        p.exit(1, f"{exc}\n")


if __name__ == "__main__":
    main()

