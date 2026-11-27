"""Execute the production FL4 arithmetic and rollback routines on ARM."""
import struct
import subprocess
import tempfile
from pathlib import Path

from test_boot_arm import load_elf
from arm_toolchain import arm_tool
from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE
from unicorn.arm_const import (
    UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1,
    UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_SP,
)

BASE = Path(__file__).resolve().parent.parent
CC = arm_tool("gcc")
RETURN_PC = 0x70001000
GATES = {
    0x63B86E68: bytes.fromhex("2de9f04f994603f5e4538bb0"),
    0x63DE876E: bytes.fromhex("00f0aafb28462146bde87040"),
    0x63DEC4A8: bytes.fromhex("38b50c46054650b101f19901"),
    0x63E1A9B2: bytes.fromhex("21464ff4c072c7f8240407f51f70"),
    0x63E28338: bytes.fromhex("06f678be"),
}
SOURCE = r"""
#include "module_fl4.c"
extern const uint32_t FL_SEG[9];
extern void preview_gamma_copy(uint32_t *dest, const uint32_t *native);

void *memcpy(void *dest, const void *src, unsigned int n)
{
    uint8_t *d = dest;
    const uint8_t *s = src;
    for (unsigned int i = 0; i < n; i++)
        d[i] = s[i];
    return dest;
}
unsigned long kallsyms_lookup_name(const char *name) { return 0; }
int printk(const char *fmt, ...) { return 0; }
int stop_machine(int (*fn)(void *), void *arg, const void *cpus) { return 0; }
void on_each_cpu(void (*fn)(void *), void *info, int wait) {}

static unsigned long copy(void *dest, const void *src, unsigned long count)
{
    memcpy(dest, src, count);
    return 0;
}
static int admin(int capability) { return capability == 21; }
static GridRow test_grids[ZVC_VISIBLE_LOOKS];
static void *test_alloc(unsigned long n) { return n <= sizeof(test_grids) ? test_grids : 0; }
static void test_free(const void *p) {}

void test_setup(void)
{
    fn_copy_from_user = copy;
    fn_capable = admin;
    fn_vmalloc = test_alloc;
    fn_vfree = test_free;
    publish(0, 15);
}

unsigned test_generation(void) { return generation; }
unsigned test_selected(void) { return snapshots[generation & 1u].sel; }

#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (0)

int test_main(unsigned run_patch)
{
    if (run_patch) {
        build_all_patches();
        return do_patch_all(0);
    }
    test_setup();
    CHECK(zvc_write_hook(ZVC_FD_APPLY, (void *)zvc_pack_adjust(adjust), 1) == -22);
    CHECK(zvc_write_hook(ZVC_FD_CATALOG, 0, 2) == 0);
    CHECK(zvc_write_hook(ZVC_FD_CATALOG, 0, ZVC_CATALOG_COMMIT) == -22);
    CHECK(zvc_write_hook(ZVC_FD_CATALOG, 0, ZVC_CATALOG_ABORT) == 0);
    CHECK(zvc_write_hook(ZVC_FD_CATALOG, 0, 1) == 0);
    static ZvcLookSlotPacket look;
    look.grid_enabled = 1;
    look.matrix[0] = 1024;
    look.coef[0] = -31;
    look.grid1620[0] = 0xffc083ff;
    for (unsigned i = 0; i < 95; i++)
        look.gamma96[i] = i * 10;
    look.gamma96[95] = 1023;
    CHECK(zvc_write_hook(ZVC_FD_LOAD, &look, sizeof(look)) == 0);
    CHECK(zvc_write_hook(ZVC_FD_CATALOG, (void *)123, ZVC_CATALOG_COMMIT) == 0);
    CHECK(zvc_write_hook(ZVC_FD_CATALOG, (void *)123, ZVC_CATALOG_MATCH) == 0);
    CHECK(zvc_write_hook(ZVC_FD_CATALOG, (void *)124, ZVC_CATALOG_MATCH) == -22);
    CHECK(zvc_write_hook(ZVC_FD_CATALOG, 0, 1) == -16);

    ZvcLookAdjust a = {0, 0, 0, 0, 9, 5};
    CHECK(zvc_write_hook(ZVC_FD_APPLY, (void *)zvc_pack_adjust(a), 1) == 0);
    ZvcLiveSnapshot one;
    zvc_read_snapshot(&one);
    CHECK(one.sel == 1 && one.strength10 == 5 && one.coef[0] == -15);
    CHECK(one.gamma[0] >= 162 && one.gamma[95] == 1023);
    CHECK(one.grid[0] == 0x0060027f);

    a.strength10 = 10;
    CHECK(zvc_write_hook(ZVC_FD_APPLY, (void *)zvc_pack_adjust(a), 1) == 0);
    ZvcLiveSnapshot two;
    zvc_read_snapshot(&two);
    CHECK(two.generation == one.generation + 1 && two.strength10 == 10);
    CHECK(two.grid[0] == 0x0040037f && one.grid[0] == 0x0060027f);

    static uint32_t native[105], curve[96];
    for (unsigned i = 0; i < 9; i++)
        native[96 + i] = FL_SEG[i];
    preview_gamma_copy(curve, native);
    CHECK(curve[95] == 1023);
    native[96] ^= 1u;
    preview_gamma_copy(curve, native);
    CHECK(curve[95] == 0);

    static uint32_t out[7];
    static uint8_t compact[0xb1];
    grid_adapter_entry((uint8_t *)out, compact);
    CHECK(out[5] == (uint32_t)(uintptr_t)two.grid);
    CHECK(zvc_write_hook(ZVC_FD_APPLY, (void *)zvc_pack_adjust(a), 0) == 0);
    for (unsigned i = 0; i < 20; i++)
        grid_adapter_entry((uint8_t *)out, compact);
    CHECK(out[5] == (uint32_t)(uintptr_t)ZERO_GRID_1620 && out[6] == 1);
    return 0;
}
"""


