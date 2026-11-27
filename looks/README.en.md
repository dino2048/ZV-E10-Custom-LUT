# Prebuilt Look Bundles

[中文](README.md) | English

Two ready-to-import bundles are included. Copy either file to `ZVC/` at the root of your SD card and follow the [SD import guide](../docs/sd-update.en.md) to switch bundles in-camera:

- **[default-18.bin](bundles/default-18.bin)** (Default 18-in-1 bundle): 8 Sony-style + 8 Fujifilm (RFCEX-fitted) + 2 Ricoh GR looks. First-time installations deploy this bundle automatically (upgrades preserve any existing on-camera bundle by default).
- **[fuji-rfcex-12.bin](bundles/fuji-rfcex-12.bin)** (12-look Fujifilm bundle): Includes the 8 Fujifilm looks above plus `RealaAce`, `Eterna`, `BleachBypass`, and pure-monochrome `Acros`.

## 1. Default 18-in-1 bundle (`default-18.bin`)

The ΔE00 numbers for slots 09–16 are **offline forward-model test mean / P95 errors** over 17,343 held-out patches against RFCEX reference targets. Due to Gen-3 hardware pipeline and sensor differences, straight-out-of-camera JPEGs will still differ from real Fujifilm/Ricoh cameras and target LUTs. See [Color Science, 4-Pipeline ISP, and Architecture](../docs/technical.en.md) for methodology details.

| Slot | Look | Style / target source | Offline test (mean / P95 ΔE00) |
| --- | --- | --- | ---: |
| 01 | `ST` | Sony-style recipe | — |
| 02 | `PT` | Sony-style recipe | — |
| 03 | `NT` | Sony-style recipe | — |
| 04 | `FL` | Sony-style recipe | — |
| 05 | `FL2` | Sony-style recipe | — |
| 06 | `FL3` | Sony-style recipe | — |
| 07 | `IN` | Sony-style recipe | — |
| 08 | `SH` | Sony-style recipe | — |
| 09 | `ClassicChrome` | Fujifilm (RFCEX target) | 1.12 / 2.79 |
| 10 | `ClassicNeg` | Fujifilm (RFCEX target) | 1.87 / 5.06 |
| 11 | `NostalgicNeg` | Fujifilm (RFCEX target) | 1.52 / 3.35 |
| 12 | `Astia` | Fujifilm (RFCEX target) | 1.78 / 5.49 |
| 13 | `Velvia` | Fujifilm (RFCEX target) | 2.16 / 6.47 |
| 14 | `ProNegHi` | Fujifilm (RFCEX target) | 1.65 / 5.15 |
| 15 | `ProNegStd` | Fujifilm (RFCEX target) | 1.55 / 4.97 |
| 16 | `Provia` | Fujifilm (RFCEX target) | 1.82 / 5.69 |
| 17 | `GR_Positive` | Ricoh GR (Adobe DCP target) | — |
| 18 | `GR_Negative` | Ricoh GR (Adobe DCP target) | — |

## 2. 12-look Fujifilm bundle (`fuji-rfcex-12.bin`)

Slots 01–08 match slots 09–16 of the default bundle; slots 09–12 add:

| Slot | Look | Notes | Offline test (mean / P95 ΔE00) |
| --- | --- | --- | ---: |
| 01–08 | `ClassicChrome` … `Provia` | Same as default bundle slots 09–16 | See above |
| 09 | `RealaAce` | Fujifilm (RFCEX target) | 1.82 / 4.40 |
| 10 | `Eterna` | Fujifilm (RFCEX target) | 1.19 / 3.26 |
| 11 | `BleachBypass` | Fujifilm (RFCEX target) | 1.55 / 4.34 |
| 12 | `Acros` | Pure monochrome (rank-1 equal-row matrix, zero chroma; dark 0.74 / neutral 0.49) | 2.21 / 6.14 |

Brand names such as Sony, Fujifilm, and Ricoh are used solely to describe style references; the fitted recipes are provided by this project. Project code is licensed under [MIT](../LICENSE); third-party look data remains subject to its respective terms.
