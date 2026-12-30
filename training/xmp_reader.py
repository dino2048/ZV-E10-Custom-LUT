"""Self-contained Adobe Camera Raw / Lightroom Enhanced Look (.xmp) RGBTable reader.

Parses embedded Base85 + zlib `crs:RGBTable` (`dng_rgb_table`) 3D LUTs per Adobe DNG SDK
(`dng_big_table.cpp`):
  - Header `<4I`: `(btt_RGBTable=1, version=1, dimensions=3, divisions=N)`
  - Payload: `N^3 * 3` uint16 modulo-65536 deltas added to the identity grid
    `nop[i] = (i * 65535 + (N // 2)) // (N - 1)`
  - Footer `<3I2d`: `(primaries, gamma, gamut, min_amount, max_amount)`
  - Color-managed evaluation across all 5 Adobe primaries (`sRGB`, `Adobe`, `ProPhoto`,
    `P3`, `Rec2020`), 5 transfer functions (`Linear`, `sRGB`, `1.8`, `2.2`, `Rec2020`),
    gamut modes (`clip`, `extend`), and `crs:RGBTableAmount`.
"""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import struct
import xml.etree.ElementTree as ET
import zlib

import numpy as np

import pipeline_model as P

# Adobe Camera Raw Base85 alphabet (RFC 1924 / Z85 variant used in crs:Table_*).
_ACR_B85_ALPHABET = (
    "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
    ".-:+=^!/*?`'|()[]{}@%$#"
)
_ACR_B85_DECODE = {ch: idx for idx, ch in enumerate(_ACR_B85_ALPHABET)}

_BTT_RGBTABLE = 1
_RGB_TABLE_VERSION = 1
PRIMARIES_NAMES = ("sRGB", "Adobe", "ProPhoto", "P3", "Rec2020")
GAMMA_NAMES = ("Linear", "sRGB", "1.8", "2.2", "Rec2020")
GAMUT_NAMES = ("clip", "extend")

_PRIMARIES_XY = {
    "sRGB": ((0.6400, 0.3300), (0.3000, 0.6000), (0.1500, 0.0600), "D65"),
    "Adobe": ((0.6400, 0.3300), (0.2100, 0.7100), (0.1500, 0.0600), "D65"),
    "ProPhoto": ((0.734699, 0.265301), (0.159597, 0.840403), (0.036598, 0.000105), "D50"),
    "P3": ((0.6800, 0.3200), (0.2650, 0.6900), (0.1500, 0.0600), "D65"),
    "Rec2020": ((0.7080, 0.2920), (0.1700, 0.7970), (0.1310, 0.0460), "D65"),
}
_WHITE_XY = {"D65": (0.31270, 0.32900), "D50": (0.34567, 0.35850)}
_BRADFORD = np.array([
    [0.8951, 0.2664, -0.1614],
    [-0.7502, 1.7135, 0.0367],
    [0.0389, -0.0685, 1.0296],
], dtype=np.float64)

_R2020_A = 1.09929682680944
_R2020_B = 0.018053968510807


def _xy_to_xyz(x: float, y: float) -> np.ndarray:
    return np.array([x / y, 1.0, (1.0 - x - y) / y], dtype=np.float64)


def _rgb_to_xyz_d65(name: str) -> np.ndarray:
    rxy, gxy, bxy, wname = _PRIMARIES_XY[name]
    white = _xy_to_xyz(*_WHITE_XY[wname])
    m = np.column_stack((_xy_to_xyz(*rxy), _xy_to_xyz(*gxy), _xy_to_xyz(*bxy)))
    scale = np.linalg.solve(m, white)
    m = m * scale[None, :]
    if wname != "D65":
        s = _BRADFORD @ white
        d = _BRADFORD @ _xy_to_xyz(*_WHITE_XY["D65"])
        adapt = np.linalg.solve(_BRADFORD, np.diag(d / s) @ _BRADFORD)
        m = adapt @ m
    return m


def primaries_matrix(src_name: str, dst_name: str) -> np.ndarray:
    """Return 3x3 linear RGB matrix mapping src_name -> dst_name in D65 connection space."""
    if src_name == dst_name:
        return np.eye(3, dtype=np.float64)
    return np.linalg.solve(_rgb_to_xyz_d65(dst_name), _rgb_to_xyz_d65(src_name))


