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


def _list_stored_packs(camera):
    """Return existing non-hidden .bin filenames currently inside /setting/zvc/packs/."""
    out = camera.shell(f"ls -1 {DEVICE_DIR}/packs 2>/dev/null || true")
    return [
        line.strip() for line in (out or "").splitlines()
        if line.strip() and not line.strip().startswith(".") and line.strip().lower().endswith(".bin")
    ]


def _migrate_legacy_active_pack(camera, existing_packs, preset_by_md5=None):
    """If packs/ is empty and a valid legacy 24-coef active bundle exists, copy it into packs/ before seeding presets."""
    if existing_packs:
        return existing_packs
    active = f"{DEVICE_DIR}/{BUNDLE}"
    checksum = camera.digest(active)
    if checksum is None:
        return existing_packs
    data = camera.read(active, checksum)
    if not is_24_coefficient_bundle(data):
        return existing_packs
    marker = f"{DEVICE_DIR}/last-sd-lut"
    marker_sum = camera.digest(marker)
    # If active bundle is byte-identical to an incoming preset pack and has no custom marker,
    # point last-sd-lut directly to that preset pack instead of creating a duplicate legacy-active.bin.
    if marker_sum is None and preset_by_md5 and checksum in preset_by_md5:
        matched_preset = preset_by_md5[checksum]
        camera.write_stage(matched_preset.encode("utf-8"), marker)
        camera.shell(f"busybox chmod 600 {quote(marker)}")
        camera.shell("sync")
        return existing_packs
    name = "legacy-active.bin"
    if marker_sum is not None:
        try:
            raw_name = camera.read(marker, marker_sum).decode("utf-8").strip()
            if (4 < len(raw_name) <= 64 and not raw_name.startswith(".") and raw_name.lower().endswith(".bin")
                    and "/" not in raw_name and "\\" not in raw_name
                    and all(32 <= ord(ch) < 127 or ord(ch) >= 128 for ch in raw_name)):
                name = raw_name
        except UnicodeError:
            pass
    dest, cur = stored_pack(camera, name)
    if dest is None or len(f"busybox chmod 600 {quote(dest)}") > 200:
        name = "legacy-active.bin"
        dest, cur = stored_pack(camera, name)
    if dest is not None and cur is None:
        camera.write_stage(data, dest)
        camera.shell(f"busybox chmod 600 {quote(dest)}")
        if marker_sum is None or name == "legacy-active.bin":
            camera.write_stage(name.encode("utf-8"), marker)
            camera.shell(f"busybox chmod 600 {quote(marker)}")
        camera.shell("sync")
        existing_packs = [Path(dest).name]
        print(f"Migrated existing active bundle into {dest} before seeding presets.")
    return existing_packs


def _seed_preset_packs_locked(camera, packs):
    preset_payloads = []
    preset_by_md5 = {}
    for pack in packs:
        data = pack.read_bytes()
        if not is_24_coefficient_bundle(data):
            continue
        digest = md5(data)
        preset_payloads.append((pack.name, data, digest))
        preset_by_md5.setdefault(digest, pack.name)
    if not preset_payloads:
        return
    camera.shell(f"busybox mkdir -p {DEVICE_DIR}/packs")
    existing_packs = _list_stored_packs(camera)
    existing_packs = _migrate_legacy_active_pack(camera, existing_packs, preset_by_md5)
    existing_digests = set()
    for fname in existing_packs:
        chk = camera.digest(f"{DEVICE_DIR}/packs/{fname}")
        if chk is not None:
            existing_digests.add(chk)
    max_menu_packs = 18
    added = 0
    for pack_name, data, digest in preset_payloads:
        if len(existing_packs) + added >= max_menu_packs:
            break
        if digest in existing_digests:
            continue
        dest, existing = stored_pack(camera, pack_name)
        if dest is None or existing is not None:
            continue
        if len(f"busybox chmod 600 {quote(dest)}") > 200:
            raise ValueError(f"pack filename exceeds camera shell command limit: {pack_name}")
        camera.write_stage(data, dest)
        camera.shell(f"busybox chmod 600 {quote(dest)}")
        existing_digests.add(digest)
        added += 1
    if added:
        camera.shell("sync")
        print(f"Seeded {added} preset look pack(s) into {DEVICE_DIR}/packs/.")


