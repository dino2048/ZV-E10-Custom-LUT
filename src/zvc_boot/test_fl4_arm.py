"""Execute the FL4 patches on ARM with the verified 2.02 av-cam.bin fixture."""
import struct
import subprocess
import tempfile
from bisect import bisect_left
from functools import lru_cache
from pathlib import Path

from test_boot_arm import BASE as FIXTURES, load_elf
from arm_toolchain import arm_tool
from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE
from unicorn.arm_const import (
    UC_ARM_REG_CPSR, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_SP,
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4,
    UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8, UC_ARM_REG_R9,
    UC_ARM_REG_R10, UC_ARM_REG_R11, UC_ARM_REG_R12,
)

BASE = Path(__file__).resolve().parent.parent
CC = arm_tool("gcc")
RETURN_PC = 0x70001000
AVCAM_BASE = 0x635C6000
EC_START, EC_SITE, EC_RESUME, EC_RETURN = 0x63BE0148, 0x63BE0182, 0x63BE018E, 0x63BE0598
STYLE_START, STYLE_SITE, STYLE_RESUME, STYLE_END = 0x635D198E, 0x635D1990, 0x635D199C, 0x635D19B2
STYLE_SOURCE = 0x643DB16C
PP_MODE, PE_MODE = 0x6448E5CC, 0x6448E528
SETTINGS, DIRECTORY = 0x64528E66, 0x645F5C28
STILL_COORD_RETURN = 0x63B2DD0E
GATES = {
    0x63DE876E: bytes.fromhex("00f0aafb28462146bde87040"),
    0x63DEC4A8: bytes.fromhex("38b50c46054650b101f19901"),
    EC_SITE: bytes.fromhex("dff83034ea5813780992002b"),
    EC_RETURN: bytes.fromhex("404627b0bde8f08f"),
    0x63E1A9B2: bytes.fromhex("21464ff4c072c7f8240407f51f70cdf414ed"),
    0x63E1AAC0: bytes.fromhex("294605f5c0754ff4c07206f5c076cdf48eec"),
    STYLE_SITE: bytes.fromhex("84f82c10080a84f82d00080c"),
}
DYNAMIC_GATES = {address: data for address, data in GATES.items() if address != 0x63DE876E}
DYNAMIC_GATES.update({
    0x63DE8740: bytes.fromhex("70b505460c461af501fc2846"),
    0x63B0085E: bytes.fromhex("03f0abfb8f4b7c44e458a346"),
})
SOURCE = r"""
#include "module_fl4.c"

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
void zvc_de24_init(void) {}
long zvc_de24_dispatch(unsigned int fd, const void *buf, unsigned long count)
{
    (void)fd; (void)buf; (void)count;
    return -22;
}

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
    publish(0, 15, 0);
}

unsigned test_generation(void) { return generation; }
unsigned test_selected(void) { return snapshots[generation & 1u].sel; }
const volatile uint32_t *test_gamma(void) { return snapshots[generation & 1u].gamma; }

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
#if ZVC_ENABLE_DYNAMIC_CHROMA
    static ZvcLookSlotPacket24 packet;
    packet.fixed = look;
    packet.coef24[0] = -31;
    CHECK(zvc_write_hook(ZVC_FD_LOAD, &look, sizeof(look)) == -22);
    CHECK(zvc_write_hook(ZVC_FD_LOAD, &packet, sizeof(packet)) == 0);
#else
    CHECK(zvc_write_hook(ZVC_FD_LOAD, &look, sizeof(look)) == 0);
#endif
    CHECK(zvc_write_hook(ZVC_FD_CATALOG, (void *)123, ZVC_CATALOG_COMMIT) == 0);
    CHECK(zvc_write_hook(ZVC_FD_CATALOG, (void *)123, ZVC_CATALOG_MATCH) == 0);
    CHECK(zvc_write_hook(ZVC_FD_CATALOG, (void *)124, ZVC_CATALOG_MATCH) == -22);
    CHECK(zvc_write_hook(ZVC_FD_CATALOG, 0, 1) == -16);

    ZvcLookAdjust a = {0, 0, 0, 0, 9, 5};
    CHECK(zvc_write_hook(ZVC_FD_APPLY, (void *)zvc_pack_adjust(a), 1) == 0);
    ZvcLiveSnapshot one;
    zvc_read_snapshot(&one);
    CHECK(one.sel == 1 && one.strength10 == 5);
#if ZVC_ENABLE_DYNAMIC_CHROMA
    CHECK(one.chroma_mode == ZVC_CHROMA_FULL);
#else
    CHECK(one.coef[0] == -31);
#endif
    CHECK(one.gamma[0] >= 162 && one.gamma[95] == 1023);
    CHECK(one.grid[0] == 0x0060027f);

    a.strength10 = 10;
    CHECK(zvc_write_hook(ZVC_FD_APPLY, (void *)zvc_pack_adjust(a), 1) == 0);
    ZvcLiveSnapshot two;
    zvc_read_snapshot(&two);
    CHECK(two.generation == one.generation + 1 && two.strength10 == 10);
    CHECK(two.grid[0] == 0x0040037f && one.grid[0] == 0x0060027f);

    static uint32_t out[7], unrelated[7];
    static uint8_t compact[0xb1];
    grid_adapter_entry((uint8_t *)out, compact);
    CHECK(out[5] == (uint32_t)(uintptr_t)two.grid);
    load_busy = 1;
    CHECK(zvc_write_hook(FD_STAT, 0, 1) == 0);
    *(volatile uint32_t *)0x6448e5ccu = 1;
    CHECK(zvc_write_hook(FD_STAT, 0, 1) == 1);
    *(volatile uint32_t *)0x6448e528u = 1;
    CHECK(zvc_write_hook(FD_STAT, 0, 1) == 3);
    *(volatile uint32_t *)0x6448e5ccu = 0;
    CHECK(zvc_write_hook(FD_STAT, 0, 1) == 2);
    *(volatile uint32_t *)0x6448e5ccu = 1;
    *(volatile uint32_t *)0x6448e528u = 0;
    load_busy = 0;
    compact[0xac] = 4;
    grid_adapter_entry((uint8_t *)out, compact);
    CHECK(out[5] == (uint32_t)(uintptr_t)ZERO_GRID_1620 && out[6] == 1);
    compact[0xac] = 0;
    grid_adapter_entry((uint8_t *)unrelated, compact);
    CHECK(unrelated[5] == (uint32_t)(uintptr_t)ZERO_GRID_1620 && unrelated[6] == 1);
    grid_adapter_entry((uint8_t *)out, compact);
    CHECK(out[5] == (uint32_t)(uintptr_t)ZERO_GRID_1620 && out[6] == 1);
    grid_adapter_entry((uint8_t *)out, compact);
    CHECK(out[5] == (uint32_t)(uintptr_t)ZERO_GRID_1620 && out[6] == 1);
    *(volatile uint32_t *)0x6448e5ccu = 0;
    grid_adapter_entry((uint8_t *)out, compact);
    CHECK(out[5] == (uint32_t)(uintptr_t)two.grid);
    CHECK(zvc_write_hook(ZVC_FD_APPLY, (void *)zvc_pack_adjust(a), 0) == 0);
    grid_adapter_entry((uint8_t *)out, compact);
    CHECK(out[5] == (uint32_t)(uintptr_t)ZERO_GRID_1620 && out[6] == 1);
    return 0;
}

#if ZVC_ENABLE_DYNAMIC_CHROMA
/* ---- two-generation hot import tests ---- */
#define TEST_POOL_SLOTS 16
static GridRow test_pool[TEST_POOL_SLOTS];
static unsigned char test_pool_busy[TEST_POOL_SLOTS];
static unsigned test_frees, test_double_free, test_unknown_free, test_boot_free;

static unsigned test_live(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < TEST_POOL_SLOTS; i++)
        n += test_pool_busy[i];
    return n;
}

static void *pool_alloc(unsigned long n)
{
    if (n > sizeof(test_pool[0]))
        return 0;
    for (unsigned i = 0; i < TEST_POOL_SLOTS; i++)
        if (!test_pool_busy[i]) {
            test_pool_busy[i] = 1;
            return test_pool[i];
        }
    return 0;
}

static void pool_free(const void *p)
{
    if (p == boot_grids) {
        test_boot_free++;
        return;
    }
    for (unsigned i = 0; i < TEST_POOL_SLOTS; i++)
        if (p == test_pool[i]) {
            if (!test_pool_busy[i]) {
                test_double_free++;
                return;
            }
            test_pool_busy[i] = 0;
            test_frees++;
            return;
        }
    test_unknown_free++;
}

static void test_pool_setup(int with_free)
{
    fn_copy_from_user = copy;
    fn_capable = admin;
    fn_vmalloc = pool_alloc;
    fn_vfree = with_free ? pool_free : 0;
    hot_current = hot_previous = 0;
    scaled_grids = boot_grids;
    hot_grid_banks = 0;
    publish(0, 15, 0);
}

static void make_packet(ZvcLookSlotPacket24 *p, unsigned slot, unsigned grid, int marker)
{
    unsigned char *raw = (unsigned char *)p;
    for (unsigned i = 0; i < sizeof(*p); i++)
        raw[i] = 0;
    p->fixed.slot_idx = slot;
    p->fixed.grid_enabled = grid;
    p->fixed.matrix[0] = 1024;
    for (unsigned i = 0; i < 96; i++)
        p->fixed.gamma96[i] = i * 10u;
    p->fixed.gamma96[95] = 1023;
    p->fixed.grid1620[0] = (uint32_t)marker;
    for (unsigned i = 0; i < 24; i++)
        p->coef24[i] = (int16_t)(marker + (int)i);
}

static int boot_import(uint32_t digest, unsigned slots)
{
    static ZvcLookSlotPacket24 packet;
    int r = (int)zvc_write_hook(ZVC_FD_CATALOG, 0, slots);
    if (r)
        return r;
    for (unsigned i = 0; i < slots; i++) {
        make_packet(&packet, i, 1, 100 + (int)i);
        r = (int)zvc_write_hook(ZVC_FD_LOAD, &packet, sizeof(packet));
        if (r)
            return r;
    }
    return (int)zvc_write_hook(ZVC_FD_CATALOG, (void *)(uintptr_t)digest,
                               ZVC_CATALOG_COMMIT);
}

int test_load_live_view_look(void)
{
    return boot_import(123, 1);
}

static int hot_import(uint32_t digest, unsigned slots, unsigned grid, int marker)
{
    static ZvcLookSlotPacket24 packet;
    ZvcLookAdjust a = {0, 0, 0, 0, 0, 10};
    int r = (int)zvc_write_hook(ZVC_FD_CATALOG, (void *)(uintptr_t)digest,
                                ZVC_CATALOG_HOT_BEGIN + slots);
    if (r)
        return r;
    for (unsigned i = 0; i < slots; i++) {
        make_packet(&packet, i, grid, marker + (int)i);
        r = (int)zvc_write_hook(ZVC_FD_LOAD, &packet, sizeof(packet));
        if (r)
            return r;
    }
    r = (int)zvc_write_hook(ZVC_FD_CATALOG, (void *)(uintptr_t)zvc_pack_adjust(a),
                            ZVC_CATALOG_HOT_SELECT + 1);
    if (r)
        return r;
    return (int)zvc_write_hook(ZVC_FD_CATALOG, (void *)(uintptr_t)digest,
                               ZVC_CATALOG_HOT_COMMIT);
}

int test_grid_recovers(void)
{
    test_pool_setup(1);
    CHECK(boot_import(1, 1) == 0);
    for (int i = 1; i <= 30; i++) {
        CHECK(hot_import(1, 1, 1, i * 16) == 0);
        CHECK(test_live() <= 2);
        CHECK(test_boot_free == 0 && test_double_free == 0 && test_unknown_free == 0);
    }
    CHECK(test_frees == 28);
    CHECK(hot_current != 0 && hot_previous != 0);
    return 0;
}

int test_first_three(void)
{
    test_pool_setup(1);
    CHECK(boot_import(1, 1) == 0);
    CHECK(hot_import(1, 1, 1, 1) == 0);
    CHECK(test_frees == 0 && test_live() == 1);
    CHECK(hot_current != 0 && hot_previous == 0 && test_boot_free == 0);
    CHECK(hot_import(1, 1, 1, 2) == 0);
    CHECK(test_frees == 0 && test_live() == 2);
    CHECK(hot_current != 0 && hot_previous != 0 && hot_current != hot_previous);
    CHECK(hot_import(1, 1, 1, 3) == 0);
    CHECK(test_frees == 1 && test_live() == 2);
    CHECK(test_boot_free == 0 && test_double_free == 0);
    return 0;
}

int test_no_grid_mix(void)
{
    test_pool_setup(1);
    CHECK(boot_import(1, 1) == 0);
    CHECK(hot_import(1, 1, 1, 1) == 0);
    CHECK(test_live() == 1);
    CHECK(hot_import(1, 1, 0, 2) == 0);
    CHECK(test_live() == 1 && test_frees == 0);
    CHECK(scaled_grids == 0);
    CHECK(hot_import(1, 1, 1, 3) == 0);
    CHECK(test_live() == 1 && test_frees == 1);
    CHECK(hot_import(1, 1, 1, 4) == 0);
    CHECK(test_live() == 2 && test_frees == 1);
    CHECK(test_boot_free == 0 && test_double_free == 0);
    return 0;
}

int test_abort_path(void)
{
    static ZvcLookSlotPacket24 packet;
    ZvcLookAdjust a = {0, 0, 0, 0, 0, 10};
    test_pool_setup(1);
    CHECK(boot_import(1, 1) == 0);
    CHECK(hot_import(1, 1, 1, 1) == 0);
    GridRow *cur = hot_current;
    GridRow *prev = hot_previous;
    CHECK(zvc_write_hook(ZVC_FD_CATALOG, (void *)1, ZVC_CATALOG_HOT_BEGIN + 1) == 0);
    make_packet(&packet, 0, 1, 7);
    CHECK(zvc_write_hook(ZVC_FD_LOAD, &packet, sizeof(packet)) == 0);
    CHECK(zvc_write_hook(ZVC_FD_CATALOG, (void *)(uintptr_t)zvc_pack_adjust(a),
                         ZVC_CATALOG_HOT_SELECT + 1) == 0);
    CHECK(test_live() == 2);
    CHECK(zvc_write_hook(ZVC_FD_CATALOG, 0, ZVC_CATALOG_HOT_ABORT) == 0);
    CHECK(test_live() == 1);
    CHECK(hot_current == cur && hot_previous == prev);
    return 0;
}

int test_no_vfree(void)
{
    test_pool_setup(0);
    CHECK(boot_import(1, 1) == 0);
    for (int i = 1; i <= 12; i++)
        CHECK(hot_import(1, 1, 1, i) == 0);
    CHECK(test_live() == 12);
    CHECK(hot_import(1, 1, 1, 13) == -28);
    CHECK(test_live() == 12);
    CHECK(test_frees == 0 && test_double_free == 0 && test_boot_free == 0);
    return 0;
}
#endif
"""


