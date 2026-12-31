<h1 align="center">📸 ZV-E10 Custom LUT</h1>

<p align="center"><a href="README.md">中文</a> · English</p>

<p align="center">
  <strong>Native-menu in-camera custom looks & shooting toolkit for Sony ZV-E10 (firmware 2.02 / 2.03)</strong><br>
  Native 7th menu tab · 4-pipeline ISP SOOC JPEGs · Double Exposure · Focus Bracketing · LCD Calibration & Touch · Reversible
</p>

<p align="center">
  <img alt="Supported camera" src="https://img.shields.io/badge/Camera-ZV--E10%20(2.02%20%7C%202.03)-2563eb?style=flat-square">
  <img alt="Native menu" src="https://img.shields.io/badge/UI-Native%20Menu-059669?style=flat-square">
  <img alt="In-camera UI language" src="https://img.shields.io/badge/UI%20Language-EN%20%7C%20%E7%AE%80%E4%B8%AD%20%7C%20%E7%B9%81%E4%B8%AD-0ea5e9?style=flat-square">
  <a href="LICENSE"><img alt="GPLv3" src="https://img.shields.io/badge/License-GPLv3-16a34a?style=flat-square"></a>
  <a href="https://github.com/dino2048/ZV-E10-Custom-LUT/stargazers"><img alt="GitHub Stars" src="https://img.shields.io/github/stars/dino2048/ZV-E10-Custom-LUT?style=flat-square"></a>
  <a href="https://github.com/dino2048/ZV-E10-Custom-LUT/issues"><img alt="GitHub Issues" src="https://img.shields.io/github/issues/dino2048/ZV-E10-Custom-LUT?style=flat-square"></a>
</p>

<p align="center">
  <a href="https://dino2048.github.io/ZV-E10-Custom-LUT/">
    <img alt="Try Online Look Previewer" src="https://img.shields.io/badge/%F0%9F%8E%A8_Try_All_14_Packs_Online_%26_Build_Custom_Bundle-f59e0b?style=for-the-badge&logoColor=white">
  </a><br>
  <sub>Preview before installing: drop your ZV-E10 photo (JPG / ARW) for 100% local 4-stage ISP simulation (zero uploads)</sub>
</p>

<p align="center">
  <a href="#-getting-started">Getting started</a> ·
  <a href="docs/install.en.md">Installation</a> ·
  <a href="docs/usage.en.md">Usage guide</a> ·
  <a href="https://dino2048.github.io/ZV-E10-Custom-LUT/">Online Look Previewer</a> ·
  <a href="looks/README.en.md">14 preset bundles</a> ·
  <a href="docs/changelog.en.md">Changelog</a> ·
  <a href="docs/recovery.en.md">Recovery</a>
</p>

