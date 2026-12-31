#!/usr/bin/env python3
"""Install a verified Custom LUT release using a ready ZV-E10 2.02/2.03 session."""
import json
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


def _known_official_pack_md5s(extra_bytes=()):
    known = set()
    for data in extra_bytes:
        if data:
            known.add(md5(data))
    packs_hist, _ = _load_official_pack_history()
    known.update(packs_hist.keys())
    bundles_dir = ROOT / "looks" / "bundles"
    if bundles_dir.is_dir():
        for p in bundles_dir.glob("*.bin"):
            try:
                known.add(md5(p.read_bytes()))
            except OSError:
                pass
    return known


def cleanup_binary_backups(camera, current_backup, saved, official_md5s=None):
    """Remove obsolete plugin binary and official-pack backups after verified install, keeping only user LUT bundles."""
    keep_names = {BUNDLE, "stored-pack.bin"}
    known = _known_official_pack_md5s() if official_md5s is None else set(official_md5s)
    kept_any = False
    for path, bak in saved.items():
        if Path(bak).name in keep_names:
            bak_chk = camera.digest(bak)
            if bak_chk is not None and bak_chk in known:
                try:
                    camera.remove(bak)
                except CameraError:
                    kept_any = True
            else:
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
            f"busybox rm -f {DEVICE_DIR}/backup-*/style_menu.bin {DEVICE_DIR}/backup-*/lut_view.bin"
        )
        # Reclaim historical backup-*/zve10_looks.bin and stored-pack.bin if they are known unmodified official packs.
        if known:
            out = camera.shell(
                f"ls -1 {DEVICE_DIR}/backup-*/{BUNDLE} {DEVICE_DIR}/backup-*/stored-pack.bin 2>/dev/null || true"
            )
            for line in out.splitlines():
                bak_path = line.strip()
                if not bak_path.startswith(f"{DEVICE_DIR}/backup-"):
                    continue
                bak_chk = camera.digest(bak_path)
                if bak_chk is not None and bak_chk in known:
                    try:
                        camera.remove(bak_path)
                    except CameraError:
                        pass
        camera.shell(f"busybox rmdir {DEVICE_DIR}/backup-* 2>/dev/null || true")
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


OFFICIAL_HASHES_PATH = ROOT / "looks" / "official_pack_hashes.json"


def _load_official_pack_history(hashes_path=OFFICIAL_HASHES_PATH):
    """Return (pack_md5_to_canonical, look_payload_md5_to_id) for unmodified past official releases."""
    if not hashes_path or not hashes_path.is_file():
        return {}, {}
    data = json.loads(hashes_path.read_text(encoding="utf-8"))
    raw_packs = data.get("historical_md5_to_canonical", {})
    raw_looks = data.get("historical_look_payload_md5_to_id", {})
    packs = {k.lower(): v for k, v in raw_packs.items() if isinstance(k, str) and isinstance(v, str)}
    looks = {k.lower(): v for k, v in raw_looks.items() if isinstance(k, str) and isinstance(v, str)}
    return packs, looks


def _v2_entry_payload_md5(entry):
    """MD5 of pure color core (flags + matrix + coef + gamma96 + grid1620 + coef24), independent of names/order."""
    return md5(entry[100:104] + entry[112:2200])


def _index_official_v2_entries(available_by_name):
    """Build (latest_entries_by_id, current_payload_md5s) from current official v2 bundles."""
    entries_by_id = {}
    current_pmd5s = set()
    for _, (blob, _) in available_by_name.items():
        if not is_24_coefficient_bundle(blob):
            continue
        count, stride = struct.unpack_from("<II", blob, 12)
        if stride != 2204:
            continue
        for i in range(count):
            e = blob[20 + i * stride : 20 + (i + 1) * stride]
            lid = e[:32].rstrip(b"\0").decode("utf-8", errors="replace")
            pmd5 = _v2_entry_payload_md5(e)
            current_pmd5s.add(pmd5)
            entries_by_id.setdefault(lid, e)
    return entries_by_id, current_pmd5s


