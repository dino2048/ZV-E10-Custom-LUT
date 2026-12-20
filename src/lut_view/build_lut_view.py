"""Build lut_view.bin (transparent ViewCreativeStyle LUT selector add-on)."""
import hashlib
import json
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from arm_toolchain import arm_tool
AS = arm_tool("as")
LD = arm_tool("ld")
OC = arm_tool("objcopy")
NM = arm_tool("nm")
OUT = HERE / "build"
LINK_BASE = 0x10001400  # cave + 0x1400 (past DA blob)


def run(cmd):
    return subprocess.run([str(c) for c in cmd], check=True, capture_output=True, text=True)


def main():
    OUT.mkdir(exist_ok=True)
    obj_s = OUT / "lut_view_hooks.o"
    elf = OUT / "lut_view.elf"
    blob = OUT / "lut_view.bin"
    ld_s = OUT / "link.ld"

    run([AS, "-march=armv7-a", "-o", obj_s, HERE / "lut_view_hooks.S"])

    ld_s.write_text(
        f"SECTIONS {{\n"
        f"  . = {LINK_BASE:#x};\n"
        f"  .text : {{ *(.text*) }}\n"
        f"  . = ALIGN(4);\n"
        f"  .lv_hooks : {{ *(.lv_hooks) }}\n"
        f"  . = ALIGN(4);\n"
        f"  .lv_data : {{ *(.lv_data) *(.data*) *(.rodata*) }}\n"
        f"  /DISCARD/ : {{ *(.ARM.attributes) *(.comment) }}\n"
        f"}}\n", encoding="ascii")
    run([LD, "-T", ld_s, "-e", "lv_tramp_action", "-o", elf, obj_s])
    run([OC, "-O", "binary", elf, blob])

    data = blob.read_bytes()
    if not 0 < len(data) <= 6880:
        raise SystemExit(f"LUT view does not fit its cave: {len(data)} bytes")
    syms = {}
    for line in run([NM, elf]).stdout.splitlines():
        p = line.split()
        if len(p) == 3:
            syms[p[2]] = int(p[0], 16)

    info = {
        "file": blob.name,
        "requires_boot_catalog": True,
        "bytes": len(data),
        "md5": hashlib.md5(data).hexdigest(),
        "sha256": hashlib.sha256(data).hexdigest(),
        "link_base": hex(LINK_BASE),
        "cave_offset": "0x1400",
        "sites": {
            "action": {"offset": "0x8ce9a4", "orig": "b0b5044600af1629"},
            "exit":   {"offset": "0x8cd3f0", "orig": "b0b5044600afd0f85401"},
            "transition": {"offset": "0x8cd4f0", "orig": "2de9f04100af0446"},
            "settings_value": {"offset": "0x862284", "orig": "daf80030"},
            "cs_custom_key": {"module": "libObj.so", "offset": "0x1394b0", "orig": "80b500afcff70ae9bde88040cff70cbe", "patch_size": 8},
        },
        "symbols": {k: hex(v) for k, v in syms.items() if k.startswith("lv_")},
    }
    (OUT / "manifest.json").write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(info, indent=2))


if __name__ == "__main__":
    main()
