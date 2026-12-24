#!/usr/bin/env python3
"""Install a verified Custom LUT release using a ready ZV-E10 2.02/2.03 session."""
import struct
import sys
import zlib
from pathlib import Path
from secrets import token_hex

from camera_install import (
    BUNDLE, Camera, CameraError, DEVICE_DIR, DISABLED, FILES, OPTIONAL_IMAGES, PRELOAD, PRELOAD_LINE,
    ROOT, UnknownResult, maintenance_lock, md5, parser, quote, read_diagnostic_payloads, read_payloads,
)


def install(camera, payloads, replace_bundle=False, skip_preload=False):
    camera.check()
    camera.shell(f"busybox mkdir -p {DEVICE_DIR}")
    with maintenance_lock(camera):
        install_locked(camera, payloads, replace_bundle, skip_preload)


def is_24_coefficient_bundle(data):
    if len(data) < 24 or data[:12] != b"ZVLOOK01\x02\0\0\0":
        return False
    count, stride = struct.unpack_from("<II", data, 12)
    if not 1 <= count <= 18 or stride != 2204 or len(data) != 24 + count * stride:
        return False
    if zlib.crc32(data[:-4]) != struct.unpack_from("<I", data, len(data) - 4)[0]:
        return False
    for slot in range(count):
        start = 20 + slot * stride
        end = start + stride - 4
        if (struct.unpack_from("<I", data, start + 100)[0] not in (2, 3) or
                zlib.crc32(data[start:end]) != struct.unpack_from("<I", data, end)[0]):
            return False
    return True


def disk_name(name):
    return "".join(chr(b) if b < 128 and b != 37 else f"%{b:02X}" for b in name.encode())


def stored_pack(camera, name):
    """Resolve logical UTF-8 names exactly as the camera's pack store does."""
    disk = disk_name(name)
    if len(disk) > 255:
        return None, None
    path = f"{DEVICE_DIR}/packs/{disk}"
    checksum = camera.digest(path)
    if checksum is None and disk != name and name.isascii():
        # A legacy literal may exist, unless it encodes another pack.
        from urllib.parse import unquote
        decoded = unquote(name, errors="replace")
        canonical = disk_name(decoded)
        if canonical.lower() != name.lower():
            legacy = f"{DEVICE_DIR}/packs/{name}"
            old = camera.digest(legacy)
            if old is not None:
                return legacy, old
    return path, checksum


def active_stored_pack(camera, protected):
    marker = f"{DEVICE_DIR}/last-sd-lut"
    checksum = camera.digest(marker)
    if checksum is None:
        return None
    protected[marker] = checksum
    try:
        name = camera.read(marker, checksum).decode("utf-8")
    except UnicodeError:
        return None
    if (len(name.encode("utf-8")) > 255 or name.startswith(".") or len(name) <= 4 or
            not name.lower().endswith(".bin") or "/" in name or "\\" in name or
            any(ord(ch) < 32 or ord(ch) == 127 for ch in name)):
        return None
    path, checksum = stored_pack(camera, name)
    return (path, checksum) if checksum is not None else None


def cleanup_binary_backups(camera, current_backup, saved):
    """Remove obsolete plugin binary backups after verified install, keeping only replaced user LUT bundles."""
    keep_names = {BUNDLE, "stored-pack.bin"}
    kept_any = False
    for path, bak in saved.items():
        if Path(bak).name in keep_names:
            kept_any = True
        else:
            try:
                camera.remove(bak)
            except CameraError:
                pass
    try:
        if not kept_any:
            camera.shell(f"busybox rmdir {quote(current_backup)} 2>/dev/null || true")
        # Also reclaim space from accumulated plugin binary backups left by older releases.
        camera.shell(
            f"busybox rm -f {DEVICE_DIR}/backup-*/zvc_* {DEVICE_DIR}/backup-*/libzvc_preload.so "
            f"{DEVICE_DIR}/backup-*/ld.so.preload"
        )
        camera.shell(
            f"busybox rm -f {DEVICE_DIR}/backup-*/style_menu.bin {DEVICE_DIR}/backup-*/lut_view.bin; "
            f"busybox rmdir {DEVICE_DIR}/backup-* 2>/dev/null || true"
        )
    except CameraError:
        pass