def refresh_custom_bundle_bytes(raw, look_history, latest_entries_by_id, current_payload_md5s):
    """In-place upgrade old official looks inside a user-assembled/renamed v2 bundle.

    Preserves bundle filename, slot order, custom display_name (including CJK), and defaults;
    only swaps revision, flags, and the 2,088-byte color payload for slots whose color-core MD5
    matches a known historical official look. Truly self-trained looks are never modified.
    Returns (updated_bytes, upgraded_count, self_trained_count).
    """
    if not is_24_coefficient_bundle(raw):
        return raw, 0, 0
    count, stride = struct.unpack_from("<II", raw, 12)
    if stride != 2204:
        return raw, 0, 0
    new_entries = []
    upgraded = 0
    self_trained = 0
    for i in range(count):
        e = raw[20 + i * stride : 20 + (i + 1) * stride]
        pmd5 = _v2_entry_payload_md5(e)
        target_id = look_history.get(pmd5)
        new_e = latest_entries_by_id.get(target_id) if target_id else None
        if new_e is not None and _v2_entry_payload_md5(new_e) != pmd5:
            swapped_body = e[0:96] + new_e[96:104] + e[104:112] + new_e[112:2200]
            swapped_e = swapped_body + struct.pack("<I", zlib.crc32(swapped_body) & 0xFFFFFFFF)
            new_entries.append(swapped_e)
            upgraded += 1
        else:
            new_entries.append(e)
            if pmd5 not in current_payload_md5s:
                self_trained += 1
    if not upgraded:
        return raw, 0, self_trained
    body = raw[:20] + b"".join(new_entries)
    updated = body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)
    if not is_24_coefficient_bundle(updated):
        raise ValueError("repacked custom bundle failed v2 validation")
    return updated, upgraded, self_trained


def _atomic_write_pack(camera, dest, data, expected_md5):
    tmp = f"{dest}.tmp"
    camera.write_stage(data, tmp)
    camera.shell(f"busybox chmod 600 {quote(tmp)}")
    camera.promote(tmp, dest, expected_md5)


def _update_last_sd_lut_if_matches(camera, old_name, new_name):
    if old_name == new_name:
        return
    marker = f"{DEVICE_DIR}/last-sd-lut"
    marker_sum = camera.digest(marker)
    if marker_sum is None:
        return
    try:
        cur = camera.read(marker, marker_sum).decode("utf-8").strip()
    except UnicodeError:
        return
    if cur == old_name:
        camera.write_stage(new_name.encode("utf-8"), marker)
        camera.shell(f"busybox chmod 600 {quote(marker)}")


