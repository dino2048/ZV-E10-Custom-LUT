"""Run the UI language picker on ARM: 7 -> zh-CN, 8 -> zh-TW, else English."""
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from arm_toolchain import arm_tool
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_MODE_THUMB
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0

CC = arm_tool("gcc")
RETURN_PC = 0x70001000

SOURCE = r"""
#include "zvc_lang.h"
int test_main(void)
{
    const char *cn = "cn", *tw = "tw", *en = "en";
    if (zvc_lang_pick(7, cn, tw, en) != cn) return 1;   /* Simplified Chinese */
    if (zvc_lang_pick(8, cn, tw, en) != tw) return 2;   /* Traditional Chinese */
    if (zvc_lang_pick(0, cn, tw, en) != en) return 3;   /* English */
    if (zvc_lang_pick(-1, cn, tw, en) != en) return 4;  /* not initialised */
    if (zvc_lang_pick(35, cn, tw, en) != en) return 5;  /* unknown mode */
    return 0;
}
"""


def load_elf(path):
    data = path.read_bytes()
    entry, = struct.unpack_from('<I', data, 0x18)
    phoff, = struct.unpack_from('<I', data, 0x1C)
    phentsize, phnum = struct.unpack_from('<HH', data, 0x2A)
    u = Uc(UC_ARCH_ARM, UC_MODE_ARM | UC_MODE_THUMB)
    for i in range(phnum):
        off = phoff + i * phentsize
        p_type, p_off, p_va, _, p_filesz, p_memsz, _, _ = struct.unpack_from('<8I', data, off)
        if p_type != 1:
            continue
        base = p_va & ~0xFFF
        size = ((p_va + p_memsz + 0xFFF) & ~0xFFF) - base
        u.mem_map(base, size)
        u.mem_write(p_va, data[p_off:p_off + p_filesz])
    return u, entry


def test():
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / 'lang_test.c'
        elf = Path(tmp) / 'lang_test.elf'
        src.write_text(SOURCE, encoding='ascii')
        subprocess.run([str(CC), '-mthumb', '-march=armv7-a', '-Os', '-ffreestanding',
                        '-fno-builtin', '-fno-pic', '-fno-stack-protector', '-nostdlib',
                        '-static', '-Wl,-e,test_main', '-I', str(HERE), str(src),
                        '-o', str(elf)], check=True)
        u, entry = load_elf(elf)
        u.mem_map(RETURN_PC & ~0xFFF, 0x1000)
        u.reg_write(UC_ARM_REG_LR, RETURN_PC)
        u.emu_start(entry, RETURN_PC, count=100000)
        assert u.reg_read(UC_ARM_REG_PC) == RETURN_PC
        result = u.reg_read(UC_ARM_REG_R0)
        assert result == 0, f'language picker case {result} failed'
    print('PASS: UI language picker maps 7 -> zh-CN, 8 -> zh-TW, everything else -> English')


if __name__ == '__main__':
    test()
