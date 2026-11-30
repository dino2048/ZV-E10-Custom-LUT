# Prebuilt Look Bundles

[中文](README.md) | English

All three bundles use the 24-coefficient chroma format. Copy the BIN files you want to `ZVC/` at the root of your SD card and select one in the camera menu. [SD import guide](../docs/sd-update.en.md)

- **[default-18.bin](bundles/default-18.bin)** (Default 18-in-1 bundle): 8 dynamic Sony looks, 8 Fujifilm looks fitted to RFCEX, and 2 Ricoh GR looks. Installation and upgrades deploy this bundle.
- **[sony-complete-10.bin](bundles/sony-complete-10.bin)** (10-look Sony bundle): ZV-1 II ST, PT, NT, VV, VV2, FL, IN, and SH, plus FX2-derived FL2 and FL3.
- **[fuji-rfcex-12.bin](bundles/fuji-rfcex-12.bin)** (12-look Fujifilm bundle): Includes the 8 Fujifilm looks above plus `RealaAce`, `Eterna`, `BleachBypass`, and pure-monochrome `Acros`.

Fujifilm and Ricoh color looks use their fitted base chroma and the two dynamic correction groups from the ZV-E10 factory Standard style. Acros retains its monochrome chroma. The fit scores below refer to the original training reference state.

## 1. Default 18-in-1 bundle (`default-18.bin`)

The Fujifilm color grids were refitted using the [nonlinear chroma response reported in issue #4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4). The table gives offline mean and P95 ΔE00 values from this model on 17,343 patches from the same synthetic chart, with RFCEX output as the reference. Initial camera testing found a weaker cyan cast in Classic Neg. On-camera results for the other looks remain pending. [Refit method](../training/README.en.md#reproduce-the-fujifilm-preset-grid-refit)

| Slot | Look | Style / target source | Offline test (mean / P95 ΔE00) |
| --- | --- | --- | ---: |
| 01 | `ZV-1 II ST` | Sony ZV-1 II Standard | — |
| 02 | `PT` | Sony-style recipe | — |
| 03 | `NT` | Sony-style recipe | — |
| 04 | `FL` | Sony-style recipe | — |
| 05 | `FL2` | Sony-style recipe | — |
| 06 | `FL3` | Sony-style recipe | — |
| 07 | `IN` | Sony-style recipe | — |
| 08 | `SH` | Sony-style recipe | — |
| 09 | `ClassicChrome` | Fujifilm (RFCEX target) | 1.22 / 3.50 |
| 10 | `ClassicNeg` | Fujifilm (RFCEX target) | 1.94 / 6.20 |
| 11 | `NostalgicNeg` | Fujifilm (RFCEX target) | 1.56 / 3.76 |
| 12 | `Astia` | Fujifilm (RFCEX target) | 1.88 / 7.03 |
| 13 | `Velvia` | Fujifilm (RFCEX target) | 2.35 / 7.01 |
| 14 | `ProNegHi` | Fujifilm (RFCEX target) | 1.75 / 6.18 |
| 15 | `ProNegStd` | Fujifilm (RFCEX target) | 1.61 / 5.38 |
| 16 | `Provia` | Fujifilm (RFCEX target) | 1.90 / 6.69 |
| 17 | `GR_Positive` | Ricoh GR (Adobe DCP target) | — |
| 18 | `GR_Negative` | Ricoh GR (Adobe DCP target) | — |

## 2. 12-look Fujifilm bundle (`fuji-rfcex-12.bin`)

Slots 01–08 match slots 09–16 of the default bundle; slots 09–12 add:

| Slot | Look | Notes | Offline test (mean / P95 ΔE00) |
| --- | --- | --- | ---: |
| 01–08 | `ClassicChrome` … `Provia` | Same as default bundle slots 09–16 | See above |
| 09 | `RealaAce` | Fujifilm (RFCEX target) | 1.73 / 4.48 |
| 10 | `Eterna` | Fujifilm (RFCEX target) | 1.28 / 3.71 |
| 11 | `BleachBypass` | Fujifilm (RFCEX target) | 1.42 / 3.94 |
| 12 | `Acros` | Existing monochrome recipe (equal-row matrix, zero chroma) | — |

Brand names such as Sony, Fujifilm, and Ricoh are used solely to describe style references; the fitted recipes are provided by this project. Project code is licensed under [GPL-3.0](../LICENSE); third-party look data remains subject to its respective terms.
