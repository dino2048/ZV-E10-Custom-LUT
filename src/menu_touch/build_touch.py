"""Build the standalone menu-touch image without touching the LUT build."""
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
OUT = HERE / "build"
sys.path.insert(0, str(HERE.parent))
from arm_toolchain import arm_tool

ENTRY_NAMES = ("prepare", "press", "release", "create_event", "spinal_zoom", "mfm_handle", "zoom_ratio")
BIND_NAMES = ("state_slot", "resume_press", "resume_release", "resume_create_event",
              "resume_spinal_zoom", "spinal_got_off", "resume_mfm_handle", "resume_zoom_ratio")
LINK = """SECTIONS {
    .text 0 : { *(.text*) *(.rodata*) }
    .other : { *(.data*) *(.bss*) *(COMMON) *(.got*) }
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) }
}
ASSERT(SIZEOF(.other) == 0, "image must use host-owned state")
"""


def run(tool, *args):
    return subprocess.check_output([str(arm_tool(tool)), *map(str, args)], text=True)


def build():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--mtf2", action="store_true", help="Kept for CLI compatibility (MTF2 is always built)")
    p.add_argument("--framed", action="store_true", help="Emit ZVMT-framed image for camera deployment")
    p.add_argument("--out", type=Path, default=None, help="Output file path (implies --framed if suffix is .bin)")
    p.add_argument("--flight-diag", action="store_true", help="Enable eMMC touch_diag.log recording")
    args = p.parse_args()
    OUT.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=OUT) as temp:
        tmp = Path(temp)
        script, elf, binary = (tmp / name for name in ("touch.ld", "touch.elf", "zvc_menu_touch.bin"))
        script.write_text(LINK, encoding="ascii")
        src = HERE / "mtf2_port.c"
        extra = ["-DMT_MAX_TABS=7u"]
        if args.flight_diag:
            extra.append("-DZVC_FLIGHT_DIAG")
        run("gcc", "-march=armv7-a", "-mthumb", "-mfpu=vfpv3-d16", "-mfloat-abi=softfp",
            "-Os", "-fPIC", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
            "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fvisibility=hidden",
            "-nostdlib", "-Wl,-z,noexecstack", "-Wl,--no-undefined", "-Wl,--build-id=none", f"-Wl,-T,{script}",
            "-Wl,-e,zvt_prepare", *extra, src, HERE / "entry.S", "-o", elf)
        if run("nm", "-u", elf).strip() or re.search(r"\bR_ARM_\w+", run("readelf", "-Wr", elf)):
            raise ValueError("touch image has unresolved names or relocations")
        symbols = {name: int(address, 16) for address, name in
                   re.findall(r"^([0-9a-fA-F]+)\s+\w\s+(zvt_\w+)$", run("nm", elf), re.M)}
        run("objcopy", "-O", "binary", "-j", ".text", elf, binary)
        image = binary.read_bytes()
        entries = {name: symbols["zvt_" + name] | 1 for name in ENTRY_NAMES}
        slots = {name: symbols["zvt_" + name] for name in BIND_NAMES}
        if not 0 < len(image) < 65536 or any(offset >= len(image) for offset in entries.values()):
            raise ValueError("invalid image size or entry")
        if any(offset % 4 or image[offset:offset + 4] != bytes(4) for offset in slots.values()):
            raise ValueError("invalid binding slot")
        manifest = {
            "abi": 5,
            "bytes": len(image),
            "sha256": hashlib.sha256(image).hexdigest(),
            "entries_thumb": entries,
            "binding_slots": slots,
            "state_bytes": 768,
        }
        if args.framed or args.out is not None:
            tbody = struct.pack(
                "<15I",
                entries["prepare"], entries["press"], entries["release"],
                entries["create_event"], entries["spinal_zoom"], entries["mfm_handle"],
                entries["zoom_ratio"],
                slots["state_slot"], slots["resume_press"], slots["resume_release"],
                slots["resume_create_event"], slots["resume_spinal_zoom"], slots["spinal_got_off"],
                slots["resume_mfm_handle"], slots["resume_zoom_ratio"],
            ) + image
            framed = struct.pack("<4sIII", b"ZVMT", manifest["abi"], len(tbody), zlib.crc32(tbody)) + tbody
            target = args.out if args.out is not None else (OUT / "zvc_menu_touch.zvmt.bin")
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(framed)
            print(f"{target}: {len(framed)} bytes (ZVMT), {hashlib.sha256(framed).hexdigest()}")
            return
        binary.replace(OUT / binary.name)
        (tmp / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="ascii")
        (tmp / "manifest.json").replace(OUT / "manifest.json")
    print(f'{OUT / binary.name}: {manifest["bytes"]} bytes, {manifest["sha256"]}')


if __name__ == "__main__":
    build()
