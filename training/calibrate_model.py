"""Calibrate a ZV-E10 front-end color matrix from your own RAW (.ARW) + ST 16-bit sRGB TIFF.

Usage:
    python -B training/calibrate_model.py --raw path/to/frame.ARW --st-tiff path/to/ST.tif -o my_calibration.json

Optional:
    --raw-backend arw2|rawpy   (default: arw2, pure-Python 14-bit Sony ARW2 decoder; no rawpy needed)
    --holdout-fraction 0.25    (spatial holdout fraction for ΔE00 evaluation)
"""
from __future__ import annotations

import argparse
from hashlib import sha256 as _sha256
import json
from pathlib import Path
import struct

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
    if (_ints(raw, 259, "H") != (32767,) or _ints(raw, 258, "H") != (14,)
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


def read_rgb_image(path: Path) -> np.ndarray:
    """Read an 8-bit or 16-bit RGB TIFF/PNG into float64 [0..1]."""
    from PIL import Image

    with Image.open(path) as img:
        tags = getattr(img, "tag_v2", {})
        if tags.get(258) == (16, 16, 16) and tags.get(259) == 1 and tags.get(262) == 2:
            offsets, counts = tags[273], tags[279]
            with path.open("rb") as fh:
                endian = {"II": "<", "MM": ">"}[fh.read(2).decode("ascii")]
            if all(b == a + n for a, b, n in zip(offsets, offsets[1:], counts)):
                w, h = img.size
                raw = np.memmap(path, dtype=endian + "u2", offset=offsets[0], mode="r", shape=(h, w, 3))
                return np.asarray(raw, dtype=np.float64) / 65535.0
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


def fit_front_end_matrix(sensor: np.ndarray, target_st: np.ndarray,
                         st_matrix_q10, st_coef8, st_gamma96,
                         axis=P.DEFAULT_GAMMA_AXIS, luma=P.DEFAULT_LUMA) -> dict:
    """Fit 3x3 combined sensor->pre-style matrix on ST samples using soft_l1 least squares."""
    neutral = (np.ptp(target_st, axis=1) < 0.035) & (target_st.mean(axis=1) > 0.28)
    if neutral.sum() >= 10:
        ray = np.median(sensor[neutral] / np.maximum(sensor[neutral, 1:2], 1e-6), axis=0)
    else:
        ray = np.array([0.4, 1.0, 0.6])
    initial = np.diag(0.7 / np.maximum(ray, 1e-3))

    def residue(flat):
        base = sensor @ flat.reshape(3, 3).T
        pred = P.forward_four_stage(base, st_matrix_q10, st_coef8, st_gamma96, axis=axis, luma=luma)
        return ((pred - target_st) / (0.35 + np.mean(target_st, axis=1, keepdims=True))).ravel()

    res = least_squares(residue, initial.ravel(), loss="soft_l1", f_scale=0.024,
                        max_nfev=120, diff_step=0.0001)
    mat = res.x.reshape(3, 3)
    exposure = float(mat[1] @ ray)
    if not res.success or exposure <= 0:
        raise RuntimeError(f"front-end calibration failed: {res.message}")
    return {
        "combined_sensor_to_pre_style": mat.tolist(),
        "exposure_gain": exposure,
        "neutral_sensor_ray_green_1": ray.tolist(),
        "evaluations": int(res.nfev),
        "fit_cost": float(res.cost),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--raw", type=Path, required=True, help="ZV-E10 calibration .ARW file")
    parser.add_argument("--st-tiff", type=Path, required=True, help="Same-frame Standard (ST) 16-bit sRGB TIFF")
    parser.add_argument("--raw-backend", choices=("arw2", "rawpy"), default="arw2")
    parser.add_argument("-o", "--output", type=Path, required=True, help="Output calibration JSON path")
    args = parser.parse_args()

    ref = P.load_reference_calibration()
    st_mat = ref["st_seed_matrix_q10"]
    st_coef = ref["st_seed_coef"]
    st_gamma = P.STOCK_GAMMA.tolist()

    raw, raw_meta = read_sensor_rgb(args.raw, backend=args.raw_backend)
    st = read_rgb_image(args.st_tiff)
    raw_aligned, offset = align_raw_to_tiff(raw, st)
    sensor, target, is_train = sample_aligned_patches(raw_aligned, st)
    train_idx = np.flatnonzero(is_train)
    test_idx = np.flatnonzero(~is_train)
    rng = np.random.default_rng(20261126)
    if len(train_idx) > 6500:
        train_idx = np.sort(rng.choice(train_idx, 6500, replace=False))

    fitted = fit_front_end_matrix(sensor[train_idx], target[train_idx], st_mat, st_coef, st_gamma)
    mat = np.asarray(fitted["combined_sensor_to_pre_style"])
    pred_test = P.forward_four_stage(sensor[test_idx] @ mat.T, st_mat, st_coef, st_gamma)
    metrics = E.score(pred_test, target[test_idx])

    out = {
        "schema": "zve10-forward-calibration/1",
        "description": "User-calibrated ZV-E10 front-end model",
        "camera_2_02_forward_validated": False,
        "raw_sha256": file_sha256(args.raw),
        "st_tiff_sha256": file_sha256(args.st_tiff),
        "alignment_offset_xy": offset,
        "raw_meta": raw_meta,
        "combined_sensor_to_pre_style": fitted["combined_sensor_to_pre_style"],
        "exposure_gain": fitted["exposure_gain"],
        "st_seed_matrix_q10": st_mat,
        "st_seed_coef": st_coef,
        "chroma_luma_weights": ref["chroma_luma_weights"],
        "gamma_axis_exponents": ref["gamma_axis_exponents"],
        "holdout_metrics": metrics,
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(out, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"Calibration saved to {args.output} | holdout dE00 mean={metrics['de00_mean']:.3f}, "
          f"p95={metrics['de00_p95']:.3f} (n={metrics['count']})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
