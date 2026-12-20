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
    BUNDLE, Camera, CameraError, DEVICE_DIR, DISABLED, FILES, LCD_ICONS, LCD_UI, LOCK, PRELOAD, PRELOAD_LINE,
    ROOT, UnknownResult, ZOOM_LEVER, md5, read_payloads,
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

    def check(self, required_firmware=None):
        self.checked_firmware = required_firmware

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

    def test_public_prebuilt_is_standard(self):
        payloads = read_payloads(ROOT / "prebuilt")
        self.assertEqual(len(payloads), 9)
        self.assertNotIn(ZOOM_LEVER, payloads)
        install(MemoryCamera(), payloads)

    def test_diagnostics_are_rejected_before_camera_access(self):
        for name, log in ((ZOOM_LEVER, "zoom_diag"), (ZOOM_LEVER, "zoom_probe"),
                          (ZOOM_LEVER, "zoom_stage2"), (ZOOM_LEVER, "zoom_stage3_trace"),
                          ("libzvc_preload.so", "flight"), ("zvc_menu_touch.bin", "touch_diag")):
            with self.subTest(log=log):
                camera = MemoryCamera()
                data = b"prefix\0" + f"{DEVICE_DIR}/{log}.log".encode() + b"\0"
                with self.assertRaisesRegex(ValueError, "diagnostic logging"):
                    install(camera, {**camera.bundled, name: data})
                self.assertFalse(hasattr(camera, "checked_firmware"))
                self.assertEqual(camera.commands, [])

    def test_diagnostics_opt_in_preserves_firmware_gate(self):
        camera = MemoryCamera()
        payloads = {**camera.bundled, ZOOM_LEVER: b"/setting/zvc/zoom_diag.log\0"}
        install(camera, payloads, allow_diagnostics=True)
        self.assertEqual(camera.checked_firmware, "2.03")
        self.assertIn(f"{DEVICE_DIR}/{ZOOM_LEVER}", camera.promotions)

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
        self.assertTrue(any(path.startswith(f"{DEVICE_DIR}/backup-") for path in camera.files))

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

    def test_uses_session_upload_limit_for_large_payload(self):
        camera = self.make_camera({"state": "ready", "write_mode": True,
                                   "upload": {"action": "upload-file", "max_bytes": 1 << 20}})
        data = b"A" * 67556
        dest = f"{DEVICE_DIR}/stage-ab12/preload"
        with patch.object(camera, "upload_file") as upload, patch.object(camera, "verify") as verify:
            camera.write_stage(data, dest)
        upload.assert_called_once_with(data, dest)
        verify.assert_called_once_with(dest, md5(data))

    def test_routes_at_advertised_boundary_and_falls_back_above(self):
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

    def test_zoom_lever_payload_rejected_on_fw_202_before_any_writes(self):
        class GateCamera(MemoryCamera):
            check = Camera.check
            def shell(self, cmd):
                if cmd == "cat /version.txt":
                    return "30110_05.2025031501"
                return super().shell(cmd)

        for backend in ("terminal", "jiritsu"):
            cam = GateCamera()
            cam.args = SimpleNamespace(toolkit_client=ROOT / "tools/install.py", session_dir=Path("unused"))
            payloads = {**cam.bundled, ZOOM_LEVER: b"ZVZL_fixture"}
            session = json.dumps({"state": "ready", "write_mode": True, "firmware": "2.02", "backend": backend})
            with patch.object(Path, "read_text", return_value=session), contextlib.redirect_stdout(io.StringIO()):
                with self.assertRaises(ValueError):
                    install(cam, payloads)
            self.assertEqual(cam.commands, [])
            self.assertEqual(cam.promotions, [])

    def test_zoom_lever_zvzl_header_validation_in_read_payloads(self):
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            mf = json.loads((ROOT / "prebuilt/manifest.json").read_text(encoding="utf-8"))
            for name in mf["files"]:
                (d / name).write_bytes((ROOT / "prebuilt" / name).read_bytes())

            def write_zvzl(entries, code):
                body = struct.pack("<7I", *entries) + code
                blob = struct.pack("<4sIII", b"ZVZL", 1, len(body), zlib.crc32(body)) + body
                (d / ZOOM_LEVER).write_bytes(blob)
                mf_copy = json.loads(json.dumps(mf))
                mf_copy["files"][ZOOM_LEVER] = {"bytes": len(blob), "sha256": hashlib.sha256(blob).hexdigest()}
                mf_copy["target_firmware"] = "2.03"
                (d / "manifest.json").write_text(json.dumps(mf_copy), encoding="utf-8")

            # Valid minimal ZVZL (6 Thumb entries at 1, state slot at 4 zeroed)
            write_zvzl((1, 1, 1, 1, 1, 1, 4), b"\x00\xbf\x00\xbf" + b"\x00\x00\x00\x00")
            loaded = read_payloads(d)
            self.assertIn(ZOOM_LEVER, loaded)

            # Non-Thumb entry rejected
            write_zvzl((0, 1, 1, 1, 1, 1, 4), b"\x00\xbf\x00\xbf" + b"\x00\x00\x00\x00")
            with self.assertRaises(ValueError):
                read_payloads(d)

            # Overflow/unaligned state slot rejected
            write_zvzl((1, 1, 1, 1, 1, 1, 0xFFFFFFFD), b"\x00\xbf\x00\xbf" + b"\x00\x00\x00\x00")
            with self.assertRaises(ValueError):
                read_payloads(d)

            # Non-zero state slot rejected
            write_zvzl((1, 1, 1, 1, 1, 1, 4), b"\x00\xbf\x00\xbf" + b"\x01\x00\x00\x00")
            with self.assertRaises(ValueError):
                read_payloads(d)


if __name__ == "__main__":
    unittest.main(verbosity=2)

