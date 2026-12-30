"""Full 4-stage ZV-E10 look trainer -> directly outputs a camera-ready .zvelook recipe.

Pipeline:
  1. Build strictly isolated train / tune / held-out valid color samples (all adaptive priors,
     monochrome/tint classification, and bounds are frozen from `train` ONLY — zero leakage).
  2. Jointly fit Stages 1-3 (3x3 Matrix + 8-term Chroma + 96-pt monotonic PCHIP Gamma) with
     step-normalized physical curvature and shadow-toe continuity so pure-black matte lift
     can be cleanly carried by Stage 4 without a discontinuity at x=0.
  3. Fit Stage 4 (5x9x9 signed-7 residual grid) via multi-round IRLS + L-BFGS-B Huber-CIEDE2000
     with adaptive neutral protection (strict zero-gray lock for neutral-gray looks; automatic
     5-layer gray-axis tracking & shadow-Y headroom for split-toned, sepia, and matte-lifted looks).
  4. Encode 24-term dynamic chroma (`coef24`) via exact anchor-preserving integer search (0-LSB
     anchor drift guaranteed across all 3,072 legal single-channel targets).
  5. Pack into binary `ZVLOOK01` v2 format, unpack with dual-CRC verification, and score the
     actual unpacked hardware-replayed curve (`sub0 -> sub1` g0s1 resampled + quantized) on `valid`
     plus dedicated black-point, 21-step grayscale, shadow, skin, and highlight-shoulder gates.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

import numpy as np
from scipy.interpolate import PchipInterpolator
from scipy.optimize import least_squares, minimize
from scipy.stats import qmc

HERE = Path(__file__).resolve().parent
TOOLS_DIR = HERE.parent / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import cube_parser as C
import dcp_reader as D
import evaluate_fit as E
import pipeline_model as P
import xmp_reader as X
from zve10_look_schema import SCHEMA_V2, format_zvelook, pack_bundle, static_coef24, validate_recipe

# Rec.709 (D65) -> target Log camera gamut linear conversion matrices (D65 Bradford).
REC709_TO_SGAMUT3_CINE = np.array([
    [0.645679, 0.259115, 0.095206],
    [0.087530, 0.759700, 0.152770],
    [0.036957, 0.129281, 0.833762],
], dtype=np.float64)

REC709_TO_FGAMUT = np.array([
    [0.62744137, 0.32929746, 0.04335146],
    [0.06902762, 0.91958067, 0.01136142],
    [0.01636424, 0.08801716, 0.89556497],
], dtype=np.float64)

REC709_TO_FGAMUT_C = np.array([
    [0.51708728, 0.41295276, 0.07002597],
    [0.08855655, 0.80929859, 0.10211757],
    [0.01772174, 0.10945241, 0.87277282],
], dtype=np.float64)

REC709_TO_VGAMUT = np.array([
    [0.58522875, 0.32265616, 0.09219610],
    [0.07852592, 0.81966271, 0.10178176],
    [0.02276609, 0.11422173, 0.86295943],
], dtype=np.float64)

# Neutral-locked ZV-E10 ISP pre-style linear -> scene-linear Rec.709 (D65) matrix.
# Derived from reference_calibration.json post_wb_sensor_to_pre_style + ZV-E10 ColorMatrix2,
# normalized so ST neutral 18% gray (x_isp = 0.038149) maps to exact [0.18, 0.18, 0.18].
ZVE10_ISP_TO_SCENE709 = np.array([
    [8.1300503705, -2.5260090984, -0.8857121157],
    [-0.9446621997, 8.0916420092, -2.4286506532],
    [-0.0504278203, -2.2850303410, 7.0537873176],
], dtype=np.float64)

# ZV-E10 factory Still Standard CC1 deltas (slot 0: D1[8], D2[8]) in hardware b3+0x36 order.
ST_CHROMA_DELTAS = (
    -20, 21, -33, 26, 1, -22, -5, -3,
    -34, 22, -11, -18, 20, -33, 6, -11,
)
REFERENCE_T = (-32, -32, -32, -32, 128, 128, 128, 128)

# 18 control knots on the 96-point Gamma axis.
CONTROL_KNOTS = np.array([0, 3, 7, 11, 15, 20, 25, 31, 36, 42, 48, 55, 62, 68, 74, 81, 88, 95])


def ciede2000_error(pred_rgb: np.ndarray, target_lab: np.ndarray) -> np.ndarray:
    return E.delta_e_2000(E.srgb_to_lab(np.clip(pred_rgb, 0.0, 1.0)), target_lab)


def balanced_weights(lab: np.ndarray) -> np.ndarray:
    """Inverse-density weighting across lightness x hue buckets so neutrals don't dominate."""
    light, a, b = lab.T
    chroma = np.hypot(a, b)
    hue = np.floor((np.arctan2(b, a) + np.pi) * 8.0 / (2.0 * np.pi)).astype(int) % 8
    key = np.minimum(np.maximum(light.astype(int), 0) // 12, 8) * 9 + np.where(chroma < 7.0, 0, hue + 1)
    w = np.bincount(key)[key] ** -0.22
    return np.clip(w / np.sqrt(np.mean(w ** 2)), 0.4, 3.0)


def invert_st_to_base_linear(st_srgb: np.ndarray, st_matrix_q10,
                             axis: np.ndarray = P.DEFAULT_GAMMA_AXIS,
                             st_coef8=None,
                             luma: np.ndarray = P.DEFAULT_LUMA,
                             st_grid_405x3: np.ndarray | None = None,
                             grid_model: str = P.DEFAULT_GRID_MODEL,
                             *,
                             return_diagnostics: bool = False):
    """Invert all 4 stages of Standard (ST): [3D Grid ->] 8-term Chroma -> 96-pt Gamma -> 3x3 Matrix."""
    rgb_in = np.clip(np.asarray(st_srgb, dtype=np.float64), 0.0, 1.0)
    has_st_grid = st_grid_405x3 is not None and bool(np.any(np.asarray(st_grid_405x3) != 0))
    if has_st_grid:
        rgb, rgb_unclipped = P.invert_grid(rgb_in, st_grid_405x3, grid_model=grid_model, return_unclipped=True)
        grid_clipped_strict = (rgb_unclipped.min(axis=1) < 0.0) | (rgb_unclipped.max(axis=1) > 1.0)
        grid_clipped_tol = (rgb_unclipped.min(axis=1) < -1e-5) | (rgb_unclipped.max(axis=1) > 1.0 + 1e-5)
    else:
        rgb = rgb_in
        rgb_unclipped = rgb_in
        grid_clipped_strict = np.zeros(len(rgb_in), dtype=bool)
        grid_clipped_tol = np.zeros(len(rgb_in), dtype=bool)
    if st_coef8 is not None:
        rgb = P.invert_chroma(rgb, st_coef8, luma=luma)
    y_norm = np.r_[0.0, P.STOCK_GAMMA / 1023.0]
    x_norm = np.r_[0.0, axis]
    uniq_y, idx = np.unique(y_norm, return_index=True)
    uniq_x = x_norm[idx]
    linear_post_mat = np.interp(rgb, uniq_y, uniq_x)
    inv_mat = np.linalg.inv(np.asarray(st_matrix_q10, dtype=np.float64).reshape(3, 3) / 1024.0)
    base_lin = linear_post_mat @ inv_mat.T
    if not return_diagnostics:
        return base_lin
    c8_fwd = st_coef8 if st_coef8 is not None else np.array([0, 0, 0, 0, 128, 128, 128, 128], dtype=int)
    st_rt = P.forward_four_stage(
        base_lin, st_matrix_q10, c8_fwd, P.STOCK_GAMMA,
        grid_405x3=st_grid_405x3 if has_st_grid else None,
        axis=axis, luma=luma, grid_model=grid_model,
    )
    rt_err = np.max(np.abs(st_rt - rgb_in), axis=1)
    return base_lin, {
        "grid_clipped": grid_clipped_strict,
        "grid_clipped_strict": grid_clipped_strict,
        "grid_clipped_tol_1e5": grid_clipped_tol,
        "unclipped_pre_grid": rgb_unclipped,
        "st_roundtrip": st_rt,
        "roundtrip_max_err": rt_err,
        "strictly_invertible": (~grid_clipped_strict) & (rt_err <= 1.5e-3),
    }


def kelvin_to_w1_q10(kelvin: float) -> int:
    """Map target illuminant Kelvin to ZV-E10's measured in-camera Q10 dynamic chroma weight w1 (0..1348)."""
    k = float(np.clip(kelvin, 2500.0, 9000.0))
    knots_m = np.array([1.0 / 8000.0, 1.0 / 6500.0, 1.0 / 5400.0, 1.0 / 4300.0, 1.0 / 3200.0])
    knots_w = np.array([1348.0, 1348.0, 1092.0, 176.0, 0.0])
    return int(round(float(np.interp(1.0 / k, knots_m, knots_w))))


def encode_dynamic_coef24(eff_fit: list[int], deltas_16, anchor_w1_q10: int = P.DAYLIGHT_W1_Q10) -> list[int]:
    """Encode fitted effective 8-term chroma at anchor_w1_q10 into coef24 with ZERO anchor drift.

    Searches legal integer D1 per channel such that:
      1. P0 in [lo, hi] and P1 = P0 + D1 in [lo, hi]
      2. P0 + ((D1 * anchor_w1_q10) >> 10) == eff_fit[i] (exact 0-LSB anchor match; D1=0 is always feasible)
      3. |D1 - desired_D1| is minimized (preserving full donor/ST D1 whenever in-bounds).
    """
    d = [int(v) for v in deltas_16]
    if len(d) != 16:
        raise ValueError(f"expected 16 chroma delta values (D1[8] + D2[8]), got {len(d)}")
    d1_des, d2_des = d[:8], d[8:]
    lo = (-256, -256, -256, -256, 0, 0, 0, 0)
    hi = (255,) * 8
    w_q10 = int(anchor_w1_q10)

    p0_list, d1_list, d2_list = [], [], []
    for i in range(8):
        target = int(eff_fit[i])
        if not (lo[i] <= target <= hi[i]):
            raise ValueError(f"eff_fit[{i}]={target} outside hardware range [{lo[i]}, {hi[i]}]")
        span = hi[i] - lo[i]
        best_pair = None
        for d1_cand in range(-span, span + 1):
            shift = (d1_cand * w_q10) >> 10
            p0_cand = target - shift
            p1_cand = p0_cand + d1_cand
            if lo[i] <= p0_cand <= hi[i] and lo[i] <= p1_cand <= hi[i]:
                cost = (abs(d1_cand - d1_des[i]), abs(d1_cand))
                if best_pair is None or cost < best_pair[0]:
                    best_pair = (cost, p0_cand, d1_cand)
        assert best_pair is not None  # d1_cand == 0 is always feasible
        _, p0_i, d1_i = best_pair
        p2_i = min(max(p0_i + d2_des[i], lo[i]), hi[i])
        p0_list.append(p0_i)
        d1_list.append(d1_i)
        d2_list.append(p2_i - p0_i)

    base = [p0_list[i] - REFERENCE_T[i] for i in range(8)]
    out = base + d1_list + d2_list
    check = P.effective_coef8({"coef24": out}, w1_q10=w_q10, w2_q10=0).tolist()
    if check != [int(v) for v in eff_fit]:
        raise RuntimeError(f"anchor chroma drift detected: fitted {eff_fit} vs encoded {check}")
    return out


def load_donor_deltas(donor_path: Path) -> tuple[int, ...]:
    """Load 16 dynamic chroma deltas (D1[8] + D2[8]) from a .zvelook or donor JSON file."""
    obj = json.loads(donor_path.read_text(encoding="utf-8-sig"))
    if isinstance(obj, dict):
        if "coef24" in obj and len(obj["coef24"]) == 24:
            return tuple(int(v) for v in obj["coef24"][8:24])
        if "selector_raw24" in obj and len(obj["selector_raw24"]) == 24:
            return tuple(int(v) for v in obj["selector_raw24"][8:24])
        if "deltas" in obj and len(obj["deltas"]) == 16:
            return tuple(int(v) for v in obj["deltas"])
        if "d1" in obj and "d2" in obj and len(obj["d1"]) == 8 and len(obj["d2"]) == 8:
            return tuple(int(v) for v in (*obj["d1"], *obj["d2"]))
    raise ValueError(f"unsupported --donor-deltas file (expected coef24, selector_raw24, deltas, or d1/d2): {donor_path}")


def load_optional_st_grid(st_grid_path: Path | None, calib: dict) -> np.ndarray | None:
    """Load an optional 405x3 stock Standard 3D grid from --st-grid or calibration JSON."""
    if st_grid_path is not None:
        obj = json.loads(st_grid_path.read_text(encoding="utf-8-sig"))
        if isinstance(obj, dict):
            if "grid_1620" in obj and obj["grid_1620"]:
                return P.decode_grid_u32(obj["grid_1620"])
            if "st_grid_405x3" in obj and obj["st_grid_405x3"]:
                return np.asarray(obj["st_grid_405x3"], dtype=np.int32).reshape(405, 3)
        raise ValueError(f"unsupported --st-grid file (expected grid_1620 or st_grid_405x3): {st_grid_path}")
    if calib.get("st_grid_405x3"):
        return np.asarray(calib["st_grid_405x3"], dtype=np.int32).reshape(405, 3)
    return None


def _sample_cube(cube, pts: np.ndarray) -> np.ndarray:
    """Sample a 3D .cube tetrahedrally (falling back to .sample for minimal duck-typed test stubs)."""
    fn = getattr(cube, "sample_tetrahedral", None)
    return fn(pts) if fn is not None else cube.sample(pts)


def apply_slog3_cube(srgb: np.ndarray, cube: C.Cube, ev_shift: float = 0.0) -> np.ndarray:
    """Apply an S-Log3/S-Gamut3.Cine technical/creative .cube to sRGB [0..1] samples."""
    lin_709 = P.srgb_decode(srgb) * (2.0 ** ev_shift)
    sg3c = np.clip(lin_709 @ REC709_TO_SGAMUT3_CINE.T, 0.0, None)
    cut = 0.01125000
    low = (sg3c * (171.2102946929 - 95.0) / cut + 95.0) / 1023.0
    high = (420.0 + np.log10((np.maximum(sg3c, cut) + 0.01) / (0.18 + 0.01)) * 261.5) / 1023.0
    slog3 = np.where(sg3c >= cut, high, low)
    return np.clip(_sample_cube(cube, slog3), 0.0, 1.0)


def _apply_cube_output_transfer(codes: np.ndarray, output_transfer: str) -> np.ndarray:
    clipped = np.clip(codes, 0.0, 1.0)
    if output_transfer == "gamma22":
        return np.clip(P.srgb_encode(np.power(clipped, 2.2)), 0.0, 1.0)
    return clipped


def apply_log_cube(srgb: np.ndarray, cube: C.Cube, log_space: str, ev_shift: float = 0.0,
                   output_transfer: str = "srgb") -> np.ndarray:
    """Apply an F-Log / F-Log2 / F-Log2C / V-Log / S-Log3 .cube LUT to sRGB [0..1] samples."""
    if log_space == "slog3":
        return _apply_cube_output_transfer(apply_slog3_cube(srgb, cube, ev_shift=ev_shift), output_transfer)
    lin_709 = P.srgb_decode(srgb) * (2.0 ** ev_shift)
    return apply_log_cube_from_scene709(lin_709, cube, log_space, output_transfer=output_transfer)


def apply_log_cube_from_scene709(lin_709: np.ndarray, cube: C.Cube, log_space: str,
                                 output_transfer: str = "srgb") -> np.ndarray:
    """Encode scene-linear Rec.709 (D65) directly into target camera Log, sample .cube tetrahedrally, and convert to sRGB."""
    if log_space in ("flog", "flog-zve10"):
        cam = np.clip(lin_709 @ REC709_TO_FGAMUT.T, 0.0, None)
        cut = 0.00089
        encoded = np.where(cam >= cut, 0.344676 * np.log10(0.555556 * np.maximum(cam, cut) + 0.009468) + 0.790453,
                           8.735631 * cam + 0.092864)
    elif log_space in ("flog2", "flog2-zve10"):
        cam = np.clip(lin_709 @ REC709_TO_FGAMUT.T, 0.0, None)
        cut = 0.000889
        encoded = np.where(cam >= cut, 0.245281 * np.log10(5.555556 * np.maximum(cam, cut) + 0.064829) + 0.384316,
                           8.799461 * cam + 0.092864)
    elif log_space in ("flog2c", "flog2c-zve10"):
        cam = np.clip(lin_709 @ REC709_TO_FGAMUT_C.T, 0.0, None)
        cut = 0.000889
        encoded = np.where(cam >= cut, 0.245281 * np.log10(5.555556 * np.maximum(cam, cut) + 0.064829) + 0.384316,
                           8.799461 * cam + 0.092864)
    elif log_space == "vlog":
        cam = np.clip(lin_709 @ REC709_TO_VGAMUT.T, 0.0, None)
        cut = 0.01
        encoded = np.where(cam >= cut, 0.241514 * np.log10(np.maximum(cam, cut) + 0.00873) + 0.598206,
                           5.6 * cam + 0.125)
    elif log_space == "slog3":
        sg3c = np.clip(lin_709 @ REC709_TO_SGAMUT3_CINE.T, 0.0, None)
        cut = 0.01125000
        low = (sg3c * (171.2102946929 - 95.0) / cut + 95.0) / 1023.0
        high = (420.0 + np.log10((np.maximum(sg3c, cut) + 0.01) / (0.18 + 0.01)) * 261.5) / 1023.0
        encoded = np.where(sg3c >= cut, high, low)
    else:
        raise ValueError(f"unsupported log_space: {log_space}")
    raw_out = _sample_cube(cube, encoded)
    return _apply_cube_output_transfer(raw_out, output_transfer)


def check_cube_grayscale_sanity(cube: C.Cube, cube_space: str) -> None:
    """Warn if an sRGB-mode .cube looks like a Log-to-Rec.709 technical LUT."""
    if cube_space != "srgb":
        return
    probes = np.array([[v, v, v] for v in (0.0, 0.18, 0.50, 0.80, 1.0)], dtype=np.float64)
    out_luma = cube.sample(probes) @ P.REC709_LUMA
    if out_luma[1] < 0.045 and (out_luma[2] - out_luma[1]) > 0.35:
        print(
            f"WARNING: input .cube maps 0.18 grey to {out_luma[1]:.3f} and 0.50 to {out_luma[2]:.3f}; "
            "this looks like a Log-to-Rec.709 LUT. Consider --cube-space slog3 or paired 16-bit TIFFs.",
            file=sys.stderr,
        )


def apply_p3_cube(srgb: np.ndarray, cube: C.Cube) -> np.ndarray:
    """Apply a Display P3 3D .cube to sRGB [0..1] with constant-luminance gamut compression."""
    p3_lin = P.srgb_decode(srgb) @ P.SRGB_TO_P3.T
    p3_rgb = np.clip(P.srgb_encode(p3_lin), 0.0, 1.0)
    out_p3 = np.clip(_sample_cube(cube, p3_rgb), 0.0, 1.0)
    linear = P.srgb_decode(out_p3) @ P.P3_TO_SRGB.T
    gray = np.clip(linear @ P.REC709_LUMA, 0.0, 1.0)[:, None]
    chroma = linear - gray
    limits = np.full_like(linear, np.inf)
    np.divide(np.where(chroma > 0.0, 1.0 - gray, -gray), chroma, out=limits, where=chroma != 0.0)
    scale = np.minimum(limits.min(axis=1), 1.0)[:, None]
    return np.clip(P.srgb_encode(gray + chroma * scale), 0.0, 1.0)


def _dedup_rows_preserve_order(pts: np.ndarray, decimals: int = 11) -> np.ndarray:
    _, keep_idx = np.unique(np.round(pts, decimals), axis=0, return_index=True)
    return pts[np.sort(keep_idx)]


def build_synthetic_samples(seed: int = 20261126, fast: bool = False):
    """Build strictly disjoint train / tune / valid sample partitions (zero shared neutral probes)."""
    p_train, p_tune, p_valid = (10, 9, 10) if fast else (12, 10, 12)
    train_s = qmc.Sobol(3, scramble=True, seed=seed).random_base2(p_train)
    tune_s = qmc.Sobol(3, scramble=True, seed=seed + 1).random_base2(p_tune)
    valid_s = qmc.Sobol(3, scramble=True, seed=seed + 2).random_base2(p_valid)
    lattice = np.stack(np.meshgrid(*([np.linspace(0.0, 1.0, 9)] * 3), indexing="ij"), -1).reshape(-1, 3)
    # Train neutral probes: k/32 (= 2k/64) dyadic fractions + integer near-black steps 1,2,3,4,6,8,12,16 / 255
    gray_tr_levels = np.unique(np.r_[
        np.array([0, 1, 2, 3, 4, 6, 8, 12, 16], dtype=np.float64) / 255.0,
        np.linspace(0.0, 1.0, 33),
    ])
    train_s = _dedup_rows_preserve_order(
        np.vstack((train_s, lattice, np.repeat(gray_tr_levels[:, None], 3, axis=1)))
    )
    # Tune neutral probes: strictly disjoint odd/64 midpoints (2j+1)/64 + half-step near-black {3,5,11,21}/510
    # Disjoint from train (2k/64 & a/255) AND disjoint from unseen gray256_half ((2m+1)/512)!
    gray_tu_levels = np.unique(np.r_[
        np.array([1.5, 2.5, 5.5, 10.5], dtype=np.float64) / 255.0,
        (2.0 * np.arange(32, dtype=np.float64) + 1.0) / 64.0,
    ])
    tune_s = _dedup_rows_preserve_order(
        np.vstack((tune_s, np.repeat(gray_tu_levels[:, None], 3, axis=1)))
    )
    valid_s = _dedup_rows_preserve_order(valid_s)
    all_srgb = np.vstack((train_s, tune_s, valid_s))
    n1 = len(train_s)
    n2 = n1 + len(tune_s)
    return all_srgb, np.arange(0, n1), np.arange(n1, n2), np.arange(n2, len(all_srgb))


def retract_prophoto_to_unclipped_base_gamut(
    raw_srgb: np.ndarray,
    base_dcp: D.DcpTarget,
    ev_eff: float,
    *,
    st_invert_check=None,
    preserve_valid_interior: bool = True,
    freeze_mask: np.ndarray | None = None,
) -> tuple[np.ndarray, dict]:
    """Map out-of-bounds sRGB samples into `base_dcp`'s verified jointly-feasible domain without moving valid interior points.

    Guarantees:
      1. Originally feasible points (`Base.dcp` unclipped in `[0, 1]^3` and unclipped `ST` inversion) are NEVER moved
         (`0.000` code shift when `preserve_valid_interior=True`), and any row with `freeze_mask=True` (e.g. `valid`)
         is kept strictly frozen at its original ProPhoto coordinates.
      2. Non-convex mid-ray excursions (where a ray exits `[0, 1]^3` mid-way and re-enters near the cube boundary)
         are caught via a 128-segment radial scan + first-exit bracketed bisection — never assuming ray convexity.
      3. Rays whose neutral gray center is already out-of-bounds (e.g. near-white > 1.0 or blown EV) are flagged
         infeasible (`feasible_mask=False`) rather than collapsed many-to-one onto `lo_t = 0`.
      4. Every output point undergoes mandatory per-point final verification (`feasible_mask`).
    """
    raw_arr = np.asarray(raw_srgb, dtype=np.float64)
    lin_srgb = P.srgb_decode(raw_arr)
    pp0 = lin_srgb @ P.SRGB_TO_PROPHOTO.T

    def _check_feasible(pp_pts: np.ndarray, lo_lim: float = 0.0, hi_lim: float = 1.0) -> tuple[np.ndarray, np.ndarray]:
        l_b = base_dcp.render_linear_srgb_unclipped(pp_pts, ev=ev_eff)
        ok_m = (l_b.min(axis=1) >= lo_lim) & (l_b.max(axis=1) <= hi_lim)
        if st_invert_check is not None and np.any(ok_m):
            sub_idx = np.flatnonzero(ok_m)
            st_enc = P.srgb_encode(np.clip(l_b[sub_idx], 0.0, 1.0))
            try:
                ok_m[sub_idx] &= st_invert_check(st_enc, margin=lo_lim)
            except TypeError:
                ok_m[sub_idx] &= st_invert_check(st_enc)
        return ok_m, l_b

    ok_orig, _ = _check_feasible(pp0, 0.0, 1.0)
    frozen = np.zeros(len(raw_arr), dtype=bool) if freeze_mask is None else np.asarray(freeze_mask, dtype=bool)
    pp_out = pp0.copy()

    gray = np.clip(lin_srgb @ P.REC709_LUMA, 0.0, 1.0)[:, None]
    delta = lin_srgb - gray
    mag = np.max(np.abs(delta), axis=1)
    non_neutral = mag > 1e-11

    candidates_mask = (~frozen) & ((~ok_orig) if preserve_valid_interior else non_neutral)
    cand_idx = np.flatnonzero(candidates_mask & non_neutral)
    retracted_count = 0
    infeasible_gray_count = int(np.sum((~frozen) & (~ok_orig) & (~non_neutral)))
    min_scale = 1.0

    if len(cand_idx) > 0:
        g_cand = np.repeat(gray[cand_idx], 3, axis=1) @ P.SRGB_TO_PROPHOTO.T
        ok_gray, _ = _check_feasible(g_cand, 1e-6, 1.0 - 1e-6)
        infeasible_gray_count += int(np.sum(~ok_gray))
        fix_idx = cand_idx[ok_gray]

        if len(fix_idx) > 0:
            g_fix = g_cand[ok_gray]
            d_fix = delta[fix_idx]
            gr_fix = gray[fix_idx]
            limits = np.full_like(d_fix, np.inf)
            np.divide(np.where(d_fix > 0.0, 1.0 - gr_fix, -gr_fix), d_fix, out=limits, where=np.abs(d_fix) > 1e-12)
            s_cube = np.maximum(limits.min(axis=1), 1.0)
            s0 = 1.0 / s_cube
            e_fix = np.clip(gr_fix + s_cube[:, None] * d_fix, 0.0, 1.0) @ P.SRGB_TO_PROPHOTO.T

            n_seg = 128
            s_grid = np.linspace(1.0 / n_seg, 1.0, n_seg, dtype=np.float64)
            lo_t = np.zeros(len(fix_idx), dtype=np.float64)
            hi_t = np.ones(len(fix_idx), dtype=np.float64)
            has_exit = np.zeros(len(fix_idx), dtype=bool)

            for b0 in range(0, len(fix_idx), 1024):
                b1 = min(len(fix_idx), b0 + 1024)
                gb = g_fix[b0:b1]
                eb = e_fix[b0:b1]
                pts_grid = (gb[:, None, :] + s_grid[None, :, None] * (eb - gb)[:, None, :]).reshape(-1, 3)
                ok_grid, _ = _check_feasible(pts_grid, 1e-6, 1.0 - 1e-6)
                ok_grid = ok_grid.reshape(b1 - b0, n_seg)
                any_fail = ~np.all(ok_grid, axis=1)
                first_bad = np.argmax(~ok_grid, axis=1)
                lo_b = np.where(any_fail, np.where(first_bad > 0, s_grid[np.maximum(first_bad - 1, 0)], 0.0), 1.0)
                hi_b = np.where(any_fail, s_grid[first_bad], 1.0)

                # Fallback fine sub-scan on (0, s0] if coarse 128-grid missed a narrow excursion around s0
                missed = (~any_fail) & (~ok_orig[fix_idx[b0:b1]])
                if np.any(missed):
                    m_sub = np.flatnonzero(missed)
                    s0_m = s0[b0:b1][m_sub]
                    fine_u = np.linspace(1.0 / 32.0, 1.0, 32, dtype=np.float64)
                    fine_s = s0_m[:, None] * fine_u[None, :]
                    pts_f = (gb[m_sub, None, :] + fine_s[:, :, None] * (eb[m_sub] - gb[m_sub])[:, None, :]).reshape(-1, 3)
                    ok_f, _ = _check_feasible(pts_f, 1e-6, 1.0 - 1e-6)
                    ok_f = ok_f.reshape(len(m_sub), 32)
                    fb_f = np.argmax(~ok_f, axis=1)
                    any_f = ~np.all(ok_f, axis=1)
                    lo_b[m_sub] = np.where(any_f, np.where(fb_f > 0, fine_s[np.arange(len(m_sub)), np.maximum(fb_f - 1, 0)], 0.0), 0.0)
                    hi_b[m_sub] = np.where(any_f, fine_s[np.arange(len(m_sub)), fb_f], s0_m)
                    any_fail[m_sub] = True

                lo_t[b0:b1] = lo_b
                hi_t[b0:b1] = hi_b
                has_exit[b0:b1] = any_fail

            act = np.flatnonzero(has_exit)
            if len(act) > 0:
                g_a, e_a = g_fix[act], e_fix[act]
                lo_a, hi_a = lo_t[act].copy(), hi_t[act].copy()
                for _ in range(16):
                    mid = 0.5 * (lo_a + hi_a)
                    ok_m, _ = _check_feasible(g_a + mid[:, None] * (e_a - g_a), 1e-6, 1.0 - 1e-6)
                    lo_a = np.where(ok_m, mid, lo_a)
                    hi_a = np.where(ok_m, hi_a, mid)
                s_max = 0.996 * lo_a
                valid_rad = s_max > 1e-4
                if np.any(valid_rad):
                    s0_a = s0[act]
                    if preserve_valid_interior:
                        # Map out-of-bounds radius s0 >= lo_a smoothly into [0.82 * s_max, 0.998 * s_max] with ds_new/ds0 > 0
                        u_a = np.clip((s0_a - lo_a) / np.maximum(1.0 - lo_a, 1e-6), 0.0, 1.0)
                        s_new = s_max * (0.82 + 0.178 * u_a)
                    else:
                        s_new = s_max * s0_a
                    apply_m = valid_rad
                    idx_apply = fix_idx[act[apply_m]]
                    s_apply = s_new[apply_m]
                    pp_out[idx_apply] = g_a[apply_m] + s_apply[:, None] * (e_a[apply_m] - g_a[apply_m])
                    retracted_count = int(len(idx_apply))
                    min_scale = float(np.min(s_apply / np.maximum(s0_a[apply_m], 1e-9)))

    # Mandatory per-point final verification on EVERY point (never return 0 clip rate unchecked!)
    ok_final, lin_final = _check_feasible(pp_out, 0.0, 1.0)
    active_non_frozen = ~frozen
    feasible_active = ok_final & active_non_frozen
    clip_after_feasible = (
        float(((lin_final[ok_final].min(axis=1) < 0.0) | (lin_final[ok_final].max(axis=1) > 1.0)).mean())
        if np.any(ok_final) else 0.0
    )
    clip_after_all = float(((lin_final.min(axis=1) < 0.0) | (lin_final.max(axis=1) > 1.0)).mean())
    orig_valid_shift = (
        float(np.max(np.abs(pp_out[ok_orig] - pp0[ok_orig])) * 255.0)
        if np.any(ok_orig) else 0.0
    )
    return pp_out, {
        "originally_feasible_fraction": round(float(ok_orig.mean()), 4),
        "retracted_ray_fraction": round(float(retracted_count / max(1, int(active_non_frozen.sum()))), 4),
        "infeasible_gray_center_count": int(infeasible_gray_count),
        "min_ray_scale": round(float(min_scale), 4),
        "orig_valid_max_shift_255": round(orig_valid_shift, 6),
        "post_retract_feasible_fraction": round(float(feasible_active.sum() / max(1, int(active_non_frozen.sum()))), 4),
        "post_retract_base_clip_rate": round(clip_after_feasible, 6),
        "post_retract_all_rows_clip_rate": round(clip_after_all, 6),
        "orig_feasible_mask": ok_orig,
        "feasible_mask": ok_final,
    }


def enforce_partition_and_collision_hygiene(
    raw_pts: np.ndarray,
    st_srgb: np.ndarray,
    target_srgb: np.ndarray,
    base_linear: np.ndarray,
    inv_diag: dict,
    train: np.ndarray,
    tune: np.ndarray,
    valid: np.ndarray,
    *,
    feasible_mask: np.ndarray | None = None,
    gray256_probe: tuple[np.ndarray, np.ndarray, np.ndarray] | None = None,
    dedup_on_base_only: bool = False,
    blind_holdout: bool = False,
) -> tuple[np.ndarray, np.ndarray, np.ndarray, dict]:
    """Enforce zero multi-target `base_linear` collisions and 6-pair disjointness across raw, st_srgb & base_linear."""
    n_total = len(base_linear)
    feas = np.ones(n_total, dtype=bool) if feasible_mask is None else np.asarray(feasible_mask, dtype=bool)

    def _row_keys(arr: np.ndarray, scale: float) -> list[tuple[int, int, int]]:
        q = np.rint(np.asarray(arr, dtype=np.float64) * scale).astype(np.int64)
        return [ (int(r[0]), int(r[1]), int(r[2])) for r in q ]

    k_raw = _row_keys(raw_pts, 1e9)
    k_st = _row_keys(st_srgb, 1e7)
    k_bl = _row_keys(base_linear, 1e7)

    g_raw_set: set[tuple[int, int, int]] = set()
    g_st_set: set[tuple[int, int, int]] = set()
    g_bl_set: set[tuple[int, int, int]] = set()
    if gray256_probe is not None:
        g_raw, g_st, g_bl = gray256_probe
        g_raw_set = set(_row_keys(g_raw, 1e9))
        if not dedup_on_base_only:
            g_st_set = set(_row_keys(g_st, 1e7))
        g_bl_set = set(_row_keys(g_bl, 1e7))

    split_of = np.full(n_total, -1, dtype=int)
    split_of[train] = 0
    split_of[tune] = 1
    split_of[valid] = 2

    active_indices = [
        int(i) for i in np.r_[train, tune, valid]
        if feas[i] and (k_raw[i] not in g_raw_set) and (dedup_on_base_only or (k_st[i] not in g_st_set)) and (k_bl[i] not in g_bl_set)
    ]
    infeasible_dropped = int(len(train) + len(tune) + len(valid) - len(active_indices))

    # Union-Find across active_indices linking rows that share k_raw, k_st (unless sensor-base-only), OR k_bl
    parent = list(range(len(active_indices)))

    def _find(x: int) -> int:
        while parent[x] != x:
            parent[x] = parent[parent[x]]
            x = parent[x]
        return x

    def _union(a: int, b: int) -> None:
        ra, rb = _find(a), _find(b)
        if ra != rb:
            parent[rb] = ra

    union_key_lists = (k_raw, k_bl) if dedup_on_base_only else (k_raw, k_st, k_bl)
    for key_list in union_key_lists:
        first_seen: dict[tuple[int, int, int], int] = {}
        for pos, row_i in enumerate(active_indices):
            kv = key_list[row_i]
            prev = first_seen.get(kv)
            if prev is None:
                first_seen[kv] = pos
            else:
                _union(prev, pos)

    groups: dict[int, list[int]] = {}
    for pos, row_i in enumerate(active_indices):
        groups.setdefault(_find(pos), []).append(row_i)

    strict_inv = np.asarray(inv_diag["strictly_invertible"], dtype=bool)
    rt_err = np.asarray(inv_diag["roundtrip_max_err"], dtype=np.float64)

    kept_by_split: tuple[list[int], list[int], list[int]] = ([], [], [])
    collision_groups = 0
    collided_dropped = 0
    cross_split_groups = 0
    max_train_conflict_de00 = 0.0
    posthoc_all_conflict_de00 = 0.0

    def _exact_pairwise_max_de00(rgb_sub: np.ndarray) -> float:
        uniq_rgb = np.unique(np.round(rgb_sub, 7), axis=0)
        if len(uniq_rgb) <= 1:
            return 0.0
        lab_u = E.srgb_to_lab(uniq_rgb)
        if len(lab_u) <= 96:
            diffs = E.delta_e_2000(
                np.repeat(lab_u, len(lab_u), axis=0),
                np.tile(lab_u, (len(lab_u), 1)),
            )
            return float(np.max(diffs))
        # Exact pairwise maximum via batched row scan (no median approximation!)
        max_d = 0.0
        for r_i in range(len(lab_u) - 1):
            d_row = float(np.max(E.delta_e_2000(np.repeat(lab_u[r_i:r_i + 1], len(lab_u) - r_i - 1, axis=0), lab_u[r_i + 1:])))
            if d_row > max_d:
                max_d = d_row
        return max_d

    for comp in groups.values():
        if len(comp) == 1:
            idx0 = comp[0]
            kept_by_split[int(split_of[idx0])].append(idx0)
            continue
        collision_groups += 1
        splits_present = {int(split_of[idx]) for idx in comp}
        if len(splits_present) > 1:
            cross_split_groups += 1

        # Passive post-hoc diagnostic ONLY — NEVER used to branch or filter samples!
        # In `--blind-holdout` mode, never even read non-train target rows so holdout labels can be NaN/absent!
        if not blind_holdout:
            grp_all_de = _exact_pairwise_max_de00(target_srgb[np.array(comp, dtype=int)])
            if grp_all_de > posthoc_all_conflict_de00:
                posthoc_all_conflict_de00 = grp_all_de
        tr_only_in_comp = [idx for idx in comp if int(split_of[idx]) == 0]
        if len(tr_only_in_comp) > 1:
            tr_de = _exact_pairwise_max_de00(target_srgb[np.array(tr_only_in_comp, dtype=int)])
            if tr_de > max_train_conflict_de00:
                max_train_conflict_de00 = tr_de

        # STRICT TARGET-LABEL-BLIND RESOLUTION:
        # Membership across `train`, `tune`, and `valid` depends EXCLUSIVELY on input invertibility (`strict_inv`),
        # input round-trip residual (`rt_err`), and deterministic split/index ordering — ZERO dependence on `target_srgb`!
        # 1. If NO member in the collision group is strictly ST-invertible (e.g. out-of-gamut colors clipped onto (1,0,1)),
        #    unconditionally drop the entire clipped collision group.
        # 2. If >= 1 member is strictly invertible (e.g. duplicate exact color patches in an image), keep ONE deterministic
        #    representative (preferring `valid` > `tune` > `train` when cross-split so frozen validation points stay intact,
        #    breaking ties by lowest `rt_err` then row index) and drop duplicates from all other splits.
        inv_members = [idx for idx in comp if strict_inv[idx]]
        if not inv_members:
            collided_dropped += len(comp)
            continue
        best_i = min(inv_members, key=lambda idx: (-int(split_of[idx]), float(rt_err[idx]), int(idx)))
        kept_by_split[int(split_of[best_i])].append(best_i)
        collided_dropped += len(comp) - 1

    tr_clean = np.array(sorted(kept_by_split[0]), dtype=int)
    tu_clean = np.array(sorted(kept_by_split[1]), dtype=int)
    va_clean = np.array(sorted(kept_by_split[2]), dtype=int)

    # Hard post-hygiene partition non-emptiness & color-diversity gate (prevents 16/0/0 empty-split crash on tiled/degenerate inputs!)
    if len(tr_clean) < 32 or len(tu_clean) < 8 or len(va_clean) < 8:
        raise ValueError(
            f"insufficient unique post-hygiene samples across splits "
            f"(train={len(tr_clean)}, tune={len(tu_clean)}, valid={len(va_clean)}); "
            "input has too few distinct invertible colors"
        )
    uniq_tr_colors = len(np.unique(np.rint(st_srgb[tr_clean] * 63.0).astype(int), axis=0))
    if uniq_tr_colors < 16:
        raise ValueError(
            f"insufficient post-hygiene training color diversity (unique_6bit_colors={uniq_tr_colors} < 16)"
        )

    # Hard assertion: all 6 pairwise intersections across (train, tune, valid, gray256) == 0 at all 3 levels!
    part_sets = [
        ("train", tr_clean),
        ("tune", tu_clean),
        ("valid", va_clean),
    ]
    checked_spaces = (
        (("raw", k_raw, g_raw_set), ("base_linear", k_bl, g_bl_set))
        if dedup_on_base_only
        else (("raw", k_raw, g_raw_set), ("st_srgb", k_st, g_st_set), ("base_linear", k_bl, g_bl_set))
    )
    for space_name, key_list, g_set in checked_spaces:
        split_key_sets = []
        for s_name, s_idx in part_sets:
            ks = [key_list[int(i)] for i in s_idx]
            ks_set = set(ks)
            if len(ks_set) != len(ks):
                raise AssertionError(f"duplicate {space_name} keys remain inside {s_name}")
            if g_set and (ks_set & g_set):
                raise AssertionError(f"non-zero intersection between {s_name} and gray256 in {space_name}")
            split_key_sets.append((s_name, ks_set))
        for a_i in range(len(split_key_sets)):
            for b_i in range(a_i + 1, len(split_key_sets)):
                inter = split_key_sets[a_i][1] & split_key_sets[b_i][1]
                if inter:
                    raise AssertionError(
                        f"non-zero {space_name} intersection ({len(inter)}) between "
                        f"{split_key_sets[a_i][0]} and {split_key_sets[b_i][0]}"
                    )

    return tr_clean, tu_clean, va_clean, {
        "infeasible_or_gray_overlap_dropped": infeasible_dropped,
        "collision_groups_detected": collision_groups,
        "cross_split_collision_groups": cross_split_groups,
        "collided_rows_dropped": collided_dropped,
        "train_only_collision_exact_diameter_de00": round(max_train_conflict_de00, 4),
        "posthoc_all_collision_exact_diameter_de00": None if blind_holdout else round(posthoc_all_conflict_de00, 4),
        "verified_6pair_zero_intersection": True,
        "verified_target_label_blind_hygiene": True,
        "blind_holdout_enforced": bool(blind_holdout),
    }


def load_paired_tiff_samples(base_tiff: Path, target_tiff: Path, step: int = 24, radius: int = 6):
    """Extract clean, non-clipped 12x12 patch medians from two aligned sRGB images."""
    from calibrate_model import read_rgb_image

    src = read_rgb_image(base_tiff)
    dst = read_rgb_image(target_tiff)
    if src.shape != dst.shape:
        raise ValueError(f"image shape mismatch: base {src.shape} vs target {dst.shape}")
    h, w = src.shape[:2]
    xs, ys = np.meshgrid(np.arange(radius * 2, w - radius * 2, step),
                         np.arange(radius * 2, h - radius * 2, step))
    xy = np.column_stack((xs.ravel(), ys.ravel()))
    src_p = np.array([src[y - radius:y + radius, x - radius:x + radius] for x, y in xy])
    dst_p = np.array([dst[y - radius:y + radius, x - radius:x + radius] for x, y in xy])
    src_med = np.median(src_p, axis=(1, 2))
    dst_med = np.median(dst_p, axis=(1, 2))
    src_spread = np.ptp(np.percentile(src_p, (10, 90), axis=(1, 2)), axis=0).max(axis=1)
    dst_spread = np.ptp(np.percentile(dst_p, (10, 90), axis=(1, 2)), axis=0).max(axis=1)
    # Keep uniform dark/black patches (spread < 0.045) while rejecting blown highlights (>= 0.998) & noisy edges.
    keep = (src_p.max(axis=(1, 2, 3)) < 0.998) & (src_spread < 0.075) & (dst_spread < 0.095)
    xy, src_med, dst_med = xy[keep], src_med[keep], dst_med[keep]
    if len(src_med) < 60:
        raise ValueError(f"too few clean patches extracted ({len(src_med)}); check input images")
    uniq_6bit = len(np.unique(np.rint(src_med * 63.0).astype(int), axis=0))
    luma_span = float(np.ptp(src_med @ np.array([0.299, 0.587, 0.114])))
    if uniq_6bit < 16 or luma_span < 0.12:
        raise ValueError(
            f"degenerate paired image color coverage (unique_6bit_colors={uniq_6bit}, luma_span={luma_span:.3f}); "
            "provide a diverse calibration/scene image rather than a flat-color frame"
        )
    valid_mask = ((xy[:, 0] // 256 + 3 * (xy[:, 1] // 256)) % 4 == 0)
    dev_mask = ~valid_mask
    tune_mask = dev_mask & (((xy[:, 0] // 128 + 11 * (xy[:, 1] // 128)) % 7) == 0)
    train_mask = dev_mask & ~tune_mask
    tr, tu, va = np.flatnonzero(train_mask), np.flatnonzero(tune_mask), np.flatnonzero(valid_mask)
    if len(tr) < 20 or len(tu) < 8 or len(va) < 8:
        raise ValueError(f"degenerate spatial split (train={len(tr)}, tune={len(tu)}, valid={len(va)})")
    return src_med, dst_med, tr, tu, va


def analyze_train_style_profile(st_srgb_tr: np.ndarray, st_lab_tr: np.ndarray, target_rgb_tr: np.ndarray) -> dict:
    """Derive all adaptive style flags & priors STRICTLY from the `train` partition (zero leakage)."""
    t_lab = E.srgb_to_lab(target_rgb_tr)
    st_c = np.hypot(st_lab_tr[:, 1], st_lab_tr[:, 2])

    # 1. Neutral-axis chroma (checks across all 5 lightness bands so split-toning & sepia are never averaged out)
    neutral_mask = st_c < 2.5
    if int(neutral_mask.sum()) < 8:
        neutral_mask = st_c < 6.0
    if np.any(neutral_mask):
        n_lab = t_lab[neutral_mask]
        n_c = np.hypot(n_lab[:, 1], n_lab[:, 2])
        neutral_c_p90 = float(np.percentile(n_c, 90))
        neutral_c_max = float(np.max(n_c))
    else:
        neutral_c_p90 = 0.0
        neutral_c_max = 0.0

    # 2. Pure-black matte lift, black tint & pure-white pull/tint detection from neutral train endpoints
    st_y = st_srgb_tr @ np.array([0.299, 0.587, 0.114])
    tgt_y = target_rgb_tr @ np.array([0.299, 0.587, 0.114])
    dark_neutral = (np.ptp(st_srgb_tr, axis=1) < 0.02) & (st_y < 0.008)
    if np.any(dark_neutral):
        idx_min = np.flatnonzero(dark_neutral)[int(np.argmin(st_y[dark_neutral]))]
        black_lift_y = float(max(0.0, tgt_y[idx_min] - st_y[idx_min]))
        black_rgb = target_rgb_tr[idx_min]
        black_ycc = black_rgb @ P.M_RGB2YCC.T
        black_tint_codes = int(np.ceil(max(abs(black_ycc[1]), abs(black_ycc[2])) * 256.0))
    else:
        black_lift_y = 0.0
        black_tint_codes = 0

    bright_neutral = (np.ptp(st_srgb_tr, axis=1) < 0.02) & (st_y > 0.985)
    if np.any(bright_neutral):
        idx_max = np.flatnonzero(bright_neutral)[int(np.argmax(st_y[bright_neutral]))]
        white_pull_y = float(max(0.0, st_y[idx_max] - tgt_y[idx_max]))
        white_rgb = target_rgb_tr[idx_max]
        white_ycc = white_rgb @ P.M_RGB2YCC.T
        white_tint_codes = int(np.ceil(max(abs(white_ycc[1]), abs(white_ycc[2])) * 256.0))
    else:
        white_pull_y = 0.0
        white_tint_codes = 0

    # 3. Distinguish strict neutral monochrome (BW/ACROS) vs tinted monochrome (Sepia / Cyanotype / Warm Mono)
    mono_neutral = float(np.quantile(np.ptp(target_rgb_tr, axis=1), 0.9)) < 0.025
    mono_tinted = False
    tinted_luma_ratios = np.ones(3, dtype=np.float64)
    if not mono_neutral:
        colorful = st_c > 18.0
        if int(colorful.sum()) >= 40:
            # Check residual (a*, b*) spread within lightness bins: in a 1D tinted-monochrome look,
            # saturated red, green, and blue at the same output L* collapse to the SAME (a*, b*) tint.
            c_lab = t_lab[colorful]
            resid_spreads = []
            for lo_l in range(15, 85, 15):
                in_bin = (c_lab[:, 0] >= lo_l) & (c_lab[:, 0] < lo_l + 15)
                if int(in_bin.sum()) >= 8:
                    ab = c_lab[in_bin, 1:3]
                    med = np.median(ab, axis=0)
                    resid_spreads.append(float(np.percentile(np.hypot(ab[:, 0] - med[0], ab[:, 1] - med[1]), 85)))
            if resid_spreads and max(resid_spreads) < 3.2:
                mono_tinted = True
                mid = (tgt_y > 0.15) & (tgt_y < 0.80)
                if np.any(mid):
                    ratios = np.median(target_rgb_tr[mid] / np.maximum(tgt_y[mid, None], 1e-4), axis=0)
                    tinted_luma_ratios = np.clip(ratios, 0.3, 1.7)

    MAX_HW_LIFT_Y = 63.0 / 256.0
    return {
        "neutral_c_p90": round(neutral_c_p90, 4),
        "neutral_c_max": round(neutral_c_max, 4),
        "black_lift_y": round(black_lift_y, 5),
        "black_lift_exceeds_hw_s7": bool(black_lift_y > MAX_HW_LIFT_Y + 1e-6),
        "black_tint_codes": int(black_tint_codes),
        "white_pull_y": round(white_pull_y, 5),
        "white_tint_codes": int(white_tint_codes),
        "mono_neutral": bool(mono_neutral),
        "mono_tinted": bool(mono_tinted),
        "tinted_luma_ratios": tinted_luma_ratios.round(4).tolist(),
    }


def build_matte_lift_seed_grid(style_profile: dict) -> np.ndarray | None:
    """Construct an analytic 5-layer linear-taper Y-lift seed grid when target lifts pure black.

    Providing this seed as `post_grid` during Pass 1 of `fit_native_stages` ensures Stage 4 carries
    the pure-black DC offset (`dY_0`) from the start, preventing Stage 2 `gamma96[0]` from over-lifting
    `x > 0` (`1..16/255`) and creating a near-black double-compensation bump.
    """
    lift_y = float(style_profile["black_lift_y"])
    if lift_y <= 0.008:
        return None
    vol = np.zeros((5, 9, 9, 3), dtype=int)
    for iy in range(5):
        dy = int(np.clip(np.rint(lift_y * 256.0 * max(0.0, 1.0 - iy / 4.0)), 0, 63))
        vol[iy, :, :, 0] = dy
    return vol.reshape(405, 3)


def build_sony_radial_priors(style_profile: dict, smoothness: str):
    """Build Sony-OEM-inspired radial 5x9x9 grid ridge & bounds from the frozen `train` style_profile."""
    if smoothness == "legacy":
        irls_ridge = np.full((405, 1), 0.16)
        irls_ridge[:81] = 0.32
        irls_ridge[40] = 1.7
        ref_ridge = np.full((405, 1), 0.004)
        ref_ridge[:81] = 0.012
        ref_ridge[40] = 0.10
        limits = np.tile([40, 45, 45], (405, 1))
        limits[:81] = [20, 23, 23]
        limits[40] = [9, 12, 12]
        return irls_ridge, ref_ridge, limits

    neutral_c = max(float(style_profile["neutral_c_p90"]), 0.7 * float(style_profile["neutral_c_max"]))
    black_lift_y = float(style_profile["black_lift_y"])
    black_tint = int(style_profile["black_tint_codes"])
    white_pull_y = float(style_profile.get("white_pull_y", 0.0))
    white_tint = int(style_profile.get("white_tint_codes", 0))
    max_end_tint = max(black_tint, white_tint)
    has_gray_tint = (neutral_c >= 1.6) or (max_end_tint >= 3) or bool(style_profile["mono_tinted"])
    has_black_lift = black_lift_y > 0.010
    has_white_pull = white_pull_y > 0.015

    if not has_gray_tint:
        c0_lim = 1
        r0_irls, r0_ref = 2.40, 0.14
        r1_irls, r1_ref = 0.44, 0.018
    elif neutral_c < 3.0 and max_end_tint < 4:
        c0_lim = 6
        r0_irls, r0_ref = 0.45, 0.018
        r1_irls, r1_ref = 0.26, 0.010
    else:
        c0_lim = min(56, max(int(round(neutral_c * 2.3)) + 8, max_end_tint + 8, 18))
        # Do NOT pull intentional split-toning / print-film warm white / sepia gray axis back toward zero!
        r0_irls, r0_ref = 0.12, 0.0025
        r1_irls, r1_ref = 0.14, 0.0035

    lift_codes = min(63, int(np.ceil(black_lift_y * 256.0)) + 8) if has_black_lift else 4
    white_codes = min(62, max(28, int(np.ceil(white_pull_y * 256.0)) + 10)) if (has_gray_tint or has_white_pull) else 4

    irls_by_r = (r0_irls, r1_irls, 0.22, 0.16, 0.14)
    ref_by_r = (r0_ref, r1_ref, 0.007, 0.004, 0.003)
    lim_by_r = (
        [max(4, lift_codes // 2), c0_lim, c0_lim],
        [max(15, lift_codes), max(18, c0_lim + 6), max(18, c0_lim + 6)],
        [max(28, lift_codes), max(34, c0_lim + 4), max(34, c0_lim + 4)],
        [max(42, lift_codes), 52, 52],
        [max(48, lift_codes), 58, 58],
    )

    irls_ridge = np.empty((405, 3), dtype=np.float64)
    ref_ridge = np.empty((405, 3), dtype=np.float64)
    limits = np.empty((405, 3), dtype=int)
    for iy in range(5):
        for icb in range(9):
            for icr in range(9):
                idx = iy * 81 + icb * 9 + icr
                r = max(abs(icb - 4), abs(icr - 4))
                ir_base = irls_by_r[r]
                rf_base = ref_by_r[r]
                lim = list(lim_by_r[r])
                if iy == 0:
                    y_lim0 = lift_codes if has_black_lift else max(2, lim[0] // 2)
                    c_lim0 = c0_lim if has_gray_tint else max(c0_lim if r == 0 else 10, lim[1] // 2)
                    lim = [y_lim0, max(c_lim0, lim[1] // 2), max(c_lim0, lim[2] // 2)]
                    ir_y = 0.12 if has_black_lift else ir_base * 1.6
                    rf_y = 0.002 if has_black_lift else rf_base * 2.0
                    ir_c = ir_base if has_gray_tint else ir_base * 1.6
                    rf_c = rf_base if has_gray_tint else rf_base * 2.0
                    irls_ridge[idx] = [ir_y, ir_c, ir_c]
                    ref_ridge[idx] = [rf_y, rf_c, rf_c]
                elif iy == 4:
                    if r == 0:
                        lim[0] = white_codes
                    elif r == 1 and (has_gray_tint or has_white_pull):
                        lim[0] = max(lim[0], white_codes)
                    ir_y4 = 0.12 if (has_gray_tint or has_white_pull) else ir_base
                    rf_y4 = 0.0025 if (has_gray_tint or has_white_pull) else rf_base
                    irls_ridge[idx] = [ir_y4, ir_base, ir_base]
                    ref_ridge[idx] = [rf_y4, rf_base, rf_base]
                else:
                    irls_ridge[idx] = [ir_base, ir_base, ir_base]
                    ref_ridge[idx] = [rf_base, rf_base, rf_base]
                limits[idx] = lim
    return irls_ridge, ref_ridge, limits


def _training_sample_weights(st_srgb_tr: np.ndarray, st_lab_tr: np.ndarray, style_profile: dict) -> np.ndarray:
    """Build per-sample weights for `train`, giving clean emphasis to neutral/black/white probes and downweighting base-clipped collisions."""
    w = balanced_weights(st_lab_tr)
    is_gray = np.ptp(st_srgb_tr, axis=1) < 0.015
    if np.any(is_gray):
        white_tint = int(style_profile.get("white_tint_codes", 0))
        white_pull = float(style_profile.get("white_pull_y", 0.0))
        has_special_gray = (
            style_profile["black_lift_y"] > 0.010
            or style_profile["neutral_c_p90"] >= 1.6
            or white_tint >= 3
            or white_pull > 0.015
            or style_profile["mono_tinted"]
        )
        w = np.where(is_gray, w * (2.8 if has_special_gray else 1.35), w)
        is_pure_black = is_gray & (st_srgb_tr.max(axis=1) < 0.008)
        if np.any(is_pure_black) and (style_profile["black_lift_y"] > 0.010 or int(style_profile.get("black_tint_codes", 0)) >= 2):
            w = np.where(is_pure_black, w * 3.0, w)
        is_pure_white = is_gray & (st_srgb_tr.min(axis=1) > 0.985)
        if np.any(is_pure_white) and (white_tint >= 2 or white_pull > 0.015 or has_special_gray):
            w = np.where(is_pure_white, w * 6.5, w)
    # Downweight only genuinely clipped boundary samples (>= 0.9999), never valid unclipped bright colors (0.998)!
    sat_clipped = ((st_srgb_tr.max(axis=1) >= 0.9999) & (st_srgb_tr.min(axis=1) < 0.96))
    w = np.where(sat_clipped, w * 0.45, w)
    return w


def stratified_subsample_train(
    train_idx: np.ndarray,
    st_srgb: np.ndarray,
    st_lab: np.ndarray,
    rng: np.random.Generator,
    *,
    max_true_gray: int = 256,
    max_near_gray: int = 256,
    color_budget: int = 3800,
) -> np.ndarray:
    """Stratify large training sets separately across true gray, near-gray, and 288 (L* x Hue x Chroma) color strata."""
    if len(train_idx) <= (max_true_gray + max_near_gray + color_budget):
        return train_idx
    ptp_tr = np.ptp(st_srgb[train_idx], axis=1)
    exact_g = train_idx[ptp_tr < 1e-4]
    micro_g = train_idx[(ptp_tr >= 1e-4) & (ptp_tr < 0.004)]
    near_g = train_idx[(ptp_tr >= 0.004) & (ptp_tr < 0.018)]
    color_i = train_idx[ptp_tr >= 0.018]

    def _strat_1d_luma(arr_idx: np.ndarray, cap: int) -> np.ndarray:
        if cap <= 0 or len(arr_idx) == 0:
            return np.empty(0, dtype=int)
        if len(arr_idx) <= cap:
            return arr_idx
        yv = st_srgb[arr_idx] @ np.array([0.299, 0.587, 0.114])
        order = np.argsort(yv, kind="mergesort")
        pick_pos = np.unique(np.rint(np.linspace(0, len(order) - 1, cap)).astype(int))
        return arr_idx[order[pick_pos]]

    g_exact_keep = _strat_1d_luma(exact_g, max_true_gray)
    g_micro_keep = _strat_1d_luma(micro_g, max(0, max_true_gray - len(g_exact_keep)))
    g_keep = np.concatenate((g_exact_keep, g_micro_keep))
    ng_keep = _strat_1d_luma(near_g, max_near_gray)
    if len(color_i) <= color_budget:
        return np.sort(np.concatenate((g_keep, ng_keep, color_i)))

    lab_c = st_lab[color_i]
    l_bin = np.clip((lab_c[:, 0] / 100.0 * 6.0).astype(int), 0, 5)
    c_val = np.hypot(lab_c[:, 1], lab_c[:, 2])
    h_ang = (np.degrees(np.arctan2(lab_c[:, 2], lab_c[:, 1])) + 360.0) % 360.0
    h_bin = np.clip((h_ang / 30.0).astype(int), 0, 11)
    c_edges = np.quantile(c_val, [0.25, 0.55, 0.82])
    c_bin = np.digitize(c_val, c_edges)
    strata_id = l_bin * 48 + h_bin * 4 + c_bin

    buckets: dict[int, np.ndarray] = {}
    for sid in np.unique(strata_id):
        buckets[int(sid)] = rng.permutation(color_i[strata_id == sid])

    picked_c: list[int] = []
    ptr = {k: 0 for k in buckets}
    active_keys = sorted(buckets.keys())
    while len(picked_c) < color_budget and active_keys:
        next_keys = []
        for k in active_keys:
            p = ptr[k]
            arr_k = buckets[k]
            if p < len(arr_k):
                picked_c.append(int(arr_k[p]))
                ptr[k] = p + 1
                if p + 1 < len(arr_k):
                    next_keys.append(k)
                if len(picked_c) >= color_budget:
                    break
        active_keys = next_keys
    return np.sort(np.concatenate((g_keep, ng_keep, np.array(picked_c, dtype=int))))


# --------------------------------------------------------------------------- Stage 1-3 joint fit

def fit_native_stages(base: np.ndarray, st_srgb: np.ndarray, target_rgb: np.ndarray, st_lab: np.ndarray,
                      axis: np.ndarray, luma: np.ndarray, seed_recipe: dict,
                      train: np.ndarray, tune: np.ndarray, *,
                      style_profile: dict,
                      max_nfev: int = 180, initial_matrices=None,
                      seed_shear: bool = False, post_grid=None,
                      smoothness: str = "balanced"):
    """Jointly optimize 3x3 Matrix + 8 Chroma terms + 18 PCHIP monotonic Gamma knots."""
    base_tr = base[train]
    target_lab_tr = E.srgb_to_lab(target_rgb[train])
    weight_tr = _training_sample_weights(st_srgb[train], st_lab[train], style_profile)
    base_tu = base[tune]
    target_lab_tu = E.srgb_to_lab(target_rgb[tune])

    neutral_c = max(float(style_profile["neutral_c_p90"]), 0.7 * float(style_profile["neutral_c_max"]))
    mono_neutral = bool(style_profile["mono_neutral"])
    mono_tinted = bool(style_profile["mono_tinted"])
    has_black_lift = float(style_profile["black_lift_y"]) > 0.008
    max_end_tint = max(int(style_profile.get("black_tint_codes", 0)), int(style_profile.get("white_tint_codes", 0)))
    has_gray_tint = (neutral_c >= 1.6) or (max_end_tint >= 3) or mono_tinted
    strict_neutral_matrix = (smoothness != "legacy") and (neutral_c < 1.8) and (not has_gray_tint)
    row_eq_weight = 140.0 if strict_neutral_matrix else (4.5 if has_gray_tint else 18.0)

    stock = np.asarray(seed_recipe["gamma96"], dtype=np.float64) / 1023.0
    init_mat = np.asarray(seed_recipe["matrix"], dtype=np.float64).reshape(3, 3) / 1024.0
    seed_coef = P.daylight_coef8(seed_recipe)
    init_shear = seed_coef[:4] / 256.0
    init_gains = seed_coef[4:] / 128.0
    eye = np.eye(3)

    if mono_neutral:
        init_shear = np.zeros(4)
        init_gains = np.zeros(4)
        prior_mat = np.tile([0.28, 0.62, 0.10], (3, 1))
        prior_shear, prior_gains = np.zeros(4), np.zeros(4)
    elif mono_tinted:
        ratios = np.asarray(style_profile["tinted_luma_ratios"], dtype=np.float64)
        init_shear = np.zeros(4)
        init_gains = np.zeros(4)
        prior_mat = np.outer(ratios, [0.28, 0.62, 0.10])
        prior_shear, prior_gains = np.zeros(4), np.zeros(4)
    elif smoothness == "legacy":
        prior_mat, prior_shear, prior_gains = eye, np.zeros(4), np.ones(4)
    else:
        prior_mat, prior_shear, prior_gains = init_mat, init_shear, init_gains

    axis_full = np.r_[0.0, axis]
    dx_axis = np.diff(axis_full)
    dx_mid = np.sqrt(0.5 * (dx_axis[:-1] + dx_axis[1:]))
    stock_slopes = np.diff(np.r_[0.0, stock]) / dx_axis
    knot_x = axis[CONTROL_KNOTS]

    if mono_neutral:
        lower = np.r_[np.full(9, -3.50), np.full(4, -1e-6), np.full(4, 0.0), np.zeros(len(CONTROL_KNOTS))]
        upper = np.r_[np.full(9, 3.80), np.full(4, 1e-6), np.full(4, 1e-6), np.ones(len(CONTROL_KNOTS))]
    else:
        lower = np.r_[np.full(9, -1.35), np.full(4, -1.0), np.full(4, 0.0), np.zeros(len(CONTROL_KNOTS))]
        upper = np.r_[np.full(9, 2.35), np.full(4, 255.0 / 256.0), np.full(4, 255.0 / 128.0), np.ones(len(CONTROL_KNOTS))]

    def unpack(x):
        y = np.maximum.accumulate(x[17:])
        if smoothness == "legacy":
            curve = np.interp(axis, knot_x, y)
        else:
            curve = np.clip(PchipInterpolator(knot_x, y)(axis), 0.0, 1.0)
        return x[:9].reshape(3, 3), x[9:13], x[13:17], curve

    def forward_x(x, sample):
        mat, shear, gains, curve = unpack(x)
        lin = sample @ mat.T
        rgb = np.interp(np.maximum(lin, 0.0), axis_full, np.r_[0.0, curve])
        pred = P.apply_chroma_continuous(rgb, shear, gains, luma)
        if post_grid is not None:
            pred = post_grid(pred)
        return rgb, pred

    def objective(x):
        rgb, pred = forward_x(x, base_tr)
        mat, shear, gains, curve = unpack(x)
        color = ciede2000_error(pred, target_lab_tr) * weight_tr
        knots = x[17:]
        slope = np.diff(knots) / np.maximum(np.diff(stock[CONTROL_KNOTS]), 0.035)
        row_sums = mat.sum(axis=1)
        if smoothness == "legacy":
            tail_reg = 5.0 * (knots[-3:] - np.array([0.98, 1.0, 1.0]))
        else:
            # Step-normalized physical slope second difference relative to STOCK_GAMMA:
            # zero bias on STOCK_GAMMA and zero penalty across segment step-size transitions!
            curve_slopes = np.diff(np.r_[0.0, curve]) / dx_axis
            tail_reg = 0.035 * np.diff(curve_slopes - stock_slopes) * dx_mid
        # Shadow-toe continuity: keep knot[0] (x=8, ~input gray 4/255) proportional to knot[1] & align [0,8]/[8,16] slope
        # across BOTH Pass 1 and joint_polish so Stage 4's iy=0 plane carries pure-black lift without a near-black bump or 4->5 kink!
        toe_reg = (
            np.array([
                320.0 * np.maximum(knots[0] - (0.30 * knots[1] + 0.002), 0.0),
                65.0 * (curve[1] - 2.0 * curve[0]),
            ])
            if (has_black_lift and smoothness != "legacy")
            else np.zeros(2)
        )
        soft = np.r_[
            (3.5 if mono_tinted else 7.0) * (mat - prior_mat).ravel(),
            (1.8 if mono_tinted else 9.0) * (row_sums.mean() - 1.0),
            row_eq_weight * (row_sums - row_sums.mean()),
            8.0 * (shear - prior_shear),
            5.0 * (gains - prior_gains),
            110.0 * np.minimum(np.diff(knots), 0.0),
            2.5 * np.diff(slope),
            tail_reg,
            toe_reg,
            750.0 * np.minimum(rgb @ (luma / 64.0) - 0.002, 0.0),
        ]
        return np.r_[color, soft]

    outcomes = []
    diagnostics = []
    seeds = (init_mat, eye) if initial_matrices is None else initial_matrices
    for seed_item in seeds:
        if isinstance(seed_item, dict):
            mat_seed = np.asarray(seed_item["matrix"], dtype=np.float64).reshape(3, 3) / 1024.0
            sc_item = P.daylight_coef8(seed_item)
            sh_seed = np.zeros(4) if (mono_neutral or mono_tinted) else (sc_item[:4] / 256.0)
            gn_seed = np.zeros(4) if (mono_neutral or mono_tinted) else (sc_item[4:] / 128.0)
            kn_seed = (np.asarray(seed_item["gamma96"], dtype=np.float64) / 1023.0)[CONTROL_KNOTS]
        else:
            mat_seed = np.asarray(seed_item, dtype=np.float64).reshape(3, 3)
            sh_seed = np.zeros(4) if (mono_neutral or mono_tinted) else (init_shear if seed_shear else np.zeros(4))
            gn_seed = init_gains
            kn_seed = stock[CONTROL_KNOTS]
        init = np.clip(
            np.r_[mat_seed.ravel(), sh_seed, gn_seed, np.clip(kn_seed, 1e-5, 0.99999)],
            lower, upper,
        )
        res = least_squares(objective, init, bounds=(lower, upper), loss="soft_l1",
                            f_scale=2.5, max_nfev=max_nfev, ftol=1e-4)
        mat, shear, gains, curve = unpack(res.x)
        q_mat_2d = np.clip(np.rint(mat * 1024.0), -4096, 4096).astype(int)
        if strict_neutral_matrix:
            target_rsum = int(np.rint(q_mat_2d.sum(axis=1).mean()))
            for r_idx in range(3):
                diff_r = target_rsum - int(q_mat_2d[r_idx].sum())
                q_mat_2d[r_idx, r_idx] = int(np.clip(q_mat_2d[r_idx, r_idx] + diff_r, -4096, 4096))
        q_mat = q_mat_2d.ravel()
        q_shear = np.clip(np.rint(shear * 256.0), -256, 255).astype(int)
        q_gains = np.clip(np.rint(gains * 128.0), 0, 255).astype(int)
        q_coef = np.r_[q_shear, q_gains].astype(int)
        if mono_neutral:
            q_coef = np.zeros(8, dtype=int)
        q_gamma = np.maximum.accumulate(np.clip(np.rint(curve * 1023.0), 0, 1023).astype(int))
        # Evaluate quantized candidate directly on Still sub1 resampled hardware axis!
        q_gamma_sub1 = P.resample_gamma_g0s1(q_gamma)
        pred_tu = P.forward_four_stage(base_tu, q_mat, q_coef, q_gamma_sub1, axis=P.G0S1_GAMMA_AXIS, luma=luma)
        if post_grid is not None:
            pred_tu = post_grid(pred_tu)
        de_tu = ciede2000_error(pred_tu, target_lab_tu)
        q_score = float(de_tu.mean() + 0.12 * np.percentile(de_tu, 95))
        diagnostics.append({"nfev": int(res.nfev), "status": int(res.status),
                            "message": res.message, "quantized_tune_de00": round(float(de_tu.mean()), 4),
                            "quantized_tune_rank": round(q_score, 4)})
        outcomes.append((q_score, q_mat.tolist(), q_coef.tolist(), q_gamma.tolist()))

    _, best_mat, best_coef, best_gamma = min(outcomes, key=lambda row: row[0])
    return best_mat, best_coef, best_gamma, diagnostics


def _c_saturation_matrix_q10(mat_q10: list[int], sat: int) -> list[int]:
    """Exact C integer matrix saturation mixing matching module_fl4.c::build_color."""
    if sat == 0:
        return list(mat_q10)
    weights = (306, 601, 117)
    gain_m = 1024 + sat * 64
    out_m = [0] * 9
    for row in range(3):
        for col in range(3):
            acc = 0
            for k in range(3):
                mix = ((1024 - gain_m) * weights[k]) >> 10
                if row == k:
                    mix += gain_m
                acc += mix * int(mat_q10[k * 3 + col])
            out_m[row * 3 + col] = (acc + 512) >> 10
    return out_m


def _find_per_quadrant_carrier_gains(
    probe_c: np.ndarray,
    qm_c: list[int],
    qg1_seed: np.ndarray,
    luma: np.ndarray,
    *,
    z_target_max_256: float = 40.5,
) -> list[int] | None:
    """Compute 4 independent quadrant gains [g_cr+, g_cb-, g_cr-, g_cb+] maximizing Sat=0 2D chroma spread
    while keeping max(|z_cb|, |z_cr|)*256 <= z_target_max_256 (< 43.01) across ALL sliders -9..+9 on probe_c."""
    axis_s1 = P.G0S1_GAMMA_AXIS
    qm_9 = _c_saturation_matrix_q10(qm_c, 9)
    rgb_g0 = P.apply_gamma96(probe_c @ (np.asarray(qm_c, dtype=np.float64).reshape(3, 3).T / 1024.0), qg1_seed, axis=axis_s1)
    rgb_g9 = P.apply_gamma96(probe_c @ (np.asarray(qm_9, dtype=np.float64).reshape(3, 3).T / 1024.0), qg1_seed, axis=axis_s1)
    rg0, bg0 = rgb_g0[:, 0] - rgb_g0[:, 1], rgb_g0[:, 2] - rgb_g0[:, 1]
    rg9, bg9 = rgb_g9[:, 0] - rgb_g9[:, 1], rgb_g9[:, 2] - rgb_g9[:, 1]

    g4 = [0, 0, 0, 0]
    z_lim = (z_target_max_256 - 1.5) / 256.0
    for qi, (v0, v9, cidx) in enumerate([
        (np.maximum(rg0, 0.0), np.maximum(rg9, 0.0), 1),
        (np.maximum(-bg0, 0.0), np.maximum(-bg9, 0.0), 0),
        (np.maximum(-rg0, 0.0), np.maximum(-rg9, 0.0), 1),
        (np.maximum(bg0, 0.0), np.maximum(bg9, 0.0), 0),
    ]):
        a_c = float(np.atleast_1d(P.CHROMA_COMPAND_A)[cidx])
        k_c = float(np.atleast_1d(P.CHROMA_COMPAND_K)[cidx])
        ycc_lim = a_c / k_c * np.expm1(k_c * z_lim)
        mx0, mx9 = float(v0.max()), float(v9.max())
        g0_cap = int(np.floor(128.0 * ycc_lim / max(mx0, 1e-4)))
        g9_cap = int(np.floor(128.0 * ycc_lim / max(mx9, 1e-4)))
        best_g = 0
        for gt in range(min(96, g0_cap), 1, -1):
            g_at_9 = min(255, (gt * (1024 + 9 * 48) + 512) >> 10)
            if g_at_9 <= g9_cap:
                best_g = gt
                break
        if best_g < 2:
            return None
        g4[qi] = best_g

    for _ in range(10):
        g4_9 = [min(255, (g * (1024 + 9 * 48) + 512) >> 10) for g in g4]
        p0 = P.forward_four_stage(probe_c, qm_c, [0, 0, 0, 0, *g4], qg1_seed, axis=axis_s1, luma=luma)
        p9 = P.forward_four_stage(probe_c, qm_9, [0, 0, 0, 0, *g4_9], qg1_seed, axis=axis_s1, luma=luma)
        z0 = np.abs(P.compress_ycc(p0 @ P.M_RGB2YCC.T)[:, 1:]) * 256.0
        z9 = np.abs(P.compress_ycc(p9 @ P.M_RGB2YCC.T)[:, 1:]) * 256.0
        if float(max(z0.max(), z9.max())) <= z_target_max_256:
            return g4
        g4 = [max(2, int(g * 0.90)) for g in g4]
    return None


def fit_monochrome_stages(
    base_linear: np.ndarray,
    st_srgb: np.ndarray,
    target_srgb: np.ndarray,
    st_lab: np.ndarray,
    luma: np.ndarray,
    train_native: np.ndarray,
    train_full: np.ndarray,
    tune: np.ndarray,
    *,
    style_profile: dict,
    calib: dict | None = None,
    st_grid_ref: np.ndarray | None = None,
    no_grid: bool = False,
    grid_model: str = P.DEFAULT_GRID_MODEL,
    max_nfev: int = 160,
    refine_maxiter: int = 45,
) -> tuple[list[int], list[int], list[int], np.ndarray, list[dict]]:
    """Dedicated monochrome & color-filter B&W solver (Tied3 + 3NeuronReLU + Per-Quadrant 3D Hue-Luma Carrier)."""
    axis_s1 = P.G0S1_GAMMA_AXIS
    axis_full = np.r_[0.0, axis_s1]
    stock_s1 = P.STOCK_GAMMA_SUB1.astype(np.float64) / 1023.0
    dx_axis = np.diff(axis_full)
    dx_mid = np.sqrt(0.5 * (dx_axis[:-1] + dx_axis[1:]))
    stock_slopes = np.diff(np.r_[0.0, stock_s1]) / dx_axis
    knot_x = axis_s1[CONTROL_KNOTS]
    sub0_x = P.DEFAULT_GAMMA_AXIS

    b_tr = base_linear[train_native]
    st_tr = st_srgb[train_native]
    t_tr = target_srgb[train_native]
    t_lab_tr = E.srgb_to_lab(t_tr)
    t_lab_tu = E.srgb_to_lab(target_srgb[tune])
    w_tr = balanced_weights(st_lab[train_native])

    ptp_tr = np.ptp(st_tr, axis=1)
    is_gray_tr = ptp_tr < 0.015
    is_green_tr = (st_tr[:, 1] - np.maximum(st_tr[:, 0], st_tr[:, 2])) > 0.22
    is_blue_cyan_tr = (st_tr[:, 2] - st_tr[:, 0]) > 0.22
    is_pastel_bv_tr = (ptp_tr >= 0.04) & (ptp_tr <= 0.26) & (st_tr[:, 2] > np.maximum(st_tr[:, 0], st_tr[:, 1]))
    w_tr_m = w_tr.copy()
    w_tr_m = np.where(is_green_tr | is_blue_cyan_tr, w_tr_m * 1.45, w_tr_m)
    w_tr_m = np.where(is_pastel_bv_tr, w_tr_m * 1.65, w_tr_m)
    w_tr_m = np.where(is_gray_tr, w_tr * 4.5, w_tr_m)

    st_tu = st_srgb[tune]
    is_gray_tu = np.ptp(st_tu, axis=1) < 0.02
    hue_tu = np.arctan2(st_lab[tune, 2], st_lab[tune, 1])
    chr_tu = np.hypot(st_lab[tune, 1], st_lab[tune, 2])
    hue_sectors_tu = [
        (chr_tu >= 12.0) & (hue_tu >= -np.pi + k * (np.pi / 3.0)) & (hue_tu < -np.pi + (k + 1) * (np.pi / 3.0))
        for k in range(6)
    ]

    def _tune_rank(dtu: np.ndarray, d2v: float = 0.0) -> float:
        gtu = float(np.percentile(dtu[is_gray_tu], 95)) if np.any(is_gray_tu) else 0.0
        sec_p95s = [float(np.percentile(dtu[m], 95)) for m in hue_sectors_tu if int(np.sum(m)) >= 8]
        worst_sec = max(sec_p95s) if sec_p95s else float(np.percentile(dtu, 95))
        return float(
            dtu.mean()
            + 0.22 * np.percentile(dtu, 95)
            + 0.06 * np.percentile(dtu, 99)
            + 0.08 * worst_sec
            + 0.14 * gtu
            + 0.010 * d2v
        )

    lift_y = float(style_profile["black_lift_y"])
    matte_grid = None if no_grid else build_matte_lift_seed_grid(style_profile)

    def _sub1_to_sub0_int(curve_s1: np.ndarray) -> np.ndarray:
        c0 = np.interp(sub0_x, axis_s1, curve_s1)
        return np.maximum.accumulate(np.clip(np.rint(c0 * 1023.0), 0, 1023).astype(int))

    # --- Family A: Tied-Row 3-weight [wR, wG, wB] (0 chroma across all sliders, full negative filter weights)
    lo_a = np.r_[np.full(3, -3.5), np.zeros(len(CONTROL_KNOTS))]
    hi_a = np.r_[np.full(3, 3.8), np.ones(len(CONTROL_KNOTS))]

    def _obj_a(x: np.ndarray) -> np.ndarray:
        w3 = x[:3]
        yk = np.maximum.accumulate(x[3:])
        curve = np.clip(PchipInterpolator(knot_x, yk)(axis_s1), 0.0, 1.0)
        y_out = np.interp(np.maximum(b_tr @ w3, 0.0), axis_full, np.r_[0.0, curve])
        if lift_y > 0.008 and not no_grid:
            y_out = np.clip(y_out + lift_y * np.maximum(0.0, 1.0 - y_out), 0.0, 1.0)
        pred = np.repeat(y_out[:, None], 3, axis=1)
        de = ciede2000_error(pred, t_lab_tr)
        slope = np.diff(yk) / np.maximum(np.diff(stock_s1[CONTROL_KNOTS]), 0.035)
        c_slopes = np.diff(np.r_[0.0, curve]) / dx_axis
        return np.r_[
            de * w_tr_m * (1.0 + 0.40 * np.minimum(de / 5.0, 3.0)),
            0.35 * (w3 - np.array([0.28, 0.62, 0.10])),
            1.0 * (w3.sum() - 1.0),
            110.0 * np.minimum(np.diff(x[3:]), 0.0),
            1.6 * np.diff(slope),
            0.025 * np.diff(c_slopes - stock_slopes) * dx_mid,
        ]

    zero_grid = np.zeros((405, 3), dtype=int)
    base_grid_0 = matte_grid.copy() if matte_grid is not None else zero_grid.copy()
    diag_list: list[dict] = []
    candidates: list[tuple[float, str, list[int], list[int], list[int], np.ndarray]] = []

    best_tied = None
    for sw in ([0.28, 0.62, 0.10], [0.65, 0.75, -0.40], [0.85, 1.05, -0.90],
               [1.65, 0.10, -0.75], [0.95, 0.25, -0.20], [0.15, 0.85, 0.00], [0.42, 0.33, 0.25]):
        x0 = np.clip(np.r_[sw, np.clip(stock_s1[CONTROL_KNOTS], 1e-4, 0.9999)], lo_a, hi_a)
        res = least_squares(_obj_a, x0, bounds=(lo_a, hi_a), loss="linear", max_nfev=max_nfev, ftol=1e-4)
        w3 = res.x[:3]
        c1 = np.clip(PchipInterpolator(knot_x, np.maximum.accumulate(res.x[3:]))(axis_s1), 0.0, 1.0)
        qw = np.clip(np.rint(w3 * 1024.0), -4096, 4096).astype(int)
        qm = np.tile(qw, (3, 1)).ravel().tolist()
        qg0 = _sub1_to_sub0_int(c1)
        qg1 = P.resample_gamma_g0s1(qg0)
        ptu = P.forward_four_stage(base_linear[tune], qm, [0] * 8, qg1,
                                   grid_405x3=(base_grid_0 if np.any(base_grid_0) else None),
                                   axis=axis_s1, luma=luma, grid_model=grid_model)
        sc = _tune_rank(ciede2000_error(ptu, t_lab_tu))
        diag_list.append({"family": "Tied3", "nfev": int(res.nfev), "tune_rank": round(sc, 4)})
        candidates.append((sc, "Tied3", qm, [0] * 8, qg0.tolist(), base_grid_0.copy()))
        if best_tied is None or sc < best_tied[0]:
            best_tied = (sc, w3, qm, qg0, qg1)

    # --- Family B: 3-Neuron Equal-Rowsum ReLU Matrix (0 chroma across ALL -9..+9 sliders, hardware-verified Gamma(max(x,0)))
    lo_b = np.r_[0.35, np.full(6, -2.8), np.zeros(len(CONTROL_KNOTS))]
    hi_b = np.r_[2.15, np.full(6, 3.1), np.ones(len(CONTROL_KNOTS))]

    def _unpack_b(x: np.ndarray):
        s = x[0]
        m = np.array([
            [x[1], x[2], s - x[1] - x[2]],
            [x[3], x[4], s - x[3] - x[4]],
            [x[5], x[6], s - x[5] - x[6]],
        ])
        yk = np.maximum.accumulate(x[7:])
        curve = np.clip(PchipInterpolator(knot_x, yk)(axis_s1), 0.0, 1.0)
        return m, yk, curve

    def _make_obj_b(neg_weight: float):
        def _obj_b(x: np.ndarray) -> np.ndarray:
            m, yk, curve = _unpack_b(x)
            lin3 = b_tr @ m.T
            rgb_g = np.interp(np.maximum(lin3, 0.0), axis_full, np.r_[0.0, curve])
            y_out = rgb_g @ (luma / 64.0)
            if lift_y > 0.008 and not no_grid:
                y_out = np.clip(y_out + lift_y * np.maximum(0.0, 1.0 - y_out), 0.0, 1.0)
            pred = np.repeat(y_out[:, None], 3, axis=1)
            de = ciede2000_error(pred, t_lab_tr)
            slope = np.diff(yk) / np.maximum(np.diff(stock_s1[CONTROL_KNOTS]), 0.035)
            c_slopes = np.diff(np.r_[0.0, curve]) / dx_axis
            parts = [
                de * w_tr_m * (1.0 + 0.45 * np.minimum(de / 5.0, 3.5)),
                0.25 * (m - np.tile([0.28, 0.62, 0.10], (3, 1))).ravel(),
                np.array([1.0 * (x[0] - 1.0)]),
                110.0 * np.minimum(np.diff(x[7:]), 0.0),
                1.6 * np.diff(slope),
                0.025 * np.diff(c_slopes - stock_slopes) * dx_mid,
            ]
            if neg_weight > 0.0:
                parts.append(neg_weight * np.minimum(lin3, 0.0).ravel())
            return np.concatenate(parts)
        return _obj_b

    b_seeds = [
        (500.0, [1.0, 0.80, 0.15, 0.10, 0.85, 0.10, 0.15]),
        (500.0, [1.0, 0.28, 0.62, 0.28, 0.62, 0.28, 0.62]),
        (0.0,   [1.0, 1.15, 0.20, 0.20, 1.05, 0.55, 0.55]),
        (0.0,   [1.0, 0.95, 0.65, 0.65, 0.85, 0.35, 0.45]),
        (0.0,   [1.0, 1.85, -0.10, 0.70, 0.95, 0.35, 0.45]),
        (0.0,   [1.0, 1.30, 0.40, 0.40, 1.10, 0.30, 0.35]),
    ]
    cal_mono = P.load_reference_calibration() if calib is None else calib
    lat9 = np.stack(np.meshgrid(*([np.linspace(0.0, 1.0, 9)] * 3), indexing="ij"), axis=-1).reshape(-1, 3)
    mid_base_all, mid_inv_diag = invert_st_to_base_linear(
        lat9, cal_mono["st_seed_matrix_q10"], P.DEFAULT_GAMMA_AXIS,
        st_coef8=cal_mono["st_seed_coef"], luma=luma, st_grid_405x3=st_grid_ref,
        return_diagnostics=True,
    )
    mid_ug = mid_inv_diag["unclipped_pre_grid"]
    mid_ok = (mid_ug.min(axis=1) >= 0.0) & (mid_ug.max(axis=1) <= 1.0) & (mid_inv_diag["roundtrip_max_err"] <= 1.5e-3)
    mid_probe_base = mid_base_all[mid_ok]

    def _eval_mono_intermediate_chroma(
        mat_q10: list[int], coef8: list[int], gamma_sub0: list[int], grid_arr: np.ndarray,
    ) -> tuple[float, float]:
        rec_tmp = {
            "matrix": list(mat_q10),
            "coef": list(coef8),
            "gamma96": list(gamma_sub0),
            "grid": grid_arr.tolist(),
            "grid_model": grid_model,
        }
        jumps: dict[int, float] = {}
        for sat_v in (-9, 0, 9):
            c_steps = np.empty((10, len(mid_probe_base)), dtype=np.float64)
            for s_v in range(1, 11):
                rgb_s = P.forward_recipe(
                    mid_probe_base, rec_tmp,
                    strength10=s_v, saturation=sat_v,
                    luma=luma, grid_model=grid_model, gamma_slot="still_sub1",
                )
                c_steps[s_v - 1] = np.ptp(rgb_s, axis=1) * 255.0
            jumps[sat_v] = float(np.max(np.maximum(0.0, np.diff(c_steps, axis=0))))
        return jumps[0], max(jumps[-9], jumps[9])

    best_relu = None
    best_pos_relu = None
    for neg_w, bs in b_seeds:
        x0 = np.clip(np.r_[bs, np.clip(stock_s1[CONTROL_KNOTS], 1e-4, 0.9999)], lo_b, hi_b)
        res = least_squares(_make_obj_b(neg_w), x0, bounds=(lo_b, hi_b), loss="linear", max_nfev=max_nfev, ftol=1e-4)
        m, _, c1 = _unpack_b(res.x)
        qm2 = np.clip(np.rint(m * 1024.0), -4096, 4096).astype(int)
        rs = int(np.rint(qm2.sum(axis=1).mean()))
        for ri in range(3):
            qm2[ri, 2] = int(np.clip(rs - qm2[ri, 0] - qm2[ri, 1], -4096, 4096))
        qm_list = qm2.ravel().tolist()
        qg0 = _sub1_to_sub0_int(c1)
        qg1 = P.resample_gamma_g0s1(qg0)
        p_tu = P.forward_four_stage(base_linear[tune], qm_list, [0] * 8, qg1,
                                    grid_405x3=(base_grid_0 if np.any(base_grid_0) else None),
                                    axis=axis_s1, luma=luma, grid_model=grid_model)
        sc = _tune_rank(ciede2000_error(p_tu, t_lab_tu))
        mj0, mj_ext = _eval_mono_intermediate_chroma(qm_list, [0] * 8, qg0.tolist(), base_grid_0)
        fam_name = "3NeuronPos" if neg_w > 0.0 else "3NeuronReLU"
        diag_list.append({
            "family": fam_name, "nfev": int(res.nfev), "tune_rank": round(sc, 4),
            "mid_jump_sat0": round(mj0, 2), "mid_jump_sat_ext": round(mj_ext, 2),
        })
        candidates.append((sc, fam_name, qm_list, [0] * 8, qg0.tolist(), base_grid_0.copy()))
        if best_relu is None or sc < best_relu[0]:
            best_relu = (sc, m, qm_list, qg0, qg1)
        if neg_w > 0.0 and (best_pos_relu is None or sc < best_pos_relu[0]):
            best_pos_relu = (sc, m, qm_list, qg0, qg1)

    # --- Family C: Per-Quadrant Balanced 3D Hue-Luma Carrier (r<=1 zero-chroma across ALL -9..+9 sliders on real ST [0,1]^3!)
    if (not no_grid) and grid_model == "nonlinear" and best_tied is not None:
        _, w3_best, _, qg0_best, qg1_best = best_tied
        cal_use = P.load_reference_calibration() if calib is None else calib
        lat21 = np.stack(np.meshgrid(*([np.linspace(0.0, 1.0, 21)] * 3), indexing="ij"), axis=-1).reshape(-1, 3)
        base_st_probe = invert_st_to_base_linear(
            lat21, cal_use["st_seed_matrix_q10"], P.DEFAULT_GAMMA_AXIS,
            st_coef8=cal_use["st_seed_coef"], luma=luma, st_grid_405x3=st_grid_ref,
        )
        probe_c = np.vstack([base_st_probe, base_linear[np.r_[train_full, tune]]])

        grid_c_tmpl = np.zeros((405, 3), dtype=int)
        for iy in range(5):
            for icb in range(9):
                for icr in range(9):
                    idx = iy * 81 + icb * 9 + icr
                    z_cb_n = ((icb - 4) / 8.0) / float(P.CHROMA_COMPAND_SCALE[0])
                    z_cr_n = ((icr - 4) / 8.0) / float(P.CHROMA_COMPAND_SCALE[1])
                    grid_c_tmpl[idx, 1] = int(np.clip(np.rint(-256.0 * z_cb_n), -64, 63))
                    grid_c_tmpl[idx, 2] = int(np.clip(np.rint(-256.0 * z_cr_n), -64, 63))

        carrier_unit = np.array([
            [1.0, -0.5, -0.5],
            [-0.4, 0.8, -0.4],
            [-0.5, -0.5, 1.0],
        ], dtype=np.float64)

        matrix_seeds: list[tuple[str, list[int], np.ndarray, np.ndarray]] = []
        for tag_s, w3_s, c_amp in [
            ("std_smooth", np.array([0.34, 0.54, 0.12]), 0.16),
            ("tied_gentle", w3_best, 0.15),
            ("tied_wide", w3_best, 0.28),
        ]:
            m_i = np.clip(np.rint((np.tile(w3_s, (3, 1)) + c_amp * carrier_unit) * 1024.0), -4096, 4096).astype(int)
            rsum_t = int(np.rint(w3_s.sum() * 1024.0))
            for ri in range(3):
                m_i[ri, ri] = int(np.clip(m_i[ri, ri] + (rsum_t - int(m_i[ri].sum())), -4096, 4096))
            matrix_seeds.append((tag_s, m_i.ravel().tolist(), qg0_best, qg1_best))

        if float(np.min(w3_best)) < -0.08:
            for tag_m, alpha_m, w_ref in [
                ("mid_mod", 0.50, np.array([0.34, 0.54, 0.12])),
                ("red_cyan_sep", 0.35, np.array([1.35, -0.05, -0.30])),
                ("red_pastel_sep", 0.0, np.array([1.60, -0.35, -0.25])),
            ]:
                w3_mid = alpha_m * w3_best + (1.0 - alpha_m) * w_ref
                m_i = np.clip(np.rint((np.tile(w3_mid, (3, 1)) + 0.16 * carrier_unit) * 1024.0), -4096, 4096).astype(int)
                rsum_t = int(np.rint(w3_mid.sum() * 1024.0))
                for ri in range(3):
                    m_i[ri, ri] = int(np.clip(m_i[ri, ri] + (rsum_t - int(m_i[ri].sum())), -4096, 4096))
                matrix_seeds.append((tag_m, m_i.ravel().tolist(), qg0_best, qg1_best))

        if best_pos_relu is not None:
            _, m_pr, qm_pr, qg0_pr, qg1_pr = best_pos_relu
            m_prc = np.clip(np.rint((m_pr + 0.14 * carrier_unit) * 1024.0), -4096, 4096).astype(int)
            rsum_pr = int(sum(qm_pr[:3]))
            for ri in range(3):
                m_prc[ri, ri] = int(np.clip(m_prc[ri, ri] + (rsum_pr - int(m_prc[ri].sum())), -4096, 4096))
            matrix_seeds.append(("pos_relu_carrier", m_prc.ravel().tolist(), qg0_pr, qg1_pr))

        if best_relu is not None:
            _, m_relu, qm_relu, qg0_relu, qg1_relu = best_relu
            m_rc = np.clip(np.rint((m_relu + 0.14 * carrier_unit) * 1024.0), -4096, 4096).astype(int)
            rsum_r = int(sum(qm_relu[:3]))
            for ri in range(3):
                m_rc[ri, ri] = int(np.clip(m_rc[ri, ri] + (rsum_r - int(m_rc[ri].sum())), -4096, 4096))
            matrix_seeds.append(("relu_carrier", m_rc.ravel().tolist(), qg0_relu, qg1_relu))

        rng_m = np.random.default_rng(7419)
        tr_g_idx = stratified_subsample_train(train_full, st_srgb, st_lab, rng_m, max_true_gray=512, max_near_gray=512, color_budget=14000)
        tgt_y_tr = target_srgb[tr_g_idx] @ np.array([0.299, 0.587, 0.114])
        t_lab_g = E.srgb_to_lab(target_srgb[tr_g_idx])
        smooth = P.build_curvature_405()
        s_gram = (smooth.T @ smooth).toarray()
        lift_codes = min(63, int(np.ceil(lift_y * 256.0)) + 8) if lift_y > 0.008 else 12
        ridge_y = np.full(405, 0.10)
        lim_y = np.full(405, 63, dtype=int)
        for iy in range(5):
            for icb in range(9):
                for icr in range(9):
                    idx = iy * 81 + icb * 9 + icr
                    if max(abs(icb - 4), abs(icr - 4)) == 0:
                        ridge_y[idx] = 0.20 if (iy == 0 and lift_y > 0.008) else 0.90
                        lim_y[idx] = lift_codes if iy == 0 else 12
        st_g = st_srgb[tr_g_idx]
        ptp_g = np.ptp(st_g, axis=1)
        w_g_base = balanced_weights(st_lab[tr_g_idx])
        w_grid = w_g_base.copy()
        w_grid = np.where((st_g[:, 1] - np.maximum(st_g[:, 0], st_g[:, 2])) > 0.22, w_grid * 1.45, w_grid)
        w_grid = np.where((st_g[:, 2] - st_g[:, 0]) > 0.22, w_grid * 1.45, w_grid)
        w_grid = np.where((ptp_g >= 0.04) & (ptp_g <= 0.26) & (st_g[:, 2] > np.maximum(st_g[:, 0], st_g[:, 1])), w_grid * 1.65, w_grid)
        w_grid = np.where(ptp_g < 0.015, w_g_base * 4.5, w_grid)

        best_cg = None
        for seed_tag, qm_c, qg0_seed, qg1_seed in matrix_seeds:
            g4 = _find_per_quadrant_carrier_gains(probe_c, qm_c, qg1_seed, luma, z_target_max_256=40.5)
            if g4 is None:
                continue
            qc_c = [0, 0, 0, 0, *g4]
            qm_c_sat9 = _c_saturation_matrix_q10(qm_c, 9)
            qc_c_sat9 = [0, 0, 0, 0, *[min(255, (g * (1024 + 9 * 48) + 512) >> 10) for g in g4]]

            pre_all = P.forward_four_stage(base_linear, qm_c, qc_c, qg1_seed, axis=axis_s1, luma=luma)
            pre_probe0 = P.forward_four_stage(probe_c, qm_c, qc_c, qg1_seed, axis=axis_s1, luma=luma)
            pre_probe9 = P.forward_four_stage(probe_c, qm_c_sat9, qc_c_sat9, qg1_seed, axis=axis_s1, luma=luma)
            ycc_all = pre_all @ P.M_RGB2YCC.T
            z_all = P.compress_ycc(ycc_all)
            design_tr = P.build_grid_design(z_all[tr_g_idx], grid_model="nonlinear")
            delta_y_tr = (tgt_y_tr - ycc_all[tr_g_idx, 0]) * 256.0

            for lam in (0.06, 0.14, 0.28):
                lhs = (design_tr.T @ design_tr.multiply((w_grid ** 2)[:, None])).toarray() + (lam ** 2) * s_gram + np.diag(ridge_y ** 2)
                rhs = design_tr.T @ (delta_y_tr * (w_grid ** 2))
                dy_sol = np.clip(np.rint(np.linalg.solve(lhs, rhs)), -lim_y, lim_y).astype(int)
                if refine_maxiter > 0:
                    def _obj_dy(dy_vec: np.ndarray):
                        y_pred = np.clip(ycc_all[tr_g_idx, 0] + (design_tr @ dy_vec) / 256.0, 0.0, 1.0)
                        de = ciede2000_error(np.repeat(y_pred[:, None], 3, axis=1), t_lab_g)
                        loss_s = 8.0 * (np.sqrt(1.0 + (de / 2.0) ** 2) - 1.0) + 0.12 * (de ** 2)
                        ch_y = smooth @ dy_vec
                        cost = float((w_grid ** 2) @ loss_s + 0.04 * (lam ** 2) * np.square(ch_y).sum() + 0.005 * np.sum((ridge_y * dy_vec) ** 2))
                        eps_y = 1.0 / 1024.0
                        de_p = ciede2000_error(np.repeat(np.clip(y_pred + eps_y, 0.0, 1.0)[:, None], 3, axis=1), t_lab_g)
                        de_m = ciede2000_error(np.repeat(np.clip(y_pred - eps_y, 0.0, 1.0)[:, None], 3, axis=1), t_lab_g)
                        ls_p = 8.0 * (np.sqrt(1.0 + (de_p / 2.0) ** 2) - 1.0) + 0.12 * (de_p ** 2)
                        ls_m = 8.0 * (np.sqrt(1.0 + (de_m / 2.0) ** 2) - 1.0) + 0.12 * (de_m ** 2)
                        g_yp = (ls_p - ls_m) * (w_grid ** 2) / (2.0 * eps_y)
                        grad = (design_tr.T @ g_yp) / 256.0 + 0.08 * (lam ** 2) * (smooth.T @ ch_y) + 0.01 * (ridge_y ** 2) * dy_vec
                        return cost, grad

                    res_dy = minimize(_obj_dy, dy_sol.astype(np.float64), jac=True, method="L-BFGS-B",
                                      bounds=list(zip(-lim_y, lim_y)), options={"maxiter": min(refine_maxiter, 50), "ftol": 1e-7})
                    dy_sol = np.clip(np.rint(res_dy.x), -lim_y, lim_y).astype(int)

                cand_g = grid_c_tmpl.copy()
                cand_g[:, 0] = dy_sol
                out_p0 = P.apply_grid(pre_probe0, cand_g, grid_model="nonlinear")
                out_p9 = P.apply_grid(pre_probe9, cand_g, grid_model="nonlinear")
                max_c0 = float(np.max(np.ptp(out_p0, axis=1)) * 255.0)
                max_c9 = float(np.max(np.ptp(out_p9, axis=1)) * 255.0)
                if max(max_c0, max_c9) > 0.28:
                    continue
                mj0, mj_ext = _eval_mono_intermediate_chroma(qm_c, qc_c, qg0_seed.tolist(), cand_g)
                if mj0 > 6.0 or mj_ext > 25.0:
                    continue
                ptu = P.apply_grid(pre_all[tune], cand_g, grid_model="nonlinear")
                dtu = ciede2000_error(ptu, t_lab_tu)
                d2v = P.grid_smoothness_metrics(cand_g)["d2_mean"]
                sc = _tune_rank(dtu, d2v=d2v)
                if best_cg is None or sc < best_cg[0]:
                    best_cg = (sc, seed_tag, qm_c, qc_c, qg0_seed.tolist(), cand_g, max_c0, max_c9, g4, mj0, mj_ext)

        if best_cg is not None:
            sc_c, stag, qm_win, qc_win, qg0_win, cg_win, mc0, mc9, g4_win, mj0_w, mj_ext_w = best_cg
            diag_list.append({
                "family": f"Carrier3D({stag})", "gains4": g4_win, "tune_rank": round(sc_c, 4),
                "max_chroma_sat0_255": round(mc0, 3), "max_chroma_sat9_255": round(mc9, 3),
                "mid_jump_sat0": round(mj0_w, 2), "mid_jump_sat_ext": round(mj_ext_w, 2),
            })
            candidates.append((sc_c, f"Carrier3D({stag})", qm_win, qc_win, qg0_win, cg_win))

    gated_candidates = []
    for cand_row in candidates:
        sc_k, tag_k, m_k, c_k, g0_k, gr_k = cand_row
        mj0_k, mj_ext_k = _eval_mono_intermediate_chroma(m_k, c_k, g0_k, gr_k)
        if mj0_k <= 6.0 and mj_ext_k <= 25.0:
            gated_candidates.append((sc_k, tag_k, m_k, c_k, g0_k, gr_k, mj0_k, mj_ext_k))
    if gated_candidates:
        _, win_tag, win_mat, win_coef, win_gamma, win_grid, win_mj0, win_mje = min(gated_candidates, key=lambda row: row[0])
        diag_list.append({
            "selected_monochrome_family": win_tag,
            "selected_mid_jump_sat0": round(win_mj0, 2),
            "selected_mid_jump_sat_ext": round(win_mje, 2),
        })
    else:
        raise RuntimeError(
            "no monochrome candidate satisfied intermediate-strength chroma gate "
            "(strict sat=0 <= 6.0 and sat=+-9 <= 25.0)"
        )
    return win_mat, win_coef, win_gamma, win_grid, diag_list


def enforce_post_grid_gray_monotonicity(
    intrinsic_pre_gray256: np.ndarray,
    pre_tune: np.ndarray,
    target_tune_lab: np.ndarray,
    grid: np.ndarray,
    *,
    limits: np.ndarray,
    grid_model: str = P.DEFAULT_GRID_MODEL,
) -> tuple[np.ndarray, int]:
    """Eliminate post-grid Still-sub1 neutral-ramp Y' micro-inversions using ZERO target labels for ramp detection."""
    luma_w = np.array([0.299, 0.587, 0.114], dtype=np.float64)
    cur_grid = grid.copy()

    def _ramp_neg_loss(g_cand: np.ndarray) -> tuple[int, float]:
        rgb_r = P.apply_grid(intrinsic_pre_gray256, g_cand, grid_model=grid_model)
        y_r = (rgb_r @ luma_w) * 255.0
        dy = np.diff(y_r)
        neg = dy[dy < -1e-9]
        return int(len(neg)), float(-np.sum(neg)) if len(neg) else 0.0

    neg_cnt, neg_sum = _ramp_neg_loss(cur_grid)
    if neg_cnt == 0:
        return cur_grid, 0

    ycc_r = intrinsic_pre_gray256 @ P.M_RGB2YCC.T
    z_r = P.compress_ycc(ycc_r) if grid_model == "nonlinear" else ycc_r
    design_r = P.build_grid_design(z_r, grid_model=grid_model).tocsr()
    base_tu_mean = float(ciede2000_error(P.apply_grid(pre_tune, cur_grid, grid_model=grid_model), target_tune_lab).mean())

    repaired_steps = 0
    for _ in range(24):
        rgb_r = P.apply_grid(intrinsic_pre_gray256, cur_grid, grid_model=grid_model)
        dy = np.diff((rgb_r @ luma_w) * 255.0)
        bad_k = np.flatnonzero(dy < -1e-9)
        if len(bad_k) == 0:
            break
        # Collect grid nodes influencing the worst inverted step (k -> k+1)
        k0 = int(bad_k[int(np.argmin(dy[bad_k]))])
        cand_nodes = np.unique(np.r_[design_r.getrow(k0).indices, design_r.getrow(k0 + 1).indices])
        best_move = None
        for node in cand_nodes:
            for ch in (0, 1, 2):
                orig_v = int(cur_grid[node, ch])
                for delta_v in (-1, 1):
                    nv = orig_v + delta_v
                    if nv < -int(limits[node, ch]) or nv > int(limits[node, ch]):
                        continue
                    cur_grid[node, ch] = nv
                    nc, ns = _ramp_neg_loss(cur_grid)
                    if (ns < neg_sum - 1e-6) or (nc < neg_cnt and ns <= neg_sum + 1e-6):
                        tu_m = float(ciede2000_error(P.apply_grid(pre_tune, cur_grid, grid_model=grid_model), target_tune_lab).mean())
                        if tu_m <= base_tu_mean + 0.06:
                            key = (nc, ns, tu_m)
                            if best_move is None or key < best_move[0]:
                                best_move = (key, int(node), int(ch), int(nv), nc, ns)
                cur_grid[node, ch] = orig_v
        if best_move is None:
            break
        _, b_node, b_ch, b_nv, neg_cnt, neg_sum = best_move
        cur_grid[b_node, b_ch] = b_nv
        repaired_steps += 1
        if neg_cnt == 0:
            break
    return cur_grid, repaired_steps


# --------------------------------------------------------------------------- Stage 4 grid fit + refine

def _smoothness_profile(smoothness: str):
    if smoothness == "high":
        return (0.40, 0.65, 1.00, 1.40), (0.085, 0.18, 0.35), 0.050
    if smoothness == "legacy":
        return (0.12, 0.22, 0.34, 0.49), (0.014, 0.050), 0.0
    if smoothness == "balanced":
        return (0.22, 0.36, 0.55, 0.80), (0.035, 0.085, 0.16), 0.025
    raise ValueError(f"unsupported smoothness profile: {smoothness!r}")


def fit_grid_irls(pre_rgb: np.ndarray, st_srgb: np.ndarray, target_rgb: np.ndarray, st_lab: np.ndarray,
                  train: np.ndarray, tune: np.ndarray, *,
                  priors: tuple[np.ndarray, np.ndarray, np.ndarray],
                  style_profile: dict,
                  grid_model: str = P.DEFAULT_GRID_MODEL,
                  smoothness: str = "balanced"):
    """Multi-round IRLS 5x9x9 residual grid fit using frozen `train`-derived priors."""
    a, b, c = pre_rgb[train], target_rgb[train], st_lab[train]
    a_ycc = a @ P.M_RGB2YCC.T
    b_ycc = b @ P.M_RGB2YCC.T
    z_a = P.compress_ycc(a_ycc) if grid_model == "nonlinear" else a_ycc
    z_b = P.compress_ycc(b_ycc) if grid_model == "nonlinear" else b_ycc
    design = P.build_grid_design(z_a, grid_model=grid_model)
    smooth = P.build_curvature_405()
    smooth_gram = (smooth.T @ smooth).toarray()
    delta = (z_b - z_a) * 256.0
    b_lab = E.srgb_to_lab(b)
    base_weight = _training_sample_weights(st_srgb[train], c, style_profile)

    irls_ridge, _, limits = priors
    irls_ridge_2d = np.broadcast_to(irls_ridge, (405, 3))

    irls_lams, _, d2_penalty = _smoothness_profile(smoothness)
    tune_lab = E.srgb_to_lab(target_rgb[tune])
    best = None
    for lam in irls_lams:
        robust = np.ones(len(a))
        for _ in range(3):
            weights = (base_weight ** 2) * robust
            lhs_base = (design.T @ design.multiply(weights[:, None])).toarray() + (lam ** 2) * smooth_gram
            rhs = design.T @ (delta * weights[:, None])
            grid = np.empty((405, 3), dtype=int)
            for ch in range(3):
                lhs_ch = lhs_base + np.diag(irls_ridge_2d[:, ch] ** 2)
                sol_ch = np.linalg.solve(lhs_ch, rhs[:, ch])
                grid[:, ch] = np.clip(np.rint(sol_ch), -limits[:, ch], limits[:, ch]).astype(int)
            d = ciede2000_error(P.apply_grid(a, grid, grid_model=grid_model), b_lab)
            robust = np.minimum(1.0, 3.0 / np.maximum(d, 1e-6))
        d_tu = ciede2000_error(P.apply_grid(pre_rgb[tune], grid, grid_model=grid_model), tune_lab)
        d2_val = P.grid_smoothness_metrics(grid)["d2_raw"]
        score = float(d_tu.mean() + 0.12 * np.percentile(d_tu, 95) + d2_penalty * d2_val)
        if best is None or score < best[0]:
            best = (score, lam, grid)
    return best[1], best[2]


def refine_grid_de00(pre_rgb: np.ndarray, st_srgb: np.ndarray, target_rgb: np.ndarray, st_lab: np.ndarray,
                     train: np.ndarray, tune: np.ndarray, initial_grid: np.ndarray, *,
                     priors: tuple[np.ndarray, np.ndarray, np.ndarray],
                     style_profile: dict,
                     maxiter: int = 50, grid_model: str = P.DEFAULT_GRID_MODEL,
                     smoothness: str = "balanced"):
    """Refine quantized 5x9x9 grid against regularized Huber-CIEDE2000 via L-BFGS-B."""
    src, dst = pre_rgb[train], target_rgb[train]
    target_lab = E.srgb_to_lab(dst)
    tune_lab = E.srgb_to_lab(target_rgb[tune])
    src_ycc = src @ P.M_RGB2YCC.T
    z = P.compress_ycc(src_ycc) if grid_model == "nonlinear" else src_ycc
    design = P.build_grid_design(z, grid_model=grid_model)
    base_weights = _training_sample_weights(st_srgb[train], st_lab[train], style_profile) ** 2
    roughness = P.build_curvature_405()

    _, ref_ridge, limits = priors
    ref_ridge_2d = np.broadcast_to(ref_ridge, (405, 3))
    step = 1.0 / 1024.0
    tau = 3.0

    _, refine_strengths, d2_penalty = _smoothness_profile(smoothness)

    def sample_loss(rgb):
        de = ciede2000_error(rgb, target_lab)
        return 2.0 * (tau ** 2) * (np.sqrt(1.0 + (de / tau) ** 2) - 1.0)

    def eval_tune(grid):
        d = ciede2000_error(P.apply_grid(pre_rgb[tune], grid, grid_model=grid_model), tune_lab)
        d2_val = P.grid_smoothness_metrics(grid)["d2_raw"]
        return float(d.mean() + 0.12 * np.percentile(d, 95) + d2_penalty * d2_val)

    best_grid = initial_grid.copy()
    best_score = eval_tune(best_grid)
    trials = []
    for strength in refine_strengths:
        def objective(flat):
            values = flat.reshape(405, 3)
            shifted = z + (design @ values) / 256.0
            out_ycc = P.expand_ycc(shifted) if grid_model == "nonlinear" else shifted
            rgb = out_ycc @ P.M_YCC2RGB.T
            change = roughness @ values
            cost = float(base_weights @ sample_loss(rgb) + strength * np.square(change).sum()
                         + np.sum(ref_ridge_2d * (values ** 2)))
            grad_rgb = np.empty_like(rgb)
            for ch in range(3):
                rgb[:, ch] += step
                plus = sample_loss(rgb)
                rgb[:, ch] -= 2.0 * step
                minus = sample_loss(rgb)
                rgb[:, ch] += step
                grad_rgb[:, ch] = (plus - minus) * base_weights / (2.0 * step)
            grad_ycc = grad_rgb @ P.M_YCC2RGB
            grad_shifted = grad_ycc * P.expand_ycc_deriv(shifted) if grid_model == "nonlinear" else grad_ycc
            grad = (design.T @ grad_shifted) / 256.0 + 2.0 * strength * (roughness.T @ change)
            grad += 2.0 * ref_ridge_2d * values
            return cost, grad.ravel()

        res = minimize(
            objective,
            np.clip(initial_grid, -limits, limits).astype(np.float64).ravel(),
            jac=True,
            method="L-BFGS-B",
            bounds=list(zip(-limits.ravel(), limits.ravel())),
            options={"maxiter": maxiter, "ftol": 1e-7, "maxls": 12},
        )
        cand = np.rint(res.x.reshape(405, 3)).astype(int)
        score = eval_tune(cand)
        trials.append({
            "smoothing": strength,
            "iterations": int(res.nit),
            "tune_score": score,
            "d2_mean": P.grid_smoothness_metrics(cand)["d2_mean"],
        })
        if score < best_score:
            best_score, best_grid = score, cand
    return best_grid, best_score, trials


def polish_grid_quantized(pre_rgb: np.ndarray, target_rgb: np.ndarray,
                          tune: np.ndarray, grid: np.ndarray, *,
                          priors: tuple[np.ndarray, np.ndarray, np.ndarray],
                          grid_model: str = P.DEFAULT_GRID_MODEL,
                          max_nodes: int = 32) -> tuple[np.ndarray, int]:
    """Post-quantization +/-1 integer coordinate polish within frozen bounds using raw unrounded d2.

    Uses the exact 129-point firmware chroma companding LUT ('lut129') when
    grid_model == 'nonlinear' so final quantized nodes eliminate the ~0.4-0.8 LSB
    analytic approximation residual.
    """
    _, _, limits = priors
    eval_model = "lut129" if grid_model == "nonlinear" else grid_model

    src_tu = pre_rgb[tune]
    tune_lab = E.srgb_to_lab(target_rgb[tune])
    ycc_tu = src_tu @ P.M_RGB2YCC.T
    if eval_model == "lut129":
        z_tu = P.compress_ycc_lut129(ycc_tu)
    elif eval_model == "nonlinear":
        z_tu = P.compress_ycc(ycc_tu)
    else:
        z_tu = ycc_tu
    design_tu = P.build_grid_design(z_tu, grid_model=eval_model).tocsc()

    cur_grid = grid.copy()
    cur_pred = P.apply_grid(src_tu, cur_grid, grid_model=eval_model)
    cur_de = ciede2000_error(cur_pred, tune_lab)
    cur_d2 = P.grid_smoothness_metrics(cur_grid)["d2_raw"]

    node_impact = np.asarray(design_tu.T @ cur_de).ravel()
    top_nodes = np.argsort(node_impact)[::-1][:max_nodes]

    accepted = 0
    for node in top_nodes:
        if node_impact[node] <= 1e-6:
            break
        col = design_tu.getcol(int(node))
        rows = col.indices
        if len(rows) == 0:
            continue
        sub_src = src_tu[rows]
        sub_lab = tune_lab[rows]
        base_sub_sum = float(cur_de[rows].sum())
        for ch in range(3):
            orig_val = int(cur_grid[node, ch])
            best_delta = 0
            best_sub_sum = base_sub_sum
            best_d2 = cur_d2
            for step_v in (-1, 1):
                nv = orig_val + step_v
                if nv < -limits[node, ch] or nv > limits[node, ch]:
                    continue
                cur_grid[node, ch] = nv
                cand_d2 = P.grid_smoothness_metrics(cur_grid)["d2_raw"]
                if cand_d2 > cur_d2 + 1e-9:
                    continue
                sub_de = ciede2000_error(P.apply_grid(sub_src, cur_grid, grid_model=eval_model), sub_lab)
                sub_sum = float(sub_de.sum())
                if sub_sum + 1e-4 < best_sub_sum:
                    best_sub_sum = sub_sum
                    best_delta = step_v
                    best_d2 = cand_d2
            cur_grid[node, ch] = orig_val + best_delta
            if best_delta != 0:
                cur_de[rows] = ciede2000_error(P.apply_grid(sub_src, cur_grid, grid_model=eval_model), sub_lab)
                base_sub_sum = best_sub_sum
                cur_d2 = best_d2
                accepted += 1
    return cur_grid, accepted


# --------------------------------------------------------------------------- End-to-end orchestrator

def fit_tungsten_chroma_endpoint(base_3200k: np.ndarray, target_3200k: np.ndarray,
                                 st_lab_3200k: np.ndarray, mat_q10, gamma96,
                                 grid_405x3: np.ndarray | None, eff_daylight: list[int],
                                 st_d1, axis: np.ndarray, luma: np.ndarray,
                                 train: np.ndarray, tune: np.ndarray, *,
                                 anchor_w1_q10: int = P.DAYLIGHT_W1_Q10,
                                 grid_model: str = P.DEFAULT_GRID_MODEL) -> tuple[list[int], dict]:
    """Fit the 3200K tungsten chroma endpoint P0 against a dual-illuminant DCP at 3200K (Stages 1,2,4 locked)."""
    lo = np.array([-256, -256, -256, -256, 0, 0, 0, 0], dtype=int)
    hi = np.full(8, 255, dtype=int)
    st_shift = (np.asarray(st_d1, dtype=int) * int(anchor_w1_q10)) >> 10
    p0_prior_q = np.clip(np.asarray(eff_daylight, dtype=int) - st_shift, lo, hi)
    prior_shear = p0_prior_q[:4].astype(np.float64) / 256.0
    prior_gains = p0_prior_q[4:].astype(np.float64) / 128.0

    rng = np.random.default_rng(3200)
    sub = rng.choice(train, min(len(train), 1500), replace=False) if len(train) > 1500 else train
    mat_f = np.asarray(mat_q10, dtype=np.float64).reshape(3, 3) / 1024.0
    post_gamma_tr = P.apply_gamma96(base_3200k[sub] @ mat_f.T, gamma96, axis)
    post_gamma_tu = P.apply_gamma96(base_3200k[tune] @ mat_f.T, gamma96, axis)
    target_lab_tr = E.srgb_to_lab(target_3200k[sub])
    target_lab_tu = E.srgb_to_lab(target_3200k[tune])
    w_tr = balanced_weights(st_lab_3200k[sub])
    has_grid = grid_405x3 is not None and bool(np.any(grid_405x3 != 0))
    grid_fn = P.interpolate_grid(grid_405x3, grid_model=grid_model) if has_grid else None

    def eval_q(c8):
        pred = P.apply_chroma_quantized(post_gamma_tu, c8, luma)
        if has_grid:
            pred = P.apply_grid(pred, grid_405x3, grid_model=grid_model)
        return float(ciede2000_error(pred, target_lab_tu).mean())

    prior_tu = eval_q(p0_prior_q)
    lower = np.r_[np.full(4, -1.0), np.full(4, 0.0)]
    upper = np.r_[np.full(4, 255.0 / 256.0), np.full(4, 255.0 / 128.0)]
    x0 = np.clip(np.r_[prior_shear, prior_gains], lower, upper)

    def obj(x):
        pred = P.apply_chroma_continuous(post_gamma_tr, x[:4], x[4:], luma)
        if grid_fn is not None:
            pred = grid_fn(pred)
        return np.r_[
            ciede2000_error(pred, target_lab_tr) * w_tr,
            6.0 * (x[:4] - prior_shear),
            5.0 * (x[4:] - prior_gains),
        ]

    res = least_squares(obj, x0, bounds=(lower, upper), loss="soft_l1", f_scale=2.0, max_nfev=45, ftol=1e-4)
    q_cand = np.r_[
        np.clip(np.rint(res.x[:4] * 256.0), -256, 255).astype(int),
        np.clip(np.rint(res.x[4:] * 128.0), 0, 255).astype(int),
    ]
    cand_tu = eval_q(q_cand)
    chosen = q_cand.tolist() if cand_tu + 1e-4 < prior_tu else p0_prior_q.tolist()
    return chosen, {
        "prior_3200k_tune_de00": round(prior_tu, 4),
        "fitted_3200k_tune_de00": round(min(cand_tu, prior_tu), 4),
        "accepted_dcp_3200k_fit": bool(cand_tu + 1e-4 < prior_tu),
    }


def compute_style_acceptance_diagnostics(
    st_srgb: np.ndarray,
    target_srgb: np.ndarray,
    unpacked_pred_all: np.ndarray,
    train: np.ndarray,
    valid: np.ndarray,
    *,
    independent_gray_probe: dict | None = None,
) -> dict:
    """Compute strictly partition-separated black-point, independent grayscale, and held-out `valid` sub-region metrics."""
    luma_w = np.array([0.299, 0.587, 0.114])
    # 1. Pure black & pure white constraint fit check (strictly partition-attributed; never mixes train & valid silently!)
    tr_neutrals = train[np.ptp(st_srgb[train], axis=1) < 0.025]
    va_neutrals_ep = valid[np.ptp(st_srgb[valid], axis=1) < 0.025]
    blk_tgt_255 = blk_prd_255 = blk_err_255 = None
    wht_tgt_255 = wht_prd_255 = None
    blk_partition = "none"
    wht_partition = "none"
    for part_label, pool in (("train", tr_neutrals), ("valid", va_neutrals_ep)):
        if len(pool) == 0:
            continue
        st_y_n = st_srgb[pool] @ luma_w
        if blk_tgt_255 is None:
            i_min = int(pool[int(np.argmin(st_y_n))])
            if float(st_srgb[i_min] @ luma_w) <= 0.08:
                blk_tgt_255 = (target_srgb[i_min] * 255.0).round(2).tolist()
                blk_prd_255 = (unpacked_pred_all[i_min] * 255.0).round(2).tolist()
                blk_err_255 = round(float(np.max(np.abs((target_srgb[i_min] - unpacked_pred_all[i_min]) * 255.0))), 2)
                blk_partition = part_label
        if wht_tgt_255 is None:
            i_max = int(pool[int(np.argmax(st_y_n))])
            if float(st_srgb[i_max] @ luma_w) >= 0.85:
                wht_tgt_255 = (target_srgb[i_max] * 255.0).round(2).tolist()
                wht_prd_255 = (unpacked_pred_all[i_max] * 255.0).round(2).tolist()
                wht_partition = part_label

    # 2. Strictly held-out grayscale metrics (either independent 256 half-step probe, or valid-only neutrals; NEVER train/tune!)
    val_neutrals = valid[np.ptp(st_srgb[valid], axis=1) < 0.02]
    unseen_gray_ramp = None
    full_ramp_0_255 = None
    if independent_gray_probe is not None:
        g_de = independent_gray_probe["gray256_half_de00"]
        gray_mean = round(float(g_de.mean()), 4)
        gray_p95 = round(float(np.percentile(g_de, 95)), 4)
        gray_max = round(float(g_de.max()), 4)
        gray_source = "independent_256_half_steps"
        gray_n = int(len(g_de))
        near_black_diag = independent_gray_probe["near_black_steps_0_16"]
        unseen_gray_ramp = independent_gray_probe.get("unseen_gray256_half_ramp")
        full_ramp_0_255 = independent_gray_probe.get("full_ramp_0_255_diagnostic")
    elif len(val_neutrals) >= 5:
        g_de = ciede2000_error(unpacked_pred_all[val_neutrals], E.srgb_to_lab(target_srgb[val_neutrals]))
        gray_mean = round(float(g_de.mean()), 4)
        gray_p95 = round(float(np.percentile(g_de, 95)), 4)
        gray_max = round(float(g_de.max()), 4)
        gray_source = "valid_only_neutrals"
        gray_n = int(len(g_de))
        near_black_diag = None
    else:
        gray_mean = None
        gray_p95 = None
        gray_max = None
        gray_source = "insufficient_valid_neutrals"
        gray_n = int(len(val_neutrals))
        near_black_diag = None

    # 3. Sub-region & worst-point metrics strictly on held-out `valid`
    v_st_lab = E.srgb_to_lab(st_srgb[valid])
    v_tgt_lab = E.srgb_to_lab(target_srgb[valid])
    v_de = ciede2000_error(unpacked_pred_all[valid], v_tgt_lab)
    worst_k = int(np.argmax(v_de))
    worst_v_idx = int(valid[worst_k])
    shd_m = v_st_lab[:, 0] < 22.0
    hlt_m = v_st_lab[:, 0] > 82.0
    skn_m = (
        (v_st_lab[:, 0] >= 35.0) & (v_st_lab[:, 0] <= 78.0)
        & (v_st_lab[:, 1] >= 4.0) & (v_st_lab[:, 1] <= 28.0)
        & (v_st_lab[:, 2] >= 6.0) & (v_st_lab[:, 2] <= 34.0)
    )
    return {
        "black_point_probe_partition": blk_partition,
        "black_point_target_rgb255": blk_tgt_255,
        "black_point_unpacked_rgb255": blk_prd_255,
        "black_point_max_channel_err_255": blk_err_255,
        "white_point_probe_partition": wht_partition,
        "white_point_target_rgb255": wht_tgt_255,
        "white_point_unpacked_rgb255": wht_prd_255,
        "grayscale_source": gray_source,
        "grayscale_count": gray_n,
        "grayscale_de00_mean": gray_mean,
        "grayscale_de00_p95": gray_p95,
        "grayscale_de00_max": gray_max,
        "unseen_gray256_half_ramp": unseen_gray_ramp,
        "near_black_steps_0_16": near_black_diag,
        "full_ramp_0_255_diagnostic": full_ramp_0_255,
        "valid_shadow_de00_mean": round(float(v_de[shd_m].mean()), 4) if np.any(shd_m) else None,
        "valid_highlight_shoulder_de00_mean": round(float(v_de[hlt_m].mean()), 4) if np.any(hlt_m) else None,
        "valid_skin_region_de00_mean": round(float(v_de[skn_m].mean()), 4) if np.any(skn_m) else None,
        "valid_tail_over_5_count": int(np.sum(v_de > 5.0)),
        "valid_worst_point": {
            "de00_max": round(float(v_de[worst_k]), 4),
            "st_rgb": st_srgb[worst_v_idx].round(5).tolist(),
            "target_rgb": target_srgb[worst_v_idx].round(5).tolist(),
            "unpacked_rgb": unpacked_pred_all[worst_v_idx].round(5).tolist(),
        },
    }


def fit_look(base_linear: np.ndarray, st_srgb: np.ndarray, target_srgb: np.ndarray,
             train: np.ndarray, tune: np.ndarray, valid: np.ndarray, *,
             look_id: str, name: str, calib: dict, warm_start: dict | None = None,
             st_grid_ref: np.ndarray | None = None,
             max_nfev: int = 180, refine_maxiter: int = 50,
             joint_polish_rounds: int = 0, no_grid: bool = False,
             grid_model: str = P.DEFAULT_GRID_MODEL,
             smoothness: str = "balanced", quant_polish: bool = True,
             chroma_dynamics: str = "auto",
             donor_deltas: tuple[int, ...] | None = None,
             anchor_w1_q10: int = P.DAYLIGHT_W1_Q10,
             tungsten_pair: tuple[np.ndarray, np.ndarray, np.ndarray] | None = None,
             independent_gray_eval: tuple[np.ndarray, np.ndarray | None, np.ndarray, np.ndarray | None] | None = None,
             blind_holdout: bool = False):
    """Run the full 4-stage training pipeline and return (validated_recipe, report_dict)."""
    axis = P.build_gamma_axis(calib["gamma_axis_exponents"])
    luma = np.asarray(calib["chroma_luma_weights"], dtype=np.float64)
    st_lab = E.srgb_to_lab(st_srgb)

    # STRICT ISOLATION: compute and freeze all adaptive style parameters from `train` ONLY!
    style_profile = analyze_train_style_profile(st_srgb[train], st_lab[train], target_srgb[train])
    if style_profile["black_lift_exceeds_hw_s7"]:
        print(
            f"WARNING [{look_id}]: target pure-black lift ({style_profile['black_lift_y']:.4f}) exceeds "
            "Stage-4 signed-7 hardware grid ceiling (+63/256 = 0.2461); clamping to hardware maximum.",
            file=sys.stderr,
        )
    frozen_priors = build_sony_radial_priors(style_profile, smoothness)
    mono_neutral = style_profile["mono_neutral"]
    mono_tinted = style_profile["mono_tinted"]

    default_st_seed = {
        "matrix": calib["st_seed_matrix_q10"],
        "coef": calib["st_seed_coef"],
        "gamma96": P.STOCK_GAMMA.tolist(),
    }
    seed = warm_start if warm_start is not None else default_st_seed
    st_mat_f = np.asarray(default_st_seed["matrix"], dtype=np.float64).reshape(3, 3) / 1024.0
    if mono_neutral:
        alt_mat = np.tile([0.28, 0.62, 0.10], (3, 1))
        init_mats = (alt_mat,)
    elif mono_tinted:
        ratios = np.asarray(style_profile["tinted_luma_ratios"], dtype=np.float64)
        alt_mat = np.outer(ratios, [0.28, 0.62, 0.10])
        init_mats = (alt_mat, st_mat_f)
    elif warm_start is not None:
        init_mats = (warm_start, default_st_seed, np.eye(3))
    else:
        init_mats = (st_mat_f, np.eye(3))

    # Stratified subsampling for large training sets: separate true-gray, near-gray, and 288 (L* x Hue x Chroma) color strata!
    rng = np.random.default_rng(7411)
    train_native = stratified_subsample_train(
        train, st_srgb, st_lab, rng,
        max_true_gray=256, max_near_gray=256, color_budget=3800,
    )
    train_refine = stratified_subsample_train(
        train, st_srgb, st_lab, np.random.default_rng(7412),
        max_true_gray=512, max_near_gray=512, color_budget=14000,
    )

    grid = np.zeros((405, 3), dtype=int)
    grid_lam = None
    refine_trials = []
    quant_polish_steps = 0
    mono_ramp_repairs = 0

    if mono_neutral and smoothness != "legacy":
        mat, coef, gamma96, grid, native_diag = fit_monochrome_stages(
            base_linear, st_srgb, target_srgb, st_lab, luma, train_native, train, tune,
            style_profile=style_profile, calib=calib, st_grid_ref=st_grid_ref,
            no_grid=no_grid, grid_model=grid_model,
            max_nfev=max_nfev, refine_maxiter=refine_maxiter,
        )
        pre_rgb = P.forward_four_stage(
            base_linear, mat, coef, P.resample_gamma_g0s1(gamma96),
            axis=P.G0S1_GAMMA_AXIS, luma=luma,
        )
    else:
        # Analytic matte-lift seed post_grid during Pass 1 prevents Stage 2 gamma96[0] from over-lifting near-black 1..16/255!
        matte_seed_grid = None if no_grid else build_matte_lift_seed_grid(style_profile)
        pass1_post_grid = (
            P.interpolate_grid(matte_seed_grid, grid_model=grid_model)
            if matte_seed_grid is not None else None
        )

        mat, coef, gamma96, native_diag = fit_native_stages(
            base_linear, st_srgb, target_srgb, st_lab, axis, luma, seed, train_native, tune,
            style_profile=style_profile,
            max_nfev=max_nfev, initial_matrices=init_mats, seed_shear=True,
            post_grid=pass1_post_grid,
            smoothness=smoothness,
        )
        # Front-load Still sub1 hardware-resampled curve directly into Stage 4 fitting!
        pre_rgb = P.forward_four_stage(
            base_linear, mat, coef, P.resample_gamma_g0s1(gamma96),
            axis=P.G0S1_GAMMA_AXIS, luma=luma,
        )

        if not no_grid:
            grid_lam, grid = fit_grid_irls(
                pre_rgb, st_srgb, target_srgb, st_lab, train, tune,
                priors=frozen_priors, style_profile=style_profile,
                grid_model=grid_model, smoothness=smoothness,
            )
            if refine_maxiter > 0:
                grid, _, refine_trials = refine_grid_de00(
                    pre_rgb, st_srgb, target_srgb, st_lab, train_refine, tune, grid,
                    priors=frozen_priors, style_profile=style_profile,
                    maxiter=refine_maxiter, grid_model=grid_model, smoothness=smoothness,
                )
            for _ in range(joint_polish_rounds):
                polish_seed = {"matrix": mat, "coef": coef, "gamma96": gamma96}
                mat_p, coef_p, gamma_p, _ = fit_native_stages(
                    base_linear, st_srgb, target_srgb, st_lab, axis, luma, polish_seed, train_native, tune,
                    style_profile=style_profile,
                    max_nfev=max_nfev,
                    initial_matrices=(polish_seed,),
                    seed_shear=True,
                    post_grid=P.interpolate_grid(grid, grid_model=grid_model),
                    smoothness=smoothness,
                )
                pre_p = P.forward_four_stage(
                    base_linear, mat_p, coef_p, P.resample_gamma_g0s1(gamma_p),
                    axis=P.G0S1_GAMMA_AXIS, luma=luma,
                )
                _, grid_p = fit_grid_irls(
                    pre_p, st_srgb, target_srgb, st_lab, train, tune,
                    priors=frozen_priors, style_profile=style_profile,
                    grid_model=grid_model, smoothness=smoothness,
                )
                if refine_maxiter > 0:
                    grid_p, _, _ = refine_grid_de00(
                        pre_p, st_srgb, target_srgb, st_lab, train_refine, tune, grid_p,
                        priors=frozen_priors, style_profile=style_profile,
                        maxiter=refine_maxiter, grid_model=grid_model, smoothness=smoothness,
                    )
                cur_sub1 = P.apply_grid(pre_rgb[tune], grid, grid_model=grid_model)
                new_sub1 = P.apply_grid(pre_p[tune], grid_p, grid_model=grid_model)
                tune_lab_j = E.srgb_to_lab(target_srgb[tune])
                de_cur = ciede2000_error(cur_sub1, tune_lab_j)
                de_new = ciede2000_error(new_sub1, tune_lab_j)
                if float(de_new.mean() + 0.12 * np.percentile(de_new, 95)) < float(de_cur.mean() + 0.12 * np.percentile(de_cur, 95)):
                    mat, coef, gamma96, pre_rgb, grid = mat_p, coef_p, gamma_p, pre_p, grid_p
            if quant_polish and bool(np.any(grid != 0)):
                grid, quant_polish_steps = polish_grid_quantized(
                    pre_rgb, target_srgb, tune, grid,
                    priors=frozen_priors,
                    grid_model=grid_model,
                )

    # Intrinsic post-grid Still-sub1 neutral-ramp monotonicity guard (0 target labels read from any split!)
    if (not no_grid) and bool(np.any(grid != 0)) and smoothness != "legacy":
        if independent_gray_eval is not None:
            intrinsic_r256_base = independent_gray_eval[2]
        else:
            r256_u = np.repeat((np.arange(256, dtype=np.float64) / 255.0)[:, None], 3, axis=1)
            intrinsic_r256_base = invert_st_to_base_linear(
                r256_u, calib["st_seed_matrix_q10"], axis,
                st_coef8=calib["st_seed_coef"], luma=luma, st_grid_405x3=st_grid_ref, grid_model=grid_model,
            )
        intrinsic_pre_r256 = P.forward_four_stage(
            intrinsic_r256_base, mat, coef, P.resample_gamma_g0s1(gamma96),
            axis=P.G0S1_GAMMA_AXIS, luma=luma,
        )
        mono_limits = frozen_priors[2].copy()
        if mono_neutral:
            # Lock dCb/dCr untouched on Carrier3D monochrome grids; allow only dY nudges!
            mono_limits[:, 1:] = 0
            for r_node in (40, 121, 202, 283, 364):
                mono_limits[r_node, 0] = max(mono_limits[r_node, 0], 12)
        grid, mono_ramp_repairs = enforce_post_grid_gray_monotonicity(
            intrinsic_pre_r256, pre_rgb[tune], E.srgb_to_lab(target_srgb[tune]), grid,
            limits=mono_limits, grid_model=grid_model,
        )
        quant_polish_steps += mono_ramp_repairs

    grid_enabled = (not no_grid) and bool(np.any(grid != 0))
    eff_fit = [int(v) for v in coef]
    st_deltas = tuple(int(v) for v in calib.get("st_chroma_deltas", ST_CHROMA_DELTAS))
    tungsten_diag = None
    if mono_neutral or mono_tinted or chroma_dynamics == "zero":
        coef24 = static_coef24(eff_fit)
        dyn_source = "zero"
    elif donor_deltas is not None:
        coef24 = encode_dynamic_coef24(eff_fit, donor_deltas, anchor_w1_q10=anchor_w1_q10)
        dyn_source = "donor_deltas"
    elif chroma_dynamics == "auto" and tungsten_pair is not None and anchor_w1_q10 >= 900:
        base_3200k, st_3200k, target_3200k = tungsten_pair
        p0_3200k, tungsten_diag = fit_tungsten_chroma_endpoint(
            base_3200k, target_3200k, E.srgb_to_lab(st_3200k),
            mat, gamma96, grid if grid_enabled else None,
            eff_fit, st_deltas[:8], axis, luma, train, tune,
            anchor_w1_q10=anchor_w1_q10, grid_model=grid_model,
        )
        scale_w = float(anchor_w1_q10) / 1024.0
        d1_fit = [int(round((eff_fit[i] - p0_3200k[i]) / scale_w)) for i in range(8)]
        d2_fit = [d1_fit[i] + (st_deltas[8 + i] - st_deltas[i]) for i in range(8)]
        coef24 = encode_dynamic_coef24(eff_fit, d1_fit + d2_fit, anchor_w1_q10=anchor_w1_q10)
        dyn_source = "dcp_dual_illuminant"
    else:
        coef24 = encode_dynamic_coef24(eff_fit, st_deltas, anchor_w1_q10=anchor_w1_q10)
        dyn_source = "zve10_st_slot0"

    recipe = validate_recipe({
        "schema": SCHEMA_V2,
        "id": look_id,
        "name": name,
        "revision": 1,
        "matrix": [int(v) for v in mat],
        "coef24": coef24,
        "gamma96": [int(v) for v in gamma96],
        "grid_enabled": grid_enabled,
        "grid_1620": P.encode_grid_u32(grid) if grid_enabled else [],
        "defaults": {"contrast": 0, "highlights": 0, "shadows": 0, "fade": 0, "saturation": 0, "strength10": 10},
    })

    # POST-EXPORT HARDWARE REPLAY SCORING: pack to ZVLOOK01 v2 bytes, unpack with full C-semantic & dual-CRC check,
    # replay sub0->sub1 integer g0s1 resampling + dynamic chroma arithmetic, and score on `valid`!
    packed_bytes = pack_bundle([recipe])
    unpacked = P.unpack_bundle_bytes(packed_bytes, require_v2=True)[0]
    unpacked_anchor_coef8 = P.effective_coef8(unpacked, w1_q10=anchor_w1_q10, w2_q10=0).tolist()
    if unpacked_anchor_coef8 != eff_fit:
        raise RuntimeError(f"post-pack anchor chroma drift: fitted {eff_fit} vs unpacked {unpacked_anchor_coef8}")

    unpacked_pred_all = P.forward_recipe(
        base_linear, unpacked, luma=luma, grid_model=grid_model,
        w1_q10=anchor_w1_q10, gamma_slot="still_sub1",
    )
    train_unpacked_score = E.score(unpacked_pred_all[train], target_srgb[train])
    tune_unpacked_score = E.score(unpacked_pred_all[tune], target_srgb[tune])

    if blind_holdout:
        stages123_unpacked_valid = None
        baseline_valid = None
        final_valid = None
        sub0_pre_resample_valid = None
        style_acceptance = {"blind_holdout": True}
    else:
        if tungsten_diag is not None and tungsten_pair is not None:
            base_3200k, _, target_3200k = tungsten_pair
            pred_3200_va = P.forward_recipe(base_3200k[valid], unpacked, luma=luma, grid_model=grid_model,
                                            w1_q10=0, w2_q10=0, gamma_slot="still_sub1")
            tungsten_diag = dict(tungsten_diag, post_pack_3200k_valid=E.score(pred_3200_va, target_3200k[valid]))

        unpacked_no_grid = dict(unpacked, grid_enabled=False, grid_1620=[])
        stages123_unpacked_valid = E.score(
            P.forward_recipe(base_linear[valid], unpacked_no_grid, luma=luma, grid_model=grid_model,
                             w1_q10=anchor_w1_q10, gamma_slot="still_sub1"),
            target_srgb[valid],
        )
        baseline_valid = E.score(st_srgb[valid], target_srgb[valid])
        final_valid = E.score(unpacked_pred_all[valid], target_srgb[valid])
        sub0_pre_resample_valid = E.score(
            P.forward_recipe(base_linear[valid], unpacked, luma=luma, grid_model=grid_model,
                             w1_q10=anchor_w1_q10, gamma_slot="sub0"),
            target_srgb[valid],
        )

        indep_gray_probe = None
        if independent_gray_eval is not None and independent_gray_eval[1] is not None and independent_gray_eval[3] is not None:
            g256_base, g256_tgt, r256_base, r256_tgt = independent_gray_eval
            luma_w = np.array([0.299, 0.587, 0.114])
            g256_pred = P.forward_recipe(g256_base, unpacked, luma=luma, grid_model=grid_model,
                                         w1_q10=anchor_w1_q10, gamma_slot="still_sub1")
            r256_pred = P.forward_recipe(r256_base, unpacked, luma=luma, grid_model=grid_model,
                                         w1_q10=anchor_w1_q10, gamma_slot="still_sub1")
            g_tgt_y = (g256_tgt @ luma_w) * 255.0
            g_prd_y = (g256_pred @ luma_w) * 255.0
            g_d1 = np.diff(g_prd_y)
            g_d2 = np.diff(g_d1)

            r_tgt_y = (r256_tgt @ luma_w) * 255.0
            r_prd_y = (r256_pred @ luma_w) * 255.0
            r_err = np.abs(r_prd_y - r_tgt_y)
            r_d1 = np.diff(r_prd_y)
            r_d2 = np.diff(r_d1)
            nb_idx = [0, 1, 2, 3, 4, 8, 16]
            indep_gray_probe = {
                "gray256_half_de00": ciede2000_error(g256_pred, E.srgb_to_lab(g256_tgt)),
                "unseen_gray256_half_ramp": {
                    "strictly_disjoint_from_train_tune": True,
                    "strictly_monotonic": bool(np.all(g_d1 > 0.0)),
                    "min_step_255": round(float(g_d1.min()), 4),
                    "max_step_255": round(float(g_d1.max()), 4),
                    "max_abs_second_diff_255": round(float(np.max(np.abs(g_d2))), 4),
                    "near_black_half_0_16_max_abs_err_255": round(float(np.max(np.abs(g_prd_y[:17] - g_tgt_y[:17]))), 3),
                    "near_black_half_0_16_max_slope_err_255": round(float(np.max(np.abs(np.diff(g_prd_y[:17]) - np.diff(g_tgt_y[:17])))), 3),
                    "full_axis_max_abs_err_255": round(float(np.max(np.abs(g_prd_y - g_tgt_y))), 3),
                },
                "near_black_steps_0_16": {
                    "includes_train_gray_knots": True,
                    "input_codes_255": nb_idx,
                    "target_luma_255": np.round(r_tgt_y[nb_idx], 2).tolist(),
                    "unpacked_luma_255": np.round(r_prd_y[nb_idx], 2).tolist(),
                    "max_abs_luma_err_255": round(float(np.max(r_err[:17])), 2),
                    "max_step_slope_err_0_16_255": round(float(np.max(np.abs(np.diff(r_prd_y[:17]) - np.diff(r_tgt_y[:17])))), 3),
                    "max_step_slope_err_255": round(float(np.max(np.abs(np.diff(r_prd_y[:17]) - np.diff(r_tgt_y[:17])))), 2),
                    "max_abs_second_diff_0_16_255": round(float(np.max(np.abs(r_d2[:15]))), 3),
                },
                "full_ramp_0_255_diagnostic": {
                    "includes_train_gray_knots": True,
                    "strictly_monotonic": bool(np.all(r_d1 > 0.0)),
                    "min_step_255": round(float(r_d1.min()), 4),
                    "max_step_255": round(float(r_d1.max()), 4),
                    "max_abs_second_diff_255": round(float(np.max(np.abs(r_d2))), 4),
                    "max_second_diff_at_code": int(np.argmax(np.abs(r_d2)) + 1),
                    "max_abs_luma_err_255": round(float(r_err.max()), 3),
                    "worst_luma_code_255": int(np.argmax(r_err)),
                },
            }

        style_acceptance = compute_style_acceptance_diagnostics(
            st_srgb, target_srgb, unpacked_pred_all, train, valid,
            independent_gray_probe=indep_gray_probe,
        )

    mat_arr = np.asarray(unpacked["matrix"], dtype=np.float64).reshape(3, 3) / 1024.0
    row_sums = mat_arr.sum(axis=1)
    gamma_sub1 = P.resample_gamma_g0s1(unpacked["gamma96"])
    report = {
        "look_id": recipe["id"],
        "name": recipe["name"],
        "payload_sha256": recipe["payload_sha256"],
        "sample_counts": {"train": int(len(train)), "tune": int(len(tune)), "valid": int(len(valid))},
        "train_style_profile": style_profile,
        "monochrome_target": bool(mono_neutral),
        "tinted_monochrome_target": bool(mono_tinted),
        "chroma_dynamics_source": dyn_source,
        "anchor_w1_q10": int(anchor_w1_q10),
        "fitted_anchor_coef8": eff_fit,
        "unpacked_anchor_coef8": unpacked_anchor_coef8,
        "anchor_coef8_max_drift": 0,
        "effective_daylight_coef8": P.daylight_coef8(unpacked).tolist(),
        "effective_3200k_coef8": P.reference_coef8(unpacked).tolist(),
        "effective_fluorescent_coef8": P.effective_coef8(unpacked, w1_q10=0, w2_q10=P.FLUORESCENT_W2_Q10).tolist(),
        "tungsten_3200k_fit": tungsten_diag,
        "grid_enabled": grid_enabled,
        "grid_model": grid_model,
        "smoothness": smoothness,
        "grid_nonzero_nodes": int(np.any(grid != 0, axis=1).sum()),
        "grid_lambda": grid_lam,
        "grid_metrics": {k: v for k, v in P.grid_smoothness_metrics(grid).items() if k != "d2_raw"},
        "gamma_sub1_vs_stock_max_lsb": int(np.max(np.abs(gamma_sub1 - P.STOCK_GAMMA_SUB1))),
        "quant_polish_steps": int(quant_polish_steps),
        "matrix_rowsums_q10": [int(sum(unpacked["matrix"][0:3])), int(sum(unpacked["matrix"][3:6])), int(sum(unpacked["matrix"][6:9]))],
        "matrix_rowsum_spread": round(float(np.max(np.abs(row_sums - row_sums.mean()))), 4),
        "baseline_st_vs_target_valid": baseline_valid,
        "train_4stage_unpacked": train_unpacked_score,
        "tune_4stage_unpacked": tune_unpacked_score,
        "stages123_only_valid": stages123_unpacked_valid,
        "final_4stage_valid": final_valid,
        "pre_g0s1_sub0_valid": sub0_pre_resample_valid,
        "style_acceptance": style_acceptance,
        "native_solver": native_diag,
        "grid_refine_trials": refine_trials,
    }
    return recipe, report


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    src = parser.add_mutually_exclusive_group(required=True)
    src.add_argument("--cube", type=Path, help="Path to a 3D .cube LUT file")
    src.add_argument("--xmp", type=Path, help="Path to an Adobe Camera Raw / Lightroom Enhanced Look .xmp file")
    src.add_argument("--dcp", type=Path, help="Path to a standard .dcp Camera Profile")
    src.add_argument("--target-tiff", type=Path, help="Graded 16-bit/8-bit sRGB TIFF/PNG (requires --base-tiff)")
    parser.add_argument("--base-tiff", type=Path, help="Matching ungraded Standard (ST) sRGB TIFF/PNG")
    parser.add_argument("--base-cube", type=Path, default=None,
                        help="Optional baseline Standard .cube LUT to extract relative style differences against --cube")
    parser.add_argument("--base-xmp", type=Path, default=None,
                        help="Optional baseline Standard .xmp look to pair against --xmp")
    parser.add_argument("--cube-space", choices=("srgb", "display-p3", "slog3", "flog", "flog2", "flog2c", "vlog",
                                                 "flog-zve10", "flog2-zve10", "flog2c-zve10"), default="srgb",
                        help="Color space of the input .cube LUT (*-zve10 uses exact ZV-E10 sensor-linear physics)")
    parser.add_argument("--cube-output-transfer", choices=("auto", "srgb", "gamma22"), default="auto",
                        help="Output transfer of --cube (auto uses gamma22 for *-zve10 Fujifilm LUTs, srgb otherwise)")
    parser.add_argument("--ev", type=float, default=0.0,
                        help="Pre-look exposure offset in EV for --dcp or Log --cube-space")
    parser.add_argument("--kelvin", type=float, default=6500.0, help="Illuminant color temperature for dual-illuminant --dcp (default: 6500K D65)")
    parser.add_argument("--base-dcp", type=Path, default=None,
                        help="Optional baseline Camera Standard .dcp (e.g. Sony ZV-E10 Camera Standard.dcp) "
                             "to pair scene-referred ProPhoto samples against --dcp")
    parser.add_argument("--calibration", type=Path, default=None, help="Optional calibration JSON from calibrate_model.py")
    parser.add_argument("--st-grid", type=Path, default=None,
                        help="Optional stock Standard 5x9x9 3D grid (.zvelook or JSON with st_grid_405x3) to invert as baseline")
    parser.add_argument("--warm-start", type=Path, default=None,
                        help="Seed the fit with reference values from a v1 or v2 .zvelook recipe")
    parser.add_argument("--id", required=True, help="Stable look_id (1..31 UTF-8 bytes, e.g. my-film)")
    parser.add_argument("--name", required=True, help="Display name shown on camera (1..63 UTF-8 bytes)")
    parser.add_argument("--fast", action="store_true", help="Faster preset (fewer samples/iterations)")
    parser.add_argument("--joint-polish", type=int, default=0, help="Alternating joint polish rounds (0..2)")
    parser.add_argument("--no-grid", action="store_true", help="Fit Stages 1-3 only (disable 5x9x9 residual grid)")
    parser.add_argument("--no-quant-polish", action="store_true", help="Skip post-quantization integer coordinate polish")
    parser.add_argument("--smoothness", choices=("balanced", "high", "legacy"), default="balanced",
                        help="3D grid curvature regularization profile (default: balanced)")
    parser.add_argument("--chroma-dynamics", choices=("auto", "st", "zero"), default="auto",
                        help="24-term dynamic chroma strategy: auto (fit dual-illuminant DCP 3200K P0 or use ST slot 0), "
                             "st (always ZV-E10 ST slot 0 deltas), or zero (static 8-term across CCTs)")
    parser.add_argument("--donor-deltas", type=Path, default=None,
                        help="Optional .zvelook or donor JSON providing style-specific OEM D1/D2 chroma deltas")
    parser.add_argument("--grid-model", choices=("nonlinear", "linear"), default=P.DEFAULT_GRID_MODEL,
                        help="Stage-4 5x9x9 chroma grid model (default: nonlinear)")
    parser.add_argument("--blind-holdout", action="store_true",
                        help="Mask out holdout valid target labels with NaN before hygiene & fitting so zero holdout labels are read before export")
    parser.add_argument("-o", "--output", type=Path, required=True, help="Output .zvelook path")
    args = parser.parse_args()

    calib = P.load_reference_calibration(args.calibration)
    axis = P.build_gamma_axis(calib["gamma_axis_exponents"])
    luma = np.asarray(calib["chroma_luma_weights"], dtype=np.float64)
    st_coef = calib["st_seed_coef"]
    st_grid = load_optional_st_grid(args.st_grid, calib)
    warm = json.loads(args.warm_start.read_text(encoding="utf-8-sig")) if args.warm_start else None
    donor_deltas = load_donor_deltas(args.donor_deltas) if args.donor_deltas is not None else None
    anchor_w1_q10 = P.DAYLIGHT_W1_Q10
    tungsten_pair = None
    indep_gray_eval = None
    frozen_orig_dcp_valid = None
    source_diag = {}
    g256_half_srgb = np.repeat(((np.arange(256, dtype=np.float64) + 0.5) / 256.0)[:, None], 3, axis=1)
    r256_int_srgb = np.repeat((np.arange(256, dtype=np.float64) / 255.0)[:, None], 3, axis=1)

    if args.cube is not None:
        cube = C.parse_cube(args.cube)
        check_cube_grayscale_sanity(cube, args.cube_space)
        raw_srgb, train, tune, valid = build_synthetic_samples(fast=args.fast)
        is_zve10_log = args.cube_space in ("flog-zve10", "flog2-zve10", "flog2c-zve10")
        out_xfer = ("gamma22" if is_zve10_log else "srgb") if args.cube_output_transfer == "auto" else args.cube_output_transfer
        def _eval_cube_pts(c_obj, pts, base_lin_pts=None):
            if args.cube_space == "display-p3":
                return apply_p3_cube(pts, c_obj)
            if is_zve10_log:
                if base_lin_pts is None:
                    raise ValueError(f"--cube-space {args.cube_space} requires inverted ZV-E10 ISP base_linear points")
                lin709 = np.clip((base_lin_pts @ ZVE10_ISP_TO_SCENE709.T) * (2.0 ** args.ev), 0.0, None)
                return apply_log_cube_from_scene709(lin709, c_obj, args.cube_space, output_transfer=out_xfer)
            if args.cube_space in ("slog3", "flog", "flog2", "flog2c", "vlog"):
                return apply_log_cube(pts, c_obj, args.cube_space, ev_shift=args.ev, output_transfer=out_xfer)
            if abs(args.ev) > 1e-9:
                pts = P.srgb_encode(np.clip(P.srgb_decode(pts) * (2.0 ** args.ev), 0.0, 1.0))
            return _apply_cube_output_transfer(_sample_cube(c_obj, pts), out_xfer)
        base_c_obj = C.parse_cube(args.base_cube) if args.base_cube is not None else None
        raw_base_lin = None
        if base_c_obj is not None and is_zve10_log:
            raw_base_lin = invert_st_to_base_linear(
                raw_srgb, calib["st_seed_matrix_q10"], axis,
                st_coef8=st_coef, luma=luma,
                st_grid_405x3=st_grid, grid_model=args.grid_model,
            )
        st_srgb = _eval_cube_pts(base_c_obj, raw_srgb, raw_base_lin) if base_c_obj is not None else raw_srgb
        base_linear, inv_diag = invert_st_to_base_linear(
            st_srgb, calib["st_seed_matrix_q10"], axis,
            st_coef8=st_coef, luma=luma,
            st_grid_405x3=st_grid, grid_model=args.grid_model,
            return_diagnostics=True,
        )
        src_base_lin = raw_base_lin if raw_base_lin is not None else base_linear
        if args.blind_holdout:
            keep_m = np.ones(len(raw_srgb), dtype=bool)
            keep_m[valid] = False
            target_srgb = np.full((len(raw_srgb), 3), np.nan, dtype=np.float64)
            target_srgb[keep_m] = _eval_cube_pts(cube, raw_srgb[keep_m], src_base_lin[keep_m])
        else:
            target_srgb = _eval_cube_pts(cube, raw_srgb, src_base_lin)
        g256_raw_base = None
        r256_raw_base = None
        if base_c_obj is not None and is_zve10_log:
            g256_raw_base = invert_st_to_base_linear(g256_half_srgb, calib["st_seed_matrix_q10"], axis, st_coef8=st_coef, luma=luma, st_grid_405x3=st_grid, grid_model=args.grid_model)
            r256_raw_base = invert_st_to_base_linear(r256_int_srgb, calib["st_seed_matrix_q10"], axis, st_coef8=st_coef, luma=luma, st_grid_405x3=st_grid, grid_model=args.grid_model)
        g256_st = _eval_cube_pts(base_c_obj, g256_half_srgb, g256_raw_base) if base_c_obj is not None else g256_half_srgb
        r256_st = _eval_cube_pts(base_c_obj, r256_int_srgb, r256_raw_base) if base_c_obj is not None else r256_int_srgb
        g256_base = invert_st_to_base_linear(g256_st, calib["st_seed_matrix_q10"], axis, st_coef8=st_coef, luma=luma, st_grid_405x3=st_grid, grid_model=args.grid_model)
        r256_base = invert_st_to_base_linear(r256_st, calib["st_seed_matrix_q10"], axis, st_coef8=st_coef, luma=luma, st_grid_405x3=st_grid, grid_model=args.grid_model)
        g256_src_base = g256_raw_base if g256_raw_base is not None else g256_base
        r256_src_base = r256_raw_base if r256_raw_base is not None else r256_base
        if args.blind_holdout:
            indep_gray_eval = (g256_base, None, r256_base, None)
        else:
            indep_gray_eval = (
                g256_base, _eval_cube_pts(cube, g256_half_srgb, g256_src_base),
                r256_base, _eval_cube_pts(cube, r256_int_srgb, r256_src_base),
            )
        train, tune, valid, hygiene_diag = enforce_partition_and_collision_hygiene(
            raw_srgb, st_srgb, target_srgb, base_linear, inv_diag, train, tune, valid,
            gray256_probe=(g256_half_srgb, g256_st, g256_base),
            blind_holdout=args.blind_holdout,
        )
        source_diag.update(hygiene_diag)
    elif args.xmp is not None:
        xmp_table, _ = X.parse_xmp_rgb_table(args.xmp)
        raw_srgb, train, tune, valid = build_synthetic_samples(fast=args.fast)
        if args.blind_holdout:
            keep_m = np.ones(len(raw_srgb), dtype=bool)
            keep_m[valid] = False
            target_srgb = np.full((len(raw_srgb), 3), np.nan, dtype=np.float64)
            target_srgb[keep_m] = X.apply_xmp_to_srgb(raw_srgb[keep_m], xmp_table)
        else:
            target_srgb = X.apply_xmp_to_srgb(raw_srgb, xmp_table)
        base_table = X.parse_xmp_rgb_table(args.base_xmp)[0] if args.base_xmp is not None else None
        st_srgb = X.apply_xmp_to_srgb(raw_srgb, base_table) if base_table is not None else raw_srgb
        base_linear, inv_diag = invert_st_to_base_linear(
            st_srgb, calib["st_seed_matrix_q10"], axis,
            st_coef8=st_coef, luma=luma,
            st_grid_405x3=st_grid, grid_model=args.grid_model,
            return_diagnostics=True,
        )
        g256_st = X.apply_xmp_to_srgb(g256_half_srgb, base_table) if base_table is not None else g256_half_srgb
        r256_st = X.apply_xmp_to_srgb(r256_int_srgb, base_table) if base_table is not None else r256_int_srgb
        g256_base = invert_st_to_base_linear(g256_st, calib["st_seed_matrix_q10"], axis, st_coef8=st_coef, luma=luma, st_grid_405x3=st_grid, grid_model=args.grid_model)
        r256_base = invert_st_to_base_linear(r256_st, calib["st_seed_matrix_q10"], axis, st_coef8=st_coef, luma=luma, st_grid_405x3=st_grid, grid_model=args.grid_model)
        if args.blind_holdout:
            indep_gray_eval = (g256_base, None, r256_base, None)
        else:
            indep_gray_eval = (g256_base, X.apply_xmp_to_srgb(g256_half_srgb, xmp_table), r256_base, X.apply_xmp_to_srgb(r256_int_srgb, xmp_table))
        train, tune, valid, hygiene_diag = enforce_partition_and_collision_hygiene(
            raw_srgb, st_srgb, target_srgb, base_linear, inv_diag, train, tune, valid,
            gray256_probe=(g256_half_srgb, g256_st, g256_base),
            blind_holdout=args.blind_holdout,
        )
        source_diag = {
            "xmp_primaries": xmp_table.primaries,
            "xmp_gamma": xmp_table.gamma,
            "xmp_gamut": xmp_table.gamut,
            "xmp_amount": xmp_table.amount,
            **hygiene_diag,
        }
    elif args.dcp is not None:
        anchor_w1_q10 = kelvin_to_w1_q10(args.kelvin)
        p0_st = np.asarray(calib.get("st_seed_coef_3200k", st_coef), dtype=int)
        d1_st = np.asarray(calib.get("st_chroma_deltas", ST_CHROMA_DELTAS)[:8], dtype=int)
        st_coef_k = np.clip(p0_st + ((d1_st * anchor_w1_q10) >> 10), [-256] * 4 + [0] * 4, 255).astype(int)
        dcp = D.DcpTarget(args.dcp, kelvin=args.kelvin)
        raw_samples, train, tune, valid = build_synthetic_samples(fast=args.fast)
        orig_valid_idx = valid.copy()

        def _st_inv_ok(st_pts: np.ndarray, margin: float = 0.0) -> np.ndarray:
            _, idiag = invert_st_to_base_linear(
                st_pts, calib["st_seed_matrix_q10"], axis,
                st_coef8=st_coef_k, luma=luma, st_grid_405x3=st_grid,
                grid_model=args.grid_model, return_diagnostics=True,
            )
            ug = idiag["unclipped_pre_grid"]
            in_grid = (ug.min(axis=1) >= margin) & (ug.max(axis=1) <= 1.0 - margin)
            return in_grid & (idiag["roundtrip_max_err"] <= 1.5e-3)

        if args.base_dcp is not None:
            base_dcp = D.DcpTarget(args.base_dcp, kelvin=args.kelvin)
            ev_eff = args.ev - base_dcp.baseline_exposure_offset
            # Freeze `valid` completely at its original unwarped coordinates; keep all originally feasible
            # `train`/`tune` pairs untouched (0.000 shift), and segment-scan + soft-knee map ONLY out-of-bounds train/tune rays!
            freeze_va = np.zeros(len(raw_samples), dtype=bool)
            freeze_va[valid] = True
            prophoto, retract_diag = retract_prophoto_to_unclipped_base_gamut(
                raw_samples, base_dcp, ev_eff,
                st_invert_check=_st_inv_ok,
                preserve_valid_interior=True,
                freeze_mask=freeze_va,
            )
            feas_mask = retract_diag.pop("feasible_mask")
            orig_feas_mask = retract_diag.pop("orig_feasible_mask")
            st_srgb = base_dcp.render(prophoto, ev=ev_eff)
            if args.blind_holdout:
                keep_m = np.ones(len(prophoto), dtype=bool)
                keep_m[valid] = False
                target_srgb = np.full((len(prophoto), 3), np.nan, dtype=np.float64)
                target_srgb[keep_m] = dcp.render(prophoto[keep_m], ev=ev_eff)
            else:
                target_srgb = dcp.render(prophoto, ev=ev_eff)
            g256_pp = P.srgb_decode(g256_half_srgb) @ P.SRGB_TO_PROPHOTO.T
            r256_pp = P.srgb_decode(r256_int_srgb) @ P.SRGB_TO_PROPHOTO.T
            g256_st = base_dcp.render(g256_pp, ev=ev_eff)
            g256_base = invert_st_to_base_linear(g256_st, calib["st_seed_matrix_q10"], axis, st_coef8=st_coef_k, luma=luma, st_grid_405x3=st_grid, grid_model=args.grid_model)
            r256_base = invert_st_to_base_linear(base_dcp.render(r256_pp, ev=ev_eff), calib["st_seed_matrix_q10"], axis, st_coef8=st_coef_k, luma=luma, st_grid_405x3=st_grid, grid_model=args.grid_model)
            if args.blind_holdout:
                indep_gray_eval = (g256_base, None, r256_base, None)
            else:
                pp_va_orig = P.srgb_decode(raw_samples[valid]) @ P.SRGB_TO_PROPHOTO.T
                st_va_orig = base_dcp.render(pp_va_orig, ev=ev_eff)
                tgt_va_orig = dcp.render(pp_va_orig, ev=ev_eff)
                bl_va_orig = invert_st_to_base_linear(
                    st_va_orig, calib["st_seed_matrix_q10"], axis,
                    st_coef8=st_coef_k, luma=luma, st_grid_405x3=st_grid, grid_model=args.grid_model,
                )
                frozen_orig_dcp_valid = (bl_va_orig, tgt_va_orig, orig_feas_mask[valid])
                indep_gray_eval = (g256_base, dcp.render(g256_pp, ev=ev_eff), r256_base, dcp.render(r256_pp, ev=ev_eff))
            base_linear, inv_diag = invert_st_to_base_linear(
                st_srgb, calib["st_seed_matrix_q10"], axis,
                st_coef8=st_coef_k, luma=luma,
                st_grid_405x3=st_grid, grid_model=args.grid_model,
                return_diagnostics=True,
            )
            train, tune, valid, hygiene_diag = enforce_partition_and_collision_hygiene(
                prophoto, st_srgb, target_srgb, base_linear, inv_diag, train, tune, valid,
                feasible_mask=feas_mask,
                gray256_probe=(g256_pp, g256_st, g256_base),
                blind_holdout=args.blind_holdout,
            )
            source_diag = {
                "target_dcp_offset_ev": dcp.baseline_exposure_offset,
                "base_dcp_offset_ev": base_dcp.baseline_exposure_offset,
                "applied_ev_shift": round(ev_eff, 4),
                **retract_diag,
                **hygiene_diag,
            }
        else:
            ev_eff = args.ev
            prophoto = P.srgb_decode(raw_samples) @ P.SRGB_TO_PROPHOTO.T
            st_srgb = raw_samples
            if args.blind_holdout:
                keep_m = np.ones(len(prophoto), dtype=bool)
                keep_m[valid] = False
                target_srgb = np.full((len(prophoto), 3), np.nan, dtype=np.float64)
                target_srgb[keep_m] = dcp.render(prophoto[keep_m], ev=ev_eff)
            else:
                target_srgb = dcp.render(prophoto, ev=ev_eff)
            g256_pp = P.srgb_decode(g256_half_srgb) @ P.SRGB_TO_PROPHOTO.T
            r256_pp = P.srgb_decode(r256_int_srgb) @ P.SRGB_TO_PROPHOTO.T
            g256_base = invert_st_to_base_linear(g256_half_srgb, calib["st_seed_matrix_q10"], axis, st_coef8=st_coef_k, luma=luma, st_grid_405x3=st_grid, grid_model=args.grid_model)
            r256_base = invert_st_to_base_linear(r256_int_srgb, calib["st_seed_matrix_q10"], axis, st_coef8=st_coef_k, luma=luma, st_grid_405x3=st_grid, grid_model=args.grid_model)
            if args.blind_holdout:
                indep_gray_eval = (g256_base, None, r256_base, None)
            else:
                indep_gray_eval = (g256_base, dcp.render(g256_pp, ev=ev_eff), r256_base, dcp.render(r256_pp, ev=ev_eff))
            base_linear, inv_diag = invert_st_to_base_linear(
                st_srgb, calib["st_seed_matrix_q10"], axis,
                st_coef8=st_coef_k, luma=luma,
                st_grid_405x3=st_grid, grid_model=args.grid_model,
                return_diagnostics=True,
            )
            train, tune, valid, hygiene_diag = enforce_partition_and_collision_hygiene(
                raw_samples, st_srgb, target_srgb, base_linear, inv_diag, train, tune, valid,
                gray256_probe=(g256_half_srgb, g256_half_srgb, g256_base),
                blind_holdout=args.blind_holdout,
            )
            source_diag = {
                "target_dcp_offset_ev": dcp.baseline_exposure_offset,
                "applied_ev_shift": round(ev_eff, 4),
                **hygiene_diag,
            }
        if dcp.map_weight is not None and args.chroma_dynamics == "auto" and donor_deltas is None and anchor_w1_q10 >= 900:
            dcp_3200 = D.DcpTarget(args.dcp, kelvin=3200.0)
            if args.blind_holdout:
                keep_m = np.ones(len(prophoto), dtype=bool)
                keep_m[orig_valid_idx] = False
                keep_m[valid] = False
                target_3200 = np.full((len(prophoto), 3), np.nan, dtype=np.float64)
                target_3200[keep_m] = dcp_3200.render(prophoto[keep_m], ev=ev_eff)
            else:
                target_3200 = dcp_3200.render(prophoto, ev=ev_eff)
            st_3200 = (D.DcpTarget(args.base_dcp, kelvin=3200.0).render(prophoto, ev=ev_eff)
                       if args.base_dcp is not None else raw_samples)
            st_coef_3200 = calib.get("st_seed_coef_3200k", st_coef)
            base_3200 = invert_st_to_base_linear(
                st_3200, calib["st_seed_matrix_q10"], axis,
                st_coef8=st_coef_3200, luma=luma,
                st_grid_405x3=st_grid, grid_model=args.grid_model,
            )
            tungsten_pair = (base_3200, st_3200, target_3200)
    else:
        if args.base_tiff is None:
            parser.error("--target-tiff requires --base-tiff")
        st_srgb, target_srgb, train, tune, valid = load_paired_tiff_samples(args.base_tiff, args.target_tiff)
        if args.blind_holdout:
            target_srgb = target_srgb.copy()
            target_srgb[valid] = np.nan
        base_linear, inv_diag = invert_st_to_base_linear(
            st_srgb, calib["st_seed_matrix_q10"], axis,
            st_coef8=st_coef, luma=luma,
            st_grid_405x3=st_grid, grid_model=args.grid_model,
            return_diagnostics=True,
        )
        train, tune, valid, hygiene_diag = enforce_partition_and_collision_hygiene(
            st_srgb, st_srgb, target_srgb, base_linear, inv_diag, train, tune, valid,
            blind_holdout=args.blind_holdout,
        )
        source_diag = dict(hygiene_diag)

    recipe, report = fit_look(
        base_linear, st_srgb, target_srgb, train, tune, valid,
        look_id=args.id, name=args.name, calib=calib, warm_start=warm,
        st_grid_ref=st_grid,
        max_nfev=90 if args.fast else 180,
        refine_maxiter=25 if args.fast else 50,
        joint_polish_rounds=args.joint_polish,
        no_grid=args.no_grid,
        grid_model=args.grid_model,
        smoothness=args.smoothness,
        quant_polish=not args.no_quant_polish,
        chroma_dynamics=args.chroma_dynamics,
        donor_deltas=donor_deltas,
        anchor_w1_q10=anchor_w1_q10,
        tungsten_pair=tungsten_pair,
        independent_gray_eval=indep_gray_eval,
        blind_holdout=args.blind_holdout,
    )
    if frozen_orig_dcp_valid is not None and not args.blind_holdout:
        bl_va_o, tgt_va_o, orig_ig_m = frozen_orig_dcp_valid
        unpacked_rec = P.unpack_bundle_bytes(pack_bundle([recipe]), require_v2=True)[0]
        pred_va_o = P.forward_recipe(bl_va_o, unpacked_rec, luma=luma, grid_model=args.grid_model,
                                     w1_q10=anchor_w1_q10, gamma_slot="still_sub1")
        source_diag["frozen_original_valid_in_gamut_count"] = int(orig_ig_m.sum())
        source_diag["frozen_original_valid_total_count"] = int(len(orig_ig_m))
        if np.any(orig_ig_m):
            source_diag["frozen_original_valid_in_gamut_score"] = E.score(pred_va_o[orig_ig_m], tgt_va_o[orig_ig_m])
        source_diag["frozen_original_valid_all_including_clipped_score"] = E.score(pred_va_o, tgt_va_o)
    if source_diag:
        report["source_diagnostics"] = source_diag

    gm = report["grid_metrics"]
    if args.blind_holdout:
        tu_s = report["tune_4stage_unpacked"]
        summary_line = (
            f"Unpacked Blind-Holdout Fit (valid masked with NaN): tune dE00 {tu_s['de00_mean']:.2f} "
            f"(p95 {tu_s['de00_p95']:.2f}, d2={gm['d2_mean']:.2f})"
        )
    else:
        b = report["baseline_st_vs_target_valid"]
        s3 = report["stages123_only_valid"]
        f4 = report["final_4stage_valid"]
        sa = report["style_acceptance"]
        gray_str = f"{sa['grayscale_de00_mean']:.2f}" if sa["grayscale_de00_mean"] is not None else "N/A"
        blk_str = f"{sa['black_point_max_channel_err_255']:.1f}" if sa["black_point_max_channel_err_255"] is not None else "N/A"
        summary_line = (
            f"Unpacked Valid dE00: baseline {b['de00_mean']:.2f} -> stages1-3 {s3['de00_mean']:.2f} "
            f"-> 4-stage {f4['de00_mean']:.2f} (p95 {f4['de00_p95']:.2f}, d2={gm['d2_mean']:.2f}, "
            f"gray={gray_str}, blackErr255={blk_str})"
        )

    out_path = args.output
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(format_zvelook(recipe), encoding="utf-8")
    report_path = out_path.with_suffix(".fit.json")
    report_path.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    print(f"Saved {out_path} (sha256 {recipe['payload_sha256'][:12]}...)")
    print(summary_line)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except ValueError as exc:
        print(f"error: {exc}", file=sys.stderr)
        raise SystemExit(2)