def install_locked(camera, payloads, replace_bundle, skip_preload):
    names = (*FILES, *(name for name in OPTIONAL_IMAGES if name in payloads))
    paths = {name: f"{DEVICE_DIR}/{name}" for name in names}
    config = f"{DEVICE_DIR}/zvc.cfg"
    protected = {config: camera.digest(config)}
    active = paths[BUNDLE]
    checksum = camera.digest(active)
    if not replace_bundle and checksum is not None:
        if (not payloads[BUNDLE].startswith(b"ZVLOOK01\x02\0\0\0") or
                is_24_coefficient_bundle(camera.read(active, checksum))):
            protected[active] = checksum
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

    payloads_by_path = {paths[n]: payloads[n] for n in names if paths[n] in previous}
    if active in payloads_by_path and (stored := active_stored_pack(camera, protected)):
        path, checksum = stored
        previous[path] = checksum
        payloads_by_path[path] = payloads[BUNDLE]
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
    saved = {}
    staged = {}
    for index, (path, data) in enumerate(changed.items()):
        if previous[path] is not None:
            name = "stored-pack.bin" if path.startswith(f"{DEVICE_DIR}/packs/") else Path(path).name
            saved[path] = f"{backup}/{name}"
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
    print("Tip: Want your own film looks? Train custom .cube/.dcp/TIFF pairs with training/fit_look.py (see training/README.md).")
    try:
        zvm_out = camera.shell("ls /setting/zvm/libzvm_preload.so 2>/dev/null || true")
        if "libzvm_preload.so" not in (zvm_out or ""):
            print("Tip: Companion plugin ZV-E10-Mods (https://github.com/dino2048/ZV-E10-Mods) adds ISO AUTO Min. SS + in-memory 5 GHz Wi-Fi (both recommended, zero /usr edits, coexists with Custom LUT; legacy 5 GHz firmware-patch users can migrate via its detect + restore-legacy-5g).")
    except Exception:
        pass
    try:
        camera.shell(f"busybox rmdir {stage}")
    except CameraError as exc:
        print(f"Staging cleanup failed: {exc}", file=sys.stderr)
    cleanup_binary_backups(camera, backup, saved)
    if any(Path(b).name in (BUNDLE, "stored-pack.bin") for b in saved.values()):
        print(f"User bundle backup: {backup}", flush=True)
    if was_disabled:
        print("The existing disable flag is still set.")


def seed_preset_packs(camera, bundles_dir):
    """Install bundled brand packs into /setting/zvc/packs/ without overwriting existing packs."""
    if not bundles_dir or not bundles_dir.is_dir():
        return
    packs = sorted(bundles_dir.glob("*.bin"))
    if not packs:
        return
    camera.shell(f"busybox mkdir -p {DEVICE_DIR}/packs")
    added = 0
    for pack in packs:
        data = pack.read_bytes()
        if not is_24_coefficient_bundle(data):
            continue
        dest, existing = stored_pack(camera, pack.name)
        if dest is None or existing is not None:
            continue
        camera.write_stage(data, dest)
        camera.shell(f"busybox chmod 600 {quote(dest)}")
        added += 1
    if added:
        camera.shell("sync")
        print(f"Seeded {added} preset look pack(s) into {DEVICE_DIR}/packs/.")


def main():
    p = parser(__doc__)
    p.add_argument("--payload-dir", type=Path, default=ROOT / "prebuilt")
    p.add_argument("--diagnostic", action="store_true",
                   help="Opt-in: install diagnostic logging build for troubleshooting (default installs clean release)")
    p.add_argument("--diagnostic-dir", type=Path, default=ROOT / "prebuilt-diag")
    p.add_argument("--bundles-dir", type=Path, default=ROOT / "looks" / "bundles",
                   help="Directory of preset .bin packs to seed into /setting/zvc/packs/")
    p.add_argument("--no-seed-packs", action="store_true", help="Skip seeding preset packs")
    p.add_argument("--skip-preload", action="store_true")
    p.add_argument("--replace-bundle", action="store_true", help="Install the bundled looks over an existing bundle")
    args = p.parse_args()
    try:
        camera = Camera(args)
        if args.diagnostic:
            payloads = read_diagnostic_payloads(args.payload_dir, args.diagnostic_dir)
            print("Diagnostic build selected (opt-in): logs to /setting/zvc/flight.log, crash.log, and touch_diag.log (64 KiB cap).")
            print("Re-run tools/install.py without --diagnostic after troubleshooting to restore the clean release.")
        else:
            payloads = read_payloads(args.payload_dir)
        install(camera, payloads, args.replace_bundle, args.skip_preload)
        if not args.no_seed_packs:
            seed_preset_packs(camera, args.bundles_dir)
    except UnknownResult as exc:
        p.exit(1, f"Camera state uncertain: {exc}. Inspect backups and current file hashes before retrying.\n")
    except (CameraError, OSError, ValueError, KeyError) as exc:
        p.exit(1, f"{exc}\n")


if __name__ == "__main__":
    main()