def _encode_transfer(lin: np.ndarray, gamma_name: str) -> np.ndarray:
    x = np.asarray(lin, dtype=np.float64)
    pos = np.maximum(x, 0.0)
    if gamma_name == "Linear":
        out = x
    elif gamma_name == "sRGB":
        out = np.where(pos <= 0.0031308, pos * 12.92, 1.055 * np.power(pos, 1.0 / 2.4) - 0.055)
        out = np.where(x < 0.0, x * 12.92, out)
    elif gamma_name == "1.8":
        out = np.where(x >= 0.0, np.power(pos, 1.0 / 1.8), x)
    elif gamma_name == "2.2":
        out = np.where(x >= 0.0, np.power(pos, 1.0 / 2.2), x)
    elif gamma_name == "Rec2020":
        out = np.where(pos < _R2020_B, 4.5 * pos, _R2020_A * np.power(pos, 0.45) - (_R2020_A - 1.0))
        out = np.where(x < 0.0, 4.5 * x, out)
    else:
        raise ValueError(f"unsupported XMP transfer function: {gamma_name}")
    return out


def _decode_transfer(enc: np.ndarray, gamma_name: str) -> np.ndarray:
    x = np.asarray(enc, dtype=np.float64)
    pos = np.maximum(x, 0.0)
    if gamma_name == "Linear":
        return x
    if gamma_name == "sRGB":
        out = np.where(pos <= 0.04045, pos / 12.92, np.power((pos + 0.055) / 1.055, 2.4))
        return np.where(x < 0.0, x / 12.92, out)
    if gamma_name == "1.8":
        return np.where(x >= 0.0, np.power(pos, 1.8), x)
    if gamma_name == "2.2":
        return np.where(x >= 0.0, np.power(pos, 2.2), x)
    if gamma_name == "Rec2020":
        out = np.where(pos < 4.5 * _R2020_B, pos / 4.5, np.power((pos + (_R2020_A - 1.0)) / _R2020_A, 1.0 / 0.45))
        return np.where(x < 0.0, x / 4.5, out)
    raise ValueError(f"unsupported XMP transfer function: {gamma_name}")


@dataclass(frozen=True)
class XmpRgbTable:
    """Decoded Adobe `dng_rgb_table` 3D LUT with color-space metadata."""
    table: np.ndarray          # float64 [N, N, N, 3] in [0..1], identity-restored
    primaries: str = "ProPhoto"
    gamma: str = "1.8"
    gamut: str = "clip"
    amount: float = 1.0
    min_amount: float = 0.0
    max_amount: float = 2.0

    @property
    def shape(self) -> tuple[int, ...]:
        return self.table.shape

    @property
    def divisions(self) -> int:
        return int(self.table.shape[0])


def decode_acr_b85(text: str) -> bytes:
    """Decode Adobe Camera Raw Base85 string (little-endian digit order) into raw bytes."""
    clean = "".join(ch for ch in text if not ch.isspace())
    out = bytearray()
    n = len(clean)
    i = 0
    while i < n:
        chunk = clean[i:i + 5]
        i += len(chunk)
        if len(chunk) == 1:
            raise ValueError("invalid ACR Base85 trailing single character")
        val = 0
        mul = 1
        for ch in chunk:
            if ch not in _ACR_B85_DECODE:
                raise ValueError(f"unexpected character {ch!r} in ACR Base85 table")
            val += _ACR_B85_DECODE[ch] * mul
            mul *= 85
        n_bytes = 4 if len(chunk) == 5 else (len(chunk) - 1)
        out.extend(struct.pack("<I", val & 0xFFFFFFFF)[:n_bytes])
    return bytes(out)


def encode_acr_b85(data: bytes) -> str:
    """Encode raw bytes into Adobe Camera Raw Base85 (little-endian digit order)."""
    out: list[str] = []
    n = len(data)
    i = 0
    while i < n:
        chunk = data[i:i + 4]
        i += len(chunk)
        k = len(chunk)
        val, = struct.unpack("<I", chunk + b"\x00" * (4 - k))
        n_chars = 5 if k == 4 else (k + 1)
        for _ in range(n_chars):
            out.append(_ACR_B85_ALPHABET[val % 85])
            val //= 85
    return "".join(out)