def call(elf, patch=False, fault=None):
    u, entry = load_elf(elf)
    u.reg_write(UC_ARM_REG_LR, RETURN_PC)
    u.reg_write(UC_ARM_REG_R0, int(patch))
    for address, value in GATES.items():
        u.mem_map(address & ~4095, 4096)
        u.mem_write(address, value)
    if fault:
        state = dict(written=False, triggered=False)

        def mark(uc, access, address, size, value, data):
            if address == fault:
                state["written"] = True

        def corrupt(uc, access, address, size, value, data):
            if address == fault and state["written"] and not state["triggered"]:
                original = uc.mem_read(address, 1)[0]
                uc.mem_write(address, bytes([original ^ 1]))
                state["triggered"] = True

        u.hook_add(UC_HOOK_MEM_WRITE, mark, begin=fault, end=fault)
        u.hook_add(UC_HOOK_MEM_READ, corrupt, begin=fault, end=fault)
    u.emu_start(entry, RETURN_PC, count=1000000)
    if fault:
        assert state["triggered"]
        for address, original in GATES.items():
            assert bytes(u.mem_read(address, len(original))) == original, hex(address)
    return u.reg_read(UC_ARM_REG_R0)


def build_kernel_elf():
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "kernel_test.c"
        target = Path(tmp) / "kernel_test.elf"
        source.write_text(SOURCE, encoding="ascii")
        subprocess.run([str(CC), "-march=armv5te", "-marm", "-Os", "-ffreestanding",
                        "-fno-builtin", "-fno-pic", "-fno-stack-protector",
                        "-nostdlib", "-static", "-Wl,-e,test_main",
                        "-I", str(BASE / "fl4_kmod"), str(source),
                        str(BASE / "fl4_kmod/stub_fl4.c"), "-o", str(target)], check=True)
        symbols = {}
        for line in subprocess.check_output(
            [str(arm_tool("nm")), str(target)], text=True
        ).splitlines():
            address, _, name = line.split()
            symbols[name] = int(address, 16)
        return target.read_bytes(), symbols


