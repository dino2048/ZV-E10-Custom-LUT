"""Replay native movie gamma generation and both final copies on ARM."""
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "zvc_boot"))
import test_fl4_arm as fl4
from test_fl4_arm import (
    EC_START, G0S1_SEG, KernelReplay, PE_MODE, PP_MODE, SETTINGS,
    STD_SEG, enable_gamma, resample_g0s1,
)
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import (
    UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1,
    UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_SP,
)

WRAPPER = 0x63BE0D74
FALLBACK = 0x63BDF328
ISP_COPY = 0x63E1A982
BUFFER_COPY = 0x63E1AAAA
ISP_RETURN = 0x63C080E4
BUFFER_RETURN = 0x63C07EDE
ORDINATES = 96 * 4
AXIS = 9 * 4
STACK = 0x700FFFF0


def words(*values):
    return struct.pack("<" + "I" * len(values), *values)


class MovieReplay(KernelReplay):
    def __init__(self, patched):
        super().__init__(patched=patched, dynamic_chroma=True)
        if patched:
            enable_gamma(self)
        self.source = self.SCRATCH + 0x1000
        self.isp = self.SCRATCH + 0x2000
        self.context = self.SCRATCH + 0x2800
        self.buffer = self.SCRATCH + 0x3000
        self.fallback_axis = None
        self.fallback_count = 0
        self.ec_curves = []
        for address in (0x63BDF450, 0x63BDFFEC, 0x63E1A8FE, 0x63C2FB78,
                        0x63BDFE68, 0x63D7421A, 0x638CE3B0, 0x63B9501C,
                        0x63D74222, EC_START, FALLBACK):
            self.u.hook_add(UC_HOOK_CODE, self.firmware_boundary, begin=address, end=address)

        # Resolve the two native stores to an emulated destination. Keep the
        # firmware instructions that select the fallback and copy both tables.
        wrapper_got = 0x63BE0D92 + self.word(0x63BE0DE4)
        fallback_got = 0x63BDF344 + self.word(0x63BDF374)
        self.u.mem_write(wrapper_got + self.word(0x63BE0DE8), words(self.SCRATCH + 0x6000))
        self.fallback_table = self.SCRATCH + 0x3800
        self.u.mem_write(fallback_got + self.word(0x63BDF378), words(self.fallback_table))

    def firmware_boundary(self, u, address, _size, _):
        if address == EC_START:
            assert u.reg_read(UC_ARM_REG_R2) == 1
            assert u.reg_read(UC_ARM_REG_R0) == u.reg_read(UC_ARM_REG_R1) == self.source
            return
        if address == FALLBACK:
            self.fallback_count += 1
            return
        if address == 0x63BDF450:
            self.ec_curves.append(bytes(u.mem_read(self.source, ORDINATES)))
            result = int(self.fallback_axis is not None)
        elif address == 0x63C2FB78:
            result = self.buffer
        else:
            result = 0
        u.reg_write(UC_ARM_REG_R0, result)
        u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))

    def run_native(self, start, end, args, stack_args=()):
        self.u.mem_write(STACK, words(*stack_args))
        for reg, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
            self.u.reg_write(reg, value)
        self.u.reg_write(UC_ARM_REG_SP, STACK)
        self.u.reg_write(UC_ARM_REG_LR, end | 1)
        self.u.emu_start(start | 1, end, count=200000)
        assert self.u.reg_read(UC_ARM_REG_PC) == end
        assert self.u.reg_read(UC_ARM_REG_SP) == STACK

    def movie(self, *, alternate=False, sub=0, forced=0, pp=0, pe=0,
              fallback_axis=None, stranger=False):
        u = self.u
        self.fallback_axis = fallback_axis
        self.fallback_count = 0
        self.ec_curves.clear()
        u.mem_write(self.source, bytes(0x700))
        u.mem_write(self.source + 0x636, bytes([sub]))
        u.mem_write(SETTINGS, bytes([forced]))
        u.mem_write(PP_MODE, words(pp))
        u.mem_write(PE_MODE, words(pe))
        if fallback_axis is not None:
            # The native fallback copies its stored segments through an
            # index table. Invert that table to supply the requested axis.
            index = bytes(u.mem_read(0x63BDF336 + self.word(0x63BDF370), 9))
            segments = [0] * 9
            for value, slot in zip(fallback_axis, index):
                segments[slot] = value
            u.mem_write(self.fallback_table, struct.pack("<105H", *range(96), *segments))
        if alternate:
            self.run_native(BUFFER_COPY, BUFFER_RETURN if not stranger else 0x70000000,
                            (self.source,))
            dest, axis = self.buffer, self.buffer + ORDINATES
        else:
            self.run_native(WRAPPER, 0x70000000, (self.source,))
            u.mem_write(self.context, words(self.context + 4))
            self.run_native(ISP_COPY, ISP_RETURN if not stranger else 0x70000000,
                            (self.context, self.source, 0, 0), (self.isp, self.isp + 0x500))
            dest, axis = self.isp + 0x27C, self.isp + 0x3FC
        assert self.fallback_count == (fallback_axis is not None)
        assert len(self.ec_curves) == 1
        return bytes(u.mem_read(dest, ORDINATES)), struct.unpack("<9I", u.mem_read(axis, AXIS))