def _seed_preset_packs_locked(camera, packs, *, all_available_packs=None,
                              refresh_official=True, official_history=None,
                              look_history=None, upgrade_custom_packs=None):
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

    available_by_name = {name: (data, digest) for name, data, digest in preset_payloads}
    for pack in (all_available_packs or ()):
        if pack.name in available_by_name:
            continue
        data = pack.read_bytes()
        if is_24_coefficient_bundle(data):
            available_by_name[pack.name] = (data, md5(data))

    if official_history is None or look_history is None:
        loaded_packs, loaded_looks = _load_official_pack_history()
        history = loaded_packs if official_history is None else official_history
        look_hist = loaded_looks if look_history is None else look_history
    else:
        history = official_history
        look_hist = look_history

    camera.shell(f"busybox mkdir -p {DEVICE_DIR}/packs")
    existing_packs = _list_stored_packs(camera)
    existing_packs = _migrate_legacy_active_pack(camera, existing_packs, preset_by_md5)

    # Refresh unmodified historical official packs in-place (never touch user-created/modified packs).
    # When refresh_official is None, ask interactively (or print a tip non-interactively) so the user stays in control.
    refreshed = 0
    if refresh_official is not False and history:
        official_plan = []  # (kind, src_path, src_name, canonical, dest_path, new_data, new_digest, remove_only)
        for fname in list(existing_packs):
            fpath = f"{DEVICE_DIR}/packs/{fname}"
            chk = camera.digest(fpath)
            if chk is None or chk not in history:
                continue
            canonical = history[chk]
            target_entry = available_by_name.get(canonical)
            if target_entry is None:
                continue
            new_data, new_digest = target_entry
            if new_digest == chk and fname == canonical:
                continue
            target_dest, target_existing = stored_pack(camera, canonical)
            if target_dest is None or len(f"busybox chmod 600 {quote(target_dest)}") > 200:
                continue
            if fname != canonical and target_existing is not None:
                if target_existing != new_digest and target_existing not in history:
                    # A user-modified pack occupies the canonical name; never overwrite it.
                    continue
                if target_existing == new_digest:
                    official_plan.append(("pack", fpath, fname, canonical, target_dest, new_data, new_digest, True))
                    continue
            official_plan.append(("pack", fpath, fname, canonical, target_dest, new_data, new_digest, False))

        active = f"{DEVICE_DIR}/{BUNDLE}"
        active_chk = camera.digest(active)
        if active_chk is not None and active_chk in history:
            canonical = history[active_chk]
            target_entry = available_by_name.get(canonical)
            if target_entry is not None:
                new_data, new_digest = target_entry
                if new_digest != active_chk:
                    official_plan.append(("active", active, BUNDLE, canonical, active, new_data, new_digest, False))

        if official_plan:
            do_refresh = False
            labels = [canonical for kind, _, _, canonical, _, _, _, _ in official_plan if kind == "pack"]
            if not labels:
                labels = [canonical for _, _, _, canonical, _, _, _, _ in official_plan]
            if refresh_official is True:
                do_refresh = True
            elif refresh_official is None and sys.stdin is not None and sys.stdin.isatty():
                shown = ", ".join(labels[:5]) + ("..." if len(labels) > 5 else "")
                try:
                    ans = input(
                        f"Found {len(official_plan)} outdated official look pack(s) on camera ({shown}). "
                        f"Upgrade them to the latest official versions (user packs untouched)? [Y/n] "
                        f"(检测到机内有 {len(official_plan)} 个旧版官方滤镜包，是否升级到最新官方版，不动任何自建包？默认 Y): "
                    ).strip().lower()
                except EOFError:
                    ans = ""
                do_refresh = ans in ("", "y", "yes")
            else:
                # Non-interactive default: upgrade unmodified official packs unless --no-refresh-official is passed.
                do_refresh = True

            if do_refresh:
                for kind, fpath, fname, canonical, target_dest, new_data, new_digest, remove_only in official_plan:
                    if kind == "active":
                        _atomic_write_pack(camera, active, new_data, new_digest)
                        print(f"Refreshed active official bundle {active} -> {canonical}.")
                    elif remove_only:
                        camera.remove(fpath)
                        _update_last_sd_lut_if_matches(camera, fname, canonical)
                    else:
                        _atomic_write_pack(camera, target_dest, new_data, new_digest)
                        if fname != canonical:
                            camera.remove(fpath)
                            _update_last_sd_lut_if_matches(camera, fname, canonical)
                    refreshed += 1

        if refreshed:
            camera.shell("sync")
            existing_packs = _list_stored_packs(camera)
            print(f"Refreshed {refreshed} unmodified historical official pack(s) (user packs untouched).")

    # Layer 2: inspect non-official (user-assembled / renamed) packs for old official looks by color-core MD5.
    if refresh_official is not False and look_hist and upgrade_custom_packs is not False:
        current_pack_md5s = {d for _, d in available_by_name.values()}
        latest_entries_by_id, current_pmd5s = _index_official_v2_entries(available_by_name)
        custom_candidates = []  # (path, display_label, old_md5, updated_bytes, upgraded_cnt)
        self_trained_total = 0

        active_path = f"{DEVICE_DIR}/{BUNDLE}"
        active_chk = camera.digest(active_path)
        scan_targets = [(f"{DEVICE_DIR}/packs/{fn}", fn) for fn in existing_packs]
        seen_custom_md5s = {}

        for path, label in scan_targets:
            chk = camera.digest(path)
            if chk is None or chk in current_pack_md5s:
                continue
            raw = camera.read(path, chk)
            updated, up_cnt, st_cnt = refresh_custom_bundle_bytes(
                raw, look_hist, latest_entries_by_id, current_pmd5s
            )
            self_trained_total += st_cnt
            if up_cnt > 0:
                custom_candidates.append((path, label, chk, updated, up_cnt))
                seen_custom_md5s[chk] = (updated, up_cnt)

        if active_chk is not None and active_chk not in current_pack_md5s:
            if active_chk in seen_custom_md5s:
                upd_act, up_cnt = seen_custom_md5s[active_chk]
                custom_candidates.append((active_path, BUNDLE, active_chk, upd_act, up_cnt))
            else:
                raw_act = camera.read(active_path, active_chk)
                upd_act, up_cnt, st_cnt = refresh_custom_bundle_bytes(
                    raw_act, look_hist, latest_entries_by_id, current_pmd5s
                )
                self_trained_total += st_cnt
                if up_cnt > 0:
                    custom_candidates.append((active_path, BUNDLE, active_chk, upd_act, up_cnt))

        if custom_candidates:
            do_upgrade = False
            pack_labels = [lbl for _, lbl, _, _, _ in custom_candidates if lbl != BUNDLE]
            total_slots = sum(cnt for _, lbl, _, _, cnt in custom_candidates if lbl != BUNDLE) or sum(
                cnt for _, _, _, _, cnt in custom_candidates
            )
            if upgrade_custom_packs is True:
                do_upgrade = True
            elif upgrade_custom_packs is None and sys.stdin is not None and sys.stdin.isatty():
                shown = ", ".join(pack_labels[:5]) + ("..." if len(pack_labels) > 5 else "")
                try:
                    ans = input(
                        f"Found {total_slots} outdated official look(s) inside custom/assembled pack(s) ({shown}). "
                        f"Upgrade their color parameters in-place while keeping your pack names, order & custom display names? [Y/n] "
                        f"(检测到自建/拼包中包含 {total_slots} 款旧版官方滤镜，推荐原地无损换芯升级、保留包名/顺序和中文名？默认 Y): "
                    ).strip().lower()
                except EOFError:
                    ans = ""
                do_upgrade = ans in ("", "y", "yes")
            else:
                # Non-interactive default: upgrade outdated official looks in-place unless --no-upgrade-custom-packs is passed.
                do_upgrade = True

            if do_upgrade:
                for path, label, _, updated, _ in custom_candidates:
                    _atomic_write_pack(camera, path, updated, md5(updated))
                camera.shell("sync")
                print(
                    f"Upgraded {total_slots} official look(s) inside {len(pack_labels) or 1} custom/assembled pack(s) "
                    "(pack names, slot order, custom display names & self-trained looks preserved)."
                )

        if self_trained_total > 0:
            print(
                f"Note: {self_trained_total} self-trained custom look(s) left untouched "
                "(retrain with the latest training/fit_look.py if you want the updated pipeline)."
            )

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


