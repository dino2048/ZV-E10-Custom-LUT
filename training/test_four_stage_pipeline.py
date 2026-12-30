"""End-to-end offline tests for the full 4-stage ZV-E10 look training pipeline.

Verifies:
  1. pipeline_model primitives (HSV, sRGB, Gamma, Chroma, Grid 405x3 <-> u32 round-trip).
  2. Standard ST inversion identity check (forward_four_stage reproduces ST with 0 error).
  3. Synthetic film-like 3D .cube -> fit_look.py -> .zvelook -> pack_bundle.py -> ZVLOOK01 .bin.
  4. Synthetic DCP profile parsing and rendering via dcp_reader.py.
"""
from __future__ import annotations

import json
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import zlib

import numpy as np

HERE = Path(__file__).resolve().parent
TOOLS = HERE.parent / "tools"
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(TOOLS))

import cube_parser as C
import dcp_reader as D
import evaluate_fit as E
import fit_look as FL
import pipeline_model as P
from zve10_look_schema import BUNDLE_MAGIC, validate_recipe


def synthetic_film_look(rgb: np.ndarray) -> np.ndarray:
    """Synthetic film-like grade: S-curve contrast + warm highlights + cool shadows + green-to-teal shift."""
    x = np.clip(rgb, 0.0, 1.0)
    # Mild S-curve contrast + slight black lift
    s = 0.03 + 0.95 * (3 * x * x - 2 * x * x * x) * 0.45 + 0.55 * (0.03 + 0.95 * x)
    # Split toning: warm highlights, cool cyan shadows
    luma = (0.299 * s[:, 0] + 0.587 * s[:, 1] + 0.114 * s[:, 2])[:, None]
    warm = np.array([[0.04, 0.01, -0.04]]) * luma
    cool = np.array([[-0.03, 0.01, 0.04]]) * (1.0 - luma)
    out = s + warm + cool
    # Slight green->teal shift
    g_excess = np.maximum(out[:, 1] - np.maximum(out[:, 0], out[:, 2]), 0.0)
    out[:, 2] += 0.18 * g_excess
    out[:, 0] -= 0.08 * g_excess
    return np.clip(out, 0.0, 1.0)


def test_primitives():
    rng = np.random.default_rng(42)
    rgb = rng.uniform(0.0, 1.0, (200, 3))
    assert np.allclose(P.srgb_encode(P.srgb_decode(rgb)), rgb, atol=1e-7)
    assert np.allclose(P.hsv_to_rgb(P.rgb_to_hsv(rgb)), rgb, atol=1e-7)

    grid = rng.integers(-64, 64, (405, 3))
    words = P.encode_grid_u32(grid)
    assert len(words) == 405
    assert all(0 <= w <= 0x007F7F7F for w in words)
    decoded = P.decode_grid_u32(words)
    assert np.array_equal(grid, decoded)

    # Nonlinear chroma companding round-trip, analytic derivative, and apply_grid vs interpolate_grid parity.
    ycc = rgb @ P.M_RGB2YCC.T
    z = P.compress_ycc(ycc)
    assert np.allclose(P.expand_ycc(z), ycc, atol=1e-12)
    eps = 1e-6
    deriv = P.expand_ycc_deriv(z)
    for ch in range(3):
        zp, zm = z.copy(), z.copy()
        zp[:, ch] += eps
        zm[:, ch] -= eps
        num = (P.expand_ycc(zp)[:, ch] - P.expand_ycc(zm)[:, ch]) / (2.0 * eps)
        assert np.allclose(deriv[:, ch], num, atol=1e-6), f"expand_ycc_deriv mismatch on channel {ch}"
    for mode in ("nonlinear", "linear"):
        a_out = P.apply_grid(rgb, grid, grid_model=mode)
        i_out = P.interpolate_grid(grid, grid_model=mode)(rgb)
        assert np.allclose(a_out, i_out, atol=1e-12), f"apply_grid vs interpolate_grid mismatch ({mode})"

    calib = P.load_reference_calibration()
    axis = P.build_gamma_axis(calib["gamma_axis_exponents"])
    luma = np.asarray(calib["chroma_luma_weights"], dtype=np.float64)
    # Test full 4-stage ST inversion (including 8-term Still ST chroma) on reachable ST colors.
    base_gt = rng.uniform(0.02, 0.50, (200, 3))
    st_out = P.forward_four_stage(base_gt, calib["st_seed_matrix_q10"], calib["st_seed_coef"],
                                  P.STOCK_GAMMA, axis=axis, luma=luma)
    base = FL.invert_st_to_base_linear(st_out, calib["st_seed_matrix_q10"], axis,
                                       st_coef8=calib["st_seed_coef"], luma=luma)
    recon = P.forward_four_stage(base, calib["st_seed_matrix_q10"], calib["st_seed_coef"],
                                 P.STOCK_GAMMA, axis=axis, luma=luma)
    assert np.abs(recon - st_out).max() < 0.01 and np.abs(recon - st_out).mean() < 0.002, np.abs(recon - st_out).max()
    # Verify exact ZV-E10 Still ST slot 0 recovery under measured 6500K Daylight w1_q10=1348 anchoring.
    st_c24 = FL.encode_dynamic_coef24(calib["st_seed_coef"], calib["st_chroma_deltas"], anchor_w1_q10=P.DAYLIGHT_W1_Q10)
    assert st_c24 == [29, -40, -31, 9, -34, -9, 20, -35,
                      -20, 21, -33, 26, 1, -22, -5, -3,
                      -34, 22, -11, -18, 20, -33, 6, -11], st_c24
    np.testing.assert_array_equal(P.daylight_coef8({"coef24": st_c24}), np.asarray(calib["st_seed_coef"]))
    print("PASS primitives, exact Still ST slot-0 coef24 & 4-stage ST round-trip")


