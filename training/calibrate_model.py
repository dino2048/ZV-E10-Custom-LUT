"""Calibrate a ZV-E10 front-end color matrix from one or multiple RAW (.ARW) + ST TIFF/JPEG pairs.

Supports single-frame (e.g. Imaging Edge 16-bit TIFF or in-camera ST JPEG) and multi-CCT
in-camera RAW + ST JPEG calibration (e.g. 3200K + 5500K + 7500K) with optional --st-grid.

Usage:
    python -B training/calibrate_model.py --raw frame.ARW --st-tiff ST.tif -o my_calibration.json
    python -B training/calibrate_model.py --raw 3200k.ARW 5500k.ARW 7500k.ARW --st-tiff 3200k.JPG 5500k.JPG 7500k.JPG -o multi_cct.json
"""
from __future__ import annotations

import argparse
from hashlib import sha256 as _sha256
import json
from pathlib import Path
import struct
import zlib

import numpy as np
from scipy.ndimage import gaussian_filter
from scipy.optimize import least_squares

import evaluate_fit as E
import pipeline_model as P


def file_sha256(path: Path) -> str:
    h = _sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _ifd(data: bytes, offset: int) -> dict[int, bytes]:
    sizes = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 7: 1, 8: 2, 10: 8}
    count, = struct.unpack_from("<H", data, offset)
    result = {}
    for entry in range(offset + 2, offset + 2 + 12 * count, 12):
        tag, kind, length, value = struct.unpack_from("<HHII", data, entry)
        size = length * sizes.get(kind, 0)
        start = entry + 8 if size <= 4 else value
        result[tag] = data[start:start + size]
    return result


def _ints(tags: dict[int, bytes], tag: int, kind: str) -> tuple[int, ...]:
    return tuple(item[0] for item in struct.iter_unpack("<" + kind, tags[tag]))


