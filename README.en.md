<h1 align="center">📸 ZV-E10 Custom LUT</h1>

<p align="center"><a href="README.md">中文</a> · English</p>

<p align="center">
  <strong>In-camera custom looks for the first-generation Sony ZV-E10 (firmware 2.02 / 2.03)</strong><br>
  Live-view preview · Straight-out-of-camera JPEGs · SD card import · Windows &amp; macOS installer
</p>

<p align="center">
  <img alt="Supported camera" src="https://img.shields.io/badge/Camera-ZV--E10-2563eb?style=flat-square">
  <a href="LICENSE"><img alt="GPLv3" src="https://img.shields.io/badge/License-GPLv3-16a34a?style=flat-square"></a>
  <a href="https://github.com/dino2048/ZV-E10-Custom-LUT/stargazers"><img alt="GitHub Stars" src="https://img.shields.io/github/stars/dino2048/ZV-E10-Custom-LUT?style=flat-square"></a>
  <a href="https://github.com/dino2048/ZV-E10-Custom-LUT/issues"><img alt="GitHub Issues" src="https://img.shields.io/github/issues/dino2048/ZV-E10-Custom-LUT?style=flat-square"></a>
</p>

<p align="center"><a href="docs/install.en.md">Installation guide</a> · <a href="looks/README.en.md">Filter bundles</a></p>

- **Menu entry**: Dedicated 7th menu tab (`Custom` / `自定义`); the factory Creative Style menu remains intact.
- **Creative Style**: Overridden while a custom look is active—**keep it on one of the first four styles (Standard / Vivid / Portrait / Landscape) and avoid Sunset / B&W / Sepia**; select Off (`关闭 LUT`) to restore factory rendering.
- **Mutual exclusion with PP**: Set **Picture Profile (PP) to Off** when using custom looks, and switch back to **Off (`关闭 LUT`)** when shooting with PP (do not enable both at once).

> **Before installing**
> This unofficial plugin is for first-generation ZV-E10 cameras running firmware 2.02 or 2.03 and is unaffiliated with Sony. Install it only on a camera you own or have the owner's permission to modify. Installation changes the startup configuration. Errors can cause restarts or prevent the camera from starting normally. Follow the [installation guide](docs/install.en.md) to make a backup and review the [recovery guide](docs/recovery.en.md).
>
> **This project is free and open-source. The author does not offer paid installation services and has not authorized anyone to charge fees, advertise, or provide warranties on behalf of the author or Sony.**

## ✨ Key features

- 🎨 **Four hardware imaging parameter groups**: A 3×3 matrix, a 24-coefficient chroma recipe, 96-node preview/still Gamma curves, and a 5×9×9 color grid. The camera computes the eight effective chroma values from the shooting state.
- 🎛️ **Native controls and seven per-look adjustments**: The list holds up to 18 looks plus Off (`关闭 LUT`), supports UTF-8 names and stable `look_id` values, and saves adjustments independently for each look.
- 💾 **SD card hot import**: Place multiple bundles in `ZVC/` on an SD card and choose one from the native popup. Supports read-only FAT32 access and exFAT parsing. [SD import guide](docs/sd-update.en.md)
- 📦 **Six preset bundles**: The installer includes the default 18 looks. Full Sony (10), Fujifilm (12), Ricoh GR III (6), Kodak film (14), and Leica (12) bundles are available for SD import. [Preset bundles](looks/README.en.md)

## 🆕 Recent updates