def test_dcp_reader():
    """Build synthetic DCPs (tone curve + encoding=1 HueSatTable) and verify DNG-compliant rendering."""
    curve = np.array([[0.0, 0.0], [0.25, 0.20], [0.75, 0.80], [1.0, 1.0]], dtype="<f4")
    curve_bytes = curve.tobytes()
    name_bytes = b"Synthetic DCP\x00"
    off_name = 38
    off_curve = off_name + len(name_bytes)
    header = struct.pack("<2sHI", b"II", 0x4352, 8)
    ifd = struct.pack("<H", 2)
    ifd += struct.pack("<HHII", 50936, 2, len(name_bytes), off_name)
    ifd += struct.pack("<HHII", 50940, 11, curve.size, off_curve)
    ifd += struct.pack("<I", 0)
    raw_dcp = header + ifd + name_bytes + curve_bytes

    dcp = D.DcpTarget("synthetic.dcp", profile_bytes=raw_dcp)
    assert dcp.name == "Synthetic DCP"
    assert dcp.describe()["tone_curve_points"] == 4
    pts = np.array([[0.0, 0.0, 0.0], [0.25, 0.25, 0.25], [0.5, 0.5, 0.5], [1.0, 1.0, 1.0]])
    out = dcp.render(pts, ev=0.0)
    assert out.shape == (4, 3) and np.all((out >= 0.0) & (out <= 1.0))
    assert out[0].max() < 1e-6 and out[-1].min() > 0.999

    # P0-01 regression: encoding=1 must compute H and S in linear RGB and sRGB-compand V ONLY.
    # Build a 12-hue x 2-sat x 3-val table where ONLY hue bin 1 (H=30 deg pure linear orange) shifts +12 deg;
    # hue bin 2 (H=60 deg yellow, where buggy per-channel srgb_encode falsely moved orange to 43.8 deg) has 0 shift.
    tbl = np.tile([0.0, 1.0, 1.0], (3, 12, 2, 1))
    tbl[:, 1, 1, 0] = 12.0  # +12 deg ONLY at H=30 deg, S=1.0
    hst = D.HueSatTable((12, 2, 3), tbl.ravel(), encoding=1)
    orange_lin = np.array([[0.50, 0.25, 0.00]])  # exact linear H=30.0 deg, S=1.0, V=0.50
    shifted = hst.apply(orange_lin)
    hsv_after = P.rgb_to_hsv(shifted)[0]
    assert abs(hsv_after[0] - 42.0) < 1e-9 and abs(hsv_after[1] - 1.0) < 1e-9 and abs(hsv_after[2] - 0.50) < 1e-7, hsv_after

    # P1-1 regression: bijective radial gamut retraction must eliminate out-of-gamut base_dcp clipping collisions
    boost_tbl = np.tile([0.0, 1.45, 1.0], (3, 6, 3, 1)).astype("<f4")
    dims_b = struct.pack("<3I", 6, 3, 3)
    enc_b = struct.pack("<I", 1)
    t_bytes = boost_tbl.tobytes()
    off_d = 8 + 2 + 3 * 12 + 4
    off_t = off_d + len(dims_b)
    ifd_b = (
        struct.pack("<2sHIH", b"II", 0x4352, 8, 3)
        + struct.pack("<HHII", 50981, 4, 3, off_d)
        + struct.pack("<HHII", 50982, 11, boost_tbl.size, off_t)
        + struct.pack("<HHII", 51108, 4, 1, 1)
        + struct.pack("<I", 0)
        + dims_b + t_bytes
    )
    boost_dcp = D.DcpTarget("boost.dcp", profile_bytes=ifd_b)
    col_pts = np.array([[0.0, 0.9375, 0.125], [0.0, 1.0, 0.375], [0.96, 0.06, 0.35]])
    pp_ret, r_diag = FL.retract_prophoto_to_unclipped_base_gamut(col_pts, boost_dcp, ev_eff=0.0)
    assert r_diag["post_retract_base_clip_rate"] == 0.0, r_diag
    rendered_ret = boost_dcp.render(pp_ret, ev=0.0)
    assert not np.allclose(rendered_ret[0], rendered_ret[1], atol=1e-3), rendered_ret
    print("PASS dcp_reader synthetic DCP, DNG encoding=1 linear-HSV & bijective gamut retraction")