def read_arw2(path: Path) -> tuple[np.ndarray, np.ndarray, dict]:
    """Pure-Python decoder for standard little-endian 14-bit Sony ARW2 files."""
    data = path.read_bytes()
    if data[:4] != b"II*\0":
        raise ValueError("expected little-endian classic TIFF/ARW")
    main = _ifd(data, struct.unpack_from("<I", data, 4)[0])
    raw = _ifd(data, _ints(main, 330, "I")[0])
    width, = _ints(raw, 256, "H")
    height, = _ints(raw, 257, "H")
    start, = _ints(raw, 273, "I")
    length, = _ints(raw, 279, "I")
    if (_ints(raw, 259, "H") != (32767,) or _ints(raw, 258, "H") not in ((12,), (14,))
            or length != width * height or width % 32 or len(data) < start + length):
        raise ValueError("unsupported Sony ARW2 layout (try --raw-backend rawpy)")

    white, = _ints(raw, 0xC61D, "H")
    cuts = [0, *((value >> 2) & 4095 for value in _ints(raw, 0x7010, "H")), 4095]
    codes = np.arange(4096)
    curve = sum(np.clip(codes - lo, 0, hi - lo) << shift
                for shift, (lo, hi) in enumerate(zip(cuts, cuts[1:])))
    packets = np.frombuffer(data, np.uint8, length, start).reshape(-1, 16)
    mosaic = np.empty((height, width // 32, 16, 2), dtype=np.uint16)
    for row in range(0, height, 128):
        rows = min(128, height - row)
        bits = np.unpackbits(packets[row * width // 16:(row + rows) * width // 16],
                             axis=-1, bitorder="little")
        header = bits[:, :30].astype(np.uint32) @ (1 << np.arange(30, dtype=np.uint32))
        high, low = header & 2047, (header >> 11) & 2047
        ih, il = (header >> 22) & 15, (header >> 26) & 15
        shift = sum((high - low >= limit).astype(np.uint32) for limit in (128, 256, 512, 1024))
        tail = bits[:, 30:128].reshape(-1, 14, 7) @ (1 << np.arange(7))
        for i in range(16):
            idx = np.clip(i - (i > ih).astype(int) - (i > il).astype(int), 0, 13)
            packed = np.minimum(2047, (tail[np.arange(len(bits)), idx] << shift) + low)
            encoded = np.where(i == ih, high, np.where(i == il, low, packed))
            mosaic[row:row + rows, :, i, :] = curve[encoded.astype(int) * 2].reshape(
                rows, width // 32, 2
            )
    meta = {
        "black_level_cfa": list(_ints(raw, 0x7310, "H")),
        "white_level": int(white),
    }
    pattern = np.frombuffer(raw[0x828E], np.uint8).reshape(2, 2)
    return mosaic.reshape(height, width), pattern, meta


def read_sensor_rgb(path: Path, backend: str = "arw2") -> tuple[np.ndarray, dict]:
    """Read linear CFA quad-averaged RGB in [0..1] without WB/gamma/auto-bright."""
    if backend == "arw2":
        mosaic, pattern, meta = read_arw2(path)
        black = np.asarray(meta["black_level_cfa"], dtype=np.float32)
        white = float(meta["white_level"])
        colors = "RGBG"
    else:
        import rawpy  # optional dependency

        with rawpy.imread(str(path)) as raw:
            mosaic = raw.raw_image.copy()
            pattern = raw.raw_colors[:2, :2].copy()
            black = np.asarray(raw.black_level_per_channel, dtype=np.float32)
            white = float(raw.white_level)
            colors = raw.color_desc.decode("ascii")
        meta = {"black_level_cfa": black.tolist(), "white_level": int(white)}

    out = np.zeros((mosaic.shape[0] // 2, mosaic.shape[1] // 2, 3), dtype=np.float32)
    counts = np.zeros(3, dtype=int)
    for y, x in np.ndindex(2, 2):
        cfa = int(pattern[y, x])
        rgb = "RGB".index(colors[cfa])
        out[:, :, rgb] += (mosaic[y::2, x::2].astype(np.float32) - black[cfa]) / (white - black[cfa])
        counts[rgb] += 1
    out /= counts
    return out, dict(meta, backend=backend, full_size_xy=list(mosaic.shape[::-1]))


def _read_sr2_wb_and_weights(path: Path) -> tuple[list[int] | None, list[int] | None]:
    """Read Sony ARW SR2SubIFD 0x7313 WB_RGGBLevels and 0x7848 dynamic chroma weights if present."""
    try:
        data = path.read_bytes()
        if data[:4] != b"II*\0":
            return None, None
        ifd0 = _ifd(data, struct.unpack_from("<I", data, 4)[0])
        if 0xC634 not in ifd0:
            return None, None
        priv_off, = struct.unpack_from("<I", ifd0[0xC634], 0)
        sr2p = _ifd(data, priv_off)
        if not all(t in sr2p for t in (0x7200, 0x7201, 0x7221)):
            return None, None
        off, = struct.unpack_from("<I", sr2p[0x7200], 0)
        length, = struct.unpack_from("<I", sr2p[0x7201], 0)
        key, = struct.unpack_from("<I", sr2p[0x7221], 0)
        block = data[off:off + length]
        pad = [0] * 128
        for p in range(4):
            key = (key * 48828125 + 1) & 0xFFFFFFFF
            pad[p] = key
        pad[3] = ((pad[3] << 1) | ((pad[0] ^ pad[2]) >> 31)) & 0xFFFFFFFF
        for p in range(4, 127):
            pad[p] = (((pad[p - 4] ^ pad[p - 2]) << 1) | ((pad[p - 3] ^ pad[p - 1]) >> 31)) & 0xFFFFFFFF
        pad = [int.from_bytes(v.to_bytes(4, "little"), "big") for v in pad]
        n_words = len(block) // 4
        words = list(struct.unpack(f"<{n_words}I", block[:n_words * 4]))
        p = 127
        for i in range(n_words):
            pad[p & 127] = pad[(p + 1) & 127] ^ pad[(p + 65) & 127]
            words[i] ^= pad[p & 127]
            p += 1
        dec = struct.pack(f"<{n_words}I", *words) + block[n_words * 4:]
        cnt, = struct.unpack_from("<H", dec, 0)
        sizes = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 6: 1, 7: 1, 8: 2, 9: 4, 10: 8}
        wb, w7848 = None, None
        for idx in range(cnt):
            e_off = 2 + 12 * idx
            tag, kind, num, val_off = struct.unpack_from("<HHII", dec, e_off)
            sz = num * sizes.get(kind, 0)
            raw_v = dec[e_off + 8:e_off + 8 + sz] if sz <= 4 else dec[val_off - off:val_off - off + sz]
            if tag == 0x7313 and len(raw_v) >= 8:
                wb = list(struct.unpack_from("<4h", raw_v, 0))
            elif tag == 0x7848 and len(raw_v) >= 8:
                w7848 = list(struct.unpack_from("<4h", raw_v, 0))
        return wb, w7848
    except Exception:
        return None, None


def _decode_png_16bit_rgb(raw: bytes) -> np.ndarray | None:
    """Pure-Python 16-bit RGB/RGBA PNG reader preserving full 16-bit precision with strict chunk CRC & interlace checks."""
    if raw[:8] != b"\x89PNG\r\n\x1a\n":
        return None
def _verify_and_scan_png_chunks(raw: bytes) -> tuple[tuple[int, int, int, int, int, int, int], bytes]:
    """Verify PNG signature, chunk framing, ALL chunk CRC32s (8-bit & 16-bit), and IEND presence."""
    if len(raw) < 33 or raw[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("invalid PNG signature or truncated file")
    pos = 8
    ihdr_fields = None
    saw_iend = False
    idat = bytearray()
    while pos + 12 <= len(raw):
        length, ctype = struct.unpack_from(">I4s", raw, pos)
        if pos + 12 + length > len(raw):
            raise ValueError(f"truncated PNG chunk {ctype!r}")
        chunk = raw[pos + 8:pos + 8 + length]
        stored_crc, = struct.unpack_from(">I", raw, pos + 8 + length)
        calc_crc = zlib.crc32(ctype + chunk) & 0xFFFFFFFF
        if calc_crc != stored_crc:
            raise ValueError(f"PNG chunk {ctype!r} CRC32 mismatch ({calc_crc:#010x} != {stored_crc:#010x})")
        pos += 12 + length
        if ctype == b"IHDR":
            if length < 13 or ihdr_fields is not None:
                raise ValueError("invalid or duplicate PNG IHDR chunk")
            ihdr_fields = struct.unpack(">IIBBBBB", chunk[:13])
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            saw_iend = True
            break
    if ihdr_fields is None:
        raise ValueError("PNG missing IHDR chunk")
    if not saw_iend or not idat:
        raise ValueError("truncated PNG (missing IDAT or IEND)")
    return ihdr_fields, bytes(idat)


def _decode_png_16bit_rgb(raw: bytes) -> np.ndarray | None:
    """Lossless pure-Python 16-bit RGB/RGBA PNG decoder with full chunk CRC32 & interlace verification."""
    (w, h, bit_depth, color_type, comp_m, filt_m, interlace), idat = _verify_and_scan_png_chunks(raw)
    if bit_depth != 16:
        return None
    if comp_m != 0 or filt_m != 0:
        raise ValueError(f"unsupported 16-bit PNG compression/filter method ({comp_m}, {filt_m})")
    if interlace != 0:
        raise ValueError("16-bit interlaced (Adam7) PNG is unsupported; refusing silent 8-bit downgrade")
    if color_type not in (2, 6):
        raise ValueError(f"unsupported 16-bit PNG color_type={color_type} (expected RGB=2 or RGBA=6)")
    if w <= 0 or h <= 0:
        raise ValueError("invalid 16-bit PNG dimensions")
    channels = 3 if color_type == 2 else 4
    bpp = channels * 2
    stride = w * bpp
    decomp = zlib.decompress(idat)
    if len(decomp) != h * (1 + stride):
        raise ValueError(f"16-bit PNG decompressed size mismatch ({len(decomp)} != {h * (1 + stride)})")
    rows = np.empty((h, stride), dtype=np.uint8)
    prev = np.zeros(stride, dtype=np.int32)
    off = 0
    for y in range(h):
        ftype = decomp[off]
        cur = np.frombuffer(decomp, dtype=np.uint8, count=stride, offset=off + 1).astype(np.int32).copy()
        off += 1 + stride
        if ftype == 0:
            rec = cur
        elif ftype == 1:
            rec = cur.copy()
            for x in range(bpp, stride):
                rec[x] = (rec[x] + rec[x - bpp]) & 0xFF
        elif ftype == 2:
            rec = (cur + prev) & 0xFF
        elif ftype == 3:
            rec = cur.copy()
            for x in range(stride):
                left = rec[x - bpp] if x >= bpp else 0
                rec[x] = (rec[x] + ((left + prev[x]) >> 1)) & 0xFF
        elif ftype == 4:
            rec = cur.copy()
            for x in range(stride):
                a = rec[x - bpp] if x >= bpp else 0
                b = prev[x]
                c = prev[x - bpp] if x >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                rec[x] = (rec[x] + pr) & 0xFF
        else:
            raise ValueError(f"unsupported PNG filter type {ftype}")
        rows[y] = rec.astype(np.uint8)
        prev = rec
    u16 = np.frombuffer(rows.tobytes(), dtype=">u2").reshape(h, w, channels)[..., :3]
    return u16.astype(np.float64) / 65535.0


def read_rgb_image(path: Path) -> np.ndarray:
    """Read an 8-bit or 16-bit RGB TIFF/PNG/JPEG into float64 [0..1] without 16->8 truncation."""
    raw_bytes = path.read_bytes()
    if raw_bytes[:8] == b"\x89PNG\r\n\x1a\n":
        png16 = _decode_png_16bit_rgb(raw_bytes)
        if png16 is not None:
            return png16

    from PIL import Image

    with Image.open(path) as img:
        tags = getattr(img, "tag_v2", {})
        bps = tags.get(258)
        if bps is not None and any(int(b) > 8 for b in (bps if isinstance(bps, tuple) else (bps,))):
            comp = int(tags.get(259, 1))
            photo = int(tags.get(262, 2))
            predictor = int(tags.get(317, 1))
            planar = int(tags.get(284, 1))
            n_ch = len(bps) if isinstance(bps, tuple) else 1
            if tuple(int(b) for b in (bps if isinstance(bps, tuple) else (bps,)))[:3] != (16, 16, 16) or photo != 2 or planar != 1:
                raise ValueError(f"unsupported 16-bit TIFF layout (bps={bps}, photo={photo}, planar={planar}): {path}")
            w, h = img.size
            offsets = tags.get(273)
            counts = tags.get(279)
            if offsets is None or counts is None:
                raise ValueError(f"unsupported tiled 16-bit TIFF layout (missing StripOffsets/StripByteCounts): {path}")
            offsets = (int(offsets),) if isinstance(offsets, int) else tuple(int(x) for x in offsets)
            counts = (int(counts),) if isinstance(counts, int) else tuple(int(x) for x in counts)
            file_bytes = path.read_bytes()
            endian = {"II": "<", "MM": ">"}[file_bytes[:2].decode("ascii")]
            if comp == 1:
                buf = b"".join(file_bytes[o:o + c] for o, c in zip(offsets, counts))
            elif comp in (8, 32946):  # Deflate / Adobe ZIP
                buf = b"".join(zlib.decompress(file_bytes[o:o + c]) for o, c in zip(offsets, counts))
            else:
                raise ValueError(
                    f"unsupported 16-bit TIFF compression={comp} (refusing 8-bit downgrade; save as uncompressed or ZIP/Deflate TIFF): {path}"
                )
            arr16 = np.frombuffer(buf, dtype=endian + "u2").reshape(h, w, n_ch).astype(np.uint16).copy()
            if predictor == 2:
                arr16 = np.cumsum(arr16, axis=1, dtype=np.uint32).astype(np.uint16)
            elif predictor != 1:
                raise ValueError(f"unsupported 16-bit TIFF predictor={predictor}: {path}")
            return arr16[..., :3].astype(np.float64) / 65535.0
        if img.mode in ("I;16", "I;16L", "I;16B"):
            raise ValueError(f"single-channel 16-bit image not supported as RGB target: {path}")
        arr = np.asarray(img.convert("RGB"), dtype=np.float64)
        return arr / 255.0


def align_raw_to_tiff(raw: np.ndarray, target: np.ndarray) -> tuple[np.ndarray, list[int]]:
    """Align half-resolution linear RAW to full-resolution sRGB TIFF via luminance correlation."""
    height, width = target.shape[:2]
    raw_g = gaussian_filter(np.log(np.maximum(raw[:, :, 1], 0.001)), 2)
    raw_g -= gaussian_filter(raw_g, 8)
    green = target[:, :, 1].reshape(height // 2, 2, width // 2, 2).mean(axis=(1, 3))
    green = gaussian_filter(np.log(np.maximum(green, 0.018)), 2)
    green -= gaussian_filter(green, 8)
    dy_max, dx_max = np.array(raw_g.shape) - np.array(green.shape)
    if dy_max < 0 or dx_max < 0:
        raise ValueError("RAW frame is smaller than target TIFF")
    if dy_max == 0 and dx_max == 0:
        return raw, [0, 0]

    h2, w2 = green.shape
    results = []
    for fy in (0.2, 0.5, 0.8):
        for fx in (0.2, 0.4, 0.6, 0.8):
            cy, cx = int(h2 * fy), int(w2 * fx)
            half = min(100, cy, cx, h2 - cy, w2 - cx)
            if half < 20:
                continue
            y, x = np.mgrid[cy - half:cy + half:3, cx - half:cx + half:3]
            tmpl = green[y, x].ravel()
            scores = np.empty((dy_max + 1, dx_max + 1))
            for dy, dx in np.ndindex(scores.shape):
                ref = raw_g[y + dy, x + dx].ravel()
                scores[dy, dx] = np.corrcoef(tmpl, ref)[0, 1]
            dy, dx = np.unravel_index(np.argmax(scores), scores.shape)
            results.append([int(dx), int(dy)])
    dx, dy = np.median(np.asarray(results), axis=0).astype(int)
    return raw[dy:dy + height // 2, dx:dx + width // 2], [int(2 * dx), int(2 * dy)]


def sample_aligned_patches(raw: np.ndarray, st: np.ndarray, step: int = 32, radius: int = 8):
    """Extract clean, non-clipped, low-texture 16x16 patch medians from aligned RAW + ST."""
    height, width = st.shape[:2]
    xs, ys = np.meshgrid(np.arange(radius * 2, width - radius * 2, step),
                         np.arange(radius * 2, height - radius * 2, step))
    xy = np.column_stack((xs.ravel(), ys.ravel()))
    cfa = np.array([raw[(y - radius) // 2:(y + radius) // 2, (x - radius) // 2:(x + radius) // 2] for x, y in xy])
    ref = np.array([st[y - radius:y + radius, x - radius:x + radius] for x, y in xy])
    src_med = np.median(cfa, axis=(1, 2))
    ref_med = np.median(ref, axis=(1, 2))
    st_spread = np.ptp(np.percentile(ref, (10, 90), axis=(1, 2)), axis=0).max(axis=1)
    raw_spread = np.ptp(np.percentile(cfa, (10, 90), axis=(1, 2)), axis=0).max(axis=1)
    keep = ((ref.max(axis=(1, 2, 3)) < 0.995) & (cfa.max(axis=(1, 2, 3)) < 0.96)
            & (ref_med.max(axis=1) > 0.045) & (src_med.min(axis=1) > 0.001)
            & (st_spread < 0.085) & (raw_spread < 0.055))
    holdout = ((xy[:, 0] // 256 + 3 * (xy[:, 1] // 256)) % 4 == 0)
    return src_med[keep], ref_med[keep], ~holdout[keep]


def fit_front_end_matrix(sensor_frames: list[np.ndarray], target_frames: list[np.ndarray],
                         st_matrix_q10, st_coefs: list[list[int]], st_gamma96,
                         st_grid_405x3: np.ndarray | None = None,
                         axis=P.G0S1_GAMMA_AXIS, luma=P.DEFAULT_LUMA,
                         arw_wb_rays: list[np.ndarray | None] | None = None) -> dict:
    """Fit 3x3 post-WB sensor->pre-style matrix across one or multiple CCT frames."""
    rays = []
    wb_sources = []
    norm_sensors = []
    st_gamma_sub1 = P.resample_gamma_g0s1(st_gamma96) if np.allclose(axis, P.G0S1_GAMMA_AXIS) else st_gamma96
    for idx, (sensor, target_st) in enumerate(zip(sensor_frames, target_frames)):
        arw_ray = arw_wb_rays[idx] if (arw_wb_rays and idx < len(arw_wb_rays)) else None
        neutral = (np.ptp(target_st, axis=1) < 0.035) & (target_st.mean(axis=1) > 0.28)
        if arw_ray is not None:
            ray = np.asarray(arw_ray, dtype=np.float64)
            wb_sources.append("sr2_0x7313")
        elif neutral.sum() >= 10:
            ray = np.median(sensor[neutral] / np.maximum(sensor[neutral, 1:2], 1e-6), axis=0)
            wb_sources.append("neutral_patches")
        else:
            raise ValueError(
                f"frame {idx}: insufficient neutral patches ({int(neutral.sum())} < 10) and no SR2 0x7313 WB tag"
            )
        rays.append(ray)
        norm_sensors.append(sensor / np.maximum(ray[None, :], 1e-6))

    initial = np.diag([0.5, 0.5, 0.5])

    def residue(flat):
        m_post = flat.reshape(3, 3)
        parts = []
        for s_norm, t_st, coef_k in zip(norm_sensors, target_frames, st_coefs):
            base = s_norm @ m_post.T
            pred = P.forward_four_stage(base, st_matrix_q10, coef_k, st_gamma_sub1,
                                        grid_405x3=st_grid_405x3, axis=axis, luma=luma)
            parts.append(((pred - t_st) / (0.35 + np.mean(t_st, axis=1, keepdims=True))).ravel())
        return np.concatenate(parts)

    res = least_squares(residue, initial.ravel(), loss="soft_l1", f_scale=0.024,
                        max_nfev=120, diff_step=0.0001)
    m_post = res.x.reshape(3, 3)
    primary_ray = rays[0]
    combined_primary = m_post @ np.diag(1.0 / np.maximum(primary_ray, 1e-6))
    exposure = float(combined_primary[1] @ primary_ray)
    if not res.success or exposure <= 0:
        raise RuntimeError(f"front-end calibration failed: {res.message}")
    return {
        "combined_sensor_to_pre_style": combined_primary.tolist(),
        "post_wb_sensor_to_pre_style": m_post.tolist(),
        "exposure_gain": exposure,
        "neutral_sensor_ray_green_1": primary_ray.tolist(),
        "frame_neutral_rays": [r.tolist() for r in rays],
        "frame_wb_sources": wb_sources,
        "evaluations": int(res.nfev),
        "fit_cost": float(res.cost),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--raw", type=Path, nargs="+", required=True,
                        help="One or more ZV-E10 calibration .ARW files (e.g. 3200K / 5500K / 7500K)")
    parser.add_argument("--st-tiff", type=Path, nargs="+", required=True,
                        help="Matching Standard (ST) 16-bit TIFF or in-camera fine JPEG files")
    parser.add_argument("--kelvins", type=float, nargs="*", default=None,
                        help="Optional Kelvin labels for each frame (e.g. 3200 5500 7500) to interpolate ST dynamic chroma")
    parser.add_argument("--st-grid", type=Path, default=None,
                        help="Optional stock ST 5x9x9 grid (.zvelook or JSON) when calibrating against in-camera JPEGs")
    parser.add_argument("--raw-backend", choices=("arw2", "rawpy"), default="arw2")
    parser.add_argument("-o", "--output", type=Path, required=True, help="Output calibration JSON path")
    args = parser.parse_args()

    if len(args.raw) != len(args.st_tiff):
        parser.error("--raw and --st-tiff must have the same number of files")
    if args.kelvins and len(args.kelvins) != len(args.raw):
        parser.error("--kelvins must match the number of --raw files")

    ref = P.load_reference_calibration()
    st_mat = ref["st_seed_matrix_q10"]
    st_coef_day = np.asarray(ref["st_seed_coef"], dtype=int)
    st_coef_3200 = np.asarray(ref.get("st_seed_coef_3200k", ref["st_seed_coef"]), dtype=int)
    st_deltas = np.asarray(ref.get("st_chroma_deltas", [0] * 16), dtype=int)
    st_d1, st_d2 = st_deltas[:8], st_deltas[8:16]
    st_gamma = P.STOCK_GAMMA.tolist()
    st_gamma_sub1 = P.resample_gamma_g0s1(P.STOCK_GAMMA).tolist()
    st_grid = None
    if args.st_grid is not None:
        from fit_look import load_optional_st_grid
        st_grid = load_optional_st_grid(args.st_grid, ref)

    from fit_look import kelvin_to_w1_q10
    rng = np.random.default_rng(20261126)
    train_sensors, train_targets, test_sensors, test_targets, frame_coefs = [], [], [], [], []
    arw_wb_rays = []
    frame_records = []
    per_frame_cap = max(2000, 6500 // len(args.raw))
    for idx, (raw_path, st_path) in enumerate(zip(args.raw, args.st_tiff)):
        sr2_wb, sr2_7848 = _read_sr2_wb_and_weights(raw_path)
        if sr2_wb is not None and sr2_wb[0] > 0 and sr2_wb[1] > 0 and sr2_wb[3] > 0:
            g_ref = 0.5 * (sr2_wb[1] + sr2_wb[2]) if sr2_wb[2] > 0 else float(sr2_wb[1])
            arw_wb_rays.append(np.array([g_ref / sr2_wb[0], 1.0, g_ref / sr2_wb[3]], dtype=np.float64))
        else:
            arw_wb_rays.append(None)

        if sr2_7848 is not None:
            w1_q10, w2_q10 = int(sr2_7848[1]), int(sr2_7848[2])
            coef_k = np.clip(st_coef_3200 + ((st_d1 * w1_q10 + st_d2 * w2_q10) >> 10),
                             [-256] * 4 + [0] * 4, 255).astype(int).tolist()
            weight_source = "sr2_0x7848"
        elif args.kelvins:
            w1_q10, w2_q10 = kelvin_to_w1_q10(float(args.kelvins[idx])), 0
            coef_k = np.clip(st_coef_3200 + ((st_d1 * w1_q10) >> 10),
                             [-256] * 4 + [0] * 4, 255).astype(int).tolist()
            weight_source = "kelvin_interp"
        else:
            w1_q10, w2_q10 = P.DAYLIGHT_W1_Q10, 0
            coef_k = st_coef_day.tolist()
            weight_source = "daylight_default"

        raw, raw_meta = read_sensor_rgb(raw_path, backend=args.raw_backend)
        st = read_rgb_image(st_path)
        raw_aligned, offset = align_raw_to_tiff(raw, st)
        sensor, target, is_train = sample_aligned_patches(raw_aligned, st)
        tr_i = np.flatnonzero(is_train)
        te_i = np.flatnonzero(~is_train)
        if len(tr_i) > per_frame_cap:
            tr_i = np.sort(rng.choice(tr_i, per_frame_cap, replace=False))
        train_sensors.append(sensor[tr_i])
        train_targets.append(target[tr_i])
        test_sensors.append(sensor[te_i])
        test_targets.append(target[te_i])
        frame_coefs.append(coef_k)
        frame_records.append({
            "raw_sha256": file_sha256(raw_path),
            "st_sha256": file_sha256(st_path),
            "kelvin": args.kelvins[idx] if args.kelvins else None,
            "sr2_wb_rggb_q10": sr2_wb,
            "sr2_7848_q10": sr2_7848,
            "chroma_weight_q10": [w1_q10, w2_q10],
            "chroma_weight_source": weight_source,
            "alignment_offset_xy": offset,
            "raw_meta": raw_meta,
            "st_coef8": coef_k,
        })

    fitted = fit_front_end_matrix(
        train_sensors, train_targets, st_mat, frame_coefs, st_gamma,
        st_grid_405x3=st_grid, axis=P.G0S1_GAMMA_AXIS, arw_wb_rays=arw_wb_rays,
    )
    m_post = np.asarray(fitted["post_wb_sensor_to_pre_style"])
    all_pred, all_tgt = [], []
    for te_s, te_t, ray_k, coef_k in zip(test_sensors, test_targets, fitted["frame_neutral_rays"], frame_coefs):
        s_norm = te_s / np.maximum(np.asarray(ray_k)[None, :], 1e-6)
        pred_k = P.forward_four_stage(s_norm @ m_post.T, st_mat, coef_k, st_gamma_sub1,
                                      grid_405x3=st_grid, axis=P.G0S1_GAMMA_AXIS)
        all_pred.append(pred_k)
        all_tgt.append(te_t)
    metrics = E.score(np.vstack(all_pred), np.vstack(all_tgt))

    out = {
        "schema": "zve10-forward-calibration/1",
        "description": "User-calibrated ZV-E10 front-end model",
        "raw_sha256": frame_records[0]["raw_sha256"],
        "st_tiff_sha256": frame_records[0]["st_sha256"],
        "alignment_offset_xy": frame_records[0]["alignment_offset_xy"],
        "raw_meta": frame_records[0]["raw_meta"],
        "frames": frame_records,
        "neutral_sensor_ray_green_1": fitted["neutral_sensor_ray_green_1"],
        "frame_wb_sources": fitted["frame_wb_sources"],
        "combined_sensor_to_pre_style": fitted["combined_sensor_to_pre_style"],
        "post_wb_sensor_to_pre_style": fitted["post_wb_sensor_to_pre_style"],
        "exposure_gain": fitted["exposure_gain"],
        "st_seed_matrix_q10": st_mat,
        "st_seed_coef": ref["st_seed_coef"],
        "st_seed_coef_3200k": ref.get("st_seed_coef_3200k", ref["st_seed_coef"]),
        "st_chroma_deltas": ref.get("st_chroma_deltas"),
        "chroma_luma_weights": ref["chroma_luma_weights"],
        "gamma_axis_exponents": ref["gamma_axis_exponents"],
        "still_sub1_gamma_axis_exponents": list(P.G0S1_EXPONENTS),
        "holdout_metrics": metrics,
    }
    if st_grid is not None:
        out["st_grid_405x3"] = np.asarray(st_grid, dtype=int).reshape(405, 3).tolist()
        out["st_grid_sha256"] = _sha256(
            json.dumps(out["st_grid_405x3"], separators=(",", ":")).encode("utf-8")
        ).hexdigest()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(out, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"Calibration saved to {args.output} ({len(frame_records)} frame(s)) | "
          f"holdout dE00 mean={metrics['de00_mean']:.3f}, p95={metrics['de00_p95']:.3f} (n={metrics['count']})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