class KernelReplay:
    """Route virtual UI and boot write() calls to the compiled ARM FL4 hook."""

    SCRATCH = 0x70010000
    CONSUMER = 0x63C2F02C

    def __init__(self, boot):
        self.boot = boot
        elf, self.symbols = build_kernel_elf()
        self.u, _ = load_elf(elf)
        self.u.mem_map(self.CONSUMER & ~4095, 4096)
        self.u.hook_add(UC_HOOK_CODE, self.consume_photo, begin=self.CONSUMER, end=self.CONSUMER)
        self.call("test_setup")
        self.dispatch = boot.dispatch
        boot.dispatch = self.forward

    def call(self, symbol, *args):
        self.u.reg_write(UC_ARM_REG_SP, 0x700FFFF0)
        self.u.reg_write(UC_ARM_REG_LR, RETURN_PC)
        for reg, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
            self.u.reg_write(reg, value)
        self.u.emu_start(self.symbols[symbol], RETURN_PC, count=1000000)
        assert self.u.reg_read(UC_ARM_REG_PC) == RETURN_PC, symbol
        return self.u.reg_read(UC_ARM_REG_R0)

    def forward(self, call, fd, data, count, extra):
        if call != 4 or fd not in (0x7E5C, 0x7E5D, 0x7E5E):
            return self.dispatch(call, fd, data, count, extra)
        if fd == 0x7E5C:
            self.u.mem_write(self.SCRATCH, bytes(self.boot.u.mem_read(data, count)))
            data = self.SCRATCH
        return struct.unpack("<i", struct.pack("<I", self.call("zvc_write_hook", fd, data, count)))[0]

    def consume_photo(self, u, address, size, user_data):
        self.photo = bytes(u.mem_read(u.reg_read(UC_ARM_REG_R0), 384))
        self.segments = bytes(u.mem_read(u.reg_read(UC_ARM_REG_R1), 36))
        u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))

    def outputs(self, alternate_axis=False):
        u = self.u
        base = self.SCRATCH
        native, curve = base, base + 0x200
        dest, compact = base + 0x400, base + 0x500
        b, c, settings, b3 = base + 0x600, base + 0x620, base + 0x800, base + 0xA00
        u.mem_write(b, struct.pack("<4I", 0, 0, 0, b3))
        u.mem_write(c, struct.pack("<I", settings))
        u.mem_write(b3, bytes(0x80))
        segments = bytearray(u.mem_read(self.symbols["FL_SEG"], 36))
        if alternate_axis:
            segments[0] ^= 1
        u.mem_write(native, struct.pack("<96I", *(i * 1023 // 95 for i in range(96))) + segments)
        self.call("stub_coord_c", c, b)
        self.call("preview_gamma_copy", curve, native)
        self.call("photo_gamma_submit", native, native + 384, 0, 0)
        self.call("grid_adapter_entry", dest, compact)
        grid, enabled = struct.unpack("<IB", u.mem_read(dest + 0x14, 5))
        assert enabled == 1
        preview = bytes(u.mem_read(curve, 384))
        assert preview == self.photo and self.segments == segments
        return {
            "matrix": bytes(u.mem_read(b3 + 0x50, 18)),
            "coef": bytes(u.mem_read(b3 + 0x36, 16)),
            "gamma": preview,
            "grid": bytes(u.mem_read(grid, 1620)),
        }


def test():
    elf, _ = build_kernel_elf()
    assert (result := call(elf)) == 0, f"kernel C check at line {result}"
    assert call(elf, patch=True) == 0
    for site in GATES:
        assert call(elf, patch=True, fault=site) == 0xFFFFFFFB, hex(site)
    print("PASS: real ARM FL4 validates its bank, publishes snapshots, preserves signed grid and white point")
    print("PASS: real ARM FL4 rolls back all five kernel patch sites on readback failure")


if __name__ == "__main__":
    test()