def test_cube_to_zvelook_to_bundle():
    with tempfile.TemporaryDirectory() as tmp:
        tmp_dir = Path(tmp)
        cube_path = tmp_dir / "synthetic_film.cube"
        look_path = tmp_dir / "synthetic_film.zvelook"
        bundle_path = tmp_dir / "test_bundle.bin"

        C.write_cube(cube_path, C.functional_cube(synthetic_film_look, size=17, title="SyntheticFilm"))

        cmd_fit = [
            sys.executable, "-B", str(HERE / "fit_look.py"),
            "--cube", str(cube_path),
            "--id", "test-film",
            "--name", "Test Film",
            "--fast",
            "--joint-polish", "1",
            "-o", str(look_path),
        ]
        res = subprocess.run(cmd_fit, capture_output=True, text=True, check=True)
        print(res.stdout.strip())

        recipe = validate_recipe(json.loads(look_path.read_text(encoding="utf-8")))
        report = json.loads(look_path.with_suffix(".fit.json").read_text(encoding="utf-8"))
        base_de = report["baseline_st_vs_target_valid"]["de00_mean"]
        s3_de = report["stages123_only_valid"]["de00_mean"]
        f4_de = report["final_4stage_valid"]["de00_mean"]
        assert f4_de < base_de * 0.25, f"expected strong dE00 drop: {base_de:.2f} -> {f4_de:.2f}"
        assert f4_de <= s3_de + 0.05, f"4-stage should not degrade stages1-3: {s3_de:.2f} -> {f4_de:.2f}"
        assert report["grid_model"] == "nonlinear"
        assert recipe["id"] == "test-film"
        assert recipe["schema"] == "zve10-look/2" and "coef" not in recipe
        calib = P.load_reference_calibration()
        expected_deltas = list(calib["st_chroma_deltas"])
        assert recipe["coef24"][8:] == expected_deltas
        effective_p0 = [value + correction for value, correction in
                        zip(recipe["coef24"][:8], [-32] * 4 + [128] * 4)]
        np.testing.assert_array_equal(P.reference_coef8({"coef": effective_p0}),
                                      P.reference_coef8({**recipe, "coef24": recipe["coef24"][:8] + [1] * 16}))
        np.testing.assert_array_equal(P.daylight_coef8(recipe),
                                      np.asarray(report["effective_daylight_coef8"]))

        warm_path = tmp_dir / "warm.zvelook"
        subprocess.run(cmd_fit[:-2] + ["--warm-start", str(look_path), "-o", str(warm_path)],
                       capture_output=True, text=True, check=True)
        warm_recipe = validate_recipe(json.loads(warm_path.read_text(encoding="utf-8")))
        assert warm_recipe["schema"] == "zve10-look/2" and len(warm_recipe["coef24"]) == 24
        assert warm_recipe["coef24"][8:] == expected_deltas
        print("PASS new v2 recipe is accepted by --warm-start")

        cmd_pack = [
            sys.executable, "-B", str(TOOLS / "pack_bundle.py"),
            str(look_path), "-o", str(bundle_path),
        ]
        res_pack = subprocess.run(cmd_pack, capture_output=True, text=True, check=True)
        print(res_pack.stdout.strip())

        raw_bin = bundle_path.read_bytes()
        assert raw_bin[:8] == BUNDLE_MAGIC
        assert struct.unpack_from("<24h", raw_bin, 20 + 2152) == tuple(recipe["coef24"])
        expected_crc = zlib.crc32(raw_bin[:-4]) & 0xFFFFFFFF
        stored_crc, = struct.unpack_from("<I", raw_bin, len(raw_bin) - 4)
        assert expected_crc == stored_crc
        assert "grid_metrics" in report and "d2_mean" in report["grid_metrics"]
        assert "matrix_rowsum_spread" in report
        print(f"PASS end-to-end .cube -> .zvelook -> ZVLOOK01 .bin (dE00 {base_de:.2f} -> {s3_de:.2f} -> {f4_de:.2f}, d2={report['grid_metrics']['d2_mean']:.2f})")

        # Phase 3: --base-cube relative difference (same base & target -> near-identity fit)
        rel_path = tmp_dir / "rel_id.zvelook"
        subprocess.run([
            sys.executable, "-B", str(HERE / "fit_look.py"),
            "--cube", str(cube_path),
            "--base-cube", str(cube_path),
            "--id", "rel-id", "--name", "Rel ID",
            "--fast", "-o", str(rel_path),
        ], capture_output=True, text=True, check=True)
        rel_rep = json.loads(rel_path.with_suffix(".fit.json").read_text(encoding="utf-8"))
        assert rel_rep["baseline_st_vs_target_valid"]["de00_mean"] < 1e-6
        assert rel_rep["final_4stage_valid"]["de00_mean"] < 0.40, rel_rep["final_4stage_valid"]
        print("PASS --base-cube relative difference fit")

        # Phase 3: S-Log3 .cube path
        slog_path = tmp_dir / "slog_test.zvelook"
        subprocess.run([
            sys.executable, "-B", str(HERE / "fit_look.py"),
            "--cube", str(cube_path),
            "--cube-space", "slog3",
            "--id", "slog-test", "--name", "SLog Test",
            "--fast", "--no-grid", "-o", str(slog_path),
        ], capture_output=True, text=True, check=True)
        assert validate_recipe(json.loads(slog_path.read_text(encoding="utf-8")))["id"] == "slog-test"
        # S-Gamut3.Cine primary regression (#24-10) + Planar/Tiled 16-bit TIFF rejection (#24-11)
    id_cube = type("IdCube", (), {"sample": staticmethod(lambda pts: np.asarray(pts, dtype=np.float64))})()
    blue_s = FL.apply_slog3_cube(np.array([[0.0, 0.0, 1.0]]), id_cube)[0] * 1023.0
    assert np.allclose(blue_s, [352.87, 402.43, 589.31], atol=0.15), blue_s

    import calibrate_model as CM
    with tempfile.TemporaryDirectory() as t_tiff:
        # Minimal uncompressed 2x2 16-bit PlanarConfiguration=2 TIFF must raise ValueError (not misread)
        pix_p = np.zeros((3, 4), dtype="<u2").tobytes()
        off_p = 8 + 2 + 8 * 12 + 4
        ifd_p = (
            struct.pack("<2sHIH", b"II", 42, 8, 8)
            + struct.pack("<HHII", 256, 4, 1, 2)
            + struct.pack("<HHII", 257, 4, 1, 2)
            + struct.pack("<HHII", 258, 3, 3, off_p)
            + struct.pack("<HHII", 259, 3, 1, 1)
            + struct.pack("<HHII", 262, 3, 1, 2)
            + struct.pack("<HHII", 273, 4, 1, off_p + 6)
            + struct.pack("<HHII", 277, 3, 1, 3)
            + struct.pack("<HHII", 284, 3, 1, 2)
            + struct.pack("<I", 0)
            + struct.pack("<3H", 16, 16, 16) + pix_p
        )
        p_planar = Path(t_tiff) / "planar16.tif"
        p_planar.write_bytes(ifd_p)
        try:
            CM.read_rgb_image(p_planar)
            raise AssertionError("planar 16-bit TIFF should have raised ValueError")
        except ValueError:
            pass
    print("PASS --cube-space slog3 path & 16-bit TIFF layout guards")


def test_invert_grid_and_xmp_reader():
    import xmp_reader as X

    # Phase 1: invert_grid round-trip accuracy
    rng = np.random.default_rng(42)
    pts = rng.uniform(0.08, 0.92, size=(256, 3))
    grid = np.zeros((405, 3), dtype=int)
    grid[:, 0] = 3
    grid[:, 1] = -4
    grid[:, 2] = 5
    fwd = P.apply_grid(pts, grid, grid_model="nonlinear")
    rec = P.invert_grid(fwd, grid, grid_model="nonlinear", iterations=14)
    err = float(np.max(np.abs(rec - pts)))
    assert err < 2e-3, f"invert_grid round-trip error too large: {err}"
    print(f"PASS invert_grid nonlinear round-trip (max err {err:.2e})")

    # P0-02 regression: zero-residual dng_rgb_table (all uint16 deltas == 0) MUST reconstruct exact identity!
    size = 9
    zero_deltas_payload = (
        struct.pack("<4I", 1, 1, 3, size)
        + bytes(size * size * size * 3 * 2)
        + struct.pack("<3I2d", 4, 4, 0, 0.0, 2.0)  # Rec2020 / Rec2020 / clip
    )
    comp0 = struct.pack("<I", len(zero_deltas_payload)) + zlib.compress(zero_deltas_payload)
    b85_0 = X.encode_acr_b85(comp0)

    # Non-trivial color-managed dng_rgb_table packed via pack_dng_rgb_table_payload
    lin = np.linspace(0.0, 1.0, 5)
    rr, gg, bb = np.meshgrid(lin, lin, lin, indexing="ij")
    tbl = np.stack([
        np.clip(rr * 1.04, 0.0, 1.0),
        np.clip(gg * 0.99, 0.0, 1.0),
        np.clip(bb * 0.95, 0.0, 1.0),
    ], axis=-1)
    payload = X.pack_dng_rgb_table_payload(tbl, primaries="Rec2020", gamma="Rec2020", gamut="clip")
    comp = struct.pack("<I", len(payload)) + zlib.compress(payload)
    b85 = X.encode_acr_b85(comp)
    assert X.decode_acr_b85(b85) == comp

    def _wrap_xml(h_str: str, payload_b85: str) -> str:
        return (
            '<x:xmpmeta xmlns:x="adobe:ns:meta/">'
            '<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
            '<rdf:Description xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/" '
            f'crs:RGBTable="{h_str}" crs:Table_{h_str}="{payload_b85}"/>'
            '</rdf:RDF></x:xmpmeta>'
        )

    with tempfile.TemporaryDirectory() as tmp:
        id_xmp = Path(tmp) / "zero_residual.xmp"
        id_xmp.write_text(_wrap_xml("ZEROHASH", b85_0), encoding="utf-8")
        parsed_id, _ = X.parse_xmp_rgb_table(id_xmp)
        gray_bw = np.array([[0.0, 0.0, 0.0], [0.5, 0.5, 0.5], [1.0, 1.0, 1.0]])
        np.testing.assert_allclose(X.apply_xmp_to_srgb(gray_bw, parsed_id), gray_bw, atol=2e-5)

        xmp_path = Path(tmp) / "synthetic.xmp"
        xmp_path.write_text(_wrap_xml("TESTHASH", b85), encoding="utf-8")
        parsed, title = X.parse_xmp_rgb_table(xmp_path)
        assert title == "synthetic" and parsed.shape == (5, 5, 5, 3)
        assert parsed.primaries == "Rec2020" and parsed.gamma == "Rec2020"
        np.testing.assert_allclose(parsed.table, tbl, atol=1e-4)
        out = X.apply_xmp_to_srgb(pts[:16], parsed)
        assert out.shape == (16, 3) and np.all((out >= 0.0) & (out <= 1.0))

        xmp_look = Path(tmp) / "xmp_look.zvelook"
        subprocess.run([
            sys.executable, "-B", str(HERE / "fit_look.py"),
            "--xmp", str(xmp_path),
            "--id", "test-xmp", "--name", "Test XMP",
            "--fast", "--no-grid", "-o", str(xmp_look),
        ], capture_output=True, text=True, check=True)
        assert validate_recipe(json.loads(xmp_look.read_text(encoding="utf-8")))["id"] == "test-xmp"
    print("PASS xmp_reader zero-residual identity, Rec2020 color management & --xmp CLI fit")