def identity_nop_u16(divisions: int) -> np.ndarray:
    """Adobe dng_rgb_table uint16 identity coordinate ramp for N divisions."""
    n = int(divisions)
    if n < 3:
        raise ValueError(f"dng_rgb_table divisions must be >= 3 (N=2 overflows uint16 nop), got {n}")
    idx = np.arange(n, dtype=np.uint64)
    return ((idx * 0xFFFF + (n >> 1)) // (n - 1)).astype(np.uint16)


def pack_dng_rgb_table_payload(
    table_01: np.ndarray,
    *,
    primaries: str = "Rec2020",
    gamma: str = "Rec2020",
    gamut: str = "clip",
    min_amount: float = 0.0,
    max_amount: float = 2.0,
) -> bytes:
    """Pack an absolute [N,N,N,3] float [0..1] table into Adobe dng_rgb_table binary format."""
    arr = np.asarray(table_01, dtype=np.float64)
    if arr.ndim != 4 or arr.shape[2] != arr.shape[0] or arr.shape[1] != arr.shape[0] or arr.shape[3] != 3:
        raise ValueError(f"expected [N,N,N,3] table, got {arr.shape}")
    n = int(arr.shape[0])
    u16 = np.rint(np.clip(arr, 0.0, 1.0) * 65535.0).astype(np.uint16)
    nop = identity_nop_u16(n)
    deltas = np.empty_like(u16)
    deltas[..., 0] = (u16[..., 0].astype(np.int32) - nop[:, None, None].astype(np.int32)) & 0xFFFF
    deltas[..., 1] = (u16[..., 1].astype(np.int32) - nop[None, :, None].astype(np.int32)) & 0xFFFF
    deltas[..., 2] = (u16[..., 2].astype(np.int32) - nop[None, None, :].astype(np.int32)) & 0xFFFF
    p_idx = PRIMARIES_NAMES.index(primaries)
    g_idx = GAMMA_NAMES.index(gamma)
    m_idx = GAMUT_NAMES.index(gamut)
    header = struct.pack("<4I", _BTT_RGBTABLE, _RGB_TABLE_VERSION, 3, n)
    footer = struct.pack("<3I2d", p_idx, g_idx, m_idx, float(min_amount), float(max_amount))
    return header + deltas.astype("<u2").tobytes() + footer


def parse_xmp_rgb_table(path: Path | str) -> tuple[XmpRgbTable, str]:
    """Parse an Adobe .xmp Enhanced Look file and return (XmpRgbTable, title)."""
    p = Path(path)
    root = ET.fromstring(p.read_text(encoding="utf-8", errors="replace"))
    desc = None
    for elem in root.iter():
        if elem.tag.endswith("}Description") or elem.tag == "rdf:Description":
            desc = elem
            break
    if desc is None:
        raise ValueError(f"XMP missing rdf:Description: {p}")

    table_hash = None
    amount_attr = None
    for k, v in desc.attrib.items():
        if k.endswith("}RGBTable") or k == "crs:RGBTable":
            table_hash = v.strip()
        elif k.endswith("}RGBTableAmount") or k == "crs:RGBTableAmount":
            amount_attr = float(v.strip())
    if not table_hash:
        raise ValueError(f"XMP missing crs:RGBTable attribute: {p}")

    raw_b85 = None
    suffix = f"}}Table_{table_hash}"
    exact = f"crs:Table_{table_hash}"
    for k, v in desc.attrib.items():
        if k.endswith(suffix) or k == exact:
            raw_b85 = v
            break
    if raw_b85 is None:
        for child in desc:
            if child.tag.endswith(suffix) or child.tag == exact:
                raw_b85 = child.text
                break
    if not raw_b85:
        raise ValueError(f"XMP missing crs:Table_{table_hash}: {p}")

    blob = decode_acr_b85(raw_b85)
    if len(blob) < 4:
        raise ValueError(f"XMP RGBTable payload too short: {p}")
    unpacked_len, = struct.unpack_from("<I", blob, 0)
    data = zlib.decompress(blob[4:])
    if len(data) != unpacked_len:
        raise ValueError(f"XMP RGBTable length mismatch ({len(data)} != {unpacked_len}): {p}")
    if len(data) < 16:
        raise ValueError(f"XMP RGBTable header too short: {p}")

    btt_type, ver, dims, size = struct.unpack_from("<4I", data, 0)
    if btt_type != _BTT_RGBTABLE or ver != _RGB_TABLE_VERSION or dims != 3 or not (3 <= size <= 65):
        raise ValueError(
            f"unsupported XMP RGBTable header (type={btt_type}, ver={ver}, dims={dims}, size={size}; requires 3..65): {p}"
        )

    n_vals = size * size * size * 3
    footer_off = 16 + n_vals * 2
    if len(data) < footer_off + 28:
        raise ValueError(
            f"XMP RGBTable missing 28-byte dng_rgb_table footer (got {len(data) - footer_off} trailing bytes): {p}"
        )
    prim_idx, gamma_idx, gamut_idx, min_amt, max_amt = struct.unpack_from("<3I2d", data, footer_off)
    if prim_idx >= len(PRIMARIES_NAMES) or gamma_idx >= len(GAMMA_NAMES) or gamut_idx >= len(GAMUT_NAMES):
        raise ValueError(
            f"unsupported XMP RGBTable color metadata (primaries={prim_idx}, gamma={gamma_idx}, gamut={gamut_idx}): {p}"
        )
    if not (np.isfinite(min_amt) and np.isfinite(max_amt) and min_amt <= max_amt):
        raise ValueError(f"invalid XMP RGBTable amount bounds ({min_amt}, {max_amt}): {p}")

    amount = 1.0 if amount_attr is None else float(amount_attr)
    if not (np.isfinite(amount) and min_amt - 1e-6 <= amount <= max_amt + 1e-6):
        raise ValueError(f"XMP RGBTableAmount {amount} outside [{min_amt}, {max_amt}]: {p}")

    deltas_u16 = np.frombuffer(data, dtype="<u2", count=n_vals, offset=16).reshape(size, size, size, 3)
    nop = identity_nop_u16(size)
    restored = np.empty_like(deltas_u16, dtype=np.uint16)
    restored[..., 0] = (deltas_u16[..., 0].astype(np.uint32) + nop[:, None, None].astype(np.uint32)) & 0xFFFF
    restored[..., 1] = (deltas_u16[..., 1].astype(np.uint32) + nop[None, :, None].astype(np.uint32)) & 0xFFFF
    restored[..., 2] = (deltas_u16[..., 2].astype(np.uint32) + nop[None, None, :].astype(np.uint32)) & 0xFFFF
    table = restored.astype(np.float64) / 65535.0
    return (
        XmpRgbTable(
            table=table,
            primaries=PRIMARIES_NAMES[prim_idx],
            gamma=GAMMA_NAMES[gamma_idx],
            gamut=GAMUT_NAMES[gamut_idx],
            amount=amount,
            min_amount=float(min_amt),
            max_amount=float(max_amt),
        ),
        p.stem,
    )


def sample_rgb_table(table: np.ndarray, rgb: np.ndarray) -> np.ndarray:
    """Trilinearly sample a [N,N,N,3] table with input rgb clamped to [0..1]."""
    size = table.shape[0]
    coords = np.clip(np.asarray(rgb, dtype=np.float64), 0.0, 1.0) * (size - 1)
    idx0 = np.minimum(np.floor(coords).astype(int), size - 2)
    frac = coords - idx0
    r0, g0, b0 = idx0[:, 0], idx0[:, 1], idx0[:, 2]
    fr, fg, fb = frac[:, 0:1], frac[:, 1:2], frac[:, 2:3]

    c000 = table[r0, g0, b0]
    c001 = table[r0, g0, b0 + 1]
    c010 = table[r0, g0 + 1, b0]
    c011 = table[r0, g0 + 1, b0 + 1]
    c100 = table[r0 + 1, g0, b0]
    c101 = table[r0 + 1, g0, b0 + 1]
    c110 = table[r0 + 1, g0 + 1, b0]
    c111 = table[r0 + 1, g0 + 1, b0 + 1]

    c00 = c000 * (1.0 - fb) + c001 * fb
    c01 = c010 * (1.0 - fb) + c011 * fb
    c10 = c100 * (1.0 - fb) + c101 * fb
    c11 = c110 * (1.0 - fb) + c111 * fb
    c0 = c00 * (1.0 - fg) + c01 * fg
    c1 = c10 * (1.0 - fg) + c11 * fg
    return np.clip(c0 * (1.0 - fr) + c1 * fr, 0.0, 1.0)


def apply_xmp_to_srgb(srgb: np.ndarray, xmp_table: XmpRgbTable | np.ndarray) -> np.ndarray:
    """Apply an Adobe XmpRgbTable (in its native primaries, transfer curve, gamut & amount) to sRGB [0..1]."""
    spec = xmp_table if isinstance(xmp_table, XmpRgbTable) else XmpRgbTable(table=np.asarray(xmp_table, dtype=np.float64))
    lin_srgb = P.srgb_decode(srgb)
    srgb_to_src = primaries_matrix("sRGB", spec.primaries)
    src_to_srgb = primaries_matrix(spec.primaries, "sRGB")

    lin_src = lin_srgb @ srgb_to_src.T
    if spec.gamut == "clip":
        lin_src = np.clip(lin_src, 0.0, 1.0)
    enc_src = _encode_transfer(lin_src, spec.gamma)
    enc_clamped = np.clip(enc_src, 0.0, 1.0)
    lut_out = sample_rgb_table(spec.table, enc_clamped)
    if spec.gamut == "extend":
        lut_out = lut_out + (enc_src - enc_clamped)
    if spec.amount != 1.0:
        base_enc = enc_clamped if spec.gamut == "clip" else enc_src
        lut_out = base_enc + spec.amount * (lut_out - base_enc)

    out_lin_src = _decode_transfer(lut_out, spec.gamma)
    if spec.gamut == "clip":
        out_lin_src = np.clip(out_lin_src, 0.0, 1.0)
    out_lin_srgb = out_lin_src @ src_to_srgb.T
    return np.clip(P.srgb_encode(out_lin_srgb), 0.0, 1.0)
