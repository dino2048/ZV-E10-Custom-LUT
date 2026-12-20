"""Shared file and session checks for the Custom LUT maintenance tools."""
import argparse
import base64
from contextlib import contextmanager
import gzip
import hashlib
import json
from pathlib import Path
import re
import shlex
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parent.parent
DEVICE_DIR = "/setting/zvc"
PRELOAD = "/etc/ld.so.preload"
LOCK = f"{DEVICE_DIR}/.maintenance-lock"
PRELOAD_LINE = b"/setting/zvc/libzvc_preload.so"
DISABLED = f"{DEVICE_DIR}/zvc.disable"
BUNDLE = "zve10_looks.bin"
COMPANIONS = ("zvc_fl4.ko", "style_menu.bin", "lut_view.bin")
FILES = (*COMPANIONS, BUNDLE, "zvc_boot.elf", "libzvc_preload.so")
LCD_UI = "zvc_lcd_ui.bin"
LCD_ICONS = "zvc_lcd_icons.bin"
MENU_TOUCH = "zvc_menu_touch.bin"
ZOOM_LEVER = "zvc_zoom_lever.bin"
OPTIONAL_IMAGES = {
    LCD_UI: (b"ZVUI", (1,)),
    LCD_ICONS: (b"ZVIC", (3, 4)),
    MENU_TOUCH: (b"ZVMT", (1, 2)),
    ZOOM_LEVER: (b"ZVZL", (1,)),
}
SUPPORTED_SESSIONS = {
    ("terminal", "2.02"): "30110_05.2025031501",
    ("jiritsu", "2.02"): "30110_05.2025031501",
    ("jiritsu", "2.03"): "30110_06.2026060501",
}
SUPPORTED_SESSIONS_203 = {
    ("jiritsu", "2.03"): "30110_06.2026060501",
}
quote = shlex.quote


def md5(data):
    return hashlib.md5(data).hexdigest()


def reject_diagnostic_payloads(payloads):
    """Catch logging builds even when renamed or repackaged with a valid manifest."""
    for name, data in payloads.items():
        if name == BUNDLE:
            continue
        path = re.search(rb"/setting/zvc/[A-Za-z0-9_.-]+\.log\b", data)
        if path:
            raise ValueError(f"diagnostic logging in {name} ({path[0].decode('ascii')}). "
                             "Use a standard build or explicitly opt in with --allow-diagnostics.")


