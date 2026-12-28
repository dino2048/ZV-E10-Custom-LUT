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
    base = FL.invert_st_to_base_linear(rgb, calib["st_seed_matrix_q10"], axis)
    recon = P.forward_four_stage(base, calib["st_seed_matrix_q10"], calib["st_seed_coef"], P.STOCK_GAMMA, axis=axis)
    assert np.abs(recon - rgb).max() < 0.01 and np.abs(recon - rgb).mean() < 0.003, np.abs(recon - rgb).max()
    print("PASS primitives & ST identity round-trip")


def test_dcp_reader():
    """Build a minimal valid DCP in memory (tone curve only) and verify parsing + rendering."""
    curve = np.array([[0.0, 0.0], [0.25, 0.20], [0.75, 0.80], [1.0, 1.0]], dtype="<f4")
    curve_bytes = curve.tobytes()
    name_bytes = b"Synthetic DCP\x00"
    # Header (8B) + IFD count (2B) + 2 entries (24B) + next IFD (4B) = 38B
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
    print("PASS dcp_reader synthetic DCP parse & render")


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
        expected_deltas = [-3, 28, -43, 69, 6, -10, 11, 3, -5, 17, -4, 13, 22, -23, 18, -22]
        assert recipe["coef24"][8:] == expected_deltas
        effective = [value + correction for value, correction in
                     zip(recipe["coef24"][:8], [-32] * 4 + [128] * 4)]
        np.testing.assert_array_equal(P.reference_coef8({"coef": effective}),
                                      P.reference_coef8({**recipe, "coef24": recipe["coef24"][:8] + [1] * 16}))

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
        print("PASS --cube-space slog3 path")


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

    # Phase 3: synthetic Adobe .xmp Base85+zlib RGBTable round-trip & CLI fit
    size = 5
    lin = np.linspace(0.0, 1.0, size)
    rr, gg, bb = np.meshgrid(lin, lin, lin, indexing="ij")
    tbl = np.stack([
        np.clip(rr * 1.04, 0.0, 1.0),
        np.clip(gg * 0.99, 0.0, 1.0),
        np.clip(bb * 0.95, 0.0, 1.0),
    ], axis=-1)
    raw_u16 = np.rint(tbl * 65535.0).astype("<u2").tobytes()
    payload = struct.pack("<4I", 1, 1, 3, size) + raw_u16
    comp = struct.pack("<I", len(payload)) + zlib.compress(payload)
    b85 = X.encode_acr_b85(comp)
    assert X.decode_acr_b85(b85) == comp

    xmp_xml = (
        '<x:xmpmeta xmlns:x="adobe:ns:meta/">'
        '<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
        '<rdf:Description xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/" '
        f'crs:RGBTable="TESTHASH" crs:Table_TESTHASH="{b85}"/>'
        '</rdf:RDF></x:xmpmeta>'
    )
    with tempfile.TemporaryDirectory() as tmp:
        xmp_path = Path(tmp) / "synthetic.xmp"
        xmp_path.write_text(xmp_xml, encoding="utf-8")
        parsed, title = X.parse_xmp_rgb_table(xmp_path)
        assert title == "synthetic" and parsed.shape == (size, size, size, 3)
        np.testing.assert_allclose(parsed, tbl, atol=1e-4)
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
    print("PASS xmp_reader Base85+zlib parse, render & --xmp CLI fit")


def main() -> int:
    test_primitives()
    test_dcp_reader()
    test_invert_grid_and_xmp_reader()
    test_cube_to_zvelook_to_bundle()
    print("all 4-stage pipeline tests passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
