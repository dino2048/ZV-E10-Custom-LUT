"""Build a standalone position-independent ARM View 32 renderer."""
import argparse
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from arm_toolchain import arm_tool

LCD_UI_NAME = "zvc_lcd_ui.bin"


def run(tool, *args):
    return subprocess.check_output([str(arm_tool(tool)), *map(str, args)], text=True)


def build_lcd_ui(output):
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as directory:
        tmp = Path(directory)
        linker, elf, raw = tmp / "ui.ld", tmp / "ui.elf", tmp / "ui.raw"
        linker.write_text(
            "SECTIONS { .text 0 : { KEEP(*(.text.lcd_ui_entry)) *(.text*) *(.rodata*) } "
            ".other : { *(.data*) *(.got*) *(.bss*) *(COMMON) } "
            "/DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) } }\n"
            'ASSERT(SIZEOF(.other) == 0, "renderer state must belong to the host")\n',
            encoding="ascii",
        )
        run("gcc", "-march=armv7-a", "-marm", "-mfpu=vfpv3-d16", "-mfloat-abi=softfp",
            "-Os", "-fPIC", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
            "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fvisibility=hidden",
            "-nostdlib", "-Wl,--no-undefined", "-Wl,--build-id=none", f"-Wl,-T,{linker}",
            "-Wl,-e,zvc_lcd_ui_render", HERE / "lcd_ui_render.c", "-o", elf)
        symbols = run("nm", elf).splitlines()
        if ("00000000 T zvc_lcd_ui_render" not in symbols or run("nm", "-u", elf).strip()
                or "R_ARM_" in run("readelf", "-Wr", elf)):
            raise ValueError("LCD UI entry or relocation check failed")
        run("objcopy", "-O", "binary", "-j", ".text", elf, raw)
        code = raw.read_bytes()
        if not 4 <= len(code) <= 16384:
            raise ValueError("LCD UI code exceeds the ABI bounds")
        blob = struct.pack("<4sIII", b"ZVUI", 1, len(code), zlib.crc32(code)) + code
        staged = tmp / LCD_UI_NAME
        staged.write_bytes(blob)
        staged.replace(output)
        return blob


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=HERE / "build" / LCD_UI_NAME)
    output = parser.parse_args().out
    print(f"{output}: {len(build_lcd_ui(output))} bytes")