def call(elf, patch=False, fault=None, gates=GATES):
    u, entry = load_elf(elf)
    u.reg_write(UC_ARM_REG_LR, RETURN_PC)
    u.reg_write(UC_ARM_REG_R0, int(patch))
    for page in {address & ~4095 for address in (*gates, PP_MODE, PE_MODE)}:
        u.mem_map(page, 4096)
    for address, value in gates.items():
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
        for address, original in gates.items():
            assert bytes(u.mem_read(address, len(original))) == original, hex(address)
    return u.reg_read(UC_ARM_REG_R0)


@lru_cache(maxsize=2)
def build_kernel_elf(dynamic_chroma=False):
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "kernel_test.c"
        target = Path(tmp) / "kernel_test.elf"
        source.write_text(SOURCE, encoding="ascii")
        flags = ["-DZVC_ENABLE_DYNAMIC_CHROMA=1"] if dynamic_chroma else []
        subprocess.run([str(CC), *flags, "-march=armv5te", "-marm", "-Os", "-ffreestanding",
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


@lru_cache(maxsize=1)
def avcam_fixture():
    path = FIXTURES / "av-cam.bin"
    if not path.is_file():
        raise SystemExit(f"Place the verified 2.02 av-cam.bin fixture at {path}")
    return path.read_bytes()


class KernelReplay:
    """Route virtual UI and boot write() calls to the compiled ARM FL4 hook."""

    SCRATCH = 0x70010000
    COPY, FILL, DIVIDE = 0x63AE83EC, 0x63AE8AD0, 0x635DBAE0

    def __init__(self, boot=None, dynamic_chroma=False, patched=True):
        self.boot = boot
        elf, self.symbols = build_kernel_elf(dynamic_chroma)
        self.u, _ = load_elf(elf)
        image = avcam_fixture()
        self.u.mem_map(AVCAM_BASE, (len(image) + 4095) & ~4095)
        self.u.mem_write(AVCAM_BASE, image)
        for address in (self.COPY, self.FILL, self.DIVIDE):
            self.u.hook_add(UC_HOOK_CODE, self.firmware_helper, begin=address, end=address)
        self.pause_gamma = False
        self.u.hook_add(UC_HOOK_CODE, self.gamma_resume, begin=EC_RESUME, end=EC_RESUME)
        self.call("test_setup")
        if patched:
            assert self.call("test_main", 1) == 0
        if boot is not None:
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
        if call == 4 and fd in (0x7E60, 0x7E61):
            return 0
        if call != 4 or fd not in (0x7E59, 0x7E5C, 0x7E5D, 0x7E5E):
            return self.dispatch(call, fd, data, count, extra)
        if fd == 0x7E5C:
            self.u.mem_write(self.SCRATCH, bytes(self.boot.u.mem_read(data, count)))
            data = self.SCRATCH
        return struct.unpack("<i", struct.pack("<I", self.call("zvc_write_hook", fd, data, count)))[0]

    def firmware_helper(self, u, address, size, user_data):
        r0, r1, r2 = (u.reg_read(reg) for reg in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2))
        if address == self.COPY:
            u.mem_write(r0, bytes(u.mem_read(r1, r2)))
        elif address == self.FILL:
            u.mem_write(r0, bytes([r1 & 255]) * r2)
        else:
            u.reg_write(UC_ARM_REG_R0, r0 // r1)
        u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))

    def word(self, address):
        return struct.unpack("<I", self.u.mem_read(address, 4))[0]

    def gamma_resume(self, u, address, size, user_data):
        if self.pause_gamma:
            u.emu_stop()

    def gamma_call(self, *, sub=0, mode=2, settings=0, external=0, pp=0, pe=0,
                   reader=0, stop=RETURN_PC):
        u = self.u
        params = self.SCRATCH + 0x1000 + reader * 0x1000
        out = params + 0x800
        u.mem_write(params, bytes(0x800 + 384))
        u.mem_write(params + 0x636, bytes([sub]))
        if external:
            u.mem_write(params + external, b"\x01")
        u.mem_write(SETTINGS, bytes([settings]))
        u.mem_write(PP_MODE, struct.pack("<I", pp))
        u.mem_write(PE_MODE, struct.pack("<I", pe))
        stack = 0x700EFFF0 - reader * 0x1000
        for reg, val in ((UC_ARM_REG_R0, params), (UC_ARM_REG_R1, out),
                         (UC_ARM_REG_R2, mode), (UC_ARM_REG_R3, 0),
                         (UC_ARM_REG_SP, stack), (UC_ARM_REG_LR, RETURN_PC | 1)):
            u.reg_write(reg, val)
        self.pause_gamma = stop == EC_RESUME
        u.emu_start(EC_START | 1, RETURN_PC, count=50000)
        self.pause_gamma = False
        assert u.reg_read(UC_ARM_REG_PC) == stop, (hex(u.reg_read(UC_ARM_REG_PC)), hex(stop))
        assert u.reg_read(UC_ARM_REG_SP) == stack - (0 if stop == RETURN_PC else 192)
        return params, out

    def gamma_result(self, params, out):
        return (self.u.reg_read(UC_ARM_REG_R0), bytes(self.u.mem_read(out, 384)),
                bytes(self.u.mem_read(params + 0x180, 36)))

    def outputs(self, alternate_axis=False):
        u = self.u
        base = self.SCRATCH
        dest, compact = base + 0x400, base + 0x500
        b, c, settings, b3 = base + 0x600, base + 0x620, base + 0x800, base + 0xA00
        u.mem_write(b, struct.pack("<4I", 0, 0, 0, b3))
        u.mem_write(c, struct.pack("<I", settings))
        u.mem_write(b3, bytes(0x80))
        self.call("stub_coord_c", c, b)
        rc, gamma, _ = self.gamma_result(*self.gamma_call(sub=int(alternate_axis)))
        assert rc == 0
        self.call("grid_adapter_entry", dest, compact)
        grid, enabled = struct.unpack("<IB", u.mem_read(dest + 0x14, 5))
        assert enabled == 1
        return {
            "matrix": bytes(u.mem_read(b3 + 0x50, 18)),
            "coef": bytes(u.mem_read(b3 + 0x36, 16)),
            "gamma": gamma,
            "grid": bytes(u.mem_read(grid, 1620)),
        }


