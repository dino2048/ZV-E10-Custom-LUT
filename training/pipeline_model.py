"""ZV-E10 4-stage forward color pipeline (Matrix -> 96-pt Gamma -> 8-term Chroma -> 5x9x9 Grid).

Self-contained NumPy/SciPy implementation shared by calibrate_model.py and fit_look.py.
Uses the same firmware logical->physical permutation as zve10_grid_forward.py.
"""
from __future__ import annotations

import json
from pathlib import Path
import struct
import zlib

import numpy as np
from scipy.ndimage import map_coordinates
from scipy.sparse import csr_matrix

import zve10_grid_forward as G

DATA_DIR = Path(__file__).resolve().parent / "data"

# Standard 96-point 10-bit Gamma curve represented on .zvelook's sub0 [2,2,3,4,4,4,4,3,3] X-axis.
# Passing this array through zvc_fl4.ko's zvc_resample_gamma_g0s1() reproduces ZV-E10's in-camera
# Still Standard sub1 curve (SR2 0x7805/0x7806) 96/96 identically (0 LSB error), preserving the full
# +1.0 EV highlight shoulder across x = 2048..4096 instead of clipping 1 stop early at index 79.
STOCK_GAMMA = np.array([
    15, 30, 47, 63, 80, 97, 113, 129, 145, 160, 174, 188,
    201, 214, 226, 239, 250, 262, 273, 285, 296, 307, 318, 329,
    340, 351, 361, 372, 383, 393, 403, 413, 431, 448, 464, 479,
    493, 506, 518, 531, 542, 554, 565, 577, 588, 599, 609, 620,
    640, 658, 675, 691, 706, 720, 734, 746, 758, 769, 779, 788,
    797, 806, 814, 821, 836, 850, 864, 877, 888, 898, 906, 914,
    922, 929, 936, 942, 948, 953, 957, 961, 972, 982, 989, 996,
    1003, 1009, 1016, 1023, 1023, 1023, 1023, 1023, 1023, 1023, 1023, 1023,
], dtype=np.int32)

DEFAULT_EXPONENTS = (2, 2, 3, 4, 4, 4, 4, 3, 3)   # sub0 (.zvelook storage & rstd axis)
G0S1_EXPONENTS = (2, 2, 3, 4, 4, 4, 3, 3, 4)      # sub1 (in-camera Still Standard rg0s1 axis)
DEFAULT_LUMA = np.array([19.0, 38.0, 7.0], dtype=np.float64)
DAYLIGHT_W1_Q10 = 1348  # Measured in-camera SR2 0x7848 weight at 6500K-8000K (337/256 = 1.31640625)
FLUORESCENT_W2_Q10 = 184  # Measured in-camera SR2 0x7848 weight under Fluorescent WB (DSC05056: [840,0,184,0])
REFERENCE_T_CC1 = np.array([-32, -32, -32, -32, 128, 128, 128, 128], dtype=np.int32)

# Exact BT.601 identity for Sony's (R-G, B-G) chroma stage in hardware CC1 register order (b3+0x36):
IDENTITY_COEF = np.array([-86, -42, -86, -42, 64, 64, 64, 64], dtype=np.int32)

# Full-range BT.601 RGB <-> YCbCr (Y in [0, 1], Cb/Cr in [-0.5, 0.5]).
M_RGB2YCC = np.array([
    [0.299000, 0.587000, 0.114000],
    [-0.168736, -0.331264, 0.500000],
    [0.500000, -0.418688, -0.081312],
], dtype=np.float64)
M_YCC2RGB = np.linalg.inv(M_RGB2YCC)

# Standard ProPhoto RGB (D50) <-> linear sRGB (D65) with Bradford chromatic adaptation.
PROPHOTO_TO_SRGB = np.array([
    [2.03419304, -0.72742007, -0.30676621],
    [-0.22882779, 1.23175049, -0.00292270],
    [-0.00856542, -0.15327260, 1.16183802],
], dtype=np.float64)
SRGB_TO_PROPHOTO = np.linalg.inv(PROPHOTO_TO_SRGB)

# Standard linear sRGB (D65) <-> linear Display P3 (D65).
SRGB_TO_P3 = np.array([
    [0.82246197, 0.17753803, 0.00000000],
    [0.03319420, 0.96680580, 0.00000000],
    [0.01708263, 0.07239744, 0.91051993],
], dtype=np.float64)
P3_TO_SRGB = np.linalg.inv(SRGB_TO_P3)

REC709_LUMA = np.array([0.2126, 0.7152, 0.0722], dtype=np.float64)

# Effective nonlinear chroma companding for the 5x9x9 grid (Issue #4).
# Fitted from 8-slot on-camera hardware probes; matches the stock 129-point
# firmware lookup table across 0..255 with < 0.83 LSB max (0.43 LSB mean) deviation
# while remaining continuously differentiable for L-BFGS-B and curvature smoothing.
DEFAULT_GRID_MODEL = "nonlinear"
CHROMA_COMPAND_A = np.array([0.2601, 0.2539], dtype=np.float64)
CHROMA_COMPAND_K = np.array([2.7235, 2.7382], dtype=np.float64)
CHROMA_COMPAND_SCALE = 0.5 / (np.log1p(CHROMA_COMPAND_K / CHROMA_COMPAND_A * 0.5) / CHROMA_COMPAND_K)
CHROMA_COMPAND_LUT129 = np.asarray(G.DATA["compand_lut129"], dtype=np.float64)
_LUT129_Y = CHROMA_COMPAND_LUT129 / 1024.0   # exact firmware 129-pt chroma values in [0.0, 0.5]
_LUT129_Z = np.arange(129, dtype=np.float64) / 256.0  # lattice axis in [0.0, 0.5]


