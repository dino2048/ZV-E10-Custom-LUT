"""Exercise both compiled Thumb gates and the real shortcut module without Sony binaries."""
from pathlib import Path
from struct import pack, unpack_from
import subprocess
import sys
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                               UC_ARM_REG_R3, UC_ARM_REG_R6, UC_ARM_REG_SP,
                               UC_ARM_REG_LR, UC_ARM_REG_PC)

SRC = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SRC))
from arm_toolchain import arm_tool

BUILD = SRC / "zvc_boot/build/lcd-ui-icons-release/zoom-lever-203"
TOUCH, DIAL, IMAGE, END = 0x11200, 0x11300, 0x12000, 0x1f000
BR, ZBR, STATE, HOST, BASES, CFG = 0x20000, 0x20100, 0x21000, 0x22000, 0x22100, 0x22200
LIB, VIEW, VM = 0x10000000, 0x20000000, 0x23000
REGS = (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)


def test_shared_gate():
    u = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
    u.mem_map(0x10000, 0x20000)
    u.mem_map(LIB + 0x1300000, 0x200000)
    u.mem_map(VIEW + 0x591000, 4096)

    def words(addr, *values):
        u.mem_write(addr, pack("<" + "I" * len(values), *values))

    def gates(name, base):
        u.mem_write(base, (BUILD / (name + ".bin")).read_bytes())
        nm = subprocess.check_output([arm_tool("nm"), BUILD / (name + ".elf")], text=True)
        return {n: base + int(a, 16) for a, _, n in
                (line.split() for line in nm.splitlines() if len(line.split()) == 3)}

    def call(addr, *args):
        for reg, value in zip(REGS, args):
            u.reg_write(reg, value)
        u.reg_write(UC_ARM_REG_SP, 0x2f000)
        u.reg_write(UC_ARM_REG_LR, END | 1)
        u.emu_start(addr | 1, END, count=5000)
        assert u.reg_read(UC_ARM_REG_PC) == END
        return u.reg_read(UC_ARM_REG_R0)

    t = gates("touch_gates", TOUCH)
    z = gates("zoom_gates", DIAL)
    words(t["zvt_bridge_ptr"], BR)
    words(z["zvl_bridge_ptr"], ZBR)
    words(t["zvt_resume_create_event"], END | 1)
    words(z["zvl_resume_create"], END | 1)
    blob = (BUILD / "manual-install/zvc_menu_touch.bin").read_bytes()
    prepare, _, _, create, state_slot, _, _, resume = unpack_from("<8I", blob, 16)
    u.mem_write(IMAGE, blob[48:])
    words(IMAGE + state_slot, STATE)
    words(IMAGE + resume, END | 1)
    words(HOST, 2, 36, 1, 203, LIB, 0x700000, BASES, 0, 0)
    words(BASES, VIEW, VIEW, 0, BR)
    u.mem_write(CFG, b"menu_touch=1\n")
    assert call(IMAGE + prepare, STATE, HOST, CFG, 13) == 1
    words(LIB + 0x13dc7b4, LIB + 0x149221c)
    words(LIB + 0x149221c, VM)
    words(VM + 32, VM + 64)
    words(VM + 68, VM + 128)
    words(VIEW + 0x59140c, 0x47702000)  # Fn inactive: movs r0,0; bx lr
    w, tele = 0x15010212, 0x15010202

    def event(ev):
        # Stock prologue sets r0=16, r6=event. Suppression returns NULL.
        rc = call(t["zvt_gate_create_event"], 0x1234, ev, 4)
        assert rc in (0, 16)
        return u.reg_read(UC_ARM_REG_R6) if rc else None

    assert event(w) == w
    words(BR + 8, IMAGE + create, 0, 0x150a0122, 1)
    assert event(w) == 0x150a0122 and event(w) is None
    assert event(w - 1) is None and event(tele) is None
    words(VM, 1)
    words(VM + 128, VIEW + 0xbaabb0, 1)
    assert event(w) is None
    words(VM + 128, VIEW + 0xba68a8)
    assert event(w) == w and event(tele) == tele
    words(VM, 0)
    words(BR + 8, z["zvl_gate_create"] | 1)
    assert event(w) == w
    words(ZBR + 8, END | 1)
    call(t["zvt_gate_create_event"], 0x1234, tele, 4)
    assert [u.reg_read(r) for r in REGS] == [z["zvl_orig_create"] | 1, 0x1234, tele, 4]
    words(BR + 8, IMAGE + create)
    assert event(w) == 0x150a0122 and event(tele) is None


if __name__ == "__main__":
    test_shared_gate()
    print("PASS: stock, shortcuts, suppression, playback, dial ABI and switch back")
