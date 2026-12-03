# Prebuilt Look Bundles

[中文](README.md) | English

All six bundles use the 24-coefficient chroma format introduced in v0.3.0, upgraded from the previous 8-coefficient format (8 base coefficients plus two dynamic correction groups, reusing the camera's native dynamic chroma pipeline for better color behavior across white balance/lighting and adjustments, so **they are not cross-compatible with `v0.2.x` and earlier 8-coefficient bundles**). Copy the BIN files you want to `ZVC/` at the root of your SD card, then import one from the camera's Custom menu. [SD import guide](../docs/sd-update.en.md)

| Download | Contents |
| --- | --- |
| [default-18-film.bin](bundles/default-18-film.bin) | 18 default looks grouped by brand, including Leica M9 Standard and four film looks |
| [sony-complete-10.bin](bundles/sony-complete-10.bin) | Full set of 10 Sony looks |
| [fuji-complete-12.bin](bundles/fuji-complete-12.bin) | Full set of 12 Fujifilm looks |
| [ricoh-gr3-6.bin](bundles/ricoh-gr3-6.bin) | Six Ricoh GR III looks |
| [kodak-film-14.bin](bundles/kodak-film-14.bin) | 14 Kodak film looks, nine color and five monochrome |
| [leica-looks-12.bin](bundles/leica-looks-12.bin) | 12 Leica looks from the M series and D-Lux 7 |

**The installer includes the default 18. Upgrading replaces the active custom look bundle, including any bundle imported from SD.** Back up the active bundle before upgrading. [Installation and upgrades](../docs/install.en.md)

## Default 18 looks

| Slots | Brand | In-camera names |
| --- | --- | --- |
| 01–05 | Sony | `FL`, `FL2`, `FL3`, `IN`, `PT` |
| 06–11 | Fujifilm | `Provia`, `Classic Chrome`, `Classic Neg.`, `Reala Ace`, `Nostalgic Neg.`, `Acros` |
| 12–13 | Ricoh | `GR Positive Film`, `GR Negative Film` |
| 14 | Leica | `Leica M9 Standard` |
| 15–17 | Kodak | `Kodak Portra 400`, `Kodak Gold 200`, `Kodak 2383` |
| 18 | CineStill | `CineStill 800T` |

## Full Sony and Fujifilm bundles

- **Sony** — `ZV-1 II ST`, `PT`, `NT`, `VV`, `VV2`, `FL`, `IN`, and `SH` from the ZV-1 II, plus FX2-derived `FL2` and `FL3`.
- **Fujifilm** — `ClassicChrome`, `ClassicNeg`, `NostalgicNeg`, `Astia`, `Velvia`, `ProNegHi`, `ProNegStd`, `Provia`, `RealaAce`, `Eterna`, `BleachBypass`, and `Acros`. The color looks use Fujifilm RAW FILE CONVERTER EX output as their target. [Grid refit method](../training/README.en.md#reproduce-the-fujifilm-preset-grid-refit)

<details>
<summary>Offline scores for the Fujifilm grid refit</summary>

The Fujifilm color grids were refitted using the [nonlinear chroma response reported in issue #4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4). The model was evaluated on 17,343 patches from the same synthetic chart, with RFCEX output as the reference. Initial camera testing found a weaker cyan cast in Classic Neg.

| Slot in the full Fujifilm bundle | Look | ΔE00 mean / P95 |
| --- | --- | ---: |
| 01 | `ClassicChrome` | 1.22 / 3.50 |
| 02 | `ClassicNeg` | 1.94 / 6.20 |
| 03 | `NostalgicNeg` | 1.56 / 3.76 |
| 04 | `Astia` | 1.61 / 5.07 |
| 05 | `Velvia` | 1.94 / 5.98 |
| 06 | `ProNegHi` | 1.47 / 4.71 |
| 07 | `ProNegStd` | 1.41 / 4.47 |
| 08 | `Provia` | 1.61 / 5.10 |
| 09 | `RealaAce` | 1.73 / 4.48 |
| 10 | `Eterna` | 1.28 / 3.71 |
| 11 | `BleachBypass` | 1.42 / 3.94 |
| 12 | `Acros` | — |

</details>

## Film look sources

- **13 Kodak looks and CineStill 800T** use sRGB LUTs from GlassMeter by Glass Works (glass-works.ai). The adaptations refit color and contrast to the ZV‑E10 matrix, chroma, gamma, and grid. [Source project](https://github.com/TrondW/glassmeter-film-looks/tree/6a65ee016120d6fc3e17219c8a7d7a1d187abd90) · [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)
- **Kodak 2383** was fitted to Luttie Kodak 2383 Print. [Source look](https://luttie.app/luts/kodak-2383)
- **Leica M9 Standard, M9 Embedded, and M10-R Standard** use references from Erlla’s Sony A7 IV look library. [A7 IV project](https://github.com/Erlla/sony-a7m4-custom-firmware)
- **Six Ricoh GR III looks, Leica M8, and D-Lux 7** were fitted to Adobe Camera Matching profiles.

Newly fitted color looks use their fitted base chroma and the two dynamic correction groups from the ZV‑E10 factory Standard style. Starting in `v0.3.2`, all self-trained preset bundles are refitted with the hardware-verified nonlinear chroma grid model and DNG 1.4 paired `.dcp` workflow while remaining compatible with `v0.3.0+` 24-coefficient SD hot-import.

Brand and film names identify the style references. Project code is licensed under [GPL-3.0](../LICENSE), and third-party look data remains subject to its respective terms.
