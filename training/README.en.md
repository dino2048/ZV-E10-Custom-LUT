# 4-Pipeline Look Training & Forward Calibration

[中文](README.md) | English

> **No third-party copyrighted assets or raw photos included**
> This directory provides the complete offline **4-stage ZV-E10 training pipeline** (3×3 color matrix + 8 chroma coefficients + 96-point Gamma + 5×9×9 color grid), camera front-end calibration tool, and `.zvelook` exporter. **It contains no camera photos, calibration RAWs, color-chart images, or third-party `.cube` / `.dcp` files.** The bundled `data/reference_calibration.json` stores pure numeric front-end calibration parameters as a ready-to-use starting point; for maximum accuracy, re-calibrate with your own ZV-E10 RAW frame.

## Quick start (`.cube` / `.dcp` / graded TIFF → SD-card `.bin`)

Requires Python 3.10+, NumPy, and SciPy (no PyTorch required); Pillow is needed when reading TIFF/PNG images:

### 1. Train a `.zvelook` recipe

The trainer accepts three target inputs. It runs **joint CIEDE2000 optimization of matrix, chroma, and 96-point Gamma → IRLS 5×9×9 grid fitting → L-BFGS-B perceptual ΔE00 refinement → optional joint polish**. It produces a validated `zve10-look/2` `.zvelook` and a `.fit.json` metrics report. Color looks store eight fitted base values in camera encoding and the two delta groups from the ZV-E10 factory Standard style. Monochrome looks use zero deltas. Fit scores use the base-chroma reference state.

```powershell
# Option A: Train from a 3D .cube LUT (supports --cube-space srgb / display-p3 / slog3, plus optional --base-cube)
python -B training/fit_look.py --cube my_film.cube --id my-film --name "My Film" -o my_film.zvelook

# Option B: Train from an Adobe Camera Raw / Lightroom Enhanced Look .xmp (optional --base-xmp)
python -B training/fit_look.py --xmp my_profile.xmp --id my-xmp --name "My XMP" -o my_xmp.zvelook

# Option C: Train from a standard Adobe / custom .dcp profile
python -B training/fit_look.py --dcp profile.dcp --id my-dcp --name "My DCP" -o my_dcp.zvelook

# Option D: Train from an aligned Standard (ST) + graded image pair (16-bit/8-bit sRGB TIFF or PNG)
python -B training/fit_look.py --base-tiff ST.tif --target-tiff Graded.tif --id my-grade --name "My Grade" -o my_grade.zvelook
```

> **Pre-Training Checklist & Input Color Space Notes (For Users & AI Assistants)**
> - **1. Check `.cube` gray ramp (avoid Log-to-Rec.709 mismatch)**: `--cube` is only for creative look LUTs expecting **`sRGB` / `Rec.709`** (default) or **`Display P3`** (`--cube-space display-p3`) input. Before training, sample neutral gray `(0.0, 0.18, 0.50, 0.80, 1.0)`: if `0.18` crushes below `0.05` or `0.50` shifts drastically, it is a **Log-to-Rec.709 technical LUT** (`S-Log / F-Log / V-Log`)—**do not train it directly with `--cube`** (it will crush shadows and blow highlights); use **Option C (paired 16-bit sRGB TIFFs)** instead.
> - **2. Check `.dcp` target camera model**: Before training a `.dcp`, inspect its `UniqueCameraModel` tag. If it targets another camera (e.g., `Sony ILCE-7CM2`, Fujifilm, Panasonic), **always pass the same-camera Standard/ST profile via `--base-dcp`** (e.g., `Sony ILCE-7CM2 Camera ST.dcp` for A7C II profiles) to eliminate cross-camera color matrix and `BaselineExposureOffset` shifts.
> - **3. Inspect `.fit.json` before flashing**: A clean `ST-sRGB` `.cube` typically lands around **0.5–2.0 `Valid dE00`** after quantization. If `Valid dE00 > 5.0`, double-check the input color space or whether extreme contrast/chroma hits the 5×9×9 hardware grid bounds before importing to the camera.
> - **4. Log LUTs, Lightroom `.xmp` presets, or multi-node grades**: Always use **Option C (paired 16-bit sRGB TIFFs)**—export the Standard baseline and your final graded image from your editor for WYSIWYG fitting with zero color-space mismatch.