def read_payloads(directory):
    manifest = json.loads((directory / "manifest.json").read_text(encoding="utf-8"))
    entries = manifest["files"]
    names = (*FILES, *(name for name in OPTIONAL_IMAGES if name in entries))
    if set(entries) != set(names):
        raise ValueError("manifest must contain the release files and only supported optional modules")
    payloads = {}
    for name in names:
        data = (directory / name).read_bytes()
        actual = {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        if entries[name] != actual:
            raise ValueError(f"payload SHA-256 or length mismatch: {name}")
        if name in OPTIONAL_IMAGES:
            limit = 98348 if name == ZOOM_LEVER else (32768 if name == LCD_ICONS else 16400)
            min_size = 48 if name == ZOOM_LEVER else 20
            if not min_size <= len(data) <= limit:
                raise ValueError(f"invalid module size: {name}")
            magic, abi, size, crc = struct.unpack_from("<4sIII", data)
            expected_magic, supported_abis = OPTIONAL_IMAGES[name]
            if (magic != expected_magic or abi not in supported_abis or
                    size != len(data) - 16 or crc != zlib.crc32(data[16:])):
                raise ValueError(f"invalid module header or CRC: {name}")
            if name == ZOOM_LEVER:
                code_size = size - 28
                if code_size < 4:
                    raise ValueError(f"invalid zoom lever code size: {name}")
                entries_tbl = struct.unpack_from("<7I", data, 16)
                slot_state = entries_tbl[6]
                if any((e & 1) == 0 or (e & ~1) >= code_size for e in entries_tbl[:6]):
                    raise ValueError(f"invalid zoom lever entry table: {name}")
                if (slot_state & 3) != 0 or slot_state > code_size - 4:
                    raise ValueError(f"invalid zoom lever state slot: {name}")
                if data[44 + slot_state:44 + slot_state + 4] != b"\x00\x00\x00\x00":
                    raise ValueError(f"zoom lever state slot must be zeroed: {name}")
        payloads[name] = data
    generation = hashlib.sha256(b"".join(payloads[n] for n in COMPANIONS)).hexdigest()[:24]
    if manifest["generation"] != generation:
        raise ValueError("manifest generation does not match the payloads")
    return payloads


def payload_required_firmware(payloads, directory=None):
    """Return '2.03' when the payload set or its manifest targets FW 2.03 only."""
    if ZOOM_LEVER in payloads:
        return "2.03"
    if directory is not None:
        mf_path = Path(directory) / "manifest.json"
        if mf_path.is_file():
            mf = json.loads(mf_path.read_text(encoding="utf-8"))
            if mf.get("target_firmware") == "2.03":
                return "2.03"
    return None


def parser(description):
    p = argparse.ArgumentParser(description=description)
    p.add_argument("--session-dir", type=Path, required=True)
    p.add_argument("--toolkit-client", type=Path, required=True)
    p.add_argument("--python", default=sys.executable, help="Python interpreter for the toolkit client")
    return p


class CameraError(RuntimeError):
    """The camera rejected or failed a command and reported its status."""


class UnknownResult(RuntimeError):
    """The command may have run, but a definitive response was unavailable."""


@contextmanager
def maintenance_lock(camera):
    camera.shell(f"busybox mkdir {LOCK}")
    try:
        yield
    except UnknownResult:
        # Hold the lock until the owner has checked the uncertain write.
        raise
    except Exception as exc:
        try:
            camera.shell(f"busybox rmdir {LOCK}")
        except (CameraError, UnknownResult) as unlock_exc:
            print(f"Warning: failed to release {LOCK} after error ({exc}): {unlock_exc}", file=sys.stderr)
        raise
    else:
        camera.shell(f"busybox rmdir {LOCK}")


class Camera:
    def __init__(self, args):
        self.args = args

    def check(self, required_firmware=None):
        if not self.args.toolkit_client.is_file():
            raise ValueError("toolkit client does not exist")
        state = json.loads((self.args.session_dir / "state.json").read_text(encoding="utf-8"))
        sessions = SUPPORTED_SESSIONS_203 if required_firmware == "2.03" else SUPPORTED_SESSIONS
        expected_version = sessions.get((state.get("backend"), state.get("firmware")))
        if state.get("state") != "ready" or state.get("write_mode") is not True or expected_version is None:
            if required_firmware == "2.03":
                raise ValueError("experimental zoom lever payloads require a ready, writable ZV-E10 2.03 (jiritsu) session")
            raise ValueError("a ready, writable ZV-E10 2.02 (terminal) or 2.03 (jiritsu) session is required")
        for _ in range(2):
            if self.shell("cat /version.txt") != expected_version:
                raise ValueError("unexpected camera version; no files were written")

    def shell(self, command):
        if not command.isascii() or len(command) > 200:
            raise ValueError("command exceeds toolkit's ASCII command limit")
        request = json.dumps({"action": "shell", "command": command})
        args = self.args
        try:
            proc = subprocess.run(
                [args.python, "-B", str(args.toolkit_client), "--session-dir", str(args.session_dir),
                 "--request-json", request, "--timeout", "45"],
                capture_output=True, text=True, encoding="utf-8", timeout=115,
            )
            reply = json.loads(proc.stdout)
        except (OSError, subprocess.TimeoutExpired, ValueError) as exc:
            raise UnknownResult(f"no structured reply for {command.split()[0]}") from exc
        if not isinstance(reply, dict):
            raise UnknownResult("malformed toolkit response")
        if "refused" in reply:
            raise CameraError(str(reply["refused"]))
        if proc.returncode or "error" in reply or type(reply.get("exit_code")) is not int:
            raise UnknownResult(str(reply.get("error") or "missing camera exit status"))
        if reply["exit_code"]:
            raise CameraError(f"{command.split()[0]} failed: {reply.get('output', '').strip()}")
        return reply.get("output", "").strip()

    def digest(self, path):
        p = quote(path)
        result = self.shell(
            f'(set -- {p}; if [ -L "$1" ]; then echo invalid; elif [ -f "$1" ]; then busybox md5sum "$1"; '
            'elif [ -e "$1" ]; then echo invalid; else echo absent; fi)'
        )
        if result == "absent":
            return None
        checksum = result.split()[0] if result else ""
        if not re.fullmatch(r"[0-9a-f]{32}", checksum):
            raise CameraError(f"cannot verify a regular file: {path}")
        return checksum

    def verify(self, path, checksum):
        if self.digest(path) != checksum:
            raise CameraError(f"readback mismatch: {path}")

    def read(self, path, checksum):
        data = base64.b64decode("".join(self.shell(f"busybox base64 {quote(path)}").split()), validate=True)
        if md5(data) != checksum:
            raise CameraError(f"readback mismatch: {path}")
        return data

    def upload_max_bytes(self):
        """Return advertised fast-upload max_bytes, or 0 when unavailable."""
        try:
            state = json.loads(
                (self.args.session_dir / "state.json").read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return 0
        upload = state.get("upload")
        if (state.get("write_mode") is True and isinstance(upload, dict)
                and upload.get("action") == "upload-file"
                and isinstance(upload.get("max_bytes"), int)
                and upload["max_bytes"] > 0):
            return upload["max_bytes"]
        return 0

    def upload_available(self, size=1):
        """True when the toolkit session advertises verified fast upload for size bytes."""
        return 0 < size <= self.upload_max_bytes()

    def upload_file(self, data, path):
        """Store one file through the toolkit's single-transfer action."""
        with tempfile.NamedTemporaryFile(prefix="zvc-upload-", suffix=".bin",
                                         delete=False) as stream:
            stream.write(data)
            local = Path(stream.name)
        try:
            proc = subprocess.run(
                [self.args.python, "-B", str(self.args.toolkit_client),
                 "--session-dir", str(self.args.session_dir),
                 "--upload-file", str(local), "--upload-dest", path,
                 "--upload-mode", "600", "--timeout", "90"],
                capture_output=True, text=True, encoding="utf-8", timeout=150,
            )
            reply = json.loads(proc.stdout)
        except (OSError, subprocess.TimeoutExpired, ValueError) as exc:
            raise UnknownResult(f"no structured reply for upload {path}") from exc
        finally:
            try:
                local.unlink()
            except OSError:
                pass
        if not isinstance(reply, dict):
            raise UnknownResult("malformed toolkit upload response")
        if "refused" in reply:
            raise CameraError(str(reply["refused"]))
        if "error" in reply:
            raise CameraError(str(reply["error"]))
        if proc.returncode or reply.get("readback") is not True:
            raise UnknownResult("upload was not confirmed on the camera")

    def write_stage(self, data, path):
        if path.startswith(DEVICE_DIR + "/") and self.upload_available(len(data)):
            self.upload_file(data, path)
            self.verify(path, md5(data))
            return
        temporary = path + ".b64"
        encoded = base64.b64encode(gzip.compress(data, mtime=0)).decode("ascii")
        self.shell(f": > {quote(temporary)}")
        for start in range(0, len(encoded), 120):
            self.shell(f"printf %s {quote(encoded[start:start + 120])} >> {quote(temporary)}")
        self.shell(f"busybox base64 -d {quote(temporary)} > {quote(path + '.gz')}")
        self.shell(f"busybox gunzip -c {quote(path + '.gz')} > {quote(path)}")
        self.verify(path, md5(data))
        self.shell(f"busybox rm -f {quote(temporary)} {quote(path + '.gz')}")

    def copy_verified(self, source, destination, checksum):
        self.shell(f"busybox cp -p {quote(source)} {quote(destination)}")
        self.verify(destination, checksum)

    def promote(self, source, destination, checksum):
        self.shell(f"busybox mv {quote(source)} {quote(destination)}")
        self.verify(destination, checksum)

    def remove(self, path):
        self.shell(f"busybox rm -f {quote(path)}")
        self.verify(path, None)