> [!TIP]
> **Try every look in your browser first**: Open the **[ZV-E10 Online 4-Stage ISP Previewer](https://dino2048.github.io/ZV-E10-Custom-LUT/)** and drop a ZV-E10 photo (`ST` JPG or `ARW` with automatic EXIF/Creative Style detection) to test all **14 packs / 137 looks**, tweak all 6 in-camera sliders, and export your own custom `.bin` pack for SD card import.

> [!IMPORTANT]
> This project is **free and open-source** and unaffiliated with Sony. The author does not offer paid installation services and has not authorized anyone to charge fees, advertise, or provide warranties on behalf of the author or Sony. Supports first-generation ZV-E10 (FW 2.02 / 2.03) only; review the [installation guide](docs/install.en.md) and [recovery guide](docs/recovery.en.md) before installing.

## ✨ Key features

- **🎛️ Native 7th menu tab · Multi-language UI**: Integrates directly into Sony's main menu with automatic English / Simplified Chinese / Traditional Chinese UI.
- **🎨 4-Pipeline hardware LUTs · EXIF & playback badge**: WYSIWYG live view and SOOC JPEGs across 18 looks, 7 sliders, and dynamic short-code icons; optional photo EXIF tags and Histogram playback badge.
- **📦 11 default brand packs + 3 optional add-on packs · SD hot-swap**: Pre-installs 11 core brand packs by default; during install you can opt in to 3 add-on packs (2 spectral darkroom print packs + 1 official Fujifilm GFX Eterna 55 cinema LUT pack, 14 packs / 137 unique looks total), plus SD `ZVC/` import (up to 18 internal packs).
- **🖥️ 6-level LCD calibration & Dual HUD (Level + Histogram)**: Display-only color calibration (6 independent brightness profiles, live preview), plus native simultaneous **Level + Histogram** overlay in Stills and Movie/S&Q with dial-hint avoidance.
- **👆 Menu, Fn & playback touch**: Touch navigation across main-menu tabs 1–7, paging, popups, Fn 12-tile grid, **4-angle rotation-aware playback swipe**, and **continuous two-finger pinch-to-zoom**.
- **🎞️ 24MP Double Exposure**: Live-view ghost framing across all 4 aspect ratios (`3:2`, `16:9`, `4:3`, `1:1`), 7 blend modes, optional continuous mode, and full-res SOOC JPEG output.
- **🎯 Focus Bracketing**: `A->B Range (Step)`, `A->B Range (Shots)`, and `Standard (to Inf)` with live-view two-point picking, auto-return to `A`, and one-press shutter execution.
- **🎚️ Zoom lever guard & custom shortcuts**: Set W and T independently to Stock Zoom, Disabled during shooting (zoom preserved in playback), or 58 native shortcuts.
- **🛠️ PC training CLI · Reversible & safe**: Fit `.cube` / `.dcp` / TIFF grades into `.zvelook` packs; zero firmware flashing, auto-disable boot guard (`boot.guard`), and clean uninstall.

<details>
<summary>Show written paths and the nine core components</summary>

| Path / file | Purpose |
| --- | --- |
| `/etc/ld.so.preload` | Appends a single startup line while preserving any existing entries |
| `libzvc_preload.so` | Resident base: starts the loader, hosts LUT/SD/LCD calibration, EXIF writer & playback badge, Focus Bracketing engine, synchronous OSD HUD, and module loaders |
| `zvc_boot.elf` | Startup loader: verifies payload integrity, then loads the imaging module, custom menu, and dormant gates in RAM |
| `zvc_fl4.ko` | Imaging module: applies the active look's parameters to live view and still JPEGs, and hosts the multi-aspect 24MP hardware double-exposure engine |
| `style_menu.bin` | Menu module: adds the seventh main-menu tab (`Custom LUT` + `Display & Touch` + `Double Exposure` + `Focus Bracket` + `Extra Tools`) |
| `lut_view.bin` | Adjustment UI: provides the look selector, live preview, and seven per-look sliders |
| `zvc_lcd_ui.bin` | LCD UI module: View 32 2-page 8-axis calibration renderer and live backlight preview |
| `zvc_lcd_icons.bin` | Icon module: 6-level View 32 calibration icons + 1:1 stock-sized dynamic Custom LUT short-code icons (including `OFF`) |
| `zvc_menu_touch.bin` | Menu touch & zoom lever module: native tabs 1–7, popups, Fn 12-tile, 4-angle playback swipe & two-finger pinch-to-zoom, and W/T zoom lever disable & shortcut remapping |
| `zve10_looks.bin` | Look bundle: stores the 18 default looks included on first install |

</details>

## 🆕 Recent updates

- **`v0.7.3`**: Fixed the magenta/reddish cast on the 10 historical color Fujifilm simulations in `03-fuji-digital-12.bin` (and the 6 shared Fuji slots in `01-default-18.bin`) caused by a constant upstream pre-WB shift (`W_err ≈ [1.068, 1.0, 1.025]`, [#21](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/21), [#28](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/28)): applied train-only input-side WB inverse compensation with `lut129` grid polishing, bringing calibrated neutral-axis `a*` from `+2.0..+4.9` back near `0` and lowering holdout test ΔE00 by `0.6..0.9`; registered prior hashes in `looks/official_pack_hashes.json` for seamless in-place upgrades via `tools/install.py`.
- **`v0.7.2`**: Added playback **continuous two-finger pinch-to-zoom** (`1.10×` gentle entry, 1:1 proportional tracking, damped over-pinch exit, and clean reset on exit) and **4-angle rotation-aware playback swipe** (0°/90°/180°/270° always matching visual left/right); added **2-layer hash-verified official look upgrades** in `tools/install.py` (refreshing unmodified official packs and swapping outdated official look cores inside custom-assembled packs while preserving names/order/self-trained looks, plus automatic cleanup of obsolete official-pack backups); added **BIONZ X (CXD90045) SA-DSP microarchitecture whitepaper & offline disassembler** ([sa-dsp-architecture.en.md](docs/sa-dsp-architecture.en.md)).
- **`v0.7.1`**: Fixed rapid photo deletion triggering "Recovering Database" and reboot; fixed low-strength (`1..9`) LUT blending to interpolate strictly from native Standard (`ST`) across all 4 ISP stages.
- **`v0.7.0`**: Added native **Level + Histogram Dual HUD** (Tab 7 Page 5 `Extra Tools` Row 3, covering Stills and Movie/S&Q with dial-hint avoidance, [#22](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/22)) and read-only **Plugin Version** display ([#17](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/17)); overhauled the 4-pipeline hardware model and trainer (`still_sub1` Gamma axis & kernel `STOCK_GAMMA` alignment, DNG 1.4 gamut retraction, XMP color management, full-range `1..10` × `-9..+9` monochrome chroma gating) and retrained all **11 brand bundles**; added **2 Spectral Darkroom bundles (32 looks, `spektrafilm` `CC BY-SA 4.0`)** and **1 official Fujifilm GFX Eterna 55 cinema LUT add-on bundle (10 looks)**; fixed the **1080p 120fps 60 Hz horizontal scanline** when LUT is active, **Double Exposure Shot 1 ghost truncation & re-entry stalls** ([#23](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/23)), and same-slot-count bundle content digests, CJK digest commands, legacy pack migration & 18-pack cap, Focus Bracketing/Double Exposure mutual exclusion, and 32-slot lock-free EXIF queuing ([#24](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/24), [#25](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/25)).
- **`v0.6.6`**: Added Double Exposure preference persistence (Blend Mode and Continuous Shooting); fixed Focus Bracketing `A->B` picker Bit 6 mask and upgraded `fb.cfg` / `exif.cfg` to power-loss-safe atomic writes.
- **`v0.6.5`**: Fixed the Double Exposure and Focus Bracketing top-left OSD HUD occasionally staying hidden after certain menu transitions due to a sticky native status bit (Bit 6); upgraded **Focus Bracketing to the V2 paced linear-gain controller** to eliminate close-range overshoot/pullback and post-shutter drift.

> Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (preserves existing bundles, LCD calibration, and adjustments). See the **[full changelog (v0.2.0 – v0.7.3)](docs/changelog.en.md)**.

## 🚀 Getting started

> [!WARNING]
> Install only on a camera you own or have the owner's permission to modify. Before modifying the camera for the first time, use [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) to make one full raw eMMC backup (user area and B0/B1) and verify the hashes as your ultimate recovery safety net. One backup per camera is enough.

The installer scripts handle verification and backups automatically; users unfamiliar with the command line can also point Codex / Claude Code to [AGENTS.md](AGENTS.md) for guided setup.

1. Verify that the camera is an **ILCE-ZVE10** running firmware **2.02** (`30110_05.2025031501`) or **2.03** (`30110_06.2026060501`).
2. Set up [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) (**Windows** / **macOS**) and follow the [installation guide](docs/install.en.md) to back up, install, and verify.
3. **Power off, remove and reinsert the battery, then restart** and press `MENU` → 7th tab (`Custom`). If the 7th tab does not appear, follow the [WBI guide](docs/wbi.en.md).

> For detailed in-camera controls, mode prerequisites (Double Exposure, Focus Bracketing, touch subpage behavior, PP/PE/Creative Style interactions), and color accuracy expectations, see the **[In-Camera Usage Guide & Notes](docs/usage.en.md)**.

## 📚 Documentation

### For camera users (install, daily use, and recovery)

| Document | Description |
| --- | --- |
| [In-Camera Usage Guide & Notes](docs/usage.en.md) | Detailed controls, mode prerequisites, touch scope, coexistence, and color expectations |
| [Installation guide](docs/install.en.md) | Step-by-step backup, installation, and cold-boot verification for 2.02 / 2.03 |
| [SD card hot import and bundle packing](docs/sd-update.en.md) | Hot-swap bundles from an SD card and pack your own `.zvelook` recipes |
| [Online Look Previewer & Pack Builder](https://dino2048.github.io/ZV-E10-Custom-LUT/) | 100% local browser 4-stage ISP simulator: browse all 14 preset packs, drop ZV-E10 photos (with EXIF / Creative Style / Custom LUT detection), compare against `.cube`, and export custom `.bin` packs |
| [Preset look bundles](looks/README.en.md) | Look lists, standalone downloads, and fit sources for all 14 preset bundles |
| [Warm Boot Image (WBI) guide](docs/wbi.en.md) | Standalone WBI check & invalidation if the 7th tab does not appear after reboot |
| [Disable, uninstall, and recover](docs/recovery.en.md) | Disable while keeping user data, remove preload, and `boot.guard` behavior |
| [Full changelog](docs/changelog.en.md) | Complete release history from `v0.2.0` to `v0.7.3` |

### For color-science enthusiasts and developers

| Document | Description |
| --- | --- |
| [Color Science, 4-Pipeline ISP, and Architecture](docs/technical.en.md) | BIONZ X 4-pipeline internals, Gen-3 vs. Gen-4 differences, and LUT fitting metrics |
| [4-Pipeline look training & calibration](training/README.en.md) | `.cube` / `.dcp` / graded-TIFF → `.zvelook` training CLI (NumPy/SciPy) |
| [BIONZ X imaging and menu notes](docs/bionz-x-dev-notes.en.md) | Low-level firmware & porting notes for other BIONZ X bodies (A6400, A7 III, etc.) |
| [BIONZ X SA-DSP (`B4`) microarchitecture & ISA](docs/sa-dsp-architecture.en.md) | CXD90045 SA-DSP 16-bit Scalar ISA, ARM↔DSP MMIO bridge, 192-bit `PE_VLIW3`, and [offline inspector CLI](tools/sa_dsp_inspect.py) |
| [Build and offline verification](CONTRIBUTING.md) | Build payloads from source and run offline unit and Unicorn ARM emulation tests |
| [Agent instructions (Chinese)](AGENTS.md) | Safety rules and operational boundaries for AI assistants |

## Third-party Integrations

| Project | Target camera | Integrated / ported components |
| --- | --- | --- |
| [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin) | ZV-E10 | LUT kernel imaging module, seven-slider controls, SD hot-import, and preset bundles |
| [edwardvon/a7c_custom_lut](https://github.com/edwardvon/a7c_custom_lut) | α7C | Cross-camera derivative porting the 4-stage pipeline, native menu, seven adjustments, and look format |
| [harrisonzhenghanyu-web/a7c-look-picker](https://github.com/harrisonzhenghanyu-web/a7c-look-picker) | α7C (2.00) | Cross-camera port of the LUT kernel imaging module, overlay picker UI, and 18-look bundle |
| [waisiwei17/sony-a7c-open-plugin](https://github.com/waisiwei17/sony-a7c-open-plugin) | α7C (2.00) | Open plugin referencing and integrating the imaging kernel and color control protocol |
| [chanhf/sony-a7c-look-picker-2.0.3](https://github.com/chanhf/sony-a7c-look-picker-2.0.3) | α7C (2.03) | Downstream α7C 2.03 firmware adaptation based on `a7c-look-picker` (WIP) |

Each project above is independently maintained by its respective author.

## Credits and license

| Category | Project / Contributor | Reference and contribution |
| --- | --- | --- |
| Foundation & transport | [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) | 2.02 / 2.03 USB service session, backup, and deployment channel |
| Foundation & transport | [Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) | Sony firmware and USB service protocol research |
| Color science & pipeline | [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) | Sony color science, imaging pipeline stages, and `0x780f` / `0x7800` matrix path comparison |
| Gen-3 color pipeline | [ivica00/bionz-x-research](https://github.com/ivica00/bionz-x-research) | BIONZ X (A6400) 96-point Gamma layout, color modules, and debugging reference |
| Gen-3 color pipeline | [robinshie/Sony_A7M3](https://github.com/robinshie/Sony_A7M3) | A7 III (BIONZ X) color pipeline and 3D grid refresh behavior comparison |
| Gen-4 in-camera LUT | [Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) | A7 IV pipeline hooks, strength blending, and parameter lifetime |
| Gen-4 in-camera LUT | [QAQLeonard/a7c2-tools](https://github.com/QAQLeonard/a7c2-tools) | A7C II grid encoding and forward fitting reference |
| Gen-4 in-camera LUT | [Hearts-Ace/sony-a7r5-custom-firmware](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware) | A7R V look controls, atomic config storage, and bundle design |
| Desktop imaging & matrices | [Jannchie/llr](https://github.com/Jannchie/llr) | A7 IV desktop imaging and hue-sector matrices |
| Gen-3 menu & ecosystem | [PCIEARIA/A6400-Extra-Menu](https://github.com/PCIEARIA/A6400-Extra-Menu) | A6400 (BIONZ X) native seventh main-menu tab extension and UI injection reference |
| Native menu & Fn touch | Prism (`MTF2`, license in [PRISM-LICENSE.txt](src/menu_touch/PRISM-LICENSE.txt)) | Early ZV-E10 native menu & Fn touch prototype reference; reworked here into a boot-preloaded module adding Tab 7, custom popups, playback swipe, and zoom-lever remapping, and fixing native subpage reboots ([#16](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/16)), popup confirmation mismatch, and unrefreshed live values/grey-outs on tab/page jumps |
| Spectral film & print model | [andreavolpato/spektrafilm](https://github.com/andreavolpato/spektrafilm) (Andrea Volpato, [CC BY-SA 4.0](looks/bundles/SPEKTRAFILM_LICENSE.txt)) | Physical film emulsion, darkroom print paper, and reversal slide spectral simulation source for the 2 Spectral Darkroom bundles (packs 12 & 13) |
| Community testing & feedback | [@hlpers9183-bit](https://github.com/hlpers9183-bit) | Hardware calibration of the 5×9×9 `Cb/Cr` nonlinear companding response used for look retraining ([#4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4)), Auto HDR reboot report ([#6](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/6)), non-`3:2` Double Exposure live-view ghost report ([#20](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/20)), and comprehensive offline repro reports covering legacy pack upgrades, Double Exposure, Focus Bracketing, and the LUT training pipeline ([#24](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/24), [#25](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/25)) |
| Community testing & feedback | [@2662368304](https://github.com/2662368304) | Quantitative root-cause analysis isolating the upstream magenta pre-WB shift in the 10 historical Fujifilm color exports and proposing the leak-free input-side WB inverse-compensation fix ([#28](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/28)) |

See [LICENSE](LICENSE) and [third-party notices](licenses/). Fitting target sources are listed in the [default bundle catalog](looks/README.en.md).