Useful options:
- `--smoothness balanced|high|legacy`: select 5×9×9 grid second-order curvature regularization (`balanced` by default for smooth gradients; `high` for extra smoothness).
- `--base-cube base_standard.cube`: pair with `--cube` to extract relative style differences against a same-family Standard LUT and avoid double S-curves.
- `--st-grid stock_st.zvelook`: optionally invert a stock Standard 5×9×9 grid as the baseline.
- `--joint-polish 1` (or `2`): run alternating joint polish (re-optimize Stages 1–3 with the fitted grid fixed, then re-fit the grid) for high-contrast or heavy hue-shift looks.
- `--warm-start existing.zvelook`: seed the fit with the matrix, Gamma, and eight effective chroma values at the reference state from a v1 or v2 recipe. The v2 dynamic deltas are outside this fit.
- `--calibration my_calibration.json`: use your own calibration output from `calibrate_model.py`.
- `--grid-model nonlinear|linear`: select the Stage-4 5×9×9 chroma grid forward model. Defaults to `nonlinear` (the Issue #4 nonlinear chroma companding model shared with `refit_fuji_bundles.py`); pass `linear` for legacy linear YCbCr comparison.
- `--base-dcp base_standard.dcp`: when fitting another camera's Adobe Camera Matching `.dcp`, pass a baseline Standard profile (e.g. `Sony ZV-E10 Camera Standard.dcp`) to pair both profiles on the same linear ProPhoto scene samples, eliminating cross-camera blue-to-purple casts and `BaselineExposureOffset` shifts.
- `--fast`: faster preview preset with fewer samples and iterations.

### 2. Pack into a camera `.bin` bundle for SD hot import

```powershell
python -B tools/pack_bundle.py my_film.zvelook -o my_looks.bin
```

Copy `my_looks.bin` to `ZVC/` on your SD card and import it from Tab 7 (`Custom`) → `Import LUT from SD` (see the [SD import guide](../docs/sd-update.en.md)).

### 3. (Optional) Re-calibrate the front-end model from your own ZV-E10 RAW

Capture a well-lit ZV-E10 `.ARW` frame with diverse colors, export a Standard (ST) 16-bit sRGB TIFF via Sony Imaging Edge Desktop, and run:

```powershell
python -B training/calibrate_model.py --raw frame.ARW --st-tiff ST.tif -o my_calibration.json
```

Includes a built-in pure-Python 14-bit Sony ARW2 decoder (`--raw-backend arw2`, no `rawpy` required; `--raw-backend rawpy` is also supported).

## Reproduce the Fujifilm preset grid refit

Download the [RFCEX training asset](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/download/A7M4-ToolKit-v0.1.2/M4-LUT-training-assets.zip) and put `default-18.bin` and `fuji-rfcex-12.bin` from [v0.2.0](https://github.com/dino2048/ZV-E10-Custom-LUT/releases/tag/v0.2.0) in one directory. The script refits the Fujifilm color grids using the nonlinear chroma response reported in [Issue #4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4), with the existing matrices, chroma coefficients, and gamma curves held fixed. It writes both SD import bundles and reports offline errors under the linear and nonlinear response models.

```powershell
python -B training/refit_fuji_bundles.py --training-zip M4-LUT-training-assets.zip --baseline-dir baseline-v0.2.0 --output-dir refitted
```

## Files

| File | Role |
| --- | --- |
| `fit_look.py` | **Main trainer CLI**: supports `.cube` / `.dcp` / paired TIFFs, runs full 4-stage optimization and exports `.zvelook` + `.fit.json` |
| `calibrate_model.py` | **Calibration CLI**: aligns your ZV-E10 `.ARW` + ST 16-bit TIFF and fits the 3×3 front-end matrix |
| `pipeline_model.py` | Full 4-stage ZV-E10 forward model (Matrix → 96-pt Gamma → 8-term Chroma → 5×9×9 Grid) and `grid_1620` codec |
| `dcp_reader.py` | Self-contained standard `.dcp` parser and renderer (HueSatMap / LookTable / ProfileToneCurve) |
| `xmp_reader.py` | Self-contained Adobe `.xmp` Enhanced Look (Base85+zlib `crs:RGBTable`) parser and renderer |
| `cube_parser.py` | 3D `.cube` parser, sampler, and writer |
| `evaluate_fit.py` | RGB MAE / P95, CIEDE2000 (ΔE00), shadow, and neutral-gray error metrics |
| `data/reference_calibration.json` | Reference desktop-calibrated numeric front-end parameters (no photos or firmware dumps) |
| `data/grid_tables.json` | 405-node permutation and axis lookup tables |
| `zve10_grid_forward.py` | Low-level 1,280 B source / 1,620 B packed grid codec and single-grid forward model |
| `zve10_response_model.py` / `train_response.py` / `fit_native_grid.py` / `export_native_recipe.py` | Single-grid linear least-squares and response-calibration reference modules |
| `test_four_stage_pipeline.py` | **End-to-end 4-stage test**: synthetic `.cube` → `fit_look.py` → `.zvelook` → `pack_bundle.py` → `ZVLOOK01` `.bin` |
| `test_grid_forward.py` / `test_model_consistency.py` / `test_fit_pipeline.py` | Grid codec, mathematical consistency, and single-grid unit tests |

## Run offline tests

```powershell
python -B training/test_four_stage_pipeline.py
python -B training/test_grid_forward.py
python -B training/test_model_consistency.py
python -B training/test_fit_pipeline.py
```