def test_audit_regressions():
    """Permanent regressions for ELF STOCK_GAMMA/FL_SEG, 3072 zero-drift, C-semantic v2 check, 6-pair disjointness, non-convex DCP domain, low-strength v2 chroma, 8/16-bit PNG & degenerate TIFF gates."""
    from build_release import extract_elf32_symbol_bytes, verify_ko_stock_gamma
    import calibrate_model as CM
    import xmp_reader as X
    from zve10_look_schema import pack_bundle

    # 1. P0 + P2-1: C fl4_data.h == Python STOCK_GAMMA & FL_SEG == prebuilt/zvc_fl4.ko ELF .rodata symbols + tamper gate!
    c_hdr = (HERE.parent / "src" / "fl4_kmod" / "fl4_data.h").read_text(encoding="utf-8")
    c_vals = [int(x) for x in re.findall(r"(\d+)u", c_hdr.split("STOCK_GAMMA[96]")[1].split("};")[0])]
    assert c_vals == P.STOCK_GAMMA.tolist(), "C fl4_data.h STOCK_GAMMA diverged from Python STOCK_GAMMA"
    ko_path = HERE.parent / "prebuilt" / "zvc_fl4.ko"
    verify_ko_stock_gamma(ko_path)
    elf_vals = list(struct.unpack("<96I", extract_elf32_symbol_bytes(ko_path.read_bytes(), "STOCK_GAMMA")))
    assert elf_vals == P.STOCK_GAMMA.tolist(), f"prebuilt/zvc_fl4.ko ELF STOCK_GAMMA stale at index 79={elf_vals[79]}"
    fl_seg_vals = list(struct.unpack("<9I", extract_elf32_symbol_bytes(ko_path.read_bytes(), "FL_SEG")))
    assert fl_seg_vals == [2, 2, 4, 3, 4, 4, 3, 4, 3], fl_seg_vals

    # Tampering FL_SEG[0] (2 -> 3) in a copy of zvc_fl4.ko MUST be rejected by verify_ko_stock_gamma!
    with tempfile.TemporaryDirectory() as tmp_elf:
        ko_raw = bytearray(ko_path.read_bytes())
        seg_bytes = extract_elf32_symbol_bytes(bytes(ko_raw), "FL_SEG")
        seg_off = bytes(ko_raw).find(seg_bytes)
        assert seg_off > 0
        ko_raw[seg_off] = 3
        bad_ko = Path(tmp_elf) / "tampered_fl_seg.ko"
        bad_ko.write_bytes(bytes(ko_raw))
        try:
            verify_ko_stock_gamma(bad_ko)
            raise AssertionError("verify_ko_stock_gamma failed to reject tampered FL_SEG[0]=3")
        except SystemExit:
            pass
    non_id_gamma = np.minimum(1023, (P.STOCK_GAMMA * 92) // 100)
    for strength in range(1, 11):
        blend = (strength * 52429 + 256) >> 9
        st_blend = P.STOCK_GAMMA + (((elf_vals - P.STOCK_GAMMA) * 0 + (P.STOCK_GAMMA - np.asarray(elf_vals)) * blend + 512) >> 10)
        np.testing.assert_array_equal(P.resample_gamma_g0s1(st_blend), P.STOCK_GAMMA_SUB1)
        nid_blend = np.asarray(elf_vals) + (((non_id_gamma - np.asarray(elf_vals)) * blend + 512) >> 10)
        assert int(nid_blend[79]) <= 961 and int(P.resample_gamma_g0s1(nid_blend)[71]) == int(nid_blend[79])

    # 2. P0-04, P1-5 & P2-15: 3,072 zero-drift coef24 + inner/outer CRC + all 5 C-loader semantic violations!
    calib = P.load_reference_calibration()
    for ch in range(8):
        lo, hi = (-256, 255) if ch < 4 else (0, 255)
        for v in range(lo, hi + 1):
            eff = [0, 0, 0, 0, 64, 64, 64, 64]
            eff[ch] = v
            c24 = FL.encode_dynamic_coef24(eff, calib["st_chroma_deltas"], anchor_w1_q10=P.DAYLIGHT_W1_Q10)
            assert int(P.daylight_coef8({"coef24": c24}, w1_q10=P.DAYLIGHT_W1_Q10)[ch]) == v

    rec_dummy = validate_recipe({
        "schema": "zve10-look/2", "id": "crc-test", "name": "CRC Test", "revision": 1,
        "matrix": calib["st_seed_matrix_q10"],
        "coef24": FL.encode_dynamic_coef24(calib["st_seed_coef"], calib["st_chroma_deltas"]),
        "gamma96": P.STOCK_GAMMA.tolist(), "grid_enabled": False, "grid_1620": [],
    })
    raw_b = bytearray(pack_bundle([rec_dummy]))
    assert P.unpack_bundle_bytes(bytes(raw_b))[0]["id"] == "crc-test"

    # Outer CRC failure alone
    bad_outer = bytearray(raw_b)
    bad_outer[-1] ^= 1
    try:
        P.unpack_bundle_bytes(bytes(bad_outer))
        raise AssertionError("failed to reject outer bundle CRC corruption")
    except ValueError as exc:
        assert "bundle CRC32" in str(exc)

    # Inner entry CRC failure WITH valid recomputed outer bundle CRC!
    bad_inner = bytearray(raw_b)
    bad_inner[20 + 148] ^= 1
    struct.pack_into("<I", bad_inner, len(bad_inner) - 4, zlib.crc32(bad_inner[:-4]) & 0xFFFFFFFF)
    try:
        P.unpack_bundle_bytes(bytes(bad_inner))
        raise AssertionError("failed to reject inner entry CRC corruption")
    except ValueError as exc:
        assert "entry 0 CRC32" in str(exc)

    # All 5 C-loader semantic violations WITH valid recomputed inner AND outer CRCs!
    for mut_off, mut_val in ((100, 1), (110, 1), (109, 0), (535, 255), (151, 1)):
        bad_sem = bytearray(raw_b)
        bad_sem[20 + mut_off] = mut_val
        entry_body = bytes(bad_sem[20:20 + 2200])
        struct.pack_into("<I", bad_sem, 20 + 2200, zlib.crc32(entry_body) & 0xFFFFFFFF)
        struct.pack_into("<I", bad_sem, len(bad_sem) - 4, zlib.crc32(bad_sem[:-4]) & 0xFFFFFFFF)
        try:
            P.unpack_bundle_bytes(bytes(bad_sem))
        except ValueError:
            pass
        else:
            raise AssertionError(f"unpack_bundle_bytes accepted C-illegal mutation at entry+{mut_off}={mut_val}")

    # v1 bundle must be rejected when require_v2=True (matching zvc_parse_bundle -93)
    v1_entry = bytearray(2156)
    v1_entry[:8] = b"v1-test\x00"
    v1_entry[32:40] = b"V1 Test\x00"
    struct.pack_into("<II", v1_entry, 96, 1, 0)
    v1_entry[109] = 10
    struct.pack_into("<9h", v1_entry, 112, *calib["st_seed_matrix_q10"])
    struct.pack_into("<8h", v1_entry, 132, *calib["st_seed_coef"])
    struct.pack_into("<96I", v1_entry, 148, *P.STOCK_GAMMA.tolist())
    struct.pack_into("<I", v1_entry, 2152, zlib.crc32(v1_entry[:2152]) & 0xFFFFFFFF)
    v1_hdr = struct.pack("<8sIII", b"ZVLOOK01", 1, 1, 2156)
    v1_body = v1_hdr + bytes(v1_entry)
    v1_bundle = v1_body + struct.pack("<I", zlib.crc32(v1_body) & 0xFFFFFFFF)
    assert P.unpack_bundle_bytes(v1_bundle, require_v2=False)[0]["id"] == "v1-test"
    try:
        P.unpack_bundle_bytes(v1_bundle, require_v2=True)
        raise AssertionError("require_v2=True failed to reject v1 bundle")
    except ValueError as exc:
        assert "-93" in str(exc)

    # P1-4: Low-strength (1, 5, 10) & saturation v2 dynamic-chroma C-kernel replay golden vectors!
    st_c24 = FL.encode_dynamic_coef24(calib["st_seed_coef"], calib["st_chroma_deltas"], anchor_w1_q10=P.DAYLIGHT_W1_Q10)
    rec_st_v2 = validate_recipe({
        "schema": "zve10-look/2", "id": "st-v2", "name": "ST V2", "revision": 1,
        "matrix": [1024, 0, 0, 0, 1024, 0, 0, 0, 1024],
        "coef24": st_c24,
        "gamma96": P.STOCK_GAMMA.tolist(),
        "grid_enabled": False, "grid_1620": [],
    })
    probe_lin = np.array([[0.18, 0.12, 0.08], [0.06, 0.15, 0.24], [0.35, 0.20, 0.30]], dtype=np.float64)
    luma_arr = np.asarray(calib["chroma_luma_weights"], dtype=np.float64)
    for s10, exp_c8 in (
        (1, [-3, -4, -11, 1, 125, 124, 129, 124]),
        (5, [-15, -22, -53, 6, 112, 109, 135, 109]),
        (10, [-30, -45, -107, 11, 95, 90, 141, 89]),
    ):
        got = P.forward_recipe(probe_lin, rec_st_v2, luma=luma_arr, gamma_slot="still_sub1", strength10=s10)
        ref = P.forward_four_stage(probe_lin, [1024, 0, 0, 0, 1024, 0, 0, 0, 1024], exp_c8,
                                   P.STOCK_GAMMA_SUB1, axis=P.G0S1_GAMMA_AXIS, luma=luma_arr)
        np.testing.assert_allclose(got, ref, atol=1e-15)

    # N=2 XMP must be explicitly rejected
    try:
        X.identity_nop_u16(2)
        raise AssertionError("failed to reject N=2 dng_rgb_table")
    except ValueError:
        pass

    # 3. P1-1, P1-3, P1-05: 6-pair zero intersection + Zero validation leakage + Matte near-black smoothness!
    axis = P.build_gamma_axis(calib["gamma_axis_exponents"])
    luma = np.asarray(calib["chroma_luma_weights"], dtype=np.float64)
    raw_s, tr, tu, va = FL.build_synthetic_samples(fast=True)
    g256_srgb = np.repeat(((np.arange(256, dtype=np.float64) + 0.5) / 256.0)[:, None], 3, axis=1)
    r256_srgb = np.repeat((np.arange(256, dtype=np.float64) / 255.0)[:, None], 3, axis=1)
    base_s, inv_d = FL.invert_st_to_base_linear(
        raw_s, calib["st_seed_matrix_q10"], axis, st_coef8=calib["st_seed_coef"], luma=luma, return_diagnostics=True,
    )
    g256_base = FL.invert_st_to_base_linear(g256_srgb, calib["st_seed_matrix_q10"], axis, st_coef8=calib["st_seed_coef"], luma=luma)
    r256_base = FL.invert_st_to_base_linear(r256_srgb, calib["st_seed_matrix_q10"], axis, st_coef8=calib["st_seed_coef"], luma=luma)
    tgt_matte = np.clip(0.12 + 0.82 * raw_s, 0.0, 1.0)
    tr, tu, va, hyg = FL.enforce_partition_and_collision_hygiene(
        raw_s, raw_s, tgt_matte, base_s, inv_d, tr, tu, va,
        gray256_probe=(g256_srgb, g256_srgb, g256_base),
    )
    assert hyg["verified_6pair_zero_intersection"] is True

    tgt_poisoned = tgt_matte.copy()
    tgt_poisoned[va] = np.array([1.0, 0.0, 1.0])
    indep_eval = (g256_base, np.clip(0.12 + 0.82 * g256_srgb, 0.0, 1.0), r256_base, np.clip(0.12 + 0.82 * r256_srgb, 0.0, 1.0))

    r_clean, rep_clean = FL.fit_look(
        base_s, raw_s, tgt_matte, tr, tu, va,
        look_id="matte", name="Matte", calib=calib,
        max_nfev=60, refine_maxiter=20, joint_polish_rounds=1,
        independent_gray_eval=indep_eval,
    )
    r_pois, _ = FL.fit_look(
        base_s, raw_s, tgt_poisoned, tr, tu, va,
        look_id="matte", name="Matte", calib=calib,
        max_nfev=60, refine_maxiter=20, joint_polish_rounds=1,
    )
    assert r_clean["payload_sha256"] == r_pois["payload_sha256"], "Validation set leaked into trained recipe!"
    nb_diag = rep_clean["style_acceptance"]["near_black_steps_0_16"]
    assert nb_diag["max_abs_luma_err_255"] <= 3.0, nb_diag
    assert rep_clean["style_acceptance"]["full_ramp_0_255_diagnostic"]["strictly_monotonic"] is True
    assert rep_clean["style_acceptance"]["unseen_gray256_half_ramp"]["strictly_monotonic"] is True

    # 4. P1-4 & P1-12: 16-bit Deflate TIFF + 16-bit PNG full precision + explicit rejection of Adam7 interlaced & bad IDAT CRC!
    arr16 = np.linspace(0, 65535, 16 * 12 * 3, dtype=np.uint16).reshape(12, 16, 3)
    with tempfile.TemporaryDirectory() as tmp:
        z_strip = zlib.compress(arr16.astype("<u2").tobytes())
        bps_off = 8 + 2 + 8 * 12 + 4
        strip_off = bps_off + 6
        tiff_b = struct.pack("<2sHIH", b"II", 42, 8, 8)
        tiff_b += struct.pack("<HHII", 256, 4, 1, 16)
        tiff_b += struct.pack("<HHII", 257, 4, 1, 12)
        tiff_b += struct.pack("<HHII", 258, 3, 3, bps_off)
        tiff_b += struct.pack("<HHII", 259, 3, 1, 8)
        tiff_b += struct.pack("<HHII", 262, 3, 1, 2)
        tiff_b += struct.pack("<HHII", 273, 4, 1, strip_off)
        tiff_b += struct.pack("<HHII", 277, 3, 1, 3)
        tiff_b += struct.pack("<HHII", 279, 4, 1, len(z_strip))
        tiff_b += struct.pack("<I3H", 0, 16, 16, 16) + z_strip
        tif16_p = Path(tmp) / "comp16.tif"
        tif16_p.write_bytes(tiff_b)
        read_tif = CM.read_rgb_image(tif16_p)
        assert np.max(np.abs(read_tif - arr16.astype(np.float64) / 65535.0)) < 1e-7

        def _png_chunk(ct: bytes, payload_b: bytes) -> bytes:
            return struct.pack(">I", len(payload_b)) + ct + payload_b + struct.pack(">I", zlib.crc32(ct + payload_b) & 0xFFFFFFFF)
        raw_rows = b"".join(b"\x00" + arr16[y].astype(">u2").tobytes() for y in range(12))
        png_b = (
            b"\x89PNG\r\n\x1a\n"
            + _png_chunk(b"IHDR", struct.pack(">IIBBBBB", 16, 12, 16, 2, 0, 0, 0))
            + _png_chunk(b"IDAT", zlib.compress(raw_rows))
            + _png_chunk(b"IEND", b"")
        )
        png16_p = Path(tmp) / "img16.png"
        png16_p.write_bytes(png_b)
        read_png = CM.read_rgb_image(png16_p)
        assert np.max(np.abs(read_png - arr16.astype(np.float64) / 65535.0)) < 1e-7

        # Corrupted IDAT CRC must raise ValueError
        bad_png = bytearray(png_b)
        bad_png[-14] ^= 1
        bad_png_p = Path(tmp) / "bad_crc.png"
        bad_png_p.write_bytes(bytes(bad_png))
        try:
            CM.read_rgb_image(bad_png_p)
            raise AssertionError("failed to reject corrupted 16-bit PNG IDAT CRC")
        except ValueError:
            pass

        # Adam7 interlaced 16-bit PNG (interlace=1) must raise ValueError instead of silent 8-bit downgrade
        adam7_b = (
            b"\x89PNG\r\n\x1a\n"
            + _png_chunk(b"IHDR", struct.pack(">IIBBBBB", 16, 12, 16, 2, 0, 0, 1))
            + _png_chunk(b"IDAT", zlib.compress(raw_rows))
            + _png_chunk(b"IEND", b"")
        )
        adam7_p = Path(tmp) / "adam7.png"
        adam7_p.write_bytes(adam7_b)
        try:
            CM.read_rgb_image(adam7_p)
            raise AssertionError("failed to reject 16-bit Adam7 interlaced PNG")
        except ValueError as exc:
            assert "interlaced" in str(exc).lower()

        # P2-3: 8-bit PNG with 1-bit flipped IDAT CRC MUST ALSO be rejected before Pillow fallback!
        png8_b = bytearray(
            b"\x89PNG\r\n\x1a\n"
            + _png_chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 2, 0, 0, 0))
            + _png_chunk(b"IDAT", zlib.compress(b"\x00\x85\x5b\x47"))
            + _png_chunk(b"IEND", b"")
        )
        png8_b[-14] ^= 1
        bad_png8_p = Path(tmp) / "bad_crc8.png"
        bad_png8_p.write_bytes(bytes(png8_b))
        try:
            CM.read_rgb_image(bad_png8_p)
            raise AssertionError("failed to reject corrupted 8-bit PNG IDAT CRC")
        except ValueError as exc:
            assert "CRC32" in str(exc)

        # P1-5a & V5 P1-2: Flat-color TIFF, 16-color tiled TIFF (16/0/0 post-hygiene collapse), and no-gray multi-color TIFF!
        from PIL import Image
        flat_arr = np.broadcast_to(np.array([133, 91, 71], dtype=np.uint8), (256, 256, 3)).copy()
        flat_p = Path(tmp) / "flat.tif"
        Image.fromarray(flat_arr, mode="RGB").save(flat_p)
        try:
            FL.load_paired_tiff_samples(flat_p, flat_p)
            raise AssertionError("failed to reject degenerate flat-color paired TIFF")
        except ValueError as exc:
            assert "degenerate" in str(exc)

        # 16-color tiled palette (previously passed initial spatial split 1427/215/567 then collapsed to 16/0/0 after dedup)
        rng_t = np.random.default_rng(0)
        pal16 = rng_t.integers(25, 233, (16, 3), dtype=np.uint8)
        pal16[:, 0] = pal16[:, 1] // 2
        row16 = np.repeat(pal16[None, :, :], 24, axis=0)
        row16 = np.repeat(row16, 24, axis=1)  # (24, 384, 3)
        tiled16 = np.tile(row16, (43, 3, 1))[:1024, :1024, :]
        tiled16_p = Path(tmp) / "tiled16.tif"
        Image.fromarray(tiled16, mode="RGB").save(tiled16_p)
        out_bad_tiff = Path(tmp) / "should_not_exist.zvelook"
        res_bad_tiff = subprocess.run([
            sys.executable, "-B", str(HERE / "fit_look.py"),
            "--base-tiff", str(tiled16_p), "--target-tiff", str(tiled16_p),
            "--id", "bad-16", "--name", "Bad 16", "--fast", "--no-grid",
            "-o", str(out_bad_tiff),
        ], capture_output=True, text=True)
        assert res_bad_tiff.returncode != 0 and not out_bad_tiff.exists(), res_bad_tiff.stderr
        assert "Traceback" not in res_bad_tiff.stderr and "insufficient" in res_bad_tiff.stderr

        # No-gray diverse multi-color 42x42 palette must exit 0 cleanly with gray=N/A & blackErr255=N/A
        pal42 = rng_t.integers(25, 233, (42, 42, 3), dtype=np.uint8)
        pal42[:, :, 0] = pal42[:, :, 1] // 2
        img_nogray = np.repeat(np.repeat(pal42, 24, axis=0), 24, axis=1)
        nogray_p = Path(tmp) / "nogray.tif"
        Image.fromarray(img_nogray, mode="RGB").save(nogray_p)
        out_nogray = Path(tmp) / "nogray.zvelook"
        res_nogray = subprocess.run([
            sys.executable, "-B", str(HERE / "fit_look.py"),
            "--base-tiff", str(nogray_p), "--target-tiff", str(nogray_p),
            "--id", "no-gray", "--name", "No Gray", "--fast", "--no-grid",
            "-o", str(out_nogray),
        ], capture_output=True, text=True, check=True)
        assert "gray=N/A" in res_nogray.stdout and "blackErr255=N/A" in res_nogray.stdout

        # V5 P1-1: Single-valid-label intervention inside a cross-split ST_GRID collision group!
        # Construct a boundary-pulling ST_GRID that clips saturated magenta corners onto (1,0,1), creating a
        # cross-split collision group between train (rows 1155, 4752) and valid (row 7301), then mutate ONLY row 7301's target!
        st_grid_sim = np.zeros((5, 9, 9, 3), dtype=int)
        st_grid_sim[:, 7:, 7:, 1:] = -14
        st_grid_sim = st_grid_sim.reshape(405, 3)
        raw_f, tr_f, tu_f, va_f = FL.build_synthetic_samples(fast=False)
        base_f, inv_df = FL.invert_st_to_base_linear(
            raw_f, calib["st_seed_matrix_q10"], axis,
            st_coef8=calib["st_seed_coef"], luma=luma,
            st_grid_405x3=st_grid_sim, return_diagnostics=True,
        )
        # Find an actual cross-split collision row in `va_f` sharing quantized base_linear with `tr_f`
        bl_keys = [tuple(np.rint(r * 1e7).astype(np.int64)) for r in base_f]
        tr_key_set = {bl_keys[int(i)] for i in tr_f}
        shared_va = [int(i) for i in va_f if bl_keys[int(i)] in tr_key_set]
        assert len(shared_va) >= 1, "expected cross-split ST_GRID boundary collision for intervention test"
        v_hit = shared_va[0]
        tgt_a = np.clip((raw_f - 0.05) / 0.85, 0.0, 1.0)
        tgt_b = tgt_a.copy()
        tgt_b[v_hit] = np.array([1.0, 1.0, 1.0])  # Flip single collided valid target from magenta to white!

        tr_a, tu_a, va_a, _ = FL.enforce_partition_and_collision_hygiene(raw_f, raw_f, tgt_a, base_f, inv_df, tr_f, tu_f, va_f)
        tr_b, tu_b, va_b, _ = FL.enforce_partition_and_collision_hygiene(raw_f, raw_f, tgt_b, base_f, inv_df, tr_f, tu_f, va_f)
        np.testing.assert_array_equal(tr_a, tr_b)
        np.testing.assert_array_equal(tu_a, tu_b)
        np.testing.assert_array_equal(va_a, va_b)
        rec_a, rep_a = FL.fit_look(
            base_f, raw_f, tgt_a, tr_a, tu_a, va_a,
            look_id="intervene", name="Intervene", calib=calib,
            max_nfev=6, refine_maxiter=2, quant_polish=False,
        )
        rec_b, rep_b = FL.fit_look(
            base_f, raw_f, tgt_b, tr_b, tu_b, va_b,
            look_id="intervene", name="Intervene", calib=calib,
            max_nfev=6, refine_maxiter=2, quant_polish=False,
        )
        assert rep_a["train_style_profile"] == rep_b["train_style_profile"]
        assert rec_a["payload_sha256"] == rec_b["payload_sha256"], (
            f"Single valid label mutation changed recipe! {rec_a['payload_sha256']} vs {rec_b['payload_sha256']}"
        )

        # V9 P2-01 & P1-01: `--blind-holdout` (NaN valid targets!) must succeed and export byte-identical recipe,
        # and per-quadrant monochrome Carrier3D must keep residual chroma <= 0.30 code across -9..+9 sliders!
        tgt_nan = tgt_a.copy()
        tgt_nan[va_a] = np.nan
        tr_n, tu_n, va_n, h_nan = FL.enforce_partition_and_collision_hygiene(
            raw_f, raw_f, tgt_nan, base_f, inv_df, tr_f, tu_f, va_f, blind_holdout=True,
        )
        assert h_nan["blind_holdout_enforced"] is True and h_nan["posthoc_all_collision_exact_diameter_de00"] is None
        rec_nan, rep_nan = FL.fit_look(
            base_f, raw_f, tgt_nan, tr_n, tu_n, va_n,
            look_id="intervene", name="Intervene", calib=calib,
            max_nfev=6, refine_maxiter=2, quant_polish=False, blind_holdout=True,
        )
        assert rep_nan["final_4stage_valid"] is None
        assert rec_nan["payload_sha256"] == rec_a["payload_sha256"], "blind_holdout altered exported recipe!"

        mono_y = np.clip(0.65 * raw_f[:, 0] + 0.50 * raw_f[:, 1] - 0.15 * raw_f[:, 2], 0.0, 1.0)
        tgt_mono = np.repeat(mono_y[:, None], 3, axis=1)
        tgt_mono_nan = tgt_mono.copy()
        tgt_mono_nan[va_f] = np.nan
        tr_m, tu_m, va_m, _ = FL.enforce_partition_and_collision_hygiene(
            raw_f, raw_f, tgt_mono_nan, base_f, inv_df, tr_f, tu_f, va_f, blind_holdout=True,
        )
        rec_mono, _ = FL.fit_look(
            base_f, raw_f, tgt_mono_nan, tr_m, tu_m, va_m,
            look_id="mono-v9-test", name="Mono V9", calib=calib,
            max_nfev=25, refine_maxiter=10, blind_holdout=True,
        )
        unp_mono = P.unpack_bundle_bytes(FL.pack_bundle([rec_mono]), require_v2=True)[0]
        for sv in (-9, -5, 0, 5, 9):
            out_sv = P.forward_recipe(base_f, unp_mono, strength10=10, saturation=sv, luma=luma)
            assert float(np.max(np.ptp(out_sv, axis=1)) * 255.0) <= 0.30

        # V5 P1-3 & V9 P2-01: Fuji RFCEX --refit-acros & --blind-test byte equivalence!
        bundles_dir = HERE.parent / "looks" / "bundles"
        if (bundles_dir / "01-default-18.bin").exists() and (bundles_dir / "03-fuji-digital-12.bin").exists():
            import zipfile
            rng_f = np.random.default_rng(8)
            lin_300 = rng_f.random((300, 3)) * 0.33
            lin_300[:24] = np.repeat(np.linspace(0.01, 0.10, 24)[:, None], 3, axis=1)
            after_sscs = (lin_300 * 20000.0).astype(np.float32)
            splits_300 = np.array([("train", "valid", "test")[i % 3] for i in range(300)])
            st_300 = P.forward_four_stage(
                lin_300, calib["st_seed_matrix_q10"], calib["st_seed_coef"],
                P.STOCK_GAMMA_SUB1, axis=P.G0S1_GAMMA_AXIS, luma=luma,
            )
            acros_300 = np.clip(st_300.mean(axis=1, keepdims=True) + np.array([[0.03, 0.0, -0.03]]), 0.0, 1.0)
            import refit_fuji_bundles as RFB
            inp_npz = Path(tmp) / "sony_input.npz"
            tgt_npz = Path(tmp) / "fuji_targets.npz"
            np.savez(inp_npz, after_sscs=after_sscs, split=splits_300)
            np.savez(tgt_npz, **{f_name: (acros_300 if f_name == "ACROS" else st_300).astype(np.float32) for f_name in RFB.FUJI.values()})
            zip_p = Path(tmp) / "rfcex_synth.zip"
            with zipfile.ZipFile(zip_p, "w") as zf:
                zf.write(inp_npz, arcname="M4/charts/sony_input.npz")
                zf.write(tgt_npz, arcname="M4/charts/fuji_targets.npz")
            for mode_tag, extra_f in (("default", []), ("refit", ["--refit-acros"])):
                out_rfb = Path(tmp) / f"rfb_out_{mode_tag}"
                subprocess.run([
                    sys.executable, "-B", str(HERE / "refit_fuji_bundles.py"),
                    "--training-zip", str(zip_p),
                    "--baseline-dir", str(bundles_dir),
                    "--output-dir", str(out_rfb),
                    *extra_f,
                ], capture_output=True, text=True, check=True)
                rfb_scores = json.loads((out_rfb / "scores.json").read_text(encoding="utf-8"))
                ac_sc = rfb_scores["recipes"]["fuji-acros"]
                assert abs(ac_sc["test_after"]["mean"] - ac_sc["unpacked_test"]["mean"]) < 1e-12
                assert abs(ac_sc["test_after"]["p95"] - ac_sc["unpacked_test"]["p95"]) < 1e-12
            out_rfb_blind = Path(tmp) / "rfb_out_blind"
            subprocess.run([
                sys.executable, "-B", str(HERE / "refit_fuji_bundles.py"),
                "--training-zip", str(zip_p),
                "--baseline-dir", str(bundles_dir),
                "--output-dir", str(out_rfb_blind),
                "--blind-test",
            ], capture_output=True, text=True, check=True)
            assert (out_rfb_blind / "03-fuji-digital-12.bin").read_bytes() == (Path(tmp) / "rfb_out_default" / "03-fuji-digital-12.bin").read_bytes()
            assert (out_rfb_blind / "01-default-18.bin").read_bytes() == (Path(tmp) / "rfb_out_default" / "01-default-18.bin").read_bytes()

            # V6/V7 P1-05: path traversal, empty string, duplicate bundle name, and hardlinked output file MUST all be rejected without mutating baseline!
            for bad_pair in (
                ["--default-bundle", str(bundles_dir / "01-default-18.bin"), "--fuji-bundle", str(bundles_dir / "03-fuji-digital-12.bin")],
                ["--default-bundle", "../01-default-18.bin", "--fuji-bundle", "03-fuji-digital-12.bin"],
                ["--default-bundle", "01-default-18.bin"],
                ["--default-bundle", "", "--fuji-bundle", "03-fuji-digital-12.bin"],
                ["--default-bundle", "03-fuji-digital-12.bin", "--fuji-bundle", "03-fuji-digital-12.bin"],
            ):
                res_bad_rfb = subprocess.run([
                    sys.executable, "-B", str(HERE / "refit_fuji_bundles.py"),
                    "--training-zip", str(zip_p),
                    "--baseline-dir", str(bundles_dir),
                    "--output-dir", str(Path(tmp) / "rfb_bad"),
                    *bad_pair,
                ], capture_output=True, text=True)
                assert res_bad_rfb.returncode != 0, f"expected failure for {bad_pair}, got exit 0"

            # Hardlink injection test on isolated baseline copy: output hardlinked to baseline MUST fail and preserve baseline SHA-256!
            import hashlib
            import os
            import shutil
            base_copy_dir = Path(tmp) / "rfb_base_copy"
            base_copy_dir.mkdir(parents=True, exist_ok=True)
            for bname in ("01-default-18.bin", "03-fuji-digital-12.bin"):
                shutil.copy2(bundles_dir / bname, base_copy_dir / bname)
            sha_before = hashlib.sha256((base_copy_dir / "01-default-18.bin").read_bytes()).hexdigest()
            hl_out_dir = Path(tmp) / "rfb_hardlink_out"
            hl_out_dir.mkdir(parents=True, exist_ok=True)
            os.link(base_copy_dir / "01-default-18.bin", hl_out_dir / "01-default-18.bin")
            res_hl = subprocess.run([
                sys.executable, "-B", str(HERE / "refit_fuji_bundles.py"),
                "--training-zip", str(zip_p),
                "--baseline-dir", str(base_copy_dir),
                "--output-dir", str(hl_out_dir),
            ], capture_output=True, text=True)
            sha_after = hashlib.sha256((base_copy_dir / "01-default-18.bin").read_bytes()).hexdigest()
            assert res_hl.returncode != 0, "hardlinked output target must be rejected"
            assert sha_before == sha_after, f"hardlinked baseline was mutated! {sha_before} -> {sha_after}"
    print("PASS all V3/V4/V5/V6 audit regressions (zero valid-label influence, post-hygiene TIFF gate, ACROS lock, ELF/PNG/v2 gates)")


def main() -> int:
    test_primitives()
    test_dcp_reader()
    test_invert_grid_and_xmp_reader()
    test_audit_regressions()
    test_cube_to_zvelook_to_bundle()
    print("all 4-stage pipeline tests passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
