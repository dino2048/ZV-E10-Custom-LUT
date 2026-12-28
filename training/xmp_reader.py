"""Self-contained Adobe Camera Raw / Lightroom Enhanced Look (.xmp) RGBTable reader.

Parses embedded Base85 + zlib `crs:RGBTable` 3D LUTs using only the Python standard
library and NumPy (zero external dependencies). Evaluates the table in linear/gamma-1.8
ProPhoto RGB space and maps back to sRGB [0..1].
"""
from __future__ import annotations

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


def parse_xmp_rgb_table(path: Path | str) -> tuple[np.ndarray, str]:
    """Parse an Adobe .xmp Enhanced Look file and return (table[N,N,N,3] float64, title)."""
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
    for k, v in desc.attrib.items():
        if k.endswith("}RGBTable") or k == "crs:RGBTable":
            table_hash = v.strip()
            break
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

    ver, sub, dims, size = struct.unpack_from("<4I", data, 0)
    if dims != 3 or size < 2 or size > 65:
        raise ValueError(f"unsupported XMP RGBTable header (ver={ver}, sub={sub}, dims={dims}, size={size})")

    n_vals = size * size * size * 3
    if len(data) < 16 + n_vals * 2:
        raise ValueError(f"XMP RGBTable truncated ({len(data)} bytes for size {size})")
    arr = np.frombuffer(data, dtype="<u2", count=n_vals, offset=16).astype(np.float64) / 65535.0
    table = arr.reshape(size, size, size, 3)
    return table, p.stem


def sample_rgb_table(table: np.ndarray, rgb: np.ndarray) -> np.ndarray:
    """Trilinearly sample a [N,N,N,3] table with input rgb in [0..1]."""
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


def apply_xmp_to_srgb(srgb: np.ndarray, table: np.ndarray) -> np.ndarray:
    """Apply an Adobe ProPhoto (gamma 1.8) RGBTable to sRGB [0..1] samples."""
    lin_srgb = P.srgb_decode(srgb)
    lin_pp = np.clip(lin_srgb @ P.SRGB_TO_PROPHOTO.T, 0.0, 1.0)
    pp_18 = np.power(lin_pp, 1.0 / 1.8)
    out_pp_18 = sample_rgb_table(table, pp_18)
    out_lin_pp = np.power(np.clip(out_pp_18, 0.0, 1.0), 1.8)
    out_lin_srgb = out_lin_pp @ P.PROPHOTO_TO_SRGB.T
    return np.clip(P.srgb_encode(out_lin_srgb), 0.0, 1.0)