OPTIONAL_EXTRA_PACKS = frozenset({
    "12-spectral-kodak-print-16.bin",
    "13-spectral-fuji-slide-16.bin",
    "14-fuji-gfx-eterna55-10.bin",
})


def _select_seed_packs(bundles_dir, include_extras=False):
    if not bundles_dir or not bundles_dir.is_dir():
        return [], []
    all_packs = sorted(bundles_dir.glob("*.bin"))
    core = [p for p in all_packs if p.name not in OPTIONAL_EXTRA_PACKS]
    extras = [p for p in all_packs if p.name in OPTIONAL_EXTRA_PACKS]
    return (core + extras if include_extras else core), extras


def seed_preset_packs(camera, bundles_dir, include_extras=False):
    """Install bundled brand packs into /setting/zvc/packs/ without overwriting or crowding out existing user packs."""
    packs, _ = _select_seed_packs(bundles_dir, include_extras=include_extras)
    if not packs:
        return
    camera.check()
    camera.shell(f"busybox mkdir -p {DEVICE_DIR}")
    with maintenance_lock(camera):
        _seed_preset_packs_locked(camera, packs)


def main():
    p = parser(__doc__)
    p.add_argument("--payload-dir", type=Path, default=ROOT / "prebuilt")
    p.add_argument("--diagnostic", action="store_true",
                   help="Opt-in: install diagnostic logging build for troubleshooting (default installs clean release)")
    p.add_argument("--diagnostic-dir", type=Path, default=ROOT / "prebuilt-diag")
    p.add_argument("--bundles-dir", type=Path, default=ROOT / "looks" / "bundles",
                   help="Directory of preset .bin packs to seed into /setting/zvc/packs/")
    p.add_argument("--no-seed-packs", action="store_true", help="Skip seeding preset packs")
    extras_grp = p.add_mutually_exclusive_group()
    extras_grp.add_argument("--include-extras", action="store_true",
                            help="Also seed optional add-on packs (12-14: Spectral Darkroom & Fuji GFX Eterna 55)")
    extras_grp.add_argument("--no-extras", action="store_true",
                            help="Skip optional add-on packs (12-14) without prompting")
    p.add_argument("--skip-preload", action="store_true")
    p.add_argument("--replace-bundle", action="store_true", help="Install the bundled looks over an existing bundle")
    args = p.parse_args()

    include_extras = bool(args.include_extras)
    _, avail_extras = _select_seed_packs(args.bundles_dir, include_extras=False)
    if (not args.no_seed_packs and avail_extras and
            not args.include_extras and not args.no_extras and
            sys.stdin is not None and sys.stdin.isatty()):
        names = ", ".join(x.name for x in avail_extras)
        try:
            ans = input(
                f"Install {len(avail_extras)} optional add-on pack(s) ({names})? [y/N] "
                f"(是否同时预装这 {len(avail_extras)} 套可选扩展包？默认 N 不装): "
            ).strip().lower()
        except EOFError:
            ans = ""
        include_extras = ans in ("y", "yes")

    try:
        camera = Camera(args)
        if args.diagnostic:
            payloads = read_diagnostic_payloads(args.payload_dir, args.diagnostic_dir)
            print("Diagnostic build selected (opt-in): logs to /setting/zvc/flight.log, crash.log, and touch_diag.log (64 KiB cap).")
            print("Re-run tools/install.py without --diagnostic after troubleshooting to restore the clean release.")
        else:
            payloads = read_payloads(args.payload_dir)
        camera.check()
        camera.shell(f"busybox mkdir -p {DEVICE_DIR}")
        with maintenance_lock(camera):
            install_locked(camera, payloads, args.replace_bundle, args.skip_preload)
            if not args.no_seed_packs:
                packs, _ = _select_seed_packs(args.bundles_dir, include_extras=include_extras)
                if packs:
                    _seed_preset_packs_locked(camera, packs)
                if avail_extras and not include_extras:
                    print(
                        f"Tip: {len(avail_extras)} optional add-on pack(s) (12-14) are available in looks/bundles/ "
                        "(re-run with --include-extras or copy to SD ZVC/ to try them)."
                    )
    except UnknownResult as exc:
        p.exit(1, f"Camera state uncertain: {exc}. Inspect backups and current file hashes before retrying.\n")
    except (CameraError, OSError, ValueError, KeyError) as exc:
        p.exit(1, f"{exc}\n")


if __name__ == "__main__":
    main()

