#!/usr/bin/env python3
"""Sony BIONZ X (CXD90045) SA-DSP (B4 / 0x3442) Binary Inspector & Disassembler.

Zero-dependency Python 3 tool for offline inspection of user-supplied Sony
SABIN v5 containers or raw B4 (0x3442) SA-DSP microcode images:
  - Parses SABIN v5 sub-image tables and B4 headers / DMA segment descriptors
  - Disassembles the 16-bit little-endian Scalar RISC ISA (aligned with
    differential analysis and ma1co/SA-DSP dsp.slaspec) with literal-pool and
    0x048xxx/0x049xxx MMIO bridge annotations
  - Detects and decodes 192-bit PE_VLIW3 (3x64-bit SoA) vector microcode blocks,
    including Unit 2 (15x4-bit Crossbar Muxes + 4-bit SeqOp sequencer control)

This tool contains no proprietary firmware binaries or copyrighted code.
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Dict, List, Optional, Tuple


# ---------------------------------------------------------------------------
# Known DSP-internal MMIO bridge registers (CXD90045 BIONZ X)
# ---------------------------------------------------------------------------
MMIO_NAMES: Dict[int, str] = {
    0x00048020: "DSP_BUS_FENCE (AXI write-buffer drain)",
    0x00048030: "DSP_IRQ_FACTOR_A (ARM +0x104 int_fact)",
    0x00048170: "DSP_MBOX_IN_A (ARM +0x110 Host->SA param ptr)",
    0x00048174: "DSP_ERR_STAT_A (on-chip DMA/HW error status)",
    0x00048188: "DSP_MBOX_OUT_A (ARM +0x120 SA->Host status/err)",
    0x000481D0: "DSP_MBOX_SFR (LiveView sfr_mode==1 stream regs)",
    0x00048208: "DSP_CORE_RUN_CLR (cleared before WFI/sleep)",
    0x00048258: "DSP_IRQ_TRIGGER_B (ARM +0x104 completion/err)",
    0x00049804: "DSP_PE_DMA_BUSY (poll == 0 before IRQ)",
    0x00049C00: "DSP_HW_ERR_FLAG (non-zero -> OR 0x20 into IRQ)",
    0x00049D00: "DSP_LOADER_DMA0 (boot/VLIW loader DMA)",
    0x00049E00: "DSP_LOADER_DMA1 (boot/VLIW loader DMA)",
}

# PE_VLIW3 hardware Reset (Cycle 0) and Idle (NOP) signatures
VLIW3_INIT0 = (0x00000000, 0x00000800)
VLIW3_INIT1 = (0x0701C000, 0xF1C78F00)
VLIW3_INIT2 = (0xFFFFFFFF, 0x8FFFFFFF)
VLIW3_NOP0_BYTES = struct.pack("<2I", 0xDC3EE1F7, 0x1F70FB87)

SEQOP_NAMES = {
    0x8: "RESET",
    0xB: "STEP",
    0x9: "PE_RET",
}


def sext(val: int, bits: int) -> int:
    sign = 1 << (bits - 1)
    return (val - (1 << bits)) if (val & sign) else val


# ---------------------------------------------------------------------------
# Container parsing: SABIN v5 & B4 (0x3442)
# ---------------------------------------------------------------------------
@dataclass
class SubImage:
    index: int
    tag: str
    isa: str
    core_mask: int
    sram_window: int
    flags: int
    payload_offset: int
    seg_table_offset: int
    seg_table_size: int
    declared_size: int
    file_offset: int
    raw: bytes


@dataclass
class SegmentInfo:
    index: int
    src_offset: int
    dst_addr: int
    size: int
    f2: int
    f3: int
    kind: str


def _read_cstr(buf: bytes, off: int, maxlen: int = 16) -> str:
    chunk = buf[off : off + maxlen]
    nul = chunk.find(b"\x00")
    if nul >= 0:
        chunk = chunk[:nul]
    return "".join(chr(b) if 32 <= b < 127 else "." for b in chunk).strip()


def _parse_b4_blob(blob: bytes, index: int, file_offset: int, tag_hint: str = "") -> Optional[SubImage]:
    if len(blob) < 0x30:
        return None
    magic = struct.unpack_from("<H", blob, 4)[0]
    if magic not in (0x3442, 0x3453):
        return None
    isa = "B4 (0x3442)" if magic == 0x3442 else "S4 (0x3453)"
    core_mask = struct.unpack_from("<H", blob, 6)[0]
    flags = struct.unpack_from("<I", blob, 0x08)[0]
    payload_off = struct.unpack_from("<I", blob, 0x10)[0]
    declared_sz = struct.unpack_from("<I", blob, 0x18)[0]
    seg_off, seg_sz = struct.unpack_from("<II", blob, 0x20)
    sram_win = struct.unpack_from("<I", blob, 0x28)[0]
    if 0 < declared_sz <= len(blob):
        blob = blob[:declared_sz]
    return SubImage(
        index=index,
        tag=tag_hint or f"sub_{index}",
        isa=isa,
        core_mask=core_mask,
        sram_window=sram_win,
        flags=flags,
        payload_offset=payload_off,
        seg_table_offset=seg_off,
        seg_table_size=seg_sz,
        declared_size=declared_sz,
        file_offset=file_offset,
        raw=blob,
    )


def load_subimages(path: Path) -> List[SubImage]:
    """Load all B4/S4 sub-images from a SABIN container or raw B4 file."""
    data = path.read_bytes()
    if len(data) < 0x30:
        raise ValueError(f"File too small ({len(data)} bytes): {path}")

    # Case 1: Raw B4 / S4 image without SABIN wrapper
    if struct.unpack_from("<H", data, 4)[0] in (0x3442, 0x3453):
        sub = _parse_b4_blob(data, 0, 0, path.stem)
        return [sub] if sub else []

    # Case 2: SABIN v5 container (magic 0x91130aaa, header size at +6)
    results: List[SubImage] = []
    hdr_sz = struct.unpack_from("<H", data, 6)[0]
    if 0x20 <= hdr_sz < len(data):
        tag = _read_cstr(data, 0x14, 12) if hdr_sz >= 0x24 else path.stem
        sub = _parse_b4_blob(data[hdr_sz:], 0, hdr_sz, tag or path.stem)
        if sub is not None:
            results.append(sub)
            # Scan for concatenated multi-subimage B4/S4 entries
            pos = hdr_sz + len(sub.raw)
            idx = 1
            while pos + 0x30 <= len(data):
                if struct.unpack_from("<H", data, pos + 4)[0] in (0x3442, 0x3453):
                    nxt = _parse_b4_blob(data[pos:], idx, pos, f"{tag or path.stem}_sub{idx}")
                    if nxt and 0x30 <= nxt.declared_size <= len(data) - pos:
                        results.append(nxt)
                        pos += len(nxt.raw)
                        idx += 1
                        continue
                pos += 4
            return results

    raise ValueError(f"Unrecognized Sony SA-DSP container format: {path}")


def classify_segment(dst_addr: int, f2: int, f3: int, size: int) -> str:
    if (f2 & 0x80000000) or f3 == 0x04000200 or (0x04000000 <= dst_addr < 0x04010000):
        return "PE_VLIW3"
    if dst_addr == 0x00000000:
        return "SCALAR_MAIN"
    if 0x00002000 <= dst_addr <= 0x00009800 and size <= 0x800:
        return "SCALAR_SLAVE"
    if dst_addr < 0x00020000:
        return "SRAM_DATA_OR_CODE"
    return "EXT_OR_MMIO"


def parse_segments(sub: SubImage) -> List[SegmentInfo]:
    segs: List[SegmentInfo] = []
    if sub.seg_table_offset == 0 or sub.seg_table_size == 0:
        return segs
    end = min(len(sub.raw), sub.seg_table_offset + sub.seg_table_size)
    is_fmt_b = bool(sub.flags & 0x00100000)
    idx = 0
    for off in range(sub.seg_table_offset, end - 15, 16):
        f0, f1, f2, f3 = struct.unpack_from("<4I", sub.raw, off)
        if f0 == 1 and f1 == 0x40000000:
            break
        if f0 == 0 and f1 == 0 and f2 == 0 and f3 == 0:
            continue
        size = ((f2 & 0x7FFF0000) >> 16) + 1
        if is_fmt_b:
            dst_addr = f1
        else:
            # Format A packs word-aligned SRAM/PE destination in f1[15:0] (<< 2)
            raw_lo = (f1 & 0xFFFF) << 2
            dst_addr = (0x04000000 | raw_lo) if f3 == 0x04000200 else raw_lo
        kind = classify_segment(dst_addr, f2, f3, size)
        segs.append(
            SegmentInfo(
                index=idx,
                src_offset=f0,
                dst_addr=dst_addr,
                size=size,
                f2=f2,
                f3=f3,
                kind=kind,
            )
        )
        idx += 1
    return segs


# ---------------------------------------------------------------------------
# 16-bit Scalar RISC Disassembler (B4 / 0x3442)
# ---------------------------------------------------------------------------
ALU_2OP: Dict[int, str] = {
    0x01: "ldrsb r{d}, [r{s}]",
    0x02: "ldrsb r{d}, [r{s}, r0]",
    0x03: "ldrsb r{d}, [r{s}], #1",
    0x04: "ldrb r{d}, [r{s}]",
    0x05: "ldrb r{d}, [r{s}, r0]",
    0x06: "ldrb r{d}, [r{s}], #1",
    0x07: "ldrh r{d}, [r{s}]",
    0x08: "ldrh r{d}, [r{s}, r0]",
    0x09: "ldrh r{d}, [r{s}], #2",
    0x0A: "ldr r{d}, [r{s}]",
    0x0B: "ldr r{d}, [r{s}, r0]",
    0x0C: "ldr r{d}, [r{s}], #4",
    0x0D: "strb r{s}, [r{d}]",
    0x0E: "strb r{s}, [r{d}, r0]",
    0x0F: "strb r{s}, [r{d}], #1",
    0x10: "strb r{s}, [r{d}, #-1]!",
    0x11: "strh r{s}, [r{d}]",
    0x12: "strh r{s}, [r{d}, r0]",
    0x13: "strh r{s}, [r{d}], #2",
    0x14: "strh r{s}, [r{d}, #-2]!",
    0x15: "str r{s}, [r{d}]",
    0x16: "str r{s}, [r{d}, r0]",
    0x17: "str r{s}, [r{d}], #4",
    0x18: "str r{s}, [r{d}, #-4]!",
    0x19: "sxtb r{d}, r{s}",
    0x1A: "sxth r{d}, r{s}",
    0x1B: "mov r{d}, r{s}",
    0x1C: "uxtb r{d}, r{s}",
    0x1D: "uxth r{d}, r{s}",
    0x1E: "add r{d}, r{s}",
    0x1F: "adcs r{d}, r{s}",
    0x20: "sub r{d}, r{s}",
    0x21: "sbcs r{d}, r{s}",
    0x22: "mul r{d}, r{s}",
    0x23: "and r{d}, r{s}",
    0x24: "orr r{d}, r{s}",
    0x25: "mvn r{d}, r{s}",
    0x26: "eor r{d}, r{s}",
    0x27: "neg r{d}, r{s}",
    0x28: "ngcs r{d}, r{s}",
    0x29: "lsl r{d}, r{s}",
    0x2A: "lsr r{d}, r{s}",
    0x2B: "asr r{d}, r{s}",
    0x2E: "cmp.eq r{d}, r{s}",
    0x2F: "cmp.geu r{d}, r{s}",
    0x30: "cmp.ges r{d}, r{s}",
    0x31: "cmp.gtu r{d}, r{s}",
    0x32: "cmp.gts r{d}, r{s}",
    0x33: "cmp.nand r{d}, r{s}",
    0x34: "fadd r{d}, r{s}",
    0x35: "fsub r{d}, r{s}",
    0x36: "fmul r{d}, r{s}",
    0x37: "fdiv r{d}, r{s}",
    0x38: "ftosi r{d}, r{s}",
    0x39: "fsito r{d}, r{s}",
}


def disasm_scalar(
    buf: bytes,
    start: int = 0,
    end: Optional[int] = None,
    base_va: int = 0,
) -> Tuple[List[str], Dict[int, int]]:
    """Disassemble 16-bit B4 scalar code; returns (lines, mmio_hit_counts)."""
    end = len(buf) if end is None else min(len(buf), end)
    end = end - (end % 2)

    lit32_offs = set()
    lit16_offs = set()
    for off in range(start, end, 2):
        hw = struct.unpack_from("<H", buf, off)[0]
        top4 = hw >> 12
        disp = (hw >> 4) & 0xFF
        va = base_va + off
        if top4 == 0x5:
            t_off = (((va & ~3) + 4) + disp * 4) - base_va
            if 0 <= t_off <= len(buf) - 4:
                lit32_offs.add(t_off)
                lit32_offs.add(t_off + 2)
        elif top4 == 0x4:
            t_off = (va + 4 + disp * 2) - base_va
            if 0 <= t_off <= len(buf) - 2:
                lit16_offs.add(t_off)

    lines: List[str] = []
    mmio_hits: Dict[int, int] = {}

    for off in range(start, end, 2):
        va = base_va + off
        hw = struct.unpack_from("<H", buf, off)[0]

        if off in lit32_offs:
            if off % 4 == 0 and off + 4 <= len(buf):
                val = struct.unpack_from("<I", buf, off)[0]
                note = f"  ; {MMIO_NAMES[val]}" if val in MMIO_NAMES else ""
                lines.append(f"  0x{va:04x}: {val:08x}  .word 0x{val:08x}{note}")
            continue
        if off in lit16_offs:
            lines.append(f"  0x{va:04x}: {hw:04x}      .hword 0x{hw:04x}")
            continue

        top4 = hw >> 12
        top8 = hw >> 8
        rs = (hw >> 4) & 0xF
        rd = hw & 0xF
        imm4 = (hw >> 8) & 0xF
        imm8 = (hw >> 4) & 0xFF

        if hw == 0x0000:
            mnem = "nop"
        elif hw == 0x0001:
            mnem = "cfr"
        elif hw == 0x0002:
            mnem = "sfr"
        elif hw == 0x0003:
            mnem = "ret"
        elif hw == 0x0004:
            mnem = "wfi"
        elif (hw & 0xFFF0) == 0x00A0:
            mnem = f"b r{rd}"
        elif (hw & 0xFFF0) == 0x00B0:
            mnem = f"bl r{rd}"
        elif (hw & 0xFFF0) == 0x00C0:
            mnem = f"ldr lr, [r{rd}], #4"
        elif (hw & 0xFFF0) == 0x00D0:
            mnem = f"str lr, [r{rd}, #-4]!"
        elif top8 in ALU_2OP:
            mnem = ALU_2OP[top8].format(d=rd, s=rs)
        elif top4 == 0x4:
            t_va = va + 4 + imm8 * 2
            t_off = t_va - base_va
            comment = ""
            if 0 <= t_off <= len(buf) - 2:
                val = struct.unpack_from("<H", buf, t_off)[0]
                comment = f"  ; = 0x{val:04x} (@0x{t_va:04x})"
            mnem = f"ldrh r{rd}, [pc, #0x{imm8 * 2:x}]{comment}"
        elif top4 == 0x5:
            t_va = ((va & ~3) + 4) + imm8 * 4
            t_off = t_va - base_va
            comment = ""
            if 0 <= t_off <= len(buf) - 4:
                val = struct.unpack_from("<I", buf, t_off)[0]
                if val in MMIO_NAMES:
                    mmio_hits[val] = mmio_hits.get(val, 0) + 1
                    comment = f"  ; = 0x{val:08x} {MMIO_NAMES[val]}"
                else:
                    comment = f"  ; = 0x{val:08x} (@0x{t_va:04x})"
            mnem = f"ldr r{rd}, [pc, #0x{imm8 * 4:x}]{comment}"
        elif top4 == 0x6:
            mnem = f"ldr r{rd}, [r{rs}, #0x{imm4 * 4:x}]"
        elif top4 == 0x7:
            mnem = f"str r{rs}, [r{rd}, #0x{imm4 * 4:x}]"
        elif top4 == 0x8:
            mnem = f"cmp.eq r{rd}, #{sext(imm8, 8)}"
        elif top4 == 0x9:
            mnem = f"mov r{rd}, #{sext(imm8, 8)}"
        elif top4 == 0xA:
            mnem = f"add r{rd}, #{sext(imm8, 8)}"
        elif top4 == 0xB:
            target = va + 4 + sext(hw & 0xFFF, 12) * 2
            mnem = f"b 0x{target:04x}"
        elif top4 == 0xC:
            target = va + 4 + sext(hw & 0xFFF, 12) * 2
            mnem = f"bfs 0x{target:04x}"
        elif top4 == 0xD:
            target = va + 4 + sext(hw & 0xFFF, 12) * 2
            mnem = f"bfc 0x{target:04x}"
        elif (hw >> 9) in (0x78, 0x79, 0x7A):
            op_name = {0x78: "lsl", 0x79: "lsr", 0x7A: "asr"}[hw >> 9]
            imm5 = (hw >> 4) & 0x1F
            mnem = f"{op_name} r{rd}, #{imm5}"
        else:
            mnem = f".hword 0x{hw:04x}"

        lines.append(f"  0x{va:04x}: {hw:04x}      {mnem}")

    return lines, mmio_hits


# ---------------------------------------------------------------------------
# PE_VLIW3 (192-bit / 3x64-bit SoA) Inspector
# ---------------------------------------------------------------------------
@dataclass
class Vliw3Block:
    seg_index: int
    src_offset: int
    dst_addr: int
    cycles: int
    size_bytes: int
    lead_offset: int
    seq_ret_cycles: List[int]
    active_cycles: int


def inspect_vliw3_blocks(sub: SubImage, segs: List[SegmentInfo]) -> List[Tuple[Vliw3Block, bytes]]:
    """Find and validate SoA 3x64-bit PE_VLIW3 codebooks in a B4 sub-image."""
    found: List[Tuple[Vliw3Block, bytes]] = []
    seen = set()

    for seg in segs:
        if (seg.src_offset, seg.size) in seen:
            continue
        base = sub.payload_offset + seg.src_offset
        if base + seg.size > len(sub.raw):
            continue
        blob = sub.raw[base : base + seg.size]

        # Some Type-0 segments prepend a 0x400-byte parameter block or pad to 3072 B
        candidates = [(0, blob)]
        if len(blob) > 0x400 + 24 and (len(blob) - 0x400) % 24 == 0:
            candidates.append((0x400, blob[0x400:]))
        elif len(blob) > 0x400 + 24 and VLIW3_NOP0_BYTES in blob[0x400:]:
            trim = ((len(blob) - 0x400) // 24) * 24
            candidates.append((0x400, blob[0x400 : 0x400 + trim]))

        for lead, data in candidates:
            if len(data) < 24 or len(data) % 24 != 0:
                continue
            n = len(data) // 24
            if n > 128:
                continue
            u0_0 = struct.unpack_from("<2I", data, 0)
            u1_0 = struct.unpack_from("<2I", data, n * 8)
            u2_0 = struct.unpack_from("<2I", data, 2 * n * 8)
            has_init = (u0_0 == VLIW3_INIT0 and u1_0 == VLIW3_INIT1 and u2_0 == VLIW3_INIT2)
            has_nop0 = VLIW3_NOP0_BYTES in data[: n * 8]
            if not (has_init or (seg.kind == "PE_VLIW3" and has_nop0)):
                continue

            ret_cycles: List[int] = []
            active = 0
            for t in range(n):
                u2_lo, u2_hi = struct.unpack_from("<2I", data, (2 * n + t) * 8)
                u2 = u2_lo | (u2_hi << 32)
                seqop = (u2 >> 60) & 0xF
                if seqop == 0x9:
                    ret_cycles.append(t)
                if (u2 & 0x0FFFFFFFFFFFFFFF) != 0x0FFFFFFFFFFFFFFF:
                    active += 1

            seen.add((seg.src_offset, seg.size))
            found.append(
                (
                    Vliw3Block(
                        seg_index=seg.index,
                        src_offset=seg.src_offset + lead,
                        dst_addr=seg.dst_addr,
                        cycles=n,
                        size_bytes=len(data),
                        lead_offset=lead,
                        seq_ret_cycles=ret_cycles,
                        active_cycles=active,
                    ),
                    data,
                )
            )
            break

    return found


def format_vliw3_detail(blk: Vliw3Block, data: bytes, max_cycles: int = 32) -> List[str]:
    n = blk.cycles
    out = [
        f"  [PE_VLIW3 seg#{blk.seg_index}] dst=0x{blk.dst_addr:08x} cycles={n}/128 "
        f"({blk.size_bytes} B / 3072 B IRAM) active_mux={blk.active_cycles} "
        f"PE_RET@t={blk.seq_ret_cycles}"
    ]
    limit = min(n, max_cycles)
    for t in range(limit):
        u0_lo, u0_hi = struct.unpack_from("<2I", data, t * 8)
        u1_lo, u1_hi = struct.unpack_from("<2I", data, (n + t) * 8)
        u2_lo, u2_hi = struct.unpack_from("<2I", data, (2 * n + t) * 8)
        u2 = u2_lo | (u2_hi << 32)
        seqop = (u2 >> 60) & 0xF
        seq_str = SEQOP_NAMES.get(seqop, f"0x{seqop:x}")
        muxes = [
            f"M{m}=0x{(u2 >> (m * 4)) & 0xF:x}"
            for m in range(15)
            if ((u2 >> (m * 4)) & 0xF) != 0xF
        ]
        mux_str = " ".join(muxes) if muxes else "(all-idle)"
        out.append(
            f"    t={t:3d}: U0={u0_hi:08x}_{u0_lo:08x}  U1={u1_hi:08x}_{u1_lo:08x}  "
            f"Seq={seq_str:6s}  {mux_str}"
        )
    if n > limit:
        out.append(f"    ... ({n - limit} more cycles; pass --vliw3-limit {n} to show all)")
    return out


# ---------------------------------------------------------------------------
# CLI Entrypoint
# ---------------------------------------------------------------------------
def build_arg_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        description="Inspect and disassemble Sony BIONZ X (CXD90045) SA-DSP B4 microcode."
    )
    p.add_argument("input", type=Path, help="Path to user-supplied SABIN v5 or raw B4 binary")
    p.add_argument("--sub", type=int, default=None, help="Inspect only sub-image index N")
    p.add_argument("--segments", action="store_true", help="Print DMA segment descriptor table")
    p.add_argument("--disasm", action="store_true", help="Disassemble main 16-bit scalar segment")
    p.add_argument("--start", type=lambda s: int(s, 0), default=0, help="Disasm start offset (hex/dec)")
    p.add_argument("--end", type=lambda s: int(s, 0), default=None, help="Disasm end offset (hex/dec)")
    p.add_argument("--vliw3", action="store_true", help="Decode PE_VLIW3 Unit 2 Crossbar & SeqOp")
    p.add_argument("--vliw3-limit", type=int, default=32, help="Max VLIW3 cycles to print per block")
    p.add_argument("--json", action="store_true", help="Emit structured JSON summary")
    return p


def main(argv: Optional[List[str]] = None) -> int:
    args = build_arg_parser().parse_args(argv)
    if not args.input.is_file():
        print(f"error: file not found: {args.input}", file=sys.stderr)
        return 2

    subs = load_subimages(args.input)
    if args.sub is not None:
        subs = [s for s in subs if s.index == args.sub]
        if not subs:
            print(f"error: sub-image {args.sub} not found", file=sys.stderr)
            return 2

    json_report = []

    for sub in subs:
        segs = parse_segments(sub) if sub.isa.startswith("B4") else []
        vliw3_list = inspect_vliw3_blocks(sub, segs) if segs else []

        # Quick MMIO scan on primary scalar payload if B4
        mmio_hits: Dict[int, int] = {}
        scalar_seg = next((s for s in segs if s.kind == "SCALAR_MAIN"), None)
        scalar_buf = b""
        if scalar_seg is not None:
            p0 = sub.payload_offset + scalar_seg.src_offset
            scalar_buf = sub.raw[p0 : p0 + scalar_seg.size]
            _, mmio_hits = disasm_scalar(scalar_buf, 0, len(scalar_buf), base_va=scalar_seg.dst_addr)

        if args.json:
            json_report.append(
                {
                    "index": sub.index,
                    "tag": sub.tag,
                    "isa": sub.isa,
                    "core_mask": f"0x{sub.core_mask:02x}",
                    "sram_window_kb": round(sub.sram_window / 1024, 1),
                    "flags": f"0x{sub.flags:08x}",
                    "declared_size": sub.declared_size,
                    "segments": [asdict(s) for s in segs],
                    "vliw3_blocks": [asdict(b) for b, _ in vliw3_list],
                    "mmio_hits": {f"0x{k:08x}": v for k, v in sorted(mmio_hits.items())},
                }
            )
            continue

        print(
            f"=== SubImage #{sub.index}: {sub.tag} | ISA={sub.isa} | "
            f"core_mask=0x{sub.core_mask:02x} | SRAM={sub.sram_window // 1024} KB (0x{sub.sram_window:x}) | "
            f"size={sub.declared_size} B ==="
        )
        print(
            f"  flags=0x{sub.flags:08x} payload_off=0x{sub.payload_offset:x} "
            f"seg_tbl=0x{sub.seg_table_offset:x}+{sub.seg_table_size}B "
            f"segments={len(segs)} vliw3_blocks={len(vliw3_list)}"
        )

        if mmio_hits:
            print("  MMIO bridge hits (main scalar):")
            for addr, cnt in sorted(mmio_hits.items()):
                print(f"    0x{addr:08x} (x{cnt:2d}) : {MMIO_NAMES[addr]}")

        if args.segments and segs:
            print("  DMA Segments:")
            for s in segs:
                print(
                    f"    [{s.index:2d}] src=0x{s.src_offset:06x} -> dst=0x{s.dst_addr:08x} "
                    f"size={s.size:6d} B  f2=0x{s.f2:08x} f3=0x{s.f3:08x}  [{s.kind}]"
                )

        if args.vliw3:
            if not vliw3_list:
                print("  No SoA PE_VLIW3 codebooks detected in this sub-image.")
            for blk, data in vliw3_list:
                for line in format_vliw3_detail(blk, data, max_cycles=args.vliw3_limit):
                    print(line)

        if args.disasm and scalar_buf:
            end = args.end if args.end is not None else min(len(scalar_buf), args.start + 0x200)
            print(f"  Scalar Disassembly (0x{args.start:04x}..0x{end:04x}):")
            lines, _ = disasm_scalar(scalar_buf, args.start, end, base_va=scalar_seg.dst_addr)
            for line in lines:
                print(line)

    if args.json:
        print(json.dumps(json_report, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