def build_gamma_axis_codes(exponents=DEFAULT_EXPONENTS) -> np.ndarray:
    """Return the 96 integer 13-bit gamma X-axis codes (0..8191) matching stub_fl4.c::build_gamma_axis."""
    starts = (0, 32, 64, 128, 256, 512, 1024, 2048, 4096)
    widths = (32, 32, 64, 128, 256, 512, 1024, 2048, 4096)
    codes = [
        min(8191, start + (width >> exp) * k)
        for start, width, exp in zip(starts, widths, exponents)
        for k in range(1, (1 << exp) + 1)
    ]
    return np.asarray(codes, dtype=np.int32)


def build_gamma_axis(exponents=DEFAULT_EXPONENTS) -> np.ndarray:
    """Reconstruct the 96-point normalized linear input axis from 9 segment exponents."""
    return (build_gamma_axis_codes(exponents).astype(np.float64) * 256.0) / (128.0 * 16383.0)


def resample_gamma_g0s1(src_y96, dst_exponents=G0S1_EXPONENTS, src_exponents=DEFAULT_EXPONENTS) -> np.ndarray:
    """Bit-exact Python equivalent of stub_fl4.c::resample_gamma (sub0 -> sub1 integer interpolation)."""
    src_x = build_gamma_axis_codes(src_exponents)
    dst_x = build_gamma_axis_codes(dst_exponents)
    src_y = np.asarray(src_y96, dtype=np.int32)
    if src_y.shape != (96,):
        raise ValueError(f"expected 96-point gamma curve, got {src_y.shape}")
    dst_y = np.empty(96, dtype=np.int32)
    j = 0
    prev = 0
    for i in range(96):
        x = int(dst_x[i])
        while j + 1 < 96 and int(src_x[j]) < x:
            j += 1
        if x <= int(src_x[0]):
            y = int(src_y[0])
        elif x >= int(src_x[95]):
            y = int(src_y[95])
        elif int(src_x[j]) == x:
            y = int(src_y[j])
        else:
            x0, x1 = int(src_x[j - 1]), int(src_x[j])
            y0, y1 = int(src_y[j - 1]), int(src_y[j])
            dx = x1 - x0
            y = (y0 + ((y1 - y0) * (x - x0) + (dx >> 1)) // dx) if dx else y1
        if y < prev:
            y = prev
        if y > 1023:
            y = 1023
        dst_y[i] = y
        prev = y
    return dst_y


DEFAULT_GAMMA_AXIS = build_gamma_axis(DEFAULT_EXPONENTS)
G0S1_GAMMA_AXIS = build_gamma_axis(G0S1_EXPONENTS)
STOCK_GAMMA_SUB1 = resample_gamma_g0s1(STOCK_GAMMA)


def load_reference_calibration(path: Path | None = None) -> dict:
    """Load reference or user-calibrated front-end parameters."""
    target = Path(path) if path is not None else (DATA_DIR / "reference_calibration.json")
    return json.loads(target.read_text(encoding="utf-8"))


# --------------------------------------------------------------------------- color helpers

def srgb_decode(rgb: np.ndarray) -> np.ndarray:
    x = np.clip(np.asarray(rgb, dtype=np.float64), 0.0, 1.0)
    return np.where(x <= 0.04045, x / 12.92, ((x + 0.055) / 1.055) ** 2.4)


def srgb_encode(linear: np.ndarray) -> np.ndarray:
    x = np.clip(np.asarray(linear, dtype=np.float64), 0.0, 1.0)
    return np.where(x <= 0.0031308, x * 12.92, 1.055 * np.power(np.maximum(x, 0.0), 1.0 / 2.4) - 0.055)


def rgb_to_hsv(rgb: np.ndarray) -> np.ndarray:
    """Vectorized RGB [0..1] -> HSV (H in [0, 360), S in [0, 1], V in [0, 1])."""
    rgb = np.atleast_2d(np.asarray(rgb, dtype=np.float64))
    r, g, b = rgb[:, 0], rgb[:, 1], rgb[:, 2]
    mx = np.maximum(np.maximum(r, g), b)
    mn = np.minimum(np.minimum(r, g), b)
    diff = mx - mn
    h = np.zeros_like(mx)
    nz = diff > 1e-12
    mask_r = nz & (mx == r)
    mask_g = nz & (~mask_r) & (mx == g)
    mask_b = nz & (~mask_r) & (~mask_g)
    h[mask_r] = (60.0 * ((g[mask_r] - b[mask_r]) / diff[mask_r])) % 360.0
    h[mask_g] = (60.0 * ((b[mask_g] - r[mask_g]) / diff[mask_g]) + 120.0) % 360.0
    h[mask_b] = (60.0 * ((r[mask_b] - g[mask_b]) / diff[mask_b]) + 240.0) % 360.0
    s = np.divide(diff, mx, out=np.zeros_like(mx), where=mx > 1e-12)
    return np.column_stack((h, s, mx))


def hsv_to_rgb(hsv: np.ndarray) -> np.ndarray:
    """Vectorized HSV (H in [0, 360), S, V in [0, 1]) -> RGB [0..1]."""
    hsv = np.atleast_2d(np.asarray(hsv, dtype=np.float64))
    h = np.mod(hsv[:, 0], 360.0) / 60.0
    s = np.clip(hsv[:, 1], 0.0, 1.0)
    v = np.clip(hsv[:, 2], 0.0, 1.0)
    c = v * s
    x = c * (1.0 - np.abs(np.mod(h, 2.0) - 1.0))
    m = v - c
    sector = np.floor(h).astype(int) % 6
    r = np.select(
        [sector == 0, sector == 1, sector == 2, sector == 3, sector == 4, sector == 5],
        [c, x, 0.0, 0.0, x, c],
    ) + m
    g = np.select(
        [sector == 0, sector == 1, sector == 2, sector == 3, sector == 4, sector == 5],
        [x, c, c, x, 0.0, 0.0],
    ) + m
    b = np.select(
        [sector == 0, sector == 1, sector == 2, sector == 3, sector == 4, sector == 5],
        [0.0, 0.0, x, c, c, x],
    ) + m
    return np.column_stack((r, g, b))


# --------------------------------------------------------------------------- 4-stage primitives

def apply_gamma96(linear: np.ndarray, gamma96: np.ndarray, axis: np.ndarray = DEFAULT_GAMMA_AXIS) -> np.ndarray:
    """Hardware-verified unsigned per-channel piecewise-linear 96-point Gamma (negative matrix outputs clamp to 0)."""
    x = np.r_[0.0, np.asarray(axis, dtype=np.float64)]
    y = np.r_[0.0, np.asarray(gamma96, dtype=np.float64) / 1023.0]
    return np.interp(np.maximum(linear, 0.0), x, y)


# Hardware CC1 register order (b3 + 0x36 / .zvelook coef8) -> SR2 0x7841 permutation:
# SR2 stores [c3*4, c0*4, c1*4, c2*4, c7*8, c4*8, c5*8, c6*8].
CC1_TO_SR2_ORDER = (3, 0, 1, 2, 7, 4, 5, 6)
SR2_TO_CC1_ORDER = (1, 2, 3, 0, 5, 6, 7, 4)

_CHROMA_OUT_MAT = np.array([
    [1.0, 1.402, 0.0],
    [1.0, -0.7141, -0.3441],
    [1.0, 0.0, 1.772],
], dtype=np.float64)
_CHROMA_OUT_INV = np.linalg.inv(_CHROMA_OUT_MAT)


def apply_chroma_continuous(rgb: np.ndarray, shear: np.ndarray, gains: np.ndarray,
                            luma: np.ndarray = DEFAULT_LUMA) -> np.ndarray:
    """Sony's native (R-G, B-G) 4-shear + 4-gain chroma stage in hardware CC1 register order.

    Hardware register order (b3 + 0x36 / .zvelook) maps via CC1_TO_SR2_ORDER = (3,0,1,2, 7,4,5,6)
    to Sony's SR2 0x7841 tag, verified against ZV-E10 live ARW/JPEG captures (DSC02826..02833
    and DSC03324..03329). Mathematical RGB identity is [-86, -42, -86, -42, 64, 64, 64, 64].
    """
    lum = rgb @ (np.asarray(luma, dtype=np.float64) / 64.0)
    rg = rgb[:, 0] - rgb[:, 1]
    bg = rgb[:, 2] - rgb[:, 1]
    cr = rg + np.where(bg < 0.0, shear[1], shear[3]) * bg
    cb = bg + np.where(rg < 0.0, shear[2], shear[0]) * rg
    cr = np.clip(cr * np.where(cr < 0.0, gains[2], gains[0]), -0.5, 0.5)
    cb = np.clip(cb * np.where(cb < 0.0, gains[1], gains[3]), -0.5, 0.5)
    return np.clip(
        lum[:, None] + np.column_stack((1.402 * cr, -0.7141 * cr - 0.3441 * cb, 1.772 * cb)),
        0.0,
        1.0,
    )


def apply_chroma_quantized(rgb: np.ndarray, coef8: np.ndarray, luma: np.ndarray = DEFAULT_LUMA) -> np.ndarray:
    """Quantized 8-term chroma stage matching hardware b3+0x36 / .zvelook encoding."""
    c = np.asarray(coef8, dtype=np.int64)
    shear = c[:4].astype(np.float64) / 256.0
    gains = c[4:].astype(np.float64) / 128.0
    return apply_chroma_continuous(rgb, shear, gains, luma)


def invert_chroma(rgb_out: np.ndarray, coef8: np.ndarray,
                  luma: np.ndarray = DEFAULT_LUMA, polish_iters: int = 4) -> np.ndarray:
    """Piecewise-analytic 4-quadrant inverse of apply_chroma_quantized with boundary polish."""
    y = np.clip(np.asarray(rgb_out, dtype=np.float64), 0.0, 1.0)
    c = np.asarray(coef8, dtype=np.float64)
    shear = c[:4] / 256.0
    gains = np.maximum(c[4:] / 128.0, 1e-4)
    w = np.asarray(luma, dtype=np.float64) / 64.0

    lcc = y @ _CHROMA_OUT_INV.T
    lum, cr_out, cb_out = lcc[:, 0], lcc[:, 1], lcc[:, 2]
    cr_pre = cr_out / np.where(cr_out < 0.0, gains[2], gains[0])
    cb_pre = cb_out / np.where(cb_out < 0.0, gains[1], gains[3])

    best_x = y.copy()
    best_err = np.full(len(y), np.inf, dtype=np.float64)
    best_qmatch = np.full(len(y), -1, dtype=np.int32)
    for ai, sr in enumerate((shear[0], shear[2])):
        for bi, sb in enumerate((shear[3], shear[1])):
            det = 1.0 - sr * sb
            if abs(det) < 1e-6:
                det = 1e-6 if det >= 0.0 else -1e-6
            rg = (cr_pre - sb * cb_pre) / det
            bg = (cb_pre - sr * cr_pre) / det
            g = lum - w[0] * rg - w[2] * bg
            cand = np.clip(np.column_stack((g + rg, g, g + bg)), 0.0, 1.0)
            c_rg = cand[:, 0] - cand[:, 1]
            c_bg = cand[:, 2] - cand[:, 1]
            qmatch = (((c_rg >= 0.0) if ai == 0 else (c_rg < 0.0)).astype(np.int32) +
                      ((c_bg >= 0.0) if bi == 0 else (c_bg < 0.0)).astype(np.int32))
            pred = apply_chroma_continuous(cand, shear, c[4:] / 128.0, luma)
            err = np.sum((pred - y) ** 2, axis=1)
            better = (err + 1e-12 < best_err) | ((np.abs(err - best_err) <= 1e-12) & (qmatch > best_qmatch))
            if np.any(better):
                best_x[better] = cand[better]
                best_err[better] = err[better]
                best_qmatch[better] = qmatch[better]

    # Gentle residual polish for pixels clipped at the [0, 1] or +/-0.5 chroma boundary.
    need = best_err > 1e-10
    if np.any(need) and polish_iters > 0:
        x_sub = best_x[need]
        y_sub = y[need]
        for _ in range(polish_iters):
            pred = apply_chroma_continuous(x_sub, shear, c[4:] / 128.0, luma)
            x_sub = np.clip(x_sub + 0.55 * (y_sub - pred), 0.0, 1.0)
        pred = apply_chroma_continuous(x_sub, shear, c[4:] / 128.0, luma)
        improved = np.sum((pred - y_sub) ** 2, axis=1) < best_err[need]
        idx = np.flatnonzero(need)[improved]
        best_x[idx] = x_sub[improved]
    return best_x


def build_trilinear_matrix(ycc: np.ndarray) -> csr_matrix:
    """Sparse (N, 405) trilinear interpolation matrix on the 5(Y) x 9(Cb) x 9(Cr) lattice."""
    n = ycc.shape[0]
    u = np.clip(ycc[:, 0], 0.0, 1.0) * 4.0
    v = np.clip(ycc[:, 1] + 0.5, 0.0, 1.0) * 8.0
    w = np.clip(ycc[:, 2] + 0.5, 0.0, 1.0) * 8.0
    i0 = np.minimum(np.floor(u).astype(int), 3)
    j0 = np.minimum(np.floor(v).astype(int), 7)
    k0 = np.minimum(np.floor(w).astype(int), 7)
    du, dv, dw = u - i0, v - j0, w - k0

    rows = np.repeat(np.arange(n), 8)
    cols = np.empty((n, 8), dtype=int)
    vals = np.empty((n, 8), dtype=np.float64)
    idx = 0
    for a, wa in ((0, 1.0 - du), (1, du)):
        for b, wb in ((0, 1.0 - dv), (1, dv)):
            for c, wc in ((0, 1.0 - dw), (1, dw)):
                cols[:, idx] = (i0 + a) * 81 + (j0 + b) * 9 + (k0 + c)
                vals[:, idx] = wa * wb * wc
                idx += 1
    return csr_matrix((vals.ravel(), (rows, cols.ravel())), shape=(n, 405))


def build_laplacian_405() -> csr_matrix:
    """First-order 3D neighbor-difference regularizer on the 5x9x9 lattice."""
    r_list, c_list, v_list = [], [], []
    row = 0
    for i in range(5):
        for j in range(9):
            for k in range(9):
                p = i * 81 + j * 9 + k
                for di, dj, dk in ((1, 0, 0), (0, 1, 0), (0, 0, 1)):
                    ni, nj, nk = i + di, j + dj, k + dk
                    if ni < 5 and nj < 9 and nk < 9:
                        q = ni * 81 + nj * 9 + nk
                        r_list.extend([row, row])
                        c_list.extend([p, q])
                        v_list.extend([1.0, -1.0])
                        row += 1
    return csr_matrix((v_list, (r_list, c_list)), shape=(row, 405))


def build_curvature_405() -> csr_matrix:
    """Second-order 3D finite-difference curvature regularizer on the 5x9x9 lattice.

    Affine/linear color ramps incur zero penalty, while local node bumps and
    banding discontinuities are penalized along Y, Cb, and Cr axes.
    """
    r_list, c_list, v_list = [], [], []
    row = 0
    for i in range(5):
        for j in range(9):
            for k in range(9):
                p = i * 81 + j * 9 + k
                for (di, dj, dk), (limit, coord) in (
                    ((1, 0, 0), (5, i)),
                    ((0, 1, 0), (9, j)),
                    ((0, 0, 1), (9, k)),
                ):
                    if 0 < coord < limit - 1:
                        p_prev = (i - di) * 81 + (j - dj) * 9 + (k - dk)
                        p_next = (i + di) * 81 + (j + dj) * 9 + (k + dk)
                        r_list.extend([row, row, row])
                        c_list.extend([p_prev, p, p_next])
                        v_list.extend([1.0, -2.0, 1.0])
                        row += 1
    return csr_matrix((v_list, (r_list, c_list)), shape=(row, 405))


def compress_ycc(ycc: np.ndarray) -> np.ndarray:
    """Apply Issue #4 nonlinear chroma companding to full-range BT.601 YCbCr."""
    out = np.asarray(ycc, dtype=np.float64).copy()
    chroma = out[:, 1:]
    out[:, 1:] = np.sign(chroma) * np.log1p(CHROMA_COMPAND_K / CHROMA_COMPAND_A * np.abs(chroma)) / CHROMA_COMPAND_K
    return out


def expand_ycc(z: np.ndarray) -> np.ndarray:
    """Invert Issue #4 nonlinear chroma companding back to full-range BT.601 YCbCr."""
    out = np.asarray(z, dtype=np.float64).copy()
    chroma = out[:, 1:]
    out[:, 1:] = np.sign(chroma) * CHROMA_COMPAND_A / CHROMA_COMPAND_K * np.expm1(CHROMA_COMPAND_K * np.abs(chroma))
    return out


def expand_ycc_deriv(z: np.ndarray) -> np.ndarray:
    """Elementwise derivative d(expand_ycc(z))/dz (1 for Y, A*exp(K*|z_c|) for Cb/Cr)."""
    z_arr = np.asarray(z, dtype=np.float64)
    deriv = np.ones_like(z_arr)
    deriv[:, 1:] = CHROMA_COMPAND_A * np.exp(CHROMA_COMPAND_K * np.abs(z_arr[:, 1:]))
    return deriv


def compress_ycc_lut129(ycc: np.ndarray) -> np.ndarray:
    """Apply exact firmware 129-point chroma companding (avcam 0x90f844) in grid working units."""
    out = np.asarray(ycc, dtype=np.float64).copy()
    chroma = out[:, 1:]
    z_scaled = np.sign(chroma) * np.interp(np.abs(chroma), _LUT129_Y, _LUT129_Z)
    out[:, 1:] = z_scaled / CHROMA_COMPAND_SCALE
    return out


def expand_ycc_lut129(z: np.ndarray) -> np.ndarray:
    """Invert exact firmware 129-point chroma companding (avcam 0x90f844) back to BT.601 YCbCr."""
    out = np.asarray(z, dtype=np.float64).copy()
    z_scaled = out[:, 1:] * CHROMA_COMPAND_SCALE
    out[:, 1:] = np.sign(z_scaled) * np.interp(np.abs(z_scaled), _LUT129_Z, _LUT129_Y)
    return out


def _validate_grid_model(grid_model: str) -> str:
    if grid_model not in ("nonlinear", "lut129", "linear"):
        raise ValueError(f"unsupported grid_model {grid_model!r}; expected 'nonlinear', 'lut129', or 'linear'")
    return grid_model


def _grid_lattice_coords(z: np.ndarray, grid_model: str) -> np.ndarray:
    """Map grid working coordinates to the [0, 1] x [-0.5, 0.5]^2 lattice domain."""
    if grid_model in ("nonlinear", "lut129"):
        coords = np.asarray(z, dtype=np.float64).copy()
        # Keep physical endpoints at +/-0.5 while interpolating on the compressed chroma axes.
        coords[:, 1:] *= CHROMA_COMPAND_SCALE
        return coords
    return np.asarray(z, dtype=np.float64)


def build_grid_design(z: np.ndarray, grid_model: str = DEFAULT_GRID_MODEL) -> csr_matrix:
    """Build sparse (N, 405) trilinear design matrix in the selected grid model domain."""
    _validate_grid_model(grid_model)
    return build_trilinear_matrix(_grid_lattice_coords(z, grid_model))


def apply_grid(rgb: np.ndarray, grid_405x3: np.ndarray,
               grid_model: str = DEFAULT_GRID_MODEL) -> np.ndarray:
    """Apply a 405x3 signed-7 YCbCr residual grid to sRGB [0..1]."""
    _validate_grid_model(grid_model)
    ycc = rgb @ M_RGB2YCC.T
    if grid_model == "lut129":
        z = compress_ycc_lut129(ycc)
    elif grid_model == "nonlinear":
        z = compress_ycc(ycc)
    else:
        z = ycc
    delta = (build_grid_design(z, grid_model=grid_model) @ np.asarray(grid_405x3, dtype=np.float64)) / 256.0
    shifted = z + delta
    if grid_model == "lut129":
        out_ycc = expand_ycc_lut129(shifted)
    elif grid_model == "nonlinear":
        out_ycc = expand_ycc(shifted)
    else:
        out_ycc = shifted
    return np.clip(out_ycc @ M_YCC2RGB.T, 0.0, 1.0)


def invert_grid(rgb: np.ndarray, grid_405x3: np.ndarray,
                grid_model: str = DEFAULT_GRID_MODEL, iterations: int = 12,
                *, return_unclipped: bool = False):
    """Invert a 405x3 residual grid via fixed-point iteration in the working YCbCr domain."""
    _validate_grid_model(grid_model)
    grid = np.asarray(grid_405x3, dtype=np.float64)
    if not np.any(grid != 0):
        raw_arr = np.asarray(rgb, dtype=np.float64)
        clipped = np.clip(raw_arr, 0.0, 1.0)
        return (clipped, raw_arr) if return_unclipped else clipped
    ycc_out = np.clip(np.asarray(rgb, dtype=np.float64), 0.0, 1.0) @ M_RGB2YCC.T
    if grid_model == "lut129":
        z_out = compress_ycc_lut129(ycc_out)
    elif grid_model == "nonlinear":
        z_out = compress_ycc(ycc_out)
    else:
        z_out = ycc_out
    z_cur = z_out.copy()
    for _ in range(iterations):
        delta = (build_grid_design(z_cur, grid_model=grid_model) @ grid) / 256.0
        z_cur = z_out - delta
    if grid_model == "lut129":
        ycc_in = expand_ycc_lut129(z_cur)
    elif grid_model == "nonlinear":
        ycc_in = expand_ycc(z_cur)
    else:
        ycc_in = z_cur
    rgb_unclipped = ycc_in @ M_YCC2RGB.T
    rgb_clipped = np.clip(rgb_unclipped, 0.0, 1.0)
    return (rgb_clipped, rgb_unclipped) if return_unclipped else rgb_clipped


def grid_smoothness_metrics(grid_405x3: np.ndarray) -> dict:
    """Compute 3D smoothness, energy, and clipping diagnostics for a 405x3 grid."""
    vol = np.asarray(grid_405x3, dtype=np.float64).reshape(5, 9, 9, 3)
    d1 = float(np.mean([np.abs(np.diff(vol, axis=a)).mean() for a in (0, 1, 2)]))
    d2 = float(np.mean([np.abs(np.diff(vol, n=2, axis=a)).mean() for a in (0, 1, 2)]))
    rms = float(np.sqrt(np.mean(vol ** 2)))
    max_abs = float(np.max(np.abs(vol)))
    clipped_mask = (vol <= -63.5) | (vol >= 62.5)
    clip_components = int(np.sum(clipped_mask))
    clip_nodes = int(np.sum(np.any(clipped_mask, axis=-1)))
    gray_chroma_max = float(np.max(np.abs(vol[:, 4, 4, 1:])))
    gray_luma_0 = float(vol[0, 4, 4, 0])
    return {
        "d1_mean": round(d1, 3),
        "d2_mean": round(d2, 3),
        "d2_raw": d2,
        "rms": round(rms, 3),
        "max_abs": round(max_abs, 1),
        "clip_nodes": clip_nodes,
        "clip_components": clip_components,
        "gray_chroma_max": round(gray_chroma_max, 1),
        "gray_luma_shadow_node": round(gray_luma_0, 1),
    }


def interpolate_grid(grid_405x3: np.ndarray, grid_model: str = DEFAULT_GRID_MODEL):
    """Return a callable applying a fixed 405x3 grid via scipy.ndimage.map_coordinates."""
    _validate_grid_model(grid_model)
    volume = np.asarray(grid_405x3, dtype=np.float64).reshape(5, 9, 9, 3)

    def _apply(rgb: np.ndarray) -> np.ndarray:
        ycc = rgb @ M_RGB2YCC.T
        z = compress_ycc(ycc) if grid_model == "nonlinear" else ycc
        lattice = _grid_lattice_coords(z, grid_model)
        coords = (np.clip(lattice + [0.0, 0.5, 0.5], 0.0, 1.0) * [4.0, 8.0, 8.0]).T
        offset = np.stack([
            map_coordinates(volume[..., k], coords, order=1, prefilter=False, mode="nearest")
            for k in range(3)
        ], axis=1)
        shifted = z + offset / 256.0
        out_ycc = expand_ycc(shifted) if grid_model == "nonlinear" else shifted
        return np.clip(out_ycc @ M_YCC2RGB.T, 0.0, 1.0)

    return _apply


def encode_grid_u32(grid_405x3: np.ndarray) -> list[int]:
    """Encode logical 405x3 signed-7 grid into 405 packed u32 words (zve10-look/1 grid_1620)."""
    arr = np.asarray(grid_405x3, dtype=int)
    if arr.shape != (405, 3):
        raise ValueError(f"expected (405, 3) grid, got {arr.shape}")
    packed_bytes = G.encode_packed([list(map(int, row)) for row in arr])
    return list(struct.unpack("<405I", packed_bytes))


def decode_grid_u32(words: list[int] | np.ndarray) -> np.ndarray:
    """Decode 405 packed u32 words (zve10-look/1 grid_1620) back to logical 405x3 signed-7."""
    if len(words) != 405:
        raise ValueError(f"expected 405 u32 words, got {len(words)}")
    raw = struct.pack("<405I", *(int(w) for w in words))
    return np.asarray(G.decode_packed(raw), dtype=int)


def forward_four_stage(base_rgb: np.ndarray, matrix_q10, coef8, gamma96,
                       grid_405x3: np.ndarray | None = None,
                       axis: np.ndarray = DEFAULT_GAMMA_AXIS,
                       luma: np.ndarray = DEFAULT_LUMA,
                       grid_model: str = DEFAULT_GRID_MODEL) -> np.ndarray:
    """Run the full 4-stage ZV-E10 forward model from pre-style linear RGB -> sRGB [0..1]."""
    mat = np.asarray(matrix_q10, dtype=np.float64).reshape(3, 3) / 1024.0
    rgb = apply_gamma96(np.asarray(base_rgb, dtype=np.float64) @ mat.T, gamma96, axis)
    rgb = apply_chroma_quantized(rgb, coef8, luma)
    if grid_405x3 is not None:
        rgb = apply_grid(rgb, grid_405x3, grid_model=grid_model)
    return rgb


def effective_coef8(recipe: dict, w1_q10: int = DAYLIGHT_W1_Q10, w2_q10: int = 0,
                    ref_t=REFERENCE_T_CC1) -> np.ndarray:
    """Return effective hardware 8-term chroma at arbitrary Q10 dynamic weights (w1_q10, w2_q10)."""
    if "coef24" in recipe:
        t = np.asarray(ref_t, dtype=int)
        c24 = np.asarray(recipe["coef24"], dtype=int)
        p0 = c24[:8] + t
        delta = (c24[8:16] * int(w1_q10) + c24[16:24] * int(w2_q10)) >> 10
        return np.clip(p0 + delta, [-256] * 4 + [0] * 4, 255)
    return np.asarray(recipe["coef"], dtype=int)


def reference_coef8(recipe: dict) -> np.ndarray:
    """Return effective chroma at the 3200K zero-delta reference endpoint (P0 = B + T, w1=0, w2=0)."""
    return effective_coef8(recipe, w1_q10=0, w2_q10=0)


def daylight_coef8(recipe: dict, w1_q10: int = DAYLIGHT_W1_Q10) -> np.ndarray:
    """Return effective chroma at the measured D65 Daylight state (P0 + ((w1_q10 * D1) >> 10))."""
    return effective_coef8(recipe, w1_q10=int(w1_q10), w2_q10=0)


def _validate_c_entry_text(buf: bytes, field_name: str) -> str:
    """Mirror look_bundle.h::zvc_entry_text (non-empty printable UTF-8, strictly NUL-padded tail)."""
    nul_pos = buf.find(b"\x00")
    if nul_pos <= 0:
        raise ValueError(f"{field_name} must be non-empty NUL-terminated UTF-8")
    if any(b != 0 for b in buf[nul_pos:]):
        raise ValueError(f"{field_name} has non-zero bytes after NUL terminator")
    raw_txt = buf[:nul_pos]
    i = 0
    n_len = len(raw_txt)
    while i < n_len:
        first = raw_txt[i]
        width = (
            1 if (0x20 <= first < 0x7F) else
            2 if (0xC2 <= first <= 0xDF) else
            3 if (0xE0 <= first <= 0xEF) else
            4 if (0xF0 <= first <= 0xF4) else 0
        )
        if width == 0 or i + width > n_len:
            raise ValueError(f"{field_name} contains invalid byte or control character at {i}")
        for j in range(1, width):
            if (raw_txt[i + j] & 0xC0) != 0x80:
                raise ValueError(f"{field_name} contains invalid UTF-8 continuation byte")
        if ((first == 0xE0 and raw_txt[i + 1] < 0xA0)
                or (first == 0xED and raw_txt[i + 1] >= 0xA0)
                or (first == 0xF0 and raw_txt[i + 1] < 0x90)
                or (first == 0xF4 and raw_txt[i + 1] >= 0x90)):
            raise ValueError(f"{field_name} contains overlong/surrogate/out-of-range UTF-8 sequence")
        i += width
    return raw_txt.decode("utf-8")


def unpack_bundle_bytes(raw: bytes, *, require_v2: bool = False) -> list[dict]:
    """Strictly validate and unpack a ZVLOOK01 v1/v2 binary bundle, mirroring look_bundle.h::zvc_parse_bundle.

    When `require_v2=True` (camera SD loader & release build mode), v1 8-coefficient bundles are
    rejected just like `zvc_parse_bundle` returns `ZVC_BUNDLE_NEEDS_24 (-93)`.
    """
    if len(raw) < 24:
        raise ValueError(f"bundle too short ({len(raw)} bytes)")
    magic, version, count, stride = struct.unpack_from("<8sIII", raw, 0)
    if magic != b"ZVLOOK01":
        raise ValueError(f"invalid bundle magic: {magic!r}")
    expected_stride = 2204 if version == 2 else (2156 if version == 1 else -1)
    if stride != expected_stride or not (1 <= count <= 18):
        raise ValueError(f"invalid bundle header (version={version}, count={count}, stride={stride})")
    if len(raw) != 24 + count * stride:
        raise ValueError(f"bundle length mismatch ({len(raw)} != {24 + count * stride})")
    bundle_crc_calc = zlib.crc32(raw[:-4]) & 0xFFFFFFFF
    bundle_crc_stored, = struct.unpack_from("<I", raw, len(raw) - 4)
    if bundle_crc_calc != bundle_crc_stored:
        raise ValueError(f"bundle CRC32 mismatch ({bundle_crc_calc:#010x} != {bundle_crc_stored:#010x})")
    if require_v2 and version != 2:
        raise ValueError(f"camera loader requires v2 24-coefficient bundle (-93), got version={version}")

    entries: list[dict] = []
    seen_ids: set[str] = set()
    for i in range(count):
        off = 20 + i * stride
        entry = raw[off:off + stride]
        entry_crc_calc = zlib.crc32(entry[:-4]) & 0xFFFFFFFF
        entry_crc_stored, = struct.unpack_from("<I", entry, stride - 4)
        if entry_crc_calc != entry_crc_stored:
            raise ValueError(f"entry {i} CRC32 mismatch ({entry_crc_calc:#010x} != {entry_crc_stored:#010x})")
        id_b, name_b, rev, flags, con, hlt, shd, sat, fade, str10, pad110, pad111 = struct.unpack_from(
            "<32s64sIIbbbbBBBB", entry, 0
        )
        look_id = _validate_c_entry_text(id_b, f"entry {i} id")
        name = _validate_c_entry_text(name_b, f"entry {i} name")
        if look_id in seen_ids:
            raise ValueError(f"duplicate look id {look_id!r} at entry {i}")
        seen_ids.add(look_id)
        if rev == 0:
            raise ValueError(f"entry {i} revision must be non-zero")
        if flags > 3:
            raise ValueError(f"entry {i} has unsupported reserved flags: {flags:#x}")
        if version == 2 and not (flags & 2):
            raise ValueError(f"entry {i} in v2 bundle missing required 24-coef flag bit (flags={flags:#x})")
        if version == 1 and (flags & 2):
            raise ValueError(f"entry {i} in v1 bundle must not set 24-coef flag bit")
        pad130, pad131 = entry[130], entry[131]
        if pad110 or pad111 or pad130 or pad131:
            raise ValueError(f"entry {i} has non-zero reserved padding bytes")
        if not (-9 <= con <= 9 and -9 <= hlt <= 9 and -9 <= shd <= 9 and -9 <= sat <= 9
                and 0 <= fade <= 9 and 1 <= str10 <= 10):
            raise ValueError(f"entry {i} slider defaults out of C loader range")
        mat = list(struct.unpack_from("<9h", entry, 112))
        if any(m < -4096 or m > 4096 for m in mat):
            raise ValueError(f"entry {i} matrix element outside [-4096, 4096]")
        coef8_v1 = list(struct.unpack_from("<8h", entry, 132))
        gamma96 = list(struct.unpack_from("<96I", entry, 148))
        for j, g_val in enumerate(gamma96):
            if g_val > 1023 or (j > 0 and g_val < gamma96[j - 1]):
                raise ValueError(f"entry {i} gamma96[{j}]={g_val} invalid or non-monotonic")
        grid_1620 = list(struct.unpack_from("<405I", entry, 532))
        grid_enabled = bool(flags & 1)
        for j, w in enumerate(grid_1620):
            if (w & ~0x007F7F7F) != 0 or ((not grid_enabled) and w != 0):
                raise ValueError(f"entry {i} grid_1620[{j}]={w:#x} violates reserved-bit or disabled-zero rule")
        rec = {
            "schema": "zve10-look/2" if version == 2 else "zve10-look/1",
            "id": look_id,
            "name": name,
            "revision": int(rev),
            "flags": int(flags),
            "matrix": mat,
            "gamma96": gamma96,
            "grid_enabled": grid_enabled,
            "grid_1620": grid_1620 if grid_enabled else [],
            "defaults": {
                "contrast": int(con), "highlights": int(hlt), "shadows": int(shd),
                "saturation": int(sat), "fade": int(fade), "strength10": int(str10),
            },
        }
        if version == 2:
            c24 = list(struct.unpack_from("<24h", entry, 2152))
            for j in range(8):
                lo_c, hi_c = (-32640, 32640) if j < 4 else (-32768, 32512)
                b_val = c24[j]
                if any(not (lo_c <= ep <= hi_c) for ep in (b_val, b_val + c24[8 + j], b_val + c24[16 + j])):
                    raise ValueError(f"entry {i} coef24 channel {j} overflows C endpoint bounds")
            rec["coef24"] = c24
        else:
            for j, cv in enumerate(coef8_v1):
                lo_c, hi_c = (-256, 255) if j < 4 else (0, 255)
                if not (lo_c <= cv <= hi_c):
                    raise ValueError(f"entry {i} v1 coef[{j}]={cv} out of bounds")
            rec["coef"] = coef8_v1
        entries.append(rec)
    return entries


def forward_recipe(base_rgb: np.ndarray, recipe: dict,
                   luma: np.ndarray = DEFAULT_LUMA,
                   grid_model: str = DEFAULT_GRID_MODEL,
                   *,
                   w1_q10: int = DAYLIGHT_W1_Q10,
                   w2_q10: int = 0,
                   use_g0s1_axis: bool = True,
                   gamma_slot: str | None = None,
                   strength10: int = 10,
                   saturation: int = 0) -> np.ndarray:
    """Evaluate a v1 or v2 recipe on pre-style linear RGB using exact C-kernel blending & g0s1 resampling."""
    if not (1 <= int(strength10) <= 10):
        raise ValueError(f"strength10 must be in 1..10, got {strength10}")
    if not (-9 <= int(saturation) <= 9):
        raise ValueError(f"saturation must be in -9..9, got {saturation}")
    slot = gamma_slot if gamma_slot is not None else ("still_sub1" if use_g0s1_axis else "sub0")
    if slot not in ("still_sub1", "sub0"):
        raise ValueError(f"unsupported gamma_slot {slot!r} (expected 'still_sub1' or 'sub0')")

    s10 = int(strength10)
    sat = int(saturation)
    blend = (s10 * 52429 + 256) >> 9
    mat_raw = np.asarray(recipe["matrix"], dtype=np.int32)
    eye_q10 = np.array([1024, 0, 0, 0, 1024, 0, 0, 0, 1024], dtype=np.int32)
    mat_blended = (eye_q10 + (((mat_raw - eye_q10) * blend + 512) >> 10)) if s10 < 10 else mat_raw
    if sat != 0:
        # Exact C integer saturation mixing from module_fl4.c::build_color
        weights = (306, 601, 117)
        gain_m = 1024 + sat * 64
        mat_eff = np.empty(9, dtype=np.int32)
        for row in range(3):
            for col in range(3):
                acc = 0
                for k in range(3):
                    mix = ((1024 - gain_m) * weights[k]) >> 10
                    if row == k:
                        mix += gain_m
                    acc += mix * int(mat_blended[k * 3 + col])
                mat_eff[row * 3 + col] = (acc + 512) >> 10
    else:
        mat_eff = mat_blended

    gamma_sub0 = np.asarray(recipe["gamma96"], dtype=np.int32)
    if s10 < 10:
        gamma_sub0 = np.maximum.accumulate(
            np.clip(STOCK_GAMMA + (((gamma_sub0 - STOCK_GAMMA) * blend + 512) >> 10), 0, 1023)
        )
    if slot == "still_sub1":
        gamma_eval = resample_gamma_g0s1(gamma_sub0)
        axis_eval = G0S1_GAMMA_AXIS
    else:
        gamma_eval = gamma_sub0
        axis_eval = DEFAULT_GAMMA_AXIS

    coef8_full = effective_coef8(recipe, w1_q10=w1_q10, w2_q10=w2_q10)
    if s10 < 10 or sat != 0:
        # Exact C integer blending & saturation gain from stub_fl4.c::submit_chroma / build_color
        c_base = np.array([0, 0, 0, 0, 128, 128, 128, 128], dtype=np.int32)
        val = c_base + (((coef8_full - c_base) * blend + 512) >> 10)
        if sat != 0:
            gain_c = 1024 + sat * 48
            val[4:] = (val[4:] * gain_c + 512) >> 10
        low_c = np.array([-256, -256, -256, -256, 0, 0, 0, 0], dtype=np.int32)
        coef8 = np.clip(val, low_c, 255)
    else:
        coef8 = coef8_full

    grid = None
    if recipe.get("grid_enabled"):
        grid = decode_grid_u32(recipe["grid_1620"])
        if s10 < 10:
            abs_g = np.abs(grid)
            scaled = (abs_g * blend + 512) >> 10
            grid = np.clip(np.where(grid < 0, -scaled, scaled), -64, 63)

    return forward_four_stage(base_rgb, mat_eff, coef8, gamma_eval,
                              grid_405x3=grid, axis=axis_eval, luma=luma, grid_model=grid_model)
