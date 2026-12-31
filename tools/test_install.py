"""Offline regressions for the public installers and the preset bundle CLI."""
import contextlib
import hashlib
import io
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from types import SimpleNamespace
from unittest.mock import patch

from camera_install import (
    BUNDLE, Camera, CameraError, DEVICE_DIR, DIAG_FILES, DISABLED, FILES, LCD_ICONS, LCD_UI, LOCK, PRELOAD, PRELOAD_LINE,
    ROOT, UnknownResult, md5, read_diagnostic_payloads, read_payloads,
)
from install import install
from uninstall import disable
from diagnose import collect_diagnostics


class MemoryCamera:
    def __init__(self):
        self.bundled = read_payloads(ROOT / "prebuilt")
        self.files = {
            f"{DEVICE_DIR}/{name}": b"prior:" + name.encode() for name in FILES
        }
        self.files.update({
            f"{DEVICE_DIR}/zvc.cfg": b"user adjustments",
            PRELOAD: b"/etc/another.so\n",
        })
        self.commands = []
        self.fail = None
        self.promotions = []
        self.locked = False

    def check(self):
        pass

    def shell(self, cmd):
        self.commands.append(cmd)
        if cmd == f"busybox mkdir {LOCK}":
            if self.locked:
                raise CameraError("maintenance already active")
            self.locked = True
        elif cmd == f"busybox rmdir {LOCK}":
            self.locked = False
        if cmd.startswith("(set -C; : > "):
            assert DISABLED not in self.files
            self.files[DISABLED] = b""
        if cmd.startswith(f"busybox rm -f {DEVICE_DIR}/backup-*/zvc_"):
            for k in list(self.files):
                if k.startswith(f"{DEVICE_DIR}/backup-/") or k.startswith(f"{DEVICE_DIR}/backup-"):
                    bn = Path(k).name
                    if bn.startswith("zvc_") or bn in ("libzvc_preload.so", "ld.so.preload"):
                        self.files.pop(k, None)
        if cmd.startswith(f"busybox rm -f {DEVICE_DIR}/backup-*/style_menu.bin"):
            for k in list(self.files):
                if k.startswith(f"{DEVICE_DIR}/backup-"):
                    if Path(k).name in ("style_menu.bin", "lut_view.bin"):
                        self.files.pop(k, None)
        if cmd.startswith(f"ls -1 {DEVICE_DIR}/backup-*/"):
            return "\n".join(sorted(
                k for k in self.files
                if k.startswith(f"{DEVICE_DIR}/backup-") and Path(k).name in (BUNDLE, "stored-pack.bin")
            ))
        if cmd.startswith(f"ls -1 {DEVICE_DIR}/packs"):
            prefix = f"{DEVICE_DIR}/packs/"
            return "\n".join(sorted(k[len(prefix):] for k in self.files if k.startswith(prefix)))
        return "yes" if cmd.startswith("if [ -x ") else ""

    def digest(self, path):
        value = self.files.get(path)
        return md5(value) if value is not None else None

    def verify(self, path, digest):
        self.assert_digest(path, digest)

    def assert_digest(self, path, digest):
        if self.digest(path) != digest:
            raise CameraError(f"readback mismatch: {path}")

    def read(self, path, digest):
        self.verify(path, digest)
        return self.files[path]

    def write_stage(self, data, path):
        if self.fail == "stage":
            raise CameraError("failed staging")
        self.files[path] = data

    def copy_verified(self, source, destination, checksum):
        self.files[destination] = self.read(source, checksum)

    def promote(self, source, destination, checksum):
        self.files[destination] = self.files.pop(source)
        self.promotions.append(destination)
        if isinstance(self.fail, tuple) and self.fail[0] == destination:
            _, error = self.fail
            self.fail = None
            raise error
        self.verify(destination, checksum)

    def remove(self, path):
        self.files.pop(path, None)
        self.verify(path, None)


