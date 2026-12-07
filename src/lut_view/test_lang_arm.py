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
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_SP

CC = arm_tool("gcc")
RETURN_PC = 0x70001000

SOURCE = r"""
#include "zvc_lang.h"
#include "sd_update.h"

static int test_mode;
static int current_mode(void) { return test_mode; }

static int same_text(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

int test_main(void)
{
    const char *cn = "cn", *tw = "tw", *en = "en";
    if (zvc_lang_pick(7, cn, tw, en) != cn) return 1;   /* Simplified Chinese */
    if (zvc_lang_pick(8, cn, tw, en) != tw) return 2;   /* Traditional Chinese */
    if (zvc_lang_pick(0, cn, tw, en) != en) return 3;   /* English */
    if (zvc_lang_pick(-1, cn, tw, en) != en) return 4;  /* not initialised */
    if (zvc_lang_pick(35, cn, tw, en) != en) return 5;  /* unknown mode */
    zvc_ui_binding.lang_mode = (u32)(uintptr_t)&current_mode;
    static const struct { int mode; const char *label; } expected[] = {
        {7, "从SD卡导入LUT"}, {8, "從SD卡匯入LUT"}, {0, "Import LUT from SD"},
    };
    for (unsigned int i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        test_mode = expected[i].mode;
        if (!same_text(zvc_sd_lang_text(ZVC_TXT_MENU_SD), expected[i].label)) return 6;
        if (!same_text(zvc_sd_lang_text(ZVC_TXT_SD_TITLE), expected[i].label)) return 7;
        const char *shortcut = test_mode == 7 ? "自定义键启动LUT" :
                               test_mode == 8 ? "自訂鍵啟動LUT" : "Custom Key LUT";
        const char *on = test_mode == 7 ? "开 (绑定创意风格)" :
                         test_mode == 8 ? "開 (綁定創意風格)" : "On (Creative Style key)";
        if (!same_text(zvc_sd_lang_text(ZVC_TXT_LUT_SHORTCUT), shortcut)) return 8;
        if (!same_text(zvc_sd_lang_text(ZVC_TXT_KEY_LUT_ON), on)) return 9;
    }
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
        src.write_text(SOURCE, encoding='utf-8')
        boot = HERE.parent / 'zvc_boot'
        subprocess.run([str(CC), '-mthumb', '-march=armv7-a', '-Os', '-ffreestanding',
                        '-fno-builtin', '-fno-pic', '-fno-stack-protector', '-nostdlib',
                        '-ffunction-sections', '-fdata-sections', '-static', '-Wl,--gc-sections,-e,test_main',
                        '-I', str(HERE), '-I', str(boot), str(src), str(boot / 'sd_update.c'),
                        '-o', str(elf)], check=True)
        u, entry = load_elf(elf)
        u.mem_map(RETURN_PC & ~0xFFF, 0x1000)
        u.mem_map(0x70002000, 0x1000)
        u.reg_write(UC_ARM_REG_SP, 0x70002FF0)
        u.reg_write(UC_ARM_REG_LR, RETURN_PC)
        u.emu_start(entry, RETURN_PC, count=100000)
        assert u.reg_read(UC_ARM_REG_PC) == RETURN_PC
        result = u.reg_read(UC_ARM_REG_R0)
        assert result == 0, f'language picker case {result} failed'
    print('PASS: UI language picker and SD menu/popup strings for zh-CN, zh-TW and English')


if __name__ == '__main__':
    test()