def seed_preset_packs(camera, bundles_dir, include_extras=False, refresh_official=True):
    """Install bundled brand packs into /setting/zvc/packs/ and refresh unmodified historical official packs."""
    packs, extras = _select_seed_packs(bundles_dir, include_extras=include_extras)
    if not packs:
        return
    camera.check()
    camera.shell(f"busybox mkdir -p {DEVICE_DIR}")
    with maintenance_lock(camera):
        _seed_preset_packs_locked(
            camera, packs,
            all_available_packs=packs + extras,
            refresh_official=refresh_official,
        )


def main():
    p = parser(__doc__)
    p.add_argument("--payload-dir", type=Path, default=ROOT / "prebuilt")
    p.add_argument("--diagnostic", action="store_true",
                   help="Opt-in: install diagnostic logging build for troubleshooting (default installs clean release)")
    p.add_argument("--diagnostic-dir", type=Path, default=ROOT / "prebuilt-diag")
    p.add_argument("--bundles-dir", type=Path, default=ROOT / "looks" / "bundles",
                   help="Directory of preset .bin packs to seed into /setting/zvc/packs/")
    p.add_argument("--no-seed-packs", action="store_true", help="Skip seeding preset packs")
    refresh_grp = p.add_mutually_exclusive_group()
    refresh_grp.add_argument("--refresh-official", action="store_true",
                             help="Upgrade unmodified historical official packs already stored on camera without prompting")
    refresh_grp.add_argument("--no-refresh-official", action="store_true",
                             help="Do not refresh historical official packs already stored on camera")
    custom_grp = p.add_mutually_exclusive_group()
    custom_grp.add_argument("--upgrade-custom-packs", action="store_true",
                            help="Also in-place upgrade outdated official looks inside user-assembled/renamed packs without prompting")
    custom_grp.add_argument("--no-upgrade-custom-packs", action="store_true",
                            help="Skip upgrading outdated official looks inside user-assembled/renamed packs")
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
                packs, extras = _select_seed_packs(args.bundles_dir, include_extras=include_extras)
                if packs:
                    refresh_official = (
                        True if args.refresh_official else
                        False if args.no_refresh_official else None
                    )
                    upgrade_custom = (
                        True if args.upgrade_custom_packs else
                        False if args.no_upgrade_custom_packs else None
                    )
                    _seed_preset_packs_locked(
                        camera, packs,
                        all_available_packs=packs + extras,
                        refresh_official=refresh_official,
                        upgrade_custom_packs=upgrade_custom,
                    )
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