- **`v0.3.1`**: Added automatic in-camera UI localization and fixed missing-glyph boxes on non-Chinese menus ([#10](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/10))—supports **Simplified Chinese**, **Traditional Chinese**, and **English** for all other camera languages (switches live without rebooting; imported user look names stay verbatim). Also refined the adjustment-bar icon layout for cleaner visual symmetry. Upgrading from `v0.3.0` only requires re-running `tools/install.py` (existing look bundles and adjustments are preserved).
- **`v0.3.0`** · Filter bundles are upgraded from 8-coefficient to 24-coefficient chroma format (8 base coefficients plus two dynamic correction groups), reusing the camera's native dynamic chroma pipeline for better color behavior across white balance/lighting conditions and strength/saturation adjustments; **as a result, `v0.3.0+` bundles are not cross-compatible with `v0.2.x` and earlier 8-coefficient bundles**. The default 18 looks are grouped by brand and add Leica M9 Standard along with Portra 400, Gold 200, Kodak 2383, and CineStill 800T. Full Sony (10), Fujifilm (12), Ricoh GR III (6), Kodak film (14), and Leica (12) bundles are also available. SD import hides legacy and mixed-format bundles, remembers the last successful import, and improves grid buffer reuse when switching bundles. [SD import guide](docs/sd-update.en.md)
- **`v0.2.2`**: Fixed Auto HDR in-camera compositing reboot ([#6](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/6)) by switching preview Gamma to a zero-net-stack (`+0 B`) trampoline for both LUT-off and LUT-on paths, relocating the photo Gamma cave to the zero-filled padding `0x63E2E474` with a `0 B` bypass tail-jump, slimming matrix/grid snapshots, and speeding up boot polling. Upgrade by re-running `tools/install.py` (existing look bundles and adjustments are preserved).
- **`v0.2.1`**: Retrained Fujifilm recipes using the measured `Cb/Cr` nonlinear chroma companding response from [#4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4) and added the 12-look Fujifilm bundle.
- **`v0.2.0`**: Fixed still-JPEG Standard Gamma resampling and stock menu labels, and added fast single-shot upload.

## Zero firmware flashing, stock system files untouched

**No custom firmware flashing, and zero edits to Sony's factory firmware files.** Installation only does two things: places the plugin inside its own `/setting/zvc/` folder and adds one startup line to `/etc/ld.so.preload`. At startup, that entry loads the plugin, which applies its menu and imaging changes in RAM.

| Path / file | Purpose |
| --- | --- |
| `/etc/ld.so.preload` | Appends a single startup line while preserving any existing entries |
| `libzvc_preload.so` | Boot entry: starts the loader only when the camera UI launches, and handles SD hot imports |
| `zvc_boot.elf` | Startup loader: verifies payload integrity, then loads the imaging module and custom menu in RAM |
| `zvc_fl4.ko` | Imaging module: applies the active look's parameters to live view and still JPEGs |
| `style_menu.bin` | Menu module: adds the seventh main-menu tab (`Custom` / `自定义`) |
| `lut_view.bin` | Adjustment UI: provides the look selector, live preview, and seven per-look sliders |
| `zve10_looks.bin` | Look bundle: stores the 18 default looks included on first install |

Use the disable tool or remove the plugin's preload entry, then cold-boot to restore factory menus and imaging behavior. After two consecutive attempts that enter plugin activation and fail to complete, `boot.guard` skips activation on subsequent boots. [Recovery guide](docs/recovery.en.md)

## 🚀 Getting started

> **Full backup recommended before first modification**
> Before modifying the camera for the first time, use [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) to perform a two-pass raw eMMC backup of the user area and B0/B1 and verify the hashes as your ultimate recovery safety net.

1. Verify that the camera is an **ILCE-ZVE10** running firmware **2.02** (`/version.txt` reads `30110_05.2025031501`) or **2.03** (`30110_06.2026060501`).
2. Set up [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) (supported on **Windows** and **macOS**) and follow the [installation guide](docs/install.en.md) to back up, install, and verify the plugin (2.02 uses the `terminal` backend; 2.03 uses the `jiritsu` backend).
3. After a cold boot, open the seventh menu tab (`自定义`). Follow the [SD import guide](docs/sd-update.en.md) to load custom or preset bundles.

**Upgrading replaces the active custom look bundle with the included default 18 looks, including any bundle previously imported from SD.** Back up the active bundle to your computer before upgrading. The installer also saves a copy on the camera before replacing it.

### Install with an AI Agent

If you use Codex or Claude Code, clone this repository and send the following prompt inside the project directory to let the agent guide backup, verification, and installation under [AGENTS.md](AGENTS.md):

```text
Please read docs/install.en.md, docs/recovery.en.md, and AGENTS.md first, and help me install ZV-E10 Custom LUT on my first-generation ZV-E10 running firmware 2.02 or 2.03.
Start with read-only checks of my camera model, firmware, session, and existing installation. Verify all six release payloads. If the plugin is already installed and I only want to change looks, guide me through SD import.
If this camera already has a full eMMC backup made with zv-e10-toolkit (user area and B0/B1), verify the files and their checksum records, then reuse it. Follow the installation guide to back up the current preload configuration, look bundle, and other required files.
If upgrading, tell me that the included default 18 looks will replace my active bundle, including any bundle imported from SD. Wait for my confirmation before running the installer. Keep its automatic backup and readback checks.
Reuse my existing USB driver and any usable session. Pause when I need to reconnect USB or operate the camera. If a write or readback fails, stop writing and check the current state before attempting recovery.
After installation succeeds, proactively download or gather the latest Release (or looks/bundles/) filter bundles for me, explain how to copy them to ZVC/ at the root of my SD card and import them in-camera, and remind me that v0.3.0+ bundles are not compatible with v0.2.x or earlier.
```

## 🎛️ In-camera controls

- **Open custom looks**: Press `MENU` → switch to the seventh tab (`Custom` / `自定义`) → select `Custom LUT` or `Import LUT from SD`. Injected UI labels automatically follow the camera's UI language at runtime (Simplified Chinese, Traditional Chinese, and plain ASCII English for all other languages; live-switches without rebooting; imported user look names stay verbatim).
- **Select or pause**: Entry 1 is Off (`关闭 LUT`), followed by up to 18 custom looks. While any custom look is active, factory Creative Style is overridden (**keep Creative Style on one of the first four regular styles—Standard / Vivid / Portrait / Landscape—and avoid Sunset / B&W / Sepia**); switching back to Off (`关闭 LUT`) restores factory Creative Style rendering while keeping your saved per-look adjustments intact.
- **Seven per-look adjustments**: Each look stores its own Contrast, Highlights, Shadows, Fade, Saturation, Sharpness, and Strength. Navigate and adjust with the directional keys, press `OK` or **half-press the shutter** to save, or press `MENU` to cancel.
- **Picture Profile (PP) mutual exclusion**: Do not enable custom looks and **Picture Profile (PP)** at the same time—set PP to **Off** when using custom looks, and switch custom looks back to **Off (`关闭 LUT`)** when shooting with PP (e.g., S-Log / HLG); your saved per-look adjustments remain intact.
- **After SD import**: A successful import selects Off (`关闭 LUT`), resets the six tonal/color adjustments to zero, sets strength to 100%, and persists across reboots.

## How it works & look accuracy expectations

The camera does not load `.cube` files directly or run a software filter. Instead, a PC-side workflow calibrates a forward color model of the ZV-E10 and optimizes four native ISP hardware parameter groups (3×3 color matrix, 24 chroma coefficients, 96-point Gamma curve, and 5×9×9 color grid) to approximate each target look, packaged into `.zvelook` / `.bin` files for real-time hardware execution.

Please keep the following limits in mind regarding look accuracy:

- **Gen-3 hardware limits**: The tunable color pipeline on Gen-3 (BIONZ X) has fewer degrees of freedom than Gen-4 (BIONZ XR), particularly in the color matrix: a single static 3×3 matrix versus Gen-4's `0x780f` hue-sector matrix (3 endpoints × 16 hue nodes, expanded into a `1024×18` lookup table).
- **Model-fitting approximation & hardware differences**: The 18 default looks are forward-model approximations. Because sensor color filters, metering, white balance, and ISP pipelines differ fundamentally across camera brands, straight-out-of-camera results will naturally differ from real Fujifilm or Ricoh cameras as well as the target LUTs, and cannot be a 100% identical match.
- **Train your own looks**: If you need closer matching for specific styles or personal preferences, use the bundled 4-stage training pipeline ([training/README.en.md](training/README.en.md)) to fit your own 3D `.cube`, `.dcp`, or paired 16-bit sRGB TIFF renders directly into `.zvelook` recipes, then pack them with `tools/pack_bundle.py` for SD import.

For the six-component boot architecture, four-pipeline ISP overview, Gen-3 vs. Gen-4 comparison, and ΔE00 fitting metrics, see [Color Science, 4-Pipeline ISP, and Architecture](docs/technical.en.md). For low-level implementation and porting notes aimed at other BIONZ X cameras, see [BIONZ X imaging and menu notes](docs/bionz-x-dev-notes.en.md).

## Scope, compatibility, and limitations

- Supported camera and firmware: **first-generation Sony ZV-E10 running firmware 2.02 or 2.03**:
  - **2.02 (`30110_05.2025031501`)**: fully verified on-device (diagnostics, uninstall, install, and cold-boot activation verified over both `terminal` and `jiritsu` backends).
  - **2.03 (`30110_06.2026060501`)**: supported and verified on-device via the `jiritsu` backend (installation, six-file readback verification, and Custom menu activation confirmed). [On-camera report](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/2#issuecomment-7221030003)
- **Fully compatible with [ZV-E10-5GHz-WiFi-Unlock](https://github.com/dino2048/ZV-E10-5GHz-WiFi-Unlock)**: 5 GHz Wi-Fi Unlock only modifies `/usr/lib/CautionConfig.so` and three Backup properties, whereas this plugin only writes `/setting/zvc/` and `/etc/ld.so.preload` and hooks in RAM. Both can coexist cleanly; cameras with 5 GHz unlocked do not need to redo it, and `tools/uninstall.py --remove-preload` removes only this plugin's preload line without disturbing other entries.
- Dedicated Fn-menu and custom-button shortcuts for the look selector are not yet available.
- Adjustment tiles reuse native placeholder icons and display the parameter name when focused.
- After installing, upgrading, or disabling the plugin, **power off, remove and reinsert the battery, then restart** as described in the guide. If the 7th tab (`自定义`) does not appear after reboot, follow the [WBI guide](docs/wbi.en.md) to check the Warm Boot Image. If it is still valid, follow the guide and cold boot again.

## 📚 Documentation

### For camera users (install, daily use, and recovery)

| Document | Description |
| --- | --- |
| [Installation guide](docs/install.en.md) | Step-by-step backup, installation, and cold-boot verification for 2.02 / 2.03 |
| [Warm Boot Image (WBI) guide](docs/wbi.en.md) | Standalone WBI check & invalidation if the 7th tab does not appear after reboot (no Wi-Fi edits required) |
| [SD card hot import and bundle packing](docs/sd-update.en.md) | Hot-swap bundles from an SD card and pack your own `.zvelook` recipes |
| [Disable, uninstall, and recover](docs/recovery.en.md) | Disable while keeping user data, remove preload, and `boot.guard` behavior |
| [Preset look bundles](looks/README.en.md) | Look lists, standalone downloads, and fit sources for the default 18, full Sony 10, and full Fujifilm 12 |

### For color-science enthusiasts and developers (architecture, internals, and builds)

| Document | Description |
| --- | --- |
| [Color Science, 4-Pipeline ISP, and Architecture](docs/technical.en.md) | Recommended if you are interested in color science, BIONZ X 4-pipeline internals, Gen-3 vs. Gen-4 differences, and LUT fitting metrics |
| [4-Pipeline look training & calibration](training/README.en.md) | Complete ZV-E10 4-stage calibration and `.cube` / `.dcp` / graded-TIFF → `.zvelook` training CLI (NumPy/SciPy, no photo assets) |
| [BIONZ X imaging and menu notes](docs/bionz-x-dev-notes.en.md) | Low-level implementation and hooking notes for developers exploring or porting to other BIONZ X cameras (A6400, A7 III, etc.) |
| [Build and offline verification](CONTRIBUTING.en.md) | Build all six payloads from source and run offline unit and ARM emulation tests |

### For AI Agents (assisted-installation rules)

| Document | Description |
| --- | --- |
| [Agent instructions (Chinese)](AGENTS.md) | Safety rules and operational boundaries for Codex / Claude Code when assisting with installation or maintenance |

## Third-party Integrations

The custom LUT imaging pipeline developed in this repository has been integrated or ported by the following community projects:

| Project | Target camera | Integrated / ported components |
| --- | --- | --- |
| [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin) | ZV-E10 | LUT kernel imaging module, look control protocol, and preset look bundles |
| [harrisonzhenghanyu-web/a7c-look-picker](https://github.com/harrisonzhenghanyu-web/a7c-look-picker) | α7C | Cross-camera port of the LUT kernel imaging module and look control system |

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
| Community testing & feedback | [@hlpers9183-bit](https://github.com/hlpers9183-bit) | Hardware calibration of the 5×9×9 `Cb/Cr` nonlinear companding response used for look retraining ([#4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4)), and Auto HDR reboot report ([#6](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/6)) |

See [LICENSE](LICENSE) and [third-party notices](licenses/). Fitting target sources are listed in the [default bundle catalog](looks/README.en.md).
