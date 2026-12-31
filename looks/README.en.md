# Prebuilt Look Bundles

[中文](README.md) | English

All 14 prebuilt bundles (11 default brand packs + 3 optional add-on packs: 2 spectral darkroom print packs + 1 official Fujifilm GFX Eterna 55 cinema LUT pack, 137 unique looks) use the 24-coefficient chroma format introduced in v0.3.0 (8 base coefficients plus two dynamic correction groups, reusing the camera's native dynamic chroma pipeline for better color behavior across white balance/lighting and adjustments, so **they are not cross-compatible with `v0.2.x` and earlier 8-coefficient bundles**). Running `tools/install.py` pre-installs the 11 core brand packs by default and prompts whether to also install the 3 optional add-on packs `12–14` (or pass `--include-extras`, or copy any `.bin` to `ZVC/` on your SD card to hot-import anytime). [SD import guide](../docs/sd-update.en.md) · [Train your own LUTs](../training/README.en.md)

| Download | Contents |
| --- | --- |
| [01-default-18.bin](bundles/01-default-18.bin) | 18 default looks grouped by brand, including Leica M9 Standard and four film looks |
| [02-sony-creative-11.bin](bundles/02-sony-creative-11.bin) | 11 Sony Creative Looks (`ST / PT / NT / VV / VV2 / FL / FL2 / FL3 / IN / SH / BW`) |
| [03-fuji-digital-12.bin](bundles/03-fuji-digital-12.bin) | 12 Fujifilm digital film simulations (RFCEX target, 2nd-order curvature nonlinear refit) |
| [04-fuji-film-12.bin](bundles/04-fuji-film-12.bin) | 12 Fujifilm physical film stocks (`F3513DI D55/D60/D65`, `Pro 400H / 160C / 800Z`, `Superia 200/800/1600`, `Reala 100`, `Velvia 50`, `Provia 100F`) |
| [05-kodak-film-16.bin](bundles/05-kodak-film-16.bin) | 16 Kodak film looks (Portra / Gold / Ektar / Ultramax / ColorPlus / E100 / 5 B&W + `Kodak 2383 D55/D60/D65`) |
| [06-leica-looks-12.bin](bundles/06-leica-looks-12.bin) | 12 Leica looks from the M9 / M10-R / M8 and D-Lux 7 |
| [07-ricoh-gr3-7.bin](bundles/07-ricoh-gr3-7.bin) | 7 Ricoh GR III looks (including Positive / Negative / HardMono) |
| [08-nikon-pc-10.bin](bundles/08-nikon-pc-10.bin) | 10 Nikon Picture Control looks (including Flat and B&W color filters) |
| [09-canon-ps-6.bin](bundles/09-canon-ps-6.bin) | 6 Canon Picture Style looks (Standard / Portrait / Landscape / Neutral / Faithful / Monochrome) |
| [10-panasonic-lumix-6.bin](bundles/10-panasonic-lumix-6.bin) | 6 Panasonic Lumix looks (Standard / Natural / Portrait / Scenery / Vivid / Monochrome) |
| [11-hasselblad-hncs-2.bin](bundles/11-hasselblad-hncs-2.bin) | 2 Hasselblad HNCS looks (X1D II / Portrait) |
| [12-spectral-kodak-print-16.bin](bundles/12-spectral-kodak-print-16.bin) | 16 Spectral Darkroom Kodak Print looks (Portra 160/400/800/+1/+2, Gold 200, UltraMax 400, Ektar 100, Verita 200D, Vision3 50D/250D/500T/200T × Endura / Edge / 2383 / 2393) |
| [13-spectral-fuji-slide-16.bin](bundles/13-spectral-fuji-slide-16.bin) | 16 Spectral Darkroom Fuji & Slide looks (Pro 400H / C200 / Superia 400 × Crystal Archive, Provia 100F / Velvia 100 / Kodachrome 64 / Ektachrome E100 direct slides & cross-paper prints) |
| [14-fuji-gfx-eterna55-10.bin](bundles/14-fuji-gfx-eterna55-10.bin) | 10 official Fujifilm GFX Eterna 55 cinema LUT add-on looks (`GFX Provia / Classic Neg / Classic Chr / Reala Ace / Astia / Velvia / Pro Neg Std / Eterna / Eterna BB / Acros`, fitted via `flog2-zve10` for a cleaner, less reddish rendition) |

**The installer includes the default 18. Upgrading replaces the active custom look bundle, including any bundle imported from SD.** Back up the active bundle before upgrading. [Installation and upgrades](../docs/install.en.md)

## Default 18 looks

| Slots | Brand | In-camera names |
| --- | --- | --- |
| 01–05 | Sony | `FL`, `FL2`, `FL3`, `IN`, `PT` |
| 06–10 | Fujifilm | `Provia`, `Classic Chrome`, `Classic Neg.`, `Reala Ace`, `Nostalgic Neg.` |
| 11–12 | Ricoh | `GR Positive Film`, `GR Negative Film` |
| 13 | Leica | `Leica M9 Standard` |
| 14 | Hasselblad | `HNCS X1D II` |
| 15–17 | Kodak | `Kodak Portra 400`, `Kodak Gold 200`, `Kodak 2383` |
| 18 | CineStill | `CineStill 800T` |

## Full Sony and Fujifilm bundles

- **Sony** — `ST`, `PT`, `NT`, `VV`, `VV2`, `FL`, `IN`, `SH`, and `BW` refitted from official Adobe `ILCE-7CM2` Camera Matching profiles paired against same-body `ST`, plus FX2-derived `FL2` and `FL3`.
- **Fujifilm** — `ClassicChrome`, `ClassicNeg`, `NostalgicNeg`, `Astia`, `Velvia`, `ProNegHi`, `ProNegStd`, `Provia`, `RealaAce`, `Eterna`, `BleachBypass`, and `Acros`. The color looks use Fujifilm RAW FILE CONVERTER EX output as their target. [Grid refit method](../training/README.en.md#reproduce-the-fujifilm-preset-grid-refit)

<details>
<summary>Offline scores for the Fujifilm digital pack (still_sub1 hardware axis, 17,343 holdout patches)</summary>

Both the color and monochrome Fujifilm looks were refitted under the `v0.7.0` hardware-verified `still_sub1` Gamma axis and the [nonlinear chroma response reported in issue #4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4). Scores below are replayed from the final unpacked `.bin` entries against RFCEX reference output on 17,343 holdout test patches (offline model evaluation; full per-look real-camera verification is pending).

| Slot in the full Fujifilm bundle | Look | ΔE00 mean / P95 |
| --- | --- | ---: |
| 01 | `Classic Chrome` | 1.67 / 5.11 |
| 02 | `Classic Neg.` | 2.82 / 8.50 |
| 03 | `Nostalgic Neg.` | 1.95 / 5.51 |
| 04 | `Astia` | 2.60 / 10.19 |
| 05 | `Velvia` | 2.86 / 10.35 |
| 06 | `PRO Neg. Hi` | 2.08 / 8.02 |
| 07 | `PRO Neg. Std` | 2.16 / 7.64 |
| 08 | `Provia` | 2.32 / 8.73 |
| 09 | `Reala Ace` | 2.48 / 7.46 |
| 10 | `Eterna` | 1.60 / 5.13 |
| 11 | `Eterna Bleach Bypass` | 1.86 / 5.97 |
| 12 | `Acros` | 1.12 / 4.04 |

</details>

## Spectral Darkroom print bundles (12 & 13)

Bundles 12 and 13 model the two-step physical darkroom pipeline ("negative spectral exposure → enlarger color balancing → RA-4 / cinema print paper", plus direct reversal slide scans), with spatial grain and halation disabled. In-camera names are prefixed with `SP` (Spectral Print) to distinguish them from the single-step 04 / 05 film packs:

- **12 Spectral Darkroom — Kodak Print (16 looks)**: `SP Portra 400 Endura`, `SP Portra 400 Soft`, `SP Portra 400 Supra`, `SP Portra 160 Endura`, `SP Portra 800 Endura`, `SP Portra 800 +1`, `SP Portra 800 +2`, `SP Gold 200 Endura`, `SP Gold 200 Edge`, `SP UltraMax 400 Endura`, `SP Ektar 100 Endura`, `SP Verita 200D Endura`, `SP Vision3 50D 2383`, `SP Vision3 250D 2383`, `SP Vision3 500T 2383`, `SP Vision3 200T 2393`.
- **13 Spectral Darkroom — Fuji & Slide (16 looks)**: `SP Pro 400H Crystal`, `SP Pro 400H Endura`, `SP Fuji C200 Crystal`, `SP Fuji C200 Endura`, `SP Superia 400 Crystal`, `SP Superia 400 Edge`, `SP Provia 100F Slide`, `SP Velvia 100 Slide`, `SP Kodachrome 64`, `SP Ektachrome E100`, `SP Portra 400 Crystal`, `SP Portra 160 Crystal`, `SP Gold 200 Crystal`, `SP Ektar 100 Ultra`, `SP Vision3 250D Crystal`, `SP Vision3 500T 2393`.
- **Attribution & License (CC BY-SA 4.0)**: Derived from **[spektrafilm](https://github.com/andreavolpato/spektrafilm)** by Andrea Volpato, adapted to the Sony ZV-E10 4-stage hardware ISP LUT format and shared under **[CC BY-SA 4.0](bundles/SPEKTRAFILM_LICENSE.txt)** (see verbatim license [SPEKTRAFILM_LICENSE.txt](bundles/SPEKTRAFILM_LICENSE.txt) and [CHANGELOG.txt](bundles/CHANGELOG.txt)).

## Film look sources

- **32 Spectral Darkroom looks (packs 12 & 13)** are derived from [spektrafilm](https://github.com/andreavolpato/spektrafilm) by Andrea Volpato ([CC BY-SA 4.0](bundles/SPEKTRAFILM_LICENSE.txt); see [CHANGELOG.txt](bundles/CHANGELOG.txt)).
- **13 Kodak looks and CineStill 800T** use sRGB LUTs from GlassMeter by Glass Works (glass-works.ai). The adaptations refit color and contrast to the ZV‑E10 matrix, chroma, gamma, and grid. [Source project](https://github.com/TrondW/glassmeter-film-looks/tree/6a65ee016120d6fc3e17219c8a7d7a1d187abd90) · [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)
- **Kodak 2383** was fitted to Luttie Kodak 2383 Print. [Source look](https://luttie.app/luts/kodak-2383)
- **Leica M9 Standard, M9 Embedded, and M10-R Standard** use references from Erlla’s Sony A7 IV look library. [A7 IV project](https://github.com/Erlla/sony-a7m4-custom-firmware)
- **Six Ricoh GR III looks, Leica M8, and D-Lux 7** were fitted to Adobe Camera Matching profiles.

Newly fitted color looks use their fitted base chroma and the two dynamic correction groups from the ZV‑E10 factory Standard style. Starting in `v0.3.2`, all self-trained preset bundles are refitted with the hardware-verified nonlinear chroma grid model and DNG 1.4 paired `.dcp` workflow while remaining compatible with `v0.3.0+` 24-coefficient SD hot-import.

Brand and film names identify the style references. Project code is licensed under [GPL-3.0](../LICENSE), and third-party look data remains subject to its respective terms.
