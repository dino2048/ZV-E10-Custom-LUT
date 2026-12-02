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
| `zvc_fl4.ko` | Hooks the four hardware imaging parameter groups in RAM for live view and still JPEGs, including seven-parameter blending |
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
        M2["96-node Piecewise-Linear Tone Curve (EC Gamma)"]
        M3["Eight Chroma Coefficients"]
        M4["5×9×9 Color Grid"]
    end
    OUT["Camera post-processing → Live View and JPEG"]
    IN --> ISP --> OUT
```

The diagram groups the parameters by function; exact execution order depends on the camera and imaging path. The sharpness adjustment uses the camera's native sharpening path. Current validation covers live view and still JPEGs and provides no comparative measurements for frame rate, autofocus speed, burst throughput, or video.

### Gen-3 (BIONZ X) vs. Gen-4 (BIONZ XR) parameter layout

| Parameter | Gen-3 (ZV-E10 / BIONZ X) | Gen-4 reference (A7 IV and related models) |
| --- | --- | --- |
| 3×3 color matrix | One static matrix per look (nine int16 values, 18 B) | Desktop research on `0x780f` describes hue-dependent matrix data with three endpoints, 16 hue nodes, and an expanded lookup table |
| 96-point Gamma | 96 nodes (384 B, 10-bit) and nine exponent terms, adopted separately in live view and stills | References show a similarly shaped piecewise curve |
| Eight chroma coefficients | Eight active values (16 B) | Reference projects show a similar coefficient layout |
| 5×9×9 color grid | 405 nodes in a 1,280 B runtime table | Reference projects document a similar grid with auxiliary tables |

The data layouts provide a basis for comparison; each model's actual tonal and saturation response needs separate measurements.

### Front-end, post-processing, and desktop reference

The camera's front end handles black-level and defect-pixel correction, demosaicing, white-balance gain, and dynamic-range processing. Exposure compensation, white-balance shift, and DRO remain native camera settings. After look application, the camera handles noise reduction, sharpening, and YUV/JPEG output. Metering, autofocus, and image quality still need separate verification under specific shooting conditions.

Regarding **Picture Profiles (PP)**: in Sony's native pipeline, PP takes precedence over the standard Creative Style path. In addition, `zvc_fl4.ko` verifies that the nine native Gamma segment exponents match the standard Creative Style axis before applying a look's 96-node curve; when a PP (such as S-Log, HLG, or Cine) switches to a non-standard axis, the module intentionally passes the native PP curve through to avoid axis mismatch, and the eight chroma coefficients are similarly gated by native state flags. As a result, PP overrides custom looks when enabled; set PP to **Off** for full four-pipeline custom look rendering.

Desktop research from [sony-look-bridge](https://github.com/751K/sony-look-bridge) serves as a reference for parameter representation: the newer-camera ARW tag `0x780f` (LinearMatrix16) describes three endpoints × 16 hue nodes × six parameters and a `1024×18` table expanded by hue interpolation, while the older `0x7800` path provides a single-matrix reference. This ZV-E10 look format uses a single 3×3 matrix; structural similarities inform fitting design, and in-camera equivalence requires separate measurements.

## What does LUT fitting mean, and how to read the errors?

The camera does not load a `.cube` file directly or run a software filter. Here, "fitting" means calibrating a forward model of the ZV-E10 on a PC (0.73–0.86 ΔE00 on the calibration samples) and iteratively optimizing parameters to approximate a target look. **Each finished look is one set of four-stage hardware parameters** saved as a `.zvelook` file and packed into a `.bin` bundle for the camera's existing imaging pipeline.

How closely a look matches its target depends mainly on **fitting accuracy** and **the camera's own hardware limits** (such as a single static 3×3 matrix). Several current Gen-4 real-time in-camera LUT projects (A7 IV, A7C II, A7R V) follow this same approach. The repository includes a [ready-to-import default bundle with 18 looks](../looks/README.en.md); to build your own recipes, apply a global recipe, `.dcp`, or `.cube` to calibration RAWs in your color-grading / RAW-editing software to export target renders (e.g., 16-bit sRGB TIFF), optimize the four hardware parameter groups via a forward-model workflow to emit `.zvelook` files, and pack them with `tools/pack_bundle.py`.

Historical fitting experiments measured the mean and 95th-percentile ΔE00 between target renders and model predictions across three sets: 3,181 same-source scene patches, a 24-patch color chart, and 4,096 synthetic gamut patches. Example means:

| Look | Scene holdout | 24-patch chart | Synthetic gamut |
| --- | ---: | ---: | ---: |
| Classic Negative (abpy target) | 0.63 | 1.32 | 2.51 |
| Ricoh GR III Hard Monotone | 1.02 | 3.58 | 4.86 |
| Mean across 32 Ricoh and Leica recipes | 0.76 | 1.06 | 1.25 |

These numbers describe the stated samples and targets. JPEG accuracy in new scenes and under other exposure and white-balance settings requires separate measurements on the camera.
