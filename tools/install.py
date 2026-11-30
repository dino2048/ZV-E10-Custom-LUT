#!/usr/bin/env python3
"""Install a verified Custom LUT release using a ready ZV-E10 2.02/2.03 session."""
import sys
from pathlib import Path
from secrets import token_hex

from camera_install import (
    BUNDLE, Camera, CameraError, DEVICE_DIR, DISABLED, FILES, PRELOAD, PRELOAD_LINE,
    ROOT, UnknownResult, maintenance_lock, md5, parser, quote, read_payloads,
)


def install(camera, payloads, replace_bundle=False, skip_preload=False):
    camera.check()
    camera.shell(f"busybox mkdir -p {DEVICE_DIR}")
    with maintenance_lock(camera):
        install_locked(camera, payloads, replace_bundle, skip_preload)


def install_locked(camera, payloads, replace_bundle, skip_preload):
    paths = {name: f"{DEVICE_DIR}/{name}" for name in FILES}
    config = f"{DEVICE_DIR}/zvc.cfg"
    protected = {config: camera.digest(config)}
    if payloads[BUNDLE].startswith(b"ZVLOOK01\x02\0\0\0"):
        replace_bundle = True
    if not replace_bundle and (checksum := camera.digest(paths[BUNDLE])) is not None:
        protected[paths[BUNDLE]] = checksum
    previous = {
        path: camera.digest(path) for path in paths.values() if path not in protected
    }
    preload = None
    if not skip_preload:
        checksum = camera.digest(PRELOAD)
        preload = camera.read(PRELOAD, checksum) if checksum is not None else b""
        if PRELOAD_LINE not in (line.strip() for line in preload.splitlines()):
            previous[PRELOAD] = checksum
            preload += (b"\n" if preload and not preload.endswith(b"\n") else b"") + PRELOAD_LINE + b"\n"
        else:
            preload = None

    payloads_by_path = {paths[n]: payloads[n] for n in FILES if paths[n] in previous}
    if preload is not None:
        payloads_by_path[PRELOAD] = preload
    boot = paths["zvc_boot.elf"]
    boot_executable = previous[boot] is not None and camera.shell(
        f"if [ -x {boot} ]; then echo yes; else echo no; fi"
    ) == "yes"
    changed = {
        path: data for path, data in payloads_by_path.items()
        if previous[path] != md5(data) or (path == boot and not boot_executable)
    }
    if not changed:
        print("Installed files already match. User settings preserved.")
        return

    tx = token_hex(4)
    backup = f"{DEVICE_DIR}/backup-{tx}"
    stage = f"{DEVICE_DIR}/stage-{tx}"
    preload_stage = f"/etc/.zvc-{tx}"
    camera.shell(f"busybox mkdir {backup} {stage}")
    print(f"Backup directory: {backup}", flush=True)
    saved = {}
    staged = {}
    for index, (path, data) in enumerate(changed.items()):
        if previous[path] is not None:
            saved[path] = f"{backup}/{Path(path).name}"
            camera.copy_verified(path, saved[path], previous[path])
        staged[path] = f"{stage}/{index}"
        if path == PRELOAD:
            staged[path] = preload_stage
        camera.write_stage(data, staged[path])
        mode = "755" if path == paths["zvc_boot.elf"] else "644" if path in (PRELOAD, paths["libzvc_preload.so"]) else "600"
        camera.shell(f"busybox chmod {mode} {quote(staged[path])}")
    camera.shell("sync")

    for path, checksum in (previous | protected).items():
        camera.verify(path, checksum)
    was_disabled = camera.digest(DISABLED) is not None
    attempted = []
    owns_disable = False
    try:
        if not was_disabled:
            camera.shell(f"(set -C; : > {DISABLED})")
            owns_disable = True
            camera.verify(DISABLED, md5(b""))
            camera.shell("sync")
        for path, data in changed.items():
            # Mark attempted before rename so a failed readback also rolls it back.
            attempted.append(path)
            camera.promote(staged[path], path, md5(data))
        for path, checksum in protected.items():
            camera.verify(path, checksum)
        camera.shell(f"test -x {boot}")
        camera.shell("sync")
        if owns_disable:
            camera.remove(DISABLED)
            camera.shell("sync")
    except UnknownResult:
        raise
    except CameraError:
        if owns_disable and camera.digest(DISABLED) is None and attempted:
            camera.shell(f"(set -C; : > {DISABLED})")
            owns_disable = True
            camera.verify(DISABLED, md5(b""))
            camera.shell("sync")
        for path in reversed(attempted):
            if previous[path] is None:
                camera.remove(path)
            else:
                rollback = preload_stage + ".old" if path == PRELOAD else f"{stage}/rollback"
                camera.copy_verified(saved[path], rollback, previous[path])
                camera.promote(rollback, path, previous[path])
        camera.shell("sync")
        if owns_disable:
            camera.remove(DISABLED)
            camera.shell("sync")
        print(f"Rolled back changed files. Backup: {backup}", file=sys.stderr)
        raise
    print("Installation verified. Close the service session before restarting the camera.")
    try:
        camera.shell(f"busybox rmdir {stage}")
    except CameraError as exc:
        print(f"Staging cleanup failed: {exc}", file=sys.stderr)
    if was_disabled:
        print("The existing disable flag is still set.")


def main():
    p = parser(__doc__)
    p.add_argument("--payload-dir", type=Path, default=ROOT / "prebuilt")
    p.add_argument("--skip-preload", action="store_true")
    p.add_argument("--replace-bundle", action="store_true", help="Install the bundled looks over an existing bundle")
    args = p.parse_args()
    try:
        install(Camera(args), read_payloads(args.payload_dir), args.replace_bundle, args.skip_preload)
    except UnknownResult as exc:
        p.exit(1, f"Camera state uncertain: {exc}. Inspect backups and current file hashes before retrying.\n")
    except (CameraError, OSError, ValueError, KeyError) as exc:
        p.exit(1, f"{exc}\n")


if __name__ == "__main__":
    main()