def run_symbol(elf, symbols, name):
    u, _ = load_elf(elf)
    u.mem_map(PP_MODE & ~4095, 4096)
    u.reg_write(UC_ARM_REG_LR, RETURN_PC)
    u.emu_start(symbols[name], RETURN_PC, count=50000000)
    assert u.reg_read(UC_ARM_REG_PC) == RETURN_PC, name
    return u.reg_read(UC_ARM_REG_R0)


STD_SEG = (2, 2, 4, 3, 4, 4, 3, 4, 3)
G0S1_SEG = (2, 2, 4, 3, 4, 4, 3, 3, 4)


def resample_g0s1(values):
    def axis(segments):
        spans = (32, 32, 64, 128, 256, 512, 1024, 2048, 4096)
        start = 0
        points = []
        order = (0, 1, 3, 2, 5, 4, 7, 6, 8)
        for width, index in zip(spans, order):
            exponent = segments[index]
            length = 1 << exponent
            points.extend(min(8191, start + width * i // length) for i in range(1, length + 1))
            start += width
        return points

    source = axis(STD_SEG)
    output = []
    for x in axis(G0S1_SEG):
        at = bisect_left(source, x)
        if at == 0 or source[at] == x:
            output.append(values[at])
        else:
            width = source[at] - source[at - 1]
            advance = x - source[at - 1]
            output.append((values[at - 1] * (width - advance) + values[at] * advance + width // 2) // width)
    return struct.pack("<96I", *output)


def enable_gamma(replay):
    assert replay.call("test_main", 0) == 0
    assert replay.call("zvc_write_hook", 0x7E57, 0, 1) == 0


def test_style_copy():
    stock = KernelReplay(dynamic_chroma=True, patched=False)
    patched = KernelReplay(dynamic_chroma=True)
    stub = patched.symbols["style_copy_entry"]
    assert stub & 3 == 0
    branch = bytes.fromhex("dff800f0") + struct.pack("<I", stub) + bytes.fromhex("00bf00bf")
    assert bytes(patched.u.mem_read(STYLE_SITE, len(branch))) == branch

    # Reject a mismatch in the last halfword before any site is written.
    original = DYNAMIC_GATES[STYLE_SITE]
    bad = original[:-1] + bytes([original[-1] ^ 1])
    stock.u.mem_write(STYLE_SITE, bad)
    assert stock.call("test_main", 1) == 0xFFFFFFEA
    for address, expected in DYNAMIC_GATES.items():
        assert bytes(stock.u.mem_read(address, len(expected))) == (bad if address == STYLE_SITE else expected)
    stock.u.mem_write(STYLE_SITE, original)

    registers = (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4,
                 UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8, UC_ARM_REG_R9,
                 UC_ARM_REG_R10, UC_ARM_REG_R11, UC_ARM_REG_R12, UC_ARM_REG_SP,
                 UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_CPSR)
    target = stock.SCRATCH + 0x800

    def execute(replay, word, flags, pp, pe):
        u = replay.u
        source = struct.pack("<III", 0x12345678, word, 0xDEADBEEF)
        u.mem_write(STYLE_SOURCE, source)
        u.mem_write(target, b"\xa5" * 64)
        u.mem_write(PP_MODE, struct.pack("<I", pp))
        u.mem_write(PE_MODE, struct.pack("<I", pe))
        for i, reg in enumerate(registers[:13]):
            u.reg_write(reg, 0x10101010 + i * 0x01010101)
        for reg, value in ((UC_ARM_REG_R3, STYLE_SOURCE), (UC_ARM_REG_R4, target),
                           (UC_ARM_REG_SP, 0x700FFFF0), (UC_ARM_REG_LR, RETURN_PC | 1)):
            u.reg_write(reg, value)
        u.reg_write(UC_ARM_REG_CPSR, (u.reg_read(UC_ARM_REG_CPSR) & ~0xF8000000) | flags)

        def regs():
            return tuple(u.reg_read(reg) for reg in registers)

        resumes, stores = [], []

        def record_resume(uc, address, size, _):
            resumes.append(regs())

        def record_store(uc, access, address, size, value, _):
            stores.append((address, size, value))

        resume_hook = u.hook_add(UC_HOOK_CODE, record_resume, begin=STYLE_RESUME, end=STYLE_RESUME)
        store_hook = u.hook_add(UC_HOOK_MEM_WRITE, record_store)
        try:
            u.emu_start(STYLE_START | 1, STYLE_END, count=100)
        finally:
            u.hook_del(resume_hook)
            u.hook_del(store_hook)
        assert u.reg_read(UC_ARM_REG_PC) == STYLE_END
        assert len(resumes) == 1
        assert u.reg_read(UC_ARM_REG_SP) == 0x700FFFF0
        assert bytes(u.mem_read(STYLE_SOURCE, len(source))) == source
        return resumes[0], regs(), bytearray(u.mem_read(target, 64)), stores

    enable_gamma(patched)
    for sel, mask, pp, pe in ((1, 15, 0, 0), (1, 0, 0, 0), (0, 15, 0, 0),
                              (1, 15, 1, 0), (1, 15, 0, 2), (1, 15, 1, 2)):
        assert patched.call("zvc_write_hook", 0x7E57, 0, sel) == 0
        assert patched.call("zvc_write_hook", 0x7E58, 0, mask) == 0
        assert patched.call("test_selected") == sel
        for word, flags in ((0xD3A50708, 0xB8000000), (0x0000870B, 0x00000000)):
            at_resume, at_end, expected, stores = execute(stock, word, flags, pp, pe)
            assert expected[0x2C:0x30] == struct.pack("<I", word)
            assert stores[0] == (target + 0x2C, 1, word & 0xFF)
            if sel and not (pp or pe):
                expected[0x2C] = 0
                stores[0] = (target + 0x2C, 1, 0)
            result = execute(patched, word, flags, pp, pe)
            assert result == (at_resume, at_end, expected, stores), (sel, mask, pp, pe, word)
    print("PASS: real 2.02 style copy forces Standard with LUT on even at mask 0, preserves LUT-off/PP/PE, and matches native registers, CPSR, SP and continuation")
    print("PASS: real 2.02 style-copy gate rejects a mismatched halfword with no patch writes")


def test_ec_gamma():
    stock, patched = KernelReplay(patched=False), KernelReplay()
    enable_gamma(patched)
    native_curve = patched.call("test_gamma")
    curve = bytes(patched.u.mem_read(native_curve, 384))
    forced_loads = []

    def check_forced_load(u, address, size, _):
        if address == 0x63BE019E:
            assert u.reg_read(UC_ARM_REG_R1) == DIRECTORY
        else:
            forced_loads.append(u.reg_read(UC_ARM_REG_R6))

    for address in (0x63BE019E, 0x63BE01A0):
        patched.u.hook_add(UC_HOOK_CODE, check_forced_load, begin=address, end=address)

    for kwargs, expected, segments in (({}, curve, STD_SEG), ({"settings": 1}, curve, STD_SEG),
                                      ({"sub": 1}, resample_g0s1(struct.unpack("<96I", curve)), G0S1_SEG)):
        rc, output, axis = patched.gamma_result(*patched.gamma_call(**kwargs))
        assert (rc, output, struct.unpack("<9I", axis)) == (0, expected, segments), kwargs

    for kwargs in ({"settings": 2}, {"settings": 2, "external": 0x631}, {"external": 0x631},
                   {"external": 0x633}, {"external": 0x635}, {"pp": 1}, {"pe": 1}):
        assert patched.gamma_result(*patched.gamma_call(**kwargs)) == stock.gamma_result(*stock.gamma_call(**kwargs)), kwargs
    assert forced_loads == [patched.word(DIRECTORY + 4)] * 2
    guard_base = patched.symbols["zvc_ec_gamma_guards"]
    assert all(patched.word(guard_base + 4 * i) & 255 == 0 for i in range(4))
    print("PASS: real EC Gamma resumes through 0x63BE019E with r1 restored, passes PP/PE and external tables, and matches all 96 + 9 values on both axes")

    paused = []
    neutral = sum(9 << shift for shift in (0, 5, 10, 15))
    for i in range(4):
        if i:
            assert patched.call("zvc_write_hook", 0x7E5D, neutral | (10 - i) << 24, 1) == 0
        curve_ptr = patched.call("test_gamma")
        expected = bytes(patched.u.mem_read(curve_ptr, 384))
        params, out = patched.gamma_call(reader=i, stop=EC_RESUME)
        paused.append((patched.u.context_save(), params, out, expected))
    assert all(patched.word(guard_base + 4 * i) & 255 == 1 for i in range(4))
    generation = patched.call("test_generation")
    assert patched.call("zvc_write_hook", 0x7E5D, neutral | 6 << 24, 1) == 0xFFFFFFF0
    assert patched.call("test_generation") == generation
    for context, params, out, expected in paused:
        patched.u.context_restore(context)
        patched.u.emu_start(EC_RESUME | 1, RETURN_PC, count=50000)
        assert patched.u.reg_read(UC_ARM_REG_PC) == RETURN_PC
        assert patched.gamma_result(params, out) == (0, expected, struct.pack("<9I", *STD_SEG))
    assert all(patched.word(guard_base + 4 * i) & 255 == 0 for i in range(4))
    assert patched.call("zvc_write_hook", 0x7E5D, neutral | 6 << 24, 1) == 0
    print("PASS: four in-flight EC readers pin their slots across publishes and release them on the native return")


def test_bw_copies():
    kernel = KernelReplay(dynamic_chroma=True)
    enable_gamma(kernel)
    assert kernel.call("zvc_write_hook", 0x7E58, 0, 4) == 0
    u = kernel.u
    c, b, b0, root, desc, task, still, aux, cache = (
        kernel.SCRATCH + offset for offset in (0, 0x20, 0x40, 0x100, 0x300, 0x400, 0x800, 0xC00, 0xD00)
    )
    u.mem_write(b0, struct.pack("<I", task))
    u.mem_write(b, struct.pack("<5I", b0, 0, aux, desc, cache))

    def native_stage(uc, address, size, _):
        if address == 0x63B02F4C:
            uc.mem_write(desc, bytes((stock_d0, stock_slot, 0, 0, 0, 0, 0, 0, mono, 0, 0)))
            for target in {task, still}:
                uc.mem_write(target + 0x364, bytes([stock_d0, stock_slot]))
                uc.mem_write(target + 0x36A, bytes([mono]))
            if aux_mode:
                uc.mem_write(aux + 0x87, bytes(uc.mem_read(desc, 11)))
            else:
                uc.mem_write(cache + 0x24, bytes([stock_slot, 0]))
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    for address in (0x63B02F4C, 0x63B00AA4, 0x63B01A04, 0x63AFF918, 0x63AFFC98, 0x63B02268):
        u.hook_add(UC_HOOK_CODE, native_stage, begin=address, end=address)
    for mono, stock_d0, stock_slot, still_flag, alias, aux_mode, pp, pe, active in (
        (2, 0x1A, 30, 1, False, 1, 0, 0, 1),   # BW still -> 0/0
        (1, 0x1A, 4,  0, True,  1, 0, 0, 1),   # SE preview -> 4/4
        (0, 0x0A, 16, 0, True,  0, 0, 0, 1),   # Sunset preview -> 4/4 + cache
        (0, 0x0A, 11, 1, False, 1, 0, 0, 1),   # Sunset still -> 0/0
        (2, 0x1A, 30, 0, False, 0, 0, 0, 1),   # BW preview -> 4/4 + cache
        (2, 0x1A, 30, 1, False, 1, 1, 0, 1),   # PP bypass -> keep stock
        (1, 0x1A, 4,  0, True,  1, 0, 1, 1),   # PE bypass -> keep stock
        (0, 0x0A, 11, 1, False, 1, 0, 0, 0),   # LUT Off -> keep Sunset
    ):
        assert kernel.call("zvc_write_hook", 0x7E57, 0, active) == 0
        u.mem_write(c, struct.pack("<2I", root, task if alias else still))
        u.mem_write(root, bytes([0, aux_mode, 0, 1]))
        u.mem_write(task + 3, bytes([still_flag]))
        u.mem_write(still + 3, bytes([still_flag]))
        u.mem_write(PP_MODE, struct.pack("<I", pp))
        u.mem_write(PE_MODE, struct.pack("<I", pe))
        u.mem_write(aux + 0x87, b"\x7f" * 11)
        u.mem_write(cache + 0x24, bytes([stock_slot, 0]))
        for reg, value in ((UC_ARM_REG_R0, c), (UC_ARM_REG_R1, b),
                           (UC_ARM_REG_SP, 0x700FFFF0), (UC_ARM_REG_LR, STILL_COORD_RETURN | 1)):
            u.reg_write(reg, value)
        u.emu_start(0x63DE8741, STILL_COORD_RETURN, count=50000)
        assert u.reg_read(UC_ARM_REG_PC) == STILL_COORD_RETURN
        effective = active and not (pp or pe)
        std_slot = 0 if still_flag else 4
        d0, color, mode = (std_slot, std_slot, 0) if effective else (stock_d0, stock_slot, mono)
        assert u.mem_read(desc, 2) == bytes([d0, color]) and u.mem_read(desc + 8, 1) == bytes([mode])
        assert u.mem_read(desc + 0x62, 2) == bytes([mode == 1, mode == 2])
        for target in (task, task if alias else still):
            assert u.mem_read(target + 0x364, 2) == bytes([d0, color])
            assert u.mem_read(target + 0x36A, 1) == bytes([mode])
        assert u.mem_read(aux + 0x87, 2) == bytes([d0, color] if aux_mode else [0x7F, 0x7F])
        assert u.mem_read(aux + 0x8F, 1) == bytes([mode if aux_mode else 0x7F])
        if not aux_mode and effective:
            assert u.mem_read(cache + 0x24, 1) == bytes([std_slot]) and u.mem_read(desc + 7, 1) == b"\x01"
    print("PASS: BW/SE/Sunset style normalization stays coherent across preview/still aliases, secondary copies and stage-6 flags")


def test_live_view_off():
    stock = KernelReplay(dynamic_chroma=True, patched=False)
    patched = KernelReplay(dynamic_chroma=True)
    assert patched.call("test_load_live_view_look") == 0
    neutral = (10 << 24) | sum(9 << shift for shift in (0, 5, 10, 15))
    matrix = struct.pack("<9h", 1031, -10, 3, 8, 1007, 9, -6, 7, 1023)
    chroma = struct.pack("<24h", -1, 2, -3, 4, 126, 129, 130, 125, *range(16))
    native_grid = struct.pack("<405I", *([0x00020703] * 405))

    def capture_frames(replay):
        u = replay.u
        c, b, root, task, b0, desc, cache, table, compact, grid, isp = (
            replay.SCRATCH + offset for offset in
            (0, 0x20, 0x100, 0x400, 0x800, 0x900, 0xA00, 0xB00, 0xC00, 0x4000, 0x5000)
        )
        u.mem_write(c, struct.pack("<2I", root, task))
        u.mem_write(b, struct.pack("<5I", b0, 0, 0, desc, cache))
        u.mem_write(b0, struct.pack("<I", task))
        u.mem_write(grid, native_grid)
        u.mem_write(isp, bytes(1620))
        reader_context = None
        coord_return = RETURN_PC + 4
        matrix_indices = (0, 3, 6, 1, 4, 7, 2, 5, 8)
        transposed = struct.pack("<9h", *(struct.unpack("<9h", matrix)[i] for i in matrix_indices))

        # Supply native stage inputs and capture their outputs at the patched
        # coordinator's boundaries. Run the reader gate itself with its native
        # frame layout so the regression checks all 24 coefficients.
        def stage(uc, address, size, _):
            nonlocal reader_context
            lr = uc.reg_read(UC_ARM_REG_LR)
            if address == 0x63B02F4C:
                uc.mem_write(desc, bytes(11))
            elif address == 0x63B00AA4:
                reader_context = uc.context_save()
                sp = uc.reg_read(UC_ARM_REG_SP) - 440
                uc.mem_write(sp + 132, struct.pack("<I", 0x63B00C97))
                uc.mem_write(sp + 436, struct.pack("<I", lr))
                for reg, value in ((UC_ARM_REG_SP, sp), (UC_ARM_REG_R0, table),
                                   (UC_ARM_REG_R1, 4), (UC_ARM_REG_R2, c), (UC_ARM_REG_R4, 0)):
                    uc.reg_write(reg, value)
                uc.reg_write(UC_ARM_REG_PC, 0x63B0085F)
                return
            elif address == 0x63B03FB8:
                uc.mem_write(uc.reg_read(UC_ARM_REG_R0), chroma)
            elif address == 0x63B024B4:
                uc.mem_write(uc.reg_read(UC_ARM_REG_R0), bytes(16))
            elif address == 0x63B0086A:
                uc.mem_write(desc + 0x36, bytes(uc.mem_read(table, 16)))
                uc.context_restore(reader_context)
                lr = uc.reg_read(UC_ARM_REG_LR)
            elif address == 0x63B01A04:
                uc.mem_write(desc + 0x50, matrix)
                uc.mem_write(task + 0xAE, transposed)
            elif address == 0x63E278D0:
                uc.reg_write(UC_ARM_REG_R0, isp)
            elif address == 0x63D122BC:
                source = replay.word(uc.reg_read(UC_ARM_REG_R1) + 4)
                uc.mem_write(isp, bytes(uc.mem_read(source, 1620)))
            uc.reg_write(UC_ARM_REG_PC, lr)

        for address in (0x63B02F4C, 0x63B00AA4, 0x63B03FB8, 0x63B024B4, 0x63B0086A,
                        0x63B01A04, 0x63AFF918, 0x63AFFC98, 0x63B02268,
                        0x63D94B64, 0x63E278D0, 0x63D121DC, 0x63D122BC):
            u.hook_add(UC_HOOK_CODE, stage, begin=address, end=address)

        def frame(dest_index=0, *, native_pointer=False, enabled=False, pp=0, pe=0):
            rc, gamma, axis = replay.gamma_result(*replay.gamma_call(pp=pp, pe=pe))
            assert rc == 0
            dest = compact + 0x100 + 0x20 * dest_index
            u.mem_write(compact + 0xAC, struct.pack("<IB", grid if native_pointer else 0, enabled))
            sp = 0x700FFFF0
            for address, end, args in (
                (0x63DE8740, coord_return, (c, b)),
                (0x63DEC4A8, RETURN_PC, (dest, compact)),
                # Execute the actual LiveView consumer's pointer/enable checks.
                (0x63C2F28C, 0x63C2F338, (0, 0, root, dest)),
            ):
                u.mem_write(sp, bytes(8))
                u.reg_write(UC_ARM_REG_SP, sp)
                u.reg_write(UC_ARM_REG_LR, end | 1)
                for reg, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
                    u.reg_write(reg, value)
                u.emu_start(address | 1, end, count=50000)
                assert u.reg_read(UC_ARM_REG_PC) == end, hex(address)
            return (bytes(u.mem_read(desc + 0x50, 18)), bytes(u.mem_read(task + 0xAE, 18)),
                    bytes(u.mem_read(table, 48)), bytes(u.mem_read(desc + 0x36, 16)),
                    (gamma, axis), bytes(u.mem_read(isp, 1620)))

        return frame

    native = capture_frames(stock)
    live = capture_frames(patched)
    baseline = native()
    channels = ("matrix", "task matrix", "24-coefficient chroma", "output chroma",
                "EC Gamma and axis", "grid")
    for dest_index, pp, pe, native_pointer in ((1, 0, 0, False), (0, 0, 0, True),
                                              (2, 1, 0, False), (3, 0, 1, False)):
        mode = dict(pp=pp, pe=pe, native_pointer=native_pointer)
        assert patched.call("zvc_write_hook", 0x7E5D, neutral, 1) == 0
        styled = live()
        for channel, actual, expected in zip(channels, styled, baseline):
            assert actual != expected, (channel, "strong LUT did not change the output")
        if not (pp or pe):
            assert patched.call("zvc_write_hook", 0x7E5D, neutral, 0) == 0
        for index in (dest_index, dest_index + 4):
            for channel, actual, expected in zip(channels, live(index, **mode), native(**mode)):
                assert actual == expected, (channel, mode, index)
        assert live(dest_index, native_pointer=True, enabled=True, pp=pp, pe=pe)[-1] == native_grid
    print("PASS: strong LUT to Off/PP/PE restores LiveView matrix, 24-coefficient chroma, EC Gamma and 1620-byte grid on the first handoff")

    # Verify low-strength blending interpolates from Sony's live stock ST matrix
    # and 24-term chroma (not identity matrix / {0,0,0,0,128,128,128,128}) and
    # produces no multi-frame feedback drift.
    half = (5 << 24) | sum(9 << shift for shift in (0, 5, 10, 15))
    assert patched.call("zvc_write_hook", 0x7E5D, half, 1) == 0
    f1 = live()
    f2 = live()
    assert f1[0] == f2[0] and f1[2] == f2[2] and f1[3] == f2[3], "multi-frame blend drift"
    stock_m = struct.unpack("<9h", baseline[0])
    full_m = struct.unpack("<9h", styled[0])
    half_m = struct.unpack("<9h", f1[0])
    blend5 = (5 * 52429 + 256) >> 9
    expected_m = tuple(s + (((t - s) * blend5 + 512) >> 10) for s, t in zip(stock_m, full_m))
    assert half_m == expected_m, (half_m, expected_m)
    stock_c24 = struct.unpack("<24h", baseline[2])
    full_c24 = struct.unpack("<24h", styled[2])
    half_c24 = struct.unpack("<24h", f1[2])
    expected_c24 = tuple(s + (((t - s) * blend5 + 512) >> 10) for s, t in zip(stock_c24, full_c24))
    assert half_c24 == expected_c24, (half_c24, expected_c24)
    assert f1[3] == struct.pack("<8h", *expected_c24[:8]), "output chroma diverged from stock-ST blend"
    print("PASS: low-strength blending interpolates cleanly from live stock ST matrix & 24-term chroma with zero drift")


def test():
    elf, _ = build_kernel_elf()
    assert (result := call(elf)) == 0, f"kernel C check at line {result}"
    assert call(elf, patch=True) == 0
    for site in GATES:
        assert call(elf, patch=True, fault=site) == 0xFFFFFFFB, hex(site)
    print("PASS: real ARM FL4 validates its bank, publishes snapshots, preserves signed grid and white point")
    print(f"PASS: ARM FL4 rolls back all {len(GATES)} sites on readback failure")

    mixed, symbols = build_kernel_elf(dynamic_chroma=True)
    assert call(mixed) == 0
    assert call(mixed, patch=True, gates=DYNAMIC_GATES) == 0
    for site in DYNAMIC_GATES:
        assert call(mixed, patch=True, fault=site, gates=DYNAMIC_GATES) == 0xFFFFFFFB, hex(site)
    print(f"PASS: 24-coefficient FL4 rejects 8-coefficient packets and rolls back all {len(DYNAMIC_GATES)} sites")

    for name in ("test_grid_recovers", "test_first_three", "test_no_grid_mix",
                 "test_abort_path", "test_no_vfree"):
        result = run_symbol(mixed, symbols, name)
        assert result == 0, f"{name} failed at line {result}"
    print("PASS: two-generation hot import reclaims banks and never frees boot_grids")
    test_ec_gamma()
    test_style_copy()
    test_bw_copies()
    test_live_view_off()


if __name__ == "__main__":
    test()
