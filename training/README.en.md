# Forward Model & Grid Fitting Reference

[中文](README.md) | English

> **Reference only (no photo assets included)**
> This directory provides a **candidate forward model** for the ZV-E10 5×9×9 color grid, response-calibration interfaces, and least-squares fitting reference code. **It contains no camera photos, calibration RAWs, color-chart images, or third-party `.cube` / `.dcp` files.** Model outputs are provided strictly as a reference starting point for offline research and self-training; users seeking higher accuracy are encouraged to capture their own calibration data and re-calibrate or re-train.

## Files

| File | Role |
| --- | --- |
| `zve10_grid_forward.py` | 1,280 B source / 1,620 B packed grid encode/decode, 5×9×9 coordinates, trilinear lookup, and forward application |
| `zve10_response_model.py` | Response model, design matrix, and 3×3 response interface |
| `train_response.py` | Interface for calibrating camera response from known grid perturbations and your own captured photos |
| `fit_native_grid.py` | Alternating least-squares fitting + smoothness regularization + 7-bit quantization + integer refinement (NumPy/SciPy, no PyTorch required) |
| `cube_parser.py` | 3D `.cube` parser, sampler, and writer |
| `evaluate_fit.py` | RGB MAE / P95, CIEDE2000 (ΔE00), shadow, and neutral-gray error metrics |
| `export_native_recipe.py` | Export 1,280 B / 1,620 B grids and recipe JSON with round-trip verification |
| `data/grid_tables.json` | 405-node permutation and axis lookup tables |
| `test_grid_forward.py` | Unit tests for grid forward model and encode/decode |
| `test_fit_pipeline.py` | End-to-end synthetic-target fitting tests |
| `test_model_consistency.py` | Mathematical consistency checks (matrix orientation, anchor, DOMAIN, etc.) |

## Requirements and tests

Requires Python 3.10+, NumPy, and SciPy:

```powershell
python -B training/test_grid_forward.py
python -B training/test_model_consistency.py
python -B training/test_fit_pipeline.py
```

## Self-training and packing workflow

1. Capture your own ZV-E10 calibration RAWs and apply your target global recipe, `.dcp`, or `.cube` in your color-grading / RAW-editing software to export target renders (e.g., 16-bit sRGB TIFF).
2. Use `train_response.py` and `fit_native_grid.py` as a reference to calibrate/fit parameters offline, and emit `.zvelook` recipes conforming to the `zve10-look/1` schema in [tools/zve10_look_schema.py](../tools/zve10_look_schema.py).
3. Pack 1–18 `.zvelook` files into a `.bin` bundle with `tools/pack_bundle.py` and copy it to `ZVC/` on your SD card (see the [SD import guide](../docs/sd-update.en.md)).