def test_movie_gamma():
    stock, patched = MovieReplay(False), MovieReplay(True)
    curve = bytes(patched.u.mem_read(patched.call("test_gamma"), ORDINATES))
    alternate_curve = resample_g0s1(struct.unpack("<96I", curve))
    for alternate in (False, True):
        for kwargs, expected in (
            ({}, (curve, STD_SEG)),
            ({"sub": 1}, (alternate_curve, G0S1_SEG)),
            ({"forced": 1}, (curve, STD_SEG)),
            ({"fallback_axis": G0S1_SEG}, (alternate_curve, G0S1_SEG)),
        ):
            original = stock.movie(alternate=alternate, **kwargs)
            result = patched.movie(alternate=alternate, **kwargs)
            assert result == expected, (alternate, kwargs, result[1])
            assert original != result
            if kwargs.get("forced"):
                assert stock.ec_curves == patched.ec_curves
        for kwargs in ({"pp": 1}, {"pe": 1}, {"stranger": True, "forced": 1},
                       {"fallback_axis": (7,) + STD_SEG[1:]},
                       {"fallback_axis": (0,) + STD_SEG[1:]}):
            assert patched.movie(alternate=alternate, **kwargs) == stock.movie(alternate=alternate, **kwargs)
        for fd, restore in ((0x7E57, 1), (0x7E58, 15)):
            assert patched.call("zvc_write_hook", fd, 0, 0) == 0
            assert patched.movie(alternate=alternate) == stock.movie(alternate=alternate)
            assert patched.call("zvc_write_hook", fd, 0, restore) == 0
    neutral = sum(9 << shift for shift in (0, 5, 10, 15)) | (10 << 24)
    assert patched.call("zvc_write_hook", 0x7E5D, neutral, 1) == 0
    original = [patched.movie(alternate=route, forced=1)[0] for route in (False, True)]
    for shift in (0, 10, 15, 20):  # Contrast, highlights, shadows, fade.
        assert patched.call("zvc_write_hook", 0x7E5D, neutral + (5 << shift), 1) == 0
        expected = bytes(patched.u.mem_read(patched.call("test_gamma"), ORDINATES))
        assert all(expected != old for old in original)
        for route in (False, True):
            assert patched.movie(alternate=route, forced=1) == (expected, STD_SEG)
    print("PASS: native movie wrapper and both final copies preserve the axis, replace the curve after native fallback, and pass OFF/PP/PE/invalid-axis/foreign callers")


def test_fl4_with_movie_sites():
    # Extend the synthetic patch/rollback fixture owned by the existing FL4
    # suite. MovieReplay separately verifies these bytes on real firmware.
    gates = {
        0x63E1A9B2: bytes.fromhex("21464ff4c072c7f8240407f51f70cdf414ed"),
        0x63E1AAC0: bytes.fromhex("294605f5c0754ff4c07206f5c076cdf48eec"),
    }
    fl4.GATES.update(gates)
    fl4.DYNAMIC_GATES.update(gates)
    fl4.test()


if __name__ == "__main__":
    if "--full-fl4" in sys.argv[1:]:
        test_fl4_with_movie_sites()
    test_movie_gamma()
