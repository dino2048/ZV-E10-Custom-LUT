# Default 18-Look Bundle

[中文](README.md) | English

[Direct download: default-18.bin](bundles/default-18.bin). First-time installations deploy this same bundle automatically. Upgrades preserve any existing on-camera bundle by default. To import manually, copy the file to `ZVC/` at the root of an SD card and follow the [SD import guide](../docs/sd-update.en.md).

## Slot list and fitting errors

The fitting errors for slot 10 (ClassicNeg) are **mean / 95th-percentile (P95) ΔE00** measuring the difference between **forward-model predictions and the target renders** (scene holdout and 24-patch chart come from calibration scenes; synthetic gamut uses 4,096 synthetic patches). Due to Gen-3 hardware pipeline and sensor differences, actual straight-out-of-camera JPEGs will still differ from real Fujifilm/Ricoh cameras and target LUTs. See [Color Science, 4-Pipeline ISP, and Architecture](../docs/technical.en.md) for methodology details.

| Slot | Look | Style / target source | Scene holdout (ΔE00) | 24-patch chart (ΔE00) | Synthetic gamut (ΔE00) |
| --- | --- | --- | ---: | ---: | ---: |
| 01 | `ST` | Sony-style recipe | — | — | — |
| 02 | `PT` | Sony-style recipe | — | — | — |
| 03 | `NT` | Sony-style recipe | — | — | — |
| 04 | `FL` | Sony-style recipe | — | — | — |
| 05 | `FL2` | Sony-style recipe | — | — | — |
| 06 | `FL3` | Sony-style recipe | — | — | — |
| 07 | `IN` | Sony-style recipe | — | — | — |
| 08 | `SH` | Sony-style recipe | — | — | — |
| 09 | `ClassicChrome` | Fujifilm (abpy target) | — | — | — |
| 10 | `ClassicNeg` | Fujifilm (abpy target) | 0.63 / 1.39 | 1.32 / 2.72 | 2.51 / 6.36 |
| 11 | `NostalgicNeg` | Fujifilm (abpy target) | — | — | — |
| 12 | `Astia` | Fujifilm (abpy target) | — | — | — |
| 13 | `Velvia` | Fujifilm (abpy target) | — | — | — |
| 14 | `ProNegHi` | Fujifilm (abpy target) | — | — | — |
| 15 | `ProNegStd` | Fujifilm (abpy target) | — | — | — |
| 16 | `Provia` | Fujifilm (abpy target) | — | — | — |
| 17 | `GR_Positive` | Ricoh GR (Adobe DCP target) | — | — | — |
| 18 | `GR_Negative` | Ricoh GR (Adobe DCP target) | — | — | — |

> Slots 01–08 use Sony-style recipes. The historical scores for slots 09 and 11–18 refer to different recipe versions. Fitting errors for those slots in the current default bundle remain unverified.

Brand names such as Sony, Fujifilm, and Ricoh are used solely to describe style references; the fitted recipes are provided by this project. Historical fitting targets include Sony Creative Look data, [abpy's Fujifilm LUTs](https://github.com/abpy/FujifilmCameraProfiles#licensing), and Adobe Camera Matching profiles. Project code is licensed under [MIT](../LICENSE); third-party look data remains subject to its respective terms.
