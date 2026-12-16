#!/usr/bin/env python3
"""Build the standalone zvc_zoom_lever.bin (ZVZL-framed freestanding ARM module)."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parent.parent
OUT = HERE / "build"
sys.path.insert(0, str(HERE.parent))
from arm_toolchain import arm_tool, reproducible_env

ENTRY_NAMES = ("init", "apply_config", "on_snd", "on_cb", "on_create", "func_name")
BIND_NAMES = ("state_slot",)
LINK = """SECTIONS {
    .text 0 : { *(.text*) *(.rodata*) }
    .other : { *(.data*) *(.bss*) *(COMMON) *(.got*) }
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.ARM.attributes) }
}
ASSERT(SIZEOF(.other) == 0, "zoom lever image must use host-owned state")
"""

SOURCES = (
    "zl_elf.c",
    "zl_input.c",
    "zl_dial.c",
    "zl_dial_layout.c",
    "zl_dial_driver.c",
    "zl_dial_render.c",
    "zl_canvas.c",
    "zl_camera_203.c",
    "zl_main.c",
    "entry.S",
)


def run(tool, *args, cwd=None):
    return subprocess.check_output(
        [str(arm_tool(tool)), *map(str, args)],
        cwd=cwd,
        env=reproducible_env(),
        text=True,
    )


def build_zoom_lever(out_path: Path | None = None, flight_diag: bool = False, probe: bool = False) -> bytes:
    OUT.mkdir(exist_ok=True)
    # Regenerate dial font header if missing
    if not (HERE / "zl_dial_font.h").is_file():
        subprocess.check_call([sys.executable, "-B", str(HERE / "gen_dial_font.py")])

    with tempfile.TemporaryDirectory(dir=OUT) as temp:
        tmp = Path(temp)
        script, elf, binary = (tmp / n for n in ("zl.ld", "zl.elf", "zl.raw"))
        script.write_text(LINK, encoding="ascii", newline="\n")
        extra = []
        if flight_diag:
            extra.append("-DZVC_FLIGHT_DIAG")
        if probe:
            extra.append("-DZVL_STAGE_PROBE")
        repro_flags = [
            "-frandom-seed=zvc_zoom_lever",
            f"-ffile-prefix-map={REPO_ROOT.as_posix()}=.",
            f"-ffile-prefix-map={REPO_ROOT}=.",
            f"-fdebug-prefix-map={REPO_ROOT.as_posix()}=.",
            f"-fdebug-prefix-map={REPO_ROOT}=.",
        ]
        run("gcc", "-march=armv7-a", "-mthumb", "-mfpu=vfpv3", "-mfloat-abi=softfp",
            "-Os", "-fPIC", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
            "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fvisibility=hidden",
            "-Wall", "-Wextra", "-Wno-unused-function",
            "-nostdlib", "-Wl,-z,noexecstack", "-Wl,--no-undefined", "-Wl,--build-id=none",
            *repro_flags,
            f"-Wl,-T,{script}", "-Wl,-e,zvl_init", *extra, *SOURCES, "-lgcc", "-o", elf,
            cwd=HERE)

        undef = run("nm", "-u", elf).strip()
        relocs = run("readelf", "-Wr", elf)
        if undef or re.search(r"\bR_ARM_\w+", relocs):
            raise ValueError(f"zoom_lever image has unresolved names ({undef}) or relocations ({relocs})")

        symbols = {name: int(addr, 16) for addr, name in
                   re.findall(r"^([0-9a-fA-F]+)\s+\w\s+(zvl_\w+)$", run("nm", elf), re.M)}
        run("objcopy", "-O", "binary", "-j", ".text", elf, binary)
        image = binary.read_bytes()

        entries = {name: symbols["zvl_" + name] | 1 for name in ENTRY_NAMES}
        slots = {name: symbols["zvl_" + name] for name in BIND_NAMES}

        if not 0 < len(image) <= 98304:
            raise ValueError(f"invalid zoom_lever image size: {len(image)}")
        if any(off >= len(image) for off in entries.values()):
            raise ValueError(f"entry out of bounds: {entries}")
        if any(off % 4 or image[off:off + 4] != bytes(4) for off in slots.values()):
            raise ValueError(f"invalid binding slot: {slots}")

        tbody = struct.pack(
            "<7I",
            entries["init"], entries["apply_config"],
            entries["on_snd"], entries["on_cb"], entries["on_create"],
            entries["func_name"], slots["state_slot"],
        ) + image
        framed = struct.pack("<4sIII", b"ZVZL", 1, len(tbody), zlib.crc32(tbody)) + tbody

        target = out_path if out_path is not None else (OUT / "zvc_zoom_lever.bin")
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(framed)

        manifest = {
            "abi": 1,
            "bytes": len(framed),
            "code_bytes": len(image),
            "sha256": hashlib.sha256(framed).hexdigest(),
            "entries_thumb": {k: hex(v) for k, v in entries.items()},
            "binding_slots": {k: hex(v) for k, v in slots.items()},
        }
        (OUT / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="ascii", newline="\n")
        print(f"{target}: {len(framed)} bytes (code={len(image)} B, ZVZL), sha256={manifest['sha256']}")
        return framed


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--out", type=Path, default=None, help="Output ZVZL binary path")
    p.add_argument("--flight-diag", action="store_true", help="Enable /setting/zvc/zoom_diag.log tracing")
    p.add_argument("--probe", action="store_true", help="Build Phase 1 zero-hook read-only diagnostic probe")
    args = p.parse_args()
    build_zoom_lever(args.out, flight_diag=args.flight_diag, probe=args.probe)


if __name__ == "__main__":
    main()