class PublicInstallTest(unittest.TestCase):
    def setUp(self):
        for redirect in (contextlib.redirect_stdout, contextlib.redirect_stderr):
            manager = redirect(io.StringIO())
            manager.__enter__()
            self.addCleanup(manager.__exit__, None, None, None)

    def test_optional_lcd_modules_are_verified_and_promoted(self):
        camera = MemoryCamera()
        code = bytes.fromhex("1eff2fe1")  # ARM bx lr, only header validation is exercised here.
        images = {name: struct.pack("<4sIII", magic, abi, len(body), zlib.crc32(body)) + body
                  for name, magic, abi, body in ((LCD_UI, b"ZVUI", 1, code),
                                                (LCD_ICONS, b"ZVIC", 4, code * 5000))}
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp)
            for name, data in camera.bundled.items():
                (directory / name).write_bytes(data)
            manifest = json.loads((ROOT / "prebuilt/manifest.json").read_text(encoding="utf-8"))

            def stage(name, blob):
                manifest["files"][name] = {"bytes": len(blob), "sha256": hashlib.sha256(blob).hexdigest()}
                (directory / name).write_bytes(blob)
                (directory / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")

            for name, image in images.items():
                stage(name, image[:-1] + b"\x00")
                with self.assertRaisesRegex(ValueError, "header or CRC"):
                    read_payloads(directory)
                stage(name, image)
            install(camera, read_payloads(directory), skip_preload=True)
        for name, image in images.items():
            self.assertEqual(camera.files[f"{DEVICE_DIR}/{name}"], image)
            self.assertIn(f"{DEVICE_DIR}/{name}", camera.promotions)

    def test_version_and_session_gate(self):
        args = SimpleNamespace(
            toolkit_client=ROOT / "tools/install.py", session_dir=Path("unused"),
        )
        ready = '{"state":"ready","write_mode":true,"backend":"terminal","firmware":"2.02"}'
        with patch.object(Path, "read_text", return_value=ready):
            camera = Camera(args)
            with patch.object(camera, "shell", side_effect=["30110_05.2025031501", "unknown"]) as shell:
                with self.assertRaisesRegex(ValueError, "unexpected camera version"):
                    install(camera, {})
                self.assertEqual([x.args for x in shell.call_args_list], [("cat /version.txt",)] * 2)
        with patch.object(Path, "read_text", return_value=ready.replace("true", "false")):
            with patch.object(Camera, "shell") as shell:
                with self.assertRaisesRegex(ValueError, "writable"):
                    install(Camera(args), {})
                shell.assert_not_called()

        ready_203 = '{"state":"ready","write_mode":true,"backend":"jiritsu","firmware":"2.03"}'
        with patch.object(Path, "read_text", return_value=ready_203):
            camera = Camera(args)
            with patch.object(camera, "shell", side_effect=["30110_06.2026060501", "30110_06.2026060501"]) as shell:
                camera.check()
                self.assertEqual([x.args for x in shell.call_args_list], [("cat /version.txt",)] * 2)
            with patch.object(camera, "shell", side_effect=["30110_05.2025031501"]) as shell:
                with self.assertRaisesRegex(ValueError, "unexpected camera version"):
                    camera.check()

        bad_pair = '{"state":"ready","write_mode":true,"backend":"terminal","firmware":"2.03"}'
        with patch.object(Path, "read_text", return_value=bad_pair):
            with patch.object(Camera, "shell") as shell:
                with self.assertRaisesRegex(ValueError, "2.02.*2.03"):
                    Camera(args).check()
                shell.assert_not_called()

    def test_legacy_upgrade_preserves_bundle_and_adjustments(self):
        camera = MemoryCamera()
        camera.bundled[BUNDLE] = b"ZVLOOK01\x01\0\0\0" + b"legacy fixture"
        old = camera.files.copy()
        install(camera, camera.bundled)
        for name in FILES:
            path = f"{DEVICE_DIR}/{name}"
            self.assertEqual(camera.files[path], old[path] if name == BUNDLE else camera.bundled[name])
        self.assertEqual(camera.files[f"{DEVICE_DIR}/zvc.cfg"], old[f"{DEVICE_DIR}/zvc.cfg"])
        self.assertEqual(camera.files[PRELOAD], old[PRELOAD] + PRELOAD_LINE + b"\n")
        self.assertNotIn(DISABLED, camera.files)
        self.assertFalse(any(path.startswith(f"{DEVICE_DIR}/backup-") for path in camera.files))

    def test_upgrade_cleans_historical_binary_backups_and_keeps_user_bundles(self):
        camera = MemoryCamera()
        camera.files[f"{DEVICE_DIR}/backup-old1/libzvc_preload.so"] = b"old so"
        camera.files[f"{DEVICE_DIR}/backup-old1/zvc_fl4.ko"] = b"old ko"
        camera.files[f"{DEVICE_DIR}/backup-old2/zvc_boot.elf"] = b"old boot"
        camera.files[f"{DEVICE_DIR}/backup-old2/style_menu.bin"] = b"old menu"
        camera.files[f"{DEVICE_DIR}/backup-old3/{BUNDLE}"] = b"old user bundle"
        official_sample = (ROOT / "looks" / "bundles" / "01-default-18.bin").read_bytes()
        camera.files[f"{DEVICE_DIR}/backup-old4/{BUNDLE}"] = official_sample
        camera.files[f"{DEVICE_DIR}/{BUNDLE}"] = camera.bundled[BUNDLE]
        install(camera, camera.bundled)
        leftover = [p for p in camera.files if p.startswith(f"{DEVICE_DIR}/backup-")]
        self.assertEqual(leftover, [f"{DEVICE_DIR}/backup-old3/{BUNDLE}"])

    def test_first_install_and_explicit_bundle_replacement(self):
        camera = MemoryCamera()
        camera.files.clear()
        install(camera, camera.bundled)
        self.assertEqual(camera.files[f"{DEVICE_DIR}/{BUNDLE}"], camera.bundled[BUNDLE])
        camera.files[f"{DEVICE_DIR}/{BUNDLE}"] = b"user bundle"
        camera.files[DISABLED] = b""
        install(camera, camera.bundled, replace_bundle=True, skip_preload=True)
        self.assertEqual(camera.files[f"{DEVICE_DIR}/{BUNDLE}"], camera.bundled[BUNDLE])
        self.assertIn(DISABLED, camera.files)

    def test_v2_upgrade_installs_bundled_catalog_and_keeps_backup(self):
        camera = MemoryCamera()
        path = f"{DEVICE_DIR}/{BUNDLE}"
        old = camera.files[path]
        camera.bundled[BUNDLE] = b"ZVLOOK01\x02\0\0\0" + b"v2 bundle"
        install(camera, camera.bundled, skip_preload=True)
        self.assertEqual(camera.files[path], camera.bundled[BUNDLE])
        self.assertTrue(any(p.startswith(f"{DEVICE_DIR}/backup-") and p.endswith("/" + BUNDLE)
                            and data == old for p, data in camera.files.items()))

    def test_staging_error_leaves_live_files_intact(self):
        camera = MemoryCamera()
        old = camera.files.copy()
        camera.fail = "stage"
        with self.assertRaises(CameraError):
            install(camera, camera.bundled)
        self.assertEqual({p: camera.files[p] for p in old}, old)
        self.assertNotIn(DISABLED, camera.files)
        self.assertFalse(camera.promotions)

    def test_failed_readback_restores_even_the_last_renamed_file(self):
        camera = MemoryCamera()
        old = camera.files.copy()
        camera.fail = (PRELOAD, CameraError("readback failed"))
        with self.assertRaises(CameraError):
            install(camera, camera.bundled)
        self.assertEqual({p: camera.files[p] for p in old}, old)
        self.assertNotIn(DISABLED, camera.files)

    def test_unknown_write_result_keeps_disable_flag_and_backups(self):
        camera = MemoryCamera()
        camera.fail = (f"{DEVICE_DIR}/style_menu.bin", UnknownResult("lost reply"))
        with self.assertRaises(UnknownResult):
            install(camera, camera.bundled)
        self.assertIn(DISABLED, camera.files)
        self.assertTrue(camera.locked)
        self.assertTrue(any(path.startswith(f"{DEVICE_DIR}/backup-") for path in camera.files))

    def test_second_maintenance_process_cannot_write(self):
        camera = MemoryCamera()
        camera.locked = True
        before = camera.files.copy()
        for action in (lambda: install(camera, camera.bundled), lambda: disable(camera)):
            with self.assertRaisesRegex(CameraError, "maintenance already active"):
                action()
        self.assertEqual(camera.files, before)
        self.assertTrue(camera.locked)

    def test_disable_and_remove_preserve_user_data_and_unrelated_preload(self):
        camera = MemoryCamera()
        original = b"# comment\r\n/setting/zvc/libzvc_preload.so\n\n /other.so  "
        camera.files[PRELOAD] = original
        disable(camera)
        self.assertEqual(camera.files[PRELOAD], original)
        disable(camera, remove_preload=True)
        self.assertEqual(camera.files[PRELOAD], b"# comment\r\n\n /other.so  ")
        self.assertTrue(any(p.endswith(".bak") and v == original for p, v in camera.files.items()))
        self.assertIn(f"{DEVICE_DIR}/zvc.cfg", camera.files)
        self.assertIn(f"{DEVICE_DIR}/{BUNDLE}", camera.files)
        self.assertFalse(any("rm -rf" in cmd for cmd in camera.commands))

    def test_preset_command_runs_from_checkout(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / "test.bin"
            recipe = {
                "schema": "zve10-look/2",
                "id": "fixture",
                "name": "Fixture",
                "matrix": [1024, 0, 0, 0, 1024, 0, 0, 0, 1024],
                "coef24": [32] * 4 + [0] * 20,
                "gamma96": [i * 1023 // 95 for i in range(96)],
            }
            recipe_path = Path(tmp) / "fixture.zvelook"
            recipe_path.write_text(json.dumps(recipe), encoding="utf-8")
            subprocess.run(
                [sys.executable, "-B", "tools/pack_bundle.py", "-o", str(output),
                 str(recipe_path)],
                cwd=ROOT, capture_output=True, check=True,
            )
            data = output.read_bytes()
            self.assertEqual(data[:8], b"ZVLOOK01")
            self.assertEqual(int.from_bytes(data[12:16], "little"), 1)

    def test_diagnose_runs_read_only_on_202_and_203(self):
        args = SimpleNamespace(
            toolkit_client=ROOT / "tools/install.py", session_dir=Path("unused"),
        )
        ro_203 = '{"state":"ready","write_mode":false,"backend":"jiritsu","firmware":"2.03"}'
        with patch.object(Path, "read_text", return_value=ro_203):
            camera = Camera(args)
            def fake_shell(cmd):
                if cmd == "cat /version.txt":
                    return "30110_06.2026060501"
                if cmd.startswith("cat /tmp/zvc_boot.log"):
                    return "release active"
                return "ok"
            with patch.object(camera, "shell", side_effect=fake_shell):
                report = collect_diagnostics(camera)
            self.assertTrue(report["version_match"])
            self.assertEqual(report["session"]["backend"], "jiritsu")
            self.assertEqual(report["boot_log"]["output"], "release active")
            self.assertIn("zvc_boot.elf", report["md5"])


class FastUploadTest(unittest.TestCase):
    def make_camera(self, state):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        session = Path(folder.name)
        (session / "state.json").write_text(json.dumps(state), encoding="utf-8")
        args = SimpleNamespace(toolkit_client=Path("client.py"),
                               session_dir=session, python="py")
        return Camera(args)

    def test_uses_fast_upload_when_advertised(self):
        camera = self.make_camera({"state": "ready", "write_mode": True,
                                   "upload": {"action": "upload-file", "max_bytes": 65536}})
        with patch.object(camera, "verify") as verify, \
             patch.object(subprocess, "run") as run:
            run.return_value = SimpleNamespace(
                returncode=0,
                stdout=json.dumps({"action": "upload-file", "readback": True}))
            camera.write_stage(b"data", f"{DEVICE_DIR}/stage-ab12/0")
        verify.assert_called_once_with(f"{DEVICE_DIR}/stage-ab12/0", md5(b"data"))
        cmd = run.call_args.args[0]
        self.assertIn("--upload-file", cmd)
        self.assertIn("--upload-dest", cmd)
        self.assertIn(f"{DEVICE_DIR}/stage-ab12/0", cmd)

    def test_falls_back_without_advertisement(self):
        camera = self.make_camera({"state": "ready", "write_mode": True})
        with patch.object(camera, "shell") as shell, \
             patch.object(subprocess, "run") as run, \
             patch.object(camera, "verify"):
            camera.write_stage(b"data", f"{DEVICE_DIR}/stage-ab12/0")
        run.assert_not_called()
        self.assertTrue(any("printf %s" in call.args[0]
                            for call in shell.call_args_list))

    def test_routes_at_65536_boundary_and_falls_back_above(self):
        camera = self.make_camera({"state": "ready", "write_mode": True,
                                   "upload": {"action": "upload-file", "max_bytes": 65536}})
        exact = b"A" * 65536
        over = b"B" * 65537
        with patch.object(camera, "verify") as verify, \
             patch.object(subprocess, "run") as run:
            run.return_value = SimpleNamespace(
                returncode=0,
                stdout=json.dumps({"action": "upload-file", "readback": True}))
            camera.write_stage(exact, f"{DEVICE_DIR}/stage-ab12/exact")
        run.assert_called_once()
        verify.assert_called_once_with(f"{DEVICE_DIR}/stage-ab12/exact", md5(exact))

        with patch.object(camera, "shell") as shell, \
             patch.object(subprocess, "run") as run, \
             patch.object(camera, "verify") as verify:
            camera.write_stage(over, f"{DEVICE_DIR}/stage-ab12/over")
        run.assert_not_called()
        verify.assert_called_once_with(f"{DEVICE_DIR}/stage-ab12/over", md5(over))
        self.assertTrue(any("printf %s" in call.args[0]
                            for call in shell.call_args_list))


    def test_v2_upgrade_preserves_valid_active_pack_and_crc_memory(self):
        camera = MemoryCamera()
        path = f"{DEVICE_DIR}/{BUNDLE}"
        data = camera.bundled[BUNDLE]
        # A valid single-look pack differs from the bundled 18-look catalog.
        body = data[:12] + struct.pack("<I", 1) + data[16:20 + 2204]
        camera.files[path] = body + struct.pack("<I", zlib.crc32(body))
        memory = f"{DEVICE_DIR}/look_adj.bin"
        camera.files[memory] = b"saved adjustment data"
        install(camera, camera.bundled)
        self.assertNotIn(path, camera.promotions)
        self.assertEqual(camera.files[memory], b"saved adjustment data")

    def test_encoded_active_pack_and_literal_percent(self):
        from install import stored_pack
        camera = MemoryCamera()
        path = f"{DEVICE_DIR}/packs/%E4%B8%AD%25.bin"
        camera.files[path] = b"old"
        camera.files[f"{DEVICE_DIR}/last-sd-lut"] = "中%.bin".encode()
        camera.files[f"{DEVICE_DIR}/{BUNDLE}"] = b"old"
        install(camera, camera.bundled, replace_bundle=True)
        self.assertEqual(camera.files[path], camera.bundled[BUNDLE])
        self.assertEqual(stored_pack(camera, "%E4%B8%AD%25.bin")[1], None)
        self.assertEqual(stored_pack(camera, "中"*28 + ".bin"), (None, None))

    def test_explicit_replacement_updates_named_stored_pack(self):
        camera = MemoryCamera()
        active = f"{DEVICE_DIR}/{BUNDLE}"
        stored = f"{DEVICE_DIR}/packs/My Look.bin"
        camera.files[f"{DEVICE_DIR}/last-sd-lut"] = b"My Look.bin"
        camera.files[active] = camera.files[stored] = b"old look"
        install(camera, camera.bundled, replace_bundle=True)
        self.assertEqual(camera.files[active], camera.bundled[BUNDLE])
        self.assertEqual(camera.files[stored], camera.bundled[BUNDLE])
        self.assertIn(b"old look", [v for k, v in camera.files.items() if k.endswith("/stored-pack.bin")])

    def test_diagnostic_overlay_and_switch_back_to_clean_release(self):
        clean = read_payloads(ROOT / "prebuilt")
        diag = read_diagnostic_payloads(ROOT / "prebuilt", ROOT / "prebuilt-diag")
        for name in clean:
            if name in DIAG_FILES:
                self.assertNotEqual(diag[name], clean[name], name)
            else:
                self.assertEqual(diag[name], clean[name], name)
        camera = MemoryCamera()
        install(camera, diag)
        for name in DIAG_FILES:
            self.assertEqual(camera.files[f"{DEVICE_DIR}/{name}"], diag[name])
        camera.promotions.clear()
        install(camera, clean)
        self.assertEqual(set(camera.promotions), {f"{DEVICE_DIR}/{name}" for name in DIAG_FILES})
        for name in DIAG_FILES:
            self.assertEqual(camera.files[f"{DEVICE_DIR}/{name}"], clean[name])
        self.assertEqual(camera.files[f"{DEVICE_DIR}/zvc.cfg"], b"user adjustments")

        with tempfile.TemporaryDirectory() as tmp:
            bad_dir = Path(tmp)
            for name in (*DIAG_FILES, "manifest.json"):
                (bad_dir / name).write_bytes((ROOT / "prebuilt-diag" / name).read_bytes())
            m = json.loads((bad_dir / "manifest.json").read_text(encoding="utf-8"))
            m["generation"] = "0" * 24
            (bad_dir / "manifest.json").write_text(json.dumps(m), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "generation"):
                read_diagnostic_payloads(ROOT / "prebuilt", bad_dir)

    def test_issue24_legacy_migration_18pack_cap_and_cjk_digest_len(self):
        from install import seed_preset_packs, stored_pack
        # 1. CJK filename command length must stay <= 200 ASCII chars (#24-3)
        cam_real = Camera(None)
        seen_cmds = []
        def _fake_shell(cmd):
            self.assertTrue(cmd.isascii() and len(cmd) <= 200, f"cmd len {len(cmd)} > 200: {cmd}")
            seen_cmds.append(cmd)
            return "-"
        cam_real.shell = _fake_shell
        p_cjk, chk_cjk = stored_pack(cam_real, "夜景胶片.bin")
        self.assertIsNotNone(p_cjk)
        self.assertIsNone(chk_cjk)
        self.assertTrue(seen_cmds and len(seen_cmds[0]) <= 200)

        # 2. Legacy v0.3 active 24-coef bundle migrated into empty packs/ BEFORE seeding presets (#24-1)
        cam1 = MemoryCamera()
        legacy_data = cam1.bundled[BUNDLE]
        body = legacy_data[:12] + struct.pack("<I", 1) + legacy_data[16:20 + 2204]
        legacy_single = body + struct.pack("<I", zlib.crc32(body))
        cam1.files[f"{DEVICE_DIR}/{BUNDLE}"] = legacy_single
        cam1.files[f"{DEVICE_DIR}/last-sd-lut"] = b"my-old-v03.bin"
        seed_preset_packs(cam1, ROOT / "looks" / "bundles")
        self.assertEqual(cam1.files.get(f"{DEVICE_DIR}/packs/my-old-v03.bin"), legacy_single)

        # 3. Existing 8 user packs + 11 presets capped at 18 total so no user pack disappears (#24-2)
        cam2 = MemoryCamera()
        for i in range(1, 9):
            cam2.files[f"{DEVICE_DIR}/packs/User{i}.bin"] = legacy_single
        seed_preset_packs(cam2, ROOT / "looks" / "bundles")
        stored_names = [k for k in cam2.files if k.startswith(f"{DEVICE_DIR}/packs/") and k.endswith(".bin")]
        self.assertLessEqual(len(stored_names), 18)
        for i in range(1, 9):
            self.assertIn(f"{DEVICE_DIR}/packs/User{i}.bin", cam2.files)

    def test_hash_verified_official_pack_refresh_preserves_user_packs(self):
        from install import _seed_preset_packs_locked, _select_seed_packs, md5
        bundles_dir = ROOT / "looks" / "bundles"
        core, extras = _select_seed_packs(bundles_dir, include_extras=False)

        def _make_fake_bundle(tag_byte):
            base = (bundles_dir / "01-default-18.bin").read_bytes()
            body = base[:12] + struct.pack("<I", 1) + base[16:20 + 2200] + bytes([tag_byte, 0, 0, 0])
            return body + struct.pack("<I", zlib.crc32(body))

        old_fuji = _make_fake_bundle(0x11)
        old_renamed_kodak = _make_fake_bundle(0x22)
        old_extra_12 = _make_fake_bundle(0x33)
        user_same_name_leica = _make_fake_bundle(0x44)
        user_custom_pack = _make_fake_bundle(0x55)

        fake_history = {
            md5(old_fuji): "03-fuji-digital-12.bin",
            md5(old_renamed_kodak): "05-kodak-film-16.bin",
            md5(old_extra_12): "12-spectral-kodak-print-16.bin",
        }

        cam = MemoryCamera()
        # Same-name old official pack -> must upgrade to latest 03-fuji-digital-12.bin
        cam.files[f"{DEVICE_DIR}/packs/03-fuji-digital-12.bin"] = old_fuji
        # Renamed old official pack -> must replace with 05-kodak-film-16.bin and update last-sd-lut
        cam.files[f"{DEVICE_DIR}/packs/kodak-film-14.bin"] = old_renamed_kodak
        cam.files[f"{DEVICE_DIR}/last-sd-lut"] = b"kodak-film-14.bin"
        # Active bundle matching historical official MD5 -> must upgrade too
        cam.files[f"{DEVICE_DIR}/{BUNDLE}"] = old_renamed_kodak
        # Previously installed optional extra pack 12 -> must upgrade even when include_extras=False
        cam.files[f"{DEVICE_DIR}/packs/12-spectral-kodak-print-16.bin"] = old_extra_12
        # User-modified pack sharing official filename -> MUST NOT be overwritten
        cam.files[f"{DEVICE_DIR}/packs/06-leica-looks-12.bin"] = user_same_name_leica
        # User custom pack -> MUST NOT be touched
        cam.files[f"{DEVICE_DIR}/packs/my-custom.bin"] = user_custom_pack

        # Explicit opt-out (refresh_official=False) must leave outdated official packs untouched.
        _seed_preset_packs_locked(
            cam, core,
            all_available_packs=core + extras,
            refresh_official=False,
            official_history=fake_history,
        )
        self.assertEqual(cam.files[f"{DEVICE_DIR}/packs/03-fuji-digital-12.bin"], old_fuji)
        self.assertEqual(cam.files[f"{DEVICE_DIR}/{BUNDLE}"], old_renamed_kodak)

        # Default non-interactive (refresh_official=None) upgrades unmodified official packs automatically.
        _seed_preset_packs_locked(
            cam, core,
            all_available_packs=core + extras,
            refresh_official=None,
            official_history=fake_history,
        )

        self.assertEqual(
            cam.files[f"{DEVICE_DIR}/packs/03-fuji-digital-12.bin"],
            (bundles_dir / "03-fuji-digital-12.bin").read_bytes(),
        )
        self.assertNotIn(f"{DEVICE_DIR}/packs/kodak-film-14.bin", cam.files)
        self.assertEqual(
            cam.files[f"{DEVICE_DIR}/packs/05-kodak-film-16.bin"],
            (bundles_dir / "05-kodak-film-16.bin").read_bytes(),
        )
        self.assertEqual(cam.files[f"{DEVICE_DIR}/last-sd-lut"], b"05-kodak-film-16.bin")
        self.assertEqual(
            cam.files[f"{DEVICE_DIR}/{BUNDLE}"],
            (bundles_dir / "05-kodak-film-16.bin").read_bytes(),
        )
        self.assertEqual(
            cam.files[f"{DEVICE_DIR}/packs/12-spectral-kodak-print-16.bin"],
            (bundles_dir / "12-spectral-kodak-print-16.bin").read_bytes(),
        )
        # User packs untouched!
        self.assertEqual(cam.files[f"{DEVICE_DIR}/packs/06-leica-looks-12.bin"], user_same_name_leica)
        self.assertEqual(cam.files[f"{DEVICE_DIR}/packs/my-custom.bin"], user_custom_pack)
        # Non-installed extra pack 13 was NOT seeded when include_extras=False
        self.assertNotIn(f"{DEVICE_DIR}/packs/13-spectral-fuji-slide-16.bin", cam.files)

    def test_layer2_custom_assembled_pack_core_swap_preserves_cjk_and_self_trained(self):
        from install import (
            _seed_preset_packs_locked, _select_seed_packs, _v2_entry_payload_md5,
            is_24_coefficient_bundle,
        )
        bundles_dir = ROOT / "looks" / "bundles"
        core, extras = _select_seed_packs(bundles_dir, include_extras=False)
        fuji_blob = (bundles_dir / "03-fuji-digital-12.bin").read_bytes()
        latest_e0 = fuji_blob[20 : 20 + 2204]
        latest_id0 = latest_e0[:32].rstrip(b"\0").decode("utf-8")
        latest_e1 = fuji_blob[20 + 2204 : 20 + 2 * 2204]

        def _repack_entry(body):
            return body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)

        # Slot 0: old official look renamed to Chinese + custom defaults (contrast=+2)
        cjk_name = "富士经典负片".encode("utf-8").ljust(64, b"\0")
        old_color_core = bytearray(latest_e0[112:2200])
        old_color_core[0] ^= 0x5A  # simulate older trained weights
        old_defaults = struct.pack("<bbbbBB2x", 2, 0, 0, 0, 0, 8)
        old_slot0 = _repack_entry(latest_e0[0:32] + cjk_name + latest_e0[96:104] + old_defaults + bytes(old_color_core))

        # Slot 1: truly self-trained custom look (unknown color core MD5)
        st_core = bytearray(latest_e1[112:2200])
        st_core[4] ^= 0x33
        self_trained_slot1 = _repack_entry(
            b"my-self-trained".ljust(32, b"\0")
            + "我的自训滤镜".encode("utf-8").ljust(64, b"\0")
            + latest_e1[96:112]
            + bytes(st_core)
        )

        # Assemble 3-slot custom pack: [old official w/ CJK name, self-trained, already-current official]
        hdr = struct.pack("<8sIII", b"ZVLOOK01", 2, 3, 2204)
        body = hdr + old_slot0 + self_trained_slot1 + latest_e1
        custom_bundle = body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)
        self.assertTrue(is_24_coefficient_bundle(custom_bundle))

        fake_look_hist = {_v2_entry_payload_md5(old_slot0): latest_id0}

        cam = MemoryCamera()
        cam.files[f"{DEVICE_DIR}/packs/my-mix.bin"] = custom_bundle
        cam.files[f"{DEVICE_DIR}/{BUNDLE}"] = custom_bundle

        _seed_preset_packs_locked(
            cam, core,
            all_available_packs=core + extras,
            refresh_official=True,
            official_history={},
            look_history=fake_look_hist,
            upgrade_custom_packs=True,
        )

        out = cam.files[f"{DEVICE_DIR}/packs/my-mix.bin"]
        self.assertTrue(is_24_coefficient_bundle(out))
        self.assertEqual(cam.files[f"{DEVICE_DIR}/{BUNDLE}"], out)
        e0 = out[20 : 20 + 2204]
        e1 = out[20 + 2204 : 20 + 2 * 2204]
        e2 = out[20 + 2 * 2204 : 20 + 3 * 2204]
        # Slot 0: CJK name & custom defaults preserved; color core upgraded to latest!
        self.assertEqual(e0[32:96], cjk_name)
        self.assertEqual(e0[104:112], old_defaults)
        self.assertEqual(e0[112:2200], latest_e0[112:2200])
        # Slot 1 (self-trained) & Slot 2 (already latest): 100% byte-identical!
        self.assertEqual(e1, self_trained_slot1)
        self.assertEqual(e2, latest_e1)


if __name__ == "__main__":
    unittest.main(verbosity=2)

