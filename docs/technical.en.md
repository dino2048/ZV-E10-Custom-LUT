# Color Science, 4-Pipeline ISP, and Architecture

[中文](technical.md) | English

## Runtime architecture and components

All release payloads live in `/setting/zvc/`. A single line in `/etc/ld.so.preload` starts the loader at boot, and all runtime hooks live strictly in RAM without modifying the read-only `/usr` firmware partition.

```mermaid
flowchart LR
    P["/etc/ld.so.preload"] --> SO["libzvc_preload.so\n(double-fork on im.elf only)"]
    SO --> BOOT["zvc_boot.elf\n(CRC32 & boot.guard checks)"]
    BOOT --> KO["zvc_fl4.ko\n(kernel 4-pipeline imaging hook)"]
    BOOT --> UI["style_menu.bin + lut_view.bin\n(7th tab & adjustment panel in im.elf)"]
    BOOT --> PKG["zve10_looks.bin + zvc.cfg\n(18 recipes & saved adjustments)"]
    SO -.-> SD["SD import callbacks\n(read-only FAT32 / exFAT hot swap)"]
```

| Component | Role and safety boundary |
| --- | --- |
| `libzvc_preload.so` | Freestanding ARM preload library (zero glibc dependencies); double-forks `zvc_boot.elf` only when `im.elf` starts and `zvc.disable` is absent, and hosts the SD hot-import callbacks |
| `zvc_boot.elf` | Checks `zvc.disable` and `boot.guard`, verifies payload CRC32s, stops `im.elf` threads, checks original UI byte gates, loads the kernel module, and injects the UI; rolls back to stock UI on failure |
| `zvc_fl4.ko` | Hooks the four hardware imaging parameter groups in RAM across live view, still JPEGs, and video, including native 24-term dynamic chroma and seven-parameter blending |
| `style_menu.bin` | Adds the seventh main-menu tab (`Custom`) and level-2 menu entries |
| `lut_view.bin` | Renders the look selector and seven per-look adjustment controls, saving `zvc.cfg` atomically |
| `zve10_looks.bin` | `ZVLOOK01` binary look bundle with both bundle-level and per-entry CRC32 checks |

See [Disable, uninstall, and recover](recovery.en.md) for `boot.guard` behavior and data-preserving deactivation. See [BIONZ X imaging and menu notes](bionz-x-dev-notes.en.md) for low-level offsets, kernel hooking, and menu internals.

### Runtime UI localization and layout notes

- **Language detection**: Injected menu labels and the SD import popup query the lock-free exported getter `LkmLanguageIF::GetMode()` in `libObj.so` (`libObj.so + 0x15ED0C`, Thumb, identical offset on firmware 2.02 and 2.03): mode `7` renders Simplified Chinese, mode `8` renders Traditional Chinese, and all other modes (including `-1` and English/Japanese/Korean/European UIs) fall back to plain ASCII English so non-Chinese font banks never render missing-glyph boxes. Changes apply immediately on live language switches without rebooting, while imported user look names remain verbatim.
- **Centralized string table**: All 10 trilingual strings live in the hidden helper `zvc_sd_lang_text(id)` inside `libzvc_preload.so` and are bound into `lut_view.bin` (`lv_fn_lang_text`) by `zvc_boot.elf`, keeping `lut_view.bin`'s code cave free of duplicated string tables.
- **Adjustment-bar icon layout**: Preserves the Gen-4 adjustment order (Contrast / Highlights / Shadows / Fade / Saturation / Sharpness / Strength) and the stock Contrast/Saturation/Sharpness icons while rotating the three reused style-box widgets (`WID_BOX4 / WID_BOX5 / WID_BOX3`) into a symmetric visual cycle.

## Four hardware imaging parameter groups

In-camera color depends on how the camera maps color and tone. This plugin hooks four hardware parameter groups in RAM while keeping the camera's own imaging and JPEG encoding pipeline intact.

```mermaid
flowchart TD
    IN["Linear RGB (after sensor front-end processing)"]
    subgraph ISP["BIONZ X color parameters"]
        M1["3×3 Linear Color Matrix"]
        M2["96-node Piecewise-Linear Tone Curve (EC Gamma, unified single hook)"]
        M3["24-term Dynamic Chroma (native Sony interpolation path)"]
        M4["5×9×9 Color Grid (nonlinear chroma companding)"]
    end
    OUT["Camera post-processing → Live View, Still JPEG, and Video"]
    IN --> ISP --> OUT
```

All four parameter groups run directly inside the BIONZ X hardware ISP with zero CPU per-pixel post-processing overhead; sharpness adjustments use the camera's native sharpening path. Hardware verification covers live view, still JPEGs, and video on firmware 2.02 and 2.03.

### Gen-3 (BIONZ X) hardware pipeline and Gen-4 (BIONZ XR) layout comparison

| Parameter | Gen-3 (ZV-E10 / BIONZ X) | Gen-4 reference (A7 IV and related models) |
| --- | --- | --- |
| 3×3 color matrix | One Q10 matrix per look (nine int16 values, 18 B); ZV-E10's stock matrix is constant across color temperatures, while cross-CCT adaptation is handled by the dynamic chroma stage | Desktop research on `0x780f` describes hue-dependent matrix data with three endpoints, 16 hue nodes, and an expanded lookup table |
| 96-point Gamma | 96 nodes (384 B, 10-bit) and nine segment exponents; a single upstream hook covers live view, stills, and video, adapting automatically to `sub0 / sub1` axes | References show a similarly shaped piecewise curve |
| 24-term dynamic chroma | Eight base values plus two dynamic delta sets (48 B), fed directly into Sony's native runtime interpolation path to compute the active eight coefficients per lighting state | Reference projects show a similar 24-term dynamic chroma layout |
| 5×9×9 color grid | 405 nodes (1,620 B pre-permuted hardware table) modeled with a camera-probed nonlinear chroma companding curve (`< 0.83 LSB` max / `0.43 LSB` mean deviation vs. the stock 129-point firmware lookup table across 0–255) | Reference projects document a similar grid with auxiliary tables |

### Front-end, post-processing, and coexistence boundaries

The camera's front end handles black-level and defect-pixel correction, demosaicing, white-balance gain, and dynamic-range processing. Exposure compensation, white-balance shift, and DRO remain native camera settings. After look application, noise reduction, sharpening, and YUV/JPEG encoding all follow the camera's native hardware pipeline.

Regarding **Picture Profiles (PP) and Picture Effect**: both take priority over Creative Style in Sony's native pipeline. `zvc_fl4.ko` checks the global PP and Picture Effect state flags at the entry of all four pipelines and passes native processing through whenever either is enabled (and verifies the 9-segment Gamma exponent axis before injecting a curve). When a custom LUT is active, the upstream task context normalizes the Creative Style baseline to Standard so stock B/W or Sepia settings never tint or desaturate the look, and restores stock behavior immediately when LUT is turned off.

## What does LUT fitting mean, and how to read the errors?

The camera does not load a `.cube` file directly or run a software filter. Here, "fitting" means calibrating a four-stage forward physical model of the ZV-E10 on a PC (3×3 matrix → 96-node Gamma → Sony's native `(R-G, B-G)` 4-shear / 4-gain chroma stage with `[19, 38, 7]/64` luma weights → nonlinear 5×9×9 color grid; same-source RAW blind validation against stock ST / VV / PT achieves **0.73 / 0.83 / 0.86 ΔE00**) and optimizing parameters to approximate a target look. **Each finished look is a set of native hardware ISP parameters** saved as `.zvelook` and packed into `.bin`.

The training CLI runs on pure NumPy / SciPy (with a built-in pure-Python 14-bit ARW2 decoder), accepts `.cube`, `.dcp`, and paired 16-bit TIFF inputs, and executes joint 3-stage fitting → 5×9×9 grid IRLS initialization → L-BFGS-B CIEDE2000 perceptual refinement with second-order curvature smoothing. The repository includes [11 ready-to-import bundles totaling 112 looks](../looks/README.en.md); offline ΔE00 summaries from the refitted packs:

| Bundle | Reference source | Offline mean ΔE00 range |
| --- | --- | ---: |
| Fujifilm Film Stocks (12) | DaVinci 3513DI + standard sRGB `.cube` | `0.35 – 1.14` |
| Panasonic Lumix (6) | Official same-body `.dcp` pairs (5 color) | `0.17 – 0.84` |
| Hasselblad HNCS (2) | Same-body `ILCE-7CM2 ST.dcp` pairs | `0.63 – 0.73` |
| Nikon Picture Control (10) | Official same-body `.dcp` pairs (6 color) | `0.15 – 1.88` |
| Canon Picture Style (6) | Official same-body `.dcp` pairs | `0.34 – 1.91` |
| Ricoh GR III (7) | Official same-body `.dcp` pairs | `0.22 – 2.35` |
| Fujifilm Digital Sims (12) | Fujifilm RFCEX 17,343 patches (11 color) | `1.23 – 2.19` |
| Sony Creative Looks (11) | Official same-body `.dcp` pairs + FX2 donor merge | `0.28 – 2.65` |
