<h1 align="center">📸 ZV-E10 Custom LUT</h1>

<p align="center"><a href="README.md">中文</a> · English</p>

<p align="center">
  <strong>Native-menu in-camera custom looks for the first-generation Sony ZV-E10 (firmware 2.02 / 2.03)</strong><br>
  Native 7th menu tab · Hardware 4-pipeline ISP SOOC JPEGs · SD hot-swap · Zero firmware flashing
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
  <a href="#-getting-started">Getting started</a> ·
  <a href="docs/install.en.md">Installation guide</a> ·
  <a href="looks/README.en.md">11 preset bundles</a> ·
  <a href="docs/recovery.en.md">Recovery</a> ·
  <a href="training/README.en.md">Train your own LUTs</a>
</p>

> [!IMPORTANT]
> This project is **free and open-source** and unaffiliated with Sony. The author does not offer paid installation services and has not authorized anyone to charge fees, advertise, or provide warranties on behalf of the author or Sony. Supports first-generation ZV-E10 (FW 2.02 / 2.03) only; review the [installation guide](docs/install.en.md) and [recovery guide](docs/recovery.en.md) before installing.

## ✨ Key features

A native-menu in-camera look plugin for the first-generation ZV-E10 (firmware 2.02 / 2.03), and the original implementation of the `zvc_fl4` 4-pipeline engine and `ZVLOOK01` / `.zvelook` format.

- **🎛️ Native 7th menu tab · Auto multi-language UI**  
  Integrates directly into Sony's stock main menu with native UI and dial controls, lightweight and responsive; supports **Simplified Chinese / Traditional Chinese**, and automatically displays **English** on all other camera languages (live-switches without rebooting).
- **🎨 Hardware 4-pipeline ISP · 24-coeff dynamic chroma · Dynamic badge icons**  
  Drives the native 3×3 matrix, 24-coefficient dynamic chroma, 96-node Gamma, and 5×9×9 color grid for WYSIWYG live view and SOOC JPEGs; holds 18 looks with 7 saved per-look adjustments and works with Auto HDR still compositing; renders **1:1 stock-proportioned smooth short-code icons** for Custom LUTs (`OFF` for slot 0, 55 preset short codes such as `FL2`/`CC`/`P400`/`800T`, automatic extraction or `LUT` fallback for third-party packs, auto-refreshed on pack switch).
- **📦 All 11 single-brand preset bundles pre-installed · SD card expansion**  
  Installation automatically seeds all 11 preset packs (Default 18, Sony 11, Fujifilm Digital 12, Fujifilm Physical Film 12, Kodak 16, Leica 12, Ricoh GR III 7, Nikon 10, Canon 6, Panasonic 6, Hasselblad 2 — 112 looks total) into internal storage for card-free switching. SD card `ZVC/` hot-import remains available for adding your own custom-trained packs (up to 18 packs stored internally, FAT32 / exFAT, [Bundles](looks/README.en.md) · [SD import](docs/sd-update.en.md)).
- **🖥️ 6-level LCD calibration (display-only)**  
  Independently implemented hardware 3×3 matrix + 3×33 curve calibration (Q27 fixed-point) affecting **the rear LCD only** (never alters still JPG/RAW or recorded video). Includes **4 practical ZV-E10 presets** (Stock / Clean Neutral / Warm Vivid / Outdoor Contrast), stores independent profiles for all 6 brightness levels (`-2 / -1 / 0 / +1 / +2 / Sunny Weather`), reuses Sony's native transparent View 32 UI with stock-style custom icons, previews backlight live while switching levels, and auto-tracks brightness from boot. Uses the standard 8-parameter (`TMP/TNT/SAT/CON/GAM/R/G/B`) `-30..+30` convention so community-shared calibration settings can be applied directly.
- **👆 Native menu, Fn & playback full touch**  
  Adds touch control to Sony's native main menu (tabs 1–7, page dots, native swipe paging across all tabs, row select/enter with physical key sync, popups including custom switches), instant-on-boot Fn 12-tile touch, and **single-finger playback swipe** (automatically skipped while zoomed), with an independent toggle under the 7th tab's `Display & Touch` page.
- **🎞️ Hardware 24MP Double Exposure (7th tab, Page 3)**  
  Drives Sony's native SA hardware image-compositing engine directly: after Shot 1, live view displays a real-time translucent ghost overlay for framing; Shot 2 outputs a full **24MP native SOOC JPEG** with hardware-rebuilt playback screenNail and EXIF thumbnail for seamless in-camera playback and 100% zoom. Supports all 7 native Sony blend modes (**Mean / Add / Lighten / Darken / Screen / Multiply / Weighted Mean**), optional continuous shooting, and automatic mode-conflict guards with native Sony caution dialogs.
- **🎚️ Zoom lever anti-misoperation & custom shortcuts**  
  Page 4 (`Zoom Lever`) under the 7th tab allows W and T to each be set independently to Stock Zoom, Disabled during shooting (zoom still works automatically in playback), or any of 58 native shortcuts (such as Shoot Mode P/A/S/M, Creative Style / Custom LUT, White Balance, ISO, Silent Shooting, Grid Line, and Focus Magnifier). Leaves your existing custom buttons untouched and automatically matches the camera's menu language.
- **🛠️ Built-in PC training pipeline**  
  Fit your own `.cube`, `.dcp`, or 16-bit sRGB TIFF grades into `.zvelook` packs with the bundled 4-pipeline calibration CLI ([Training guide](training/README.en.md)).
- **🛡️ Zero firmware flashing · Auto-disable · Reversible**  
  Leaves factory system files untouched and runs in RAM only; verifies and backs up files on install, auto-disables after two incomplete starts (`boot.guard`) to prevent boot loops, and uninstalls cleanly while coexisting with [ZV-E10-Mods](https://github.com/dino2048/ZV-E10-Mods) and [5 GHz Wi-Fi Unlock](https://github.com/dino2048/ZV-E10-5GHz-WiFi-Unlock) ([Recovery](docs/recovery.en.md)).

<details>
<summary>Show written paths and the nine core components</summary>

| Path / file | Purpose |
| --- | --- |
| `/etc/ld.so.preload` | Appends a single startup line while preserving any existing entries |
| `libzvc_preload.so` | Resident base: starts the loader, hosts LUT/SD/LCD calibration runtime and module loaders |
| `zvc_boot.elf` | Startup loader: verifies payload integrity, then loads the imaging module, custom menu, and dormant gates in RAM |
| `zvc_fl4.ko` | Imaging module: applies the active look's parameters to live view and still JPEGs, and hosts the 24MP hardware double-exposure engine |
| `style_menu.bin` | Menu module: adds the seventh main-menu tab (`Custom LUT` + `Display & Touch` + `Double Exposure` + `Zoom Lever`) |
| `lut_view.bin` | Adjustment UI: provides the look selector, live preview, and seven per-look sliders |
| `zvc_lcd_ui.bin` | LCD UI module: View 32 2-page 8-axis calibration renderer and live backlight preview |
| `zvc_lcd_icons.bin` | Icon module: 6-level View 32 calibration icons + 1:1 stock-sized dynamic Custom LUT short-code icons (including `OFF`) |
| `zvc_menu_touch.bin` | Menu touch & zoom lever module: native tabs 1–7, popups, Fn 12-tile, playback swipe touch, and W/T zoom lever disable & shortcut remapping |
| `zve10_looks.bin` | Look bundle: stores the 18 default looks included on first install |

</details>

## 🆕 Recent updates

- **`v0.5.1`**: Refined **Double Exposure** UX and stability: fixed the native Sony caution dialog showing only a generic disabled message so it now displays the exact blocking reason (Still Photo / JPEG-only / Single Shooting / Interval / Smile Shutter); fixed intermittent brief ghost disappearance in AF-C mode; optimized Shot 2 kernel wait scheduling (`usleep_range` + first-pass Q prediction) while keeping default release builds completely log-free. Note: slight live-view ghost flicker in AF-C mode is normal due to background buffer switching and does not affect the final 24MP output (switching to AF-S / MF reduces flicker noticeably). Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (preserves existing bundles, LCD calibration, and adjustments).
- **`v0.5.0`**: Added **24MP Hardware Double Exposure** (7th tab, Page 3 `Double Exposure`; `Zoom Lever` moved to Page 4): drives the camera's native SA hardware compositing engine directly with a real-time live-view ghost after Shot 1, full 24MP native SOOC JPEG output with hardware-rebuilt playback screenNail and EXIF thumbnail (seamless in-camera playback & 100% zoom), all 7 native Sony blend modes (Mean, Add, Lighten, Darken, Screen, Multiply, Weighted Mean), optional continuous shooting, and 6 mode-conflict guards (showing a native Sony caution dialog when blocked). Default release builds remain completely log-free. Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (preserves existing bundles, LCD calibration, and adjustments).
- **`v0.4.10`**: Fixed flicking a customized zoom lever inside `Menu -> Delete -> Multiple Img.` playback accidentally exiting back to live view; fixed setting one direction to Stock Zoom and the other to a custom shortcut still zooming out in still zoom-bar or Movie / S&Q modes or getting stuck after repeated flicks, now matching native `C1` behavior (flick once to open/switch, flick again to return to live view); fixed booting directly into Movie or S&Q mode requiring a trip into the Settings menu before zoom lever customization activated. Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (preserves existing bundles, LCD calibration, and adjustments).

<details>
<summary>Show earlier releases (v0.2.0 – v0.4.9)</summary>

- **`v0.4.9`**: Fixed pressing the Delete (`?`) button inside Custom LUT or Custom LCD Calibration opening a blank guide screen and rebooting on confirmation; pressing Delete inside Custom LUT now saves the selected look and exits cleanly back to live view (matching `C1`), pressing Delete inside LCD Calibration is safely ignored, and the stock Creative Style In-Camera Guide remains untouched. Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (preserves existing bundles, LCD calibration, and adjustments).

- **`v0.4.8`**: Fixed pressing Down on the first row of Page 3 (`Zoom Lever`) jumping back to the top tab bar; cleaned up non-ZV-E10 and hold-only options in the Zoom Lever shortcut list, replacing them with verified ZV-E10 single-flick shortcuts (Playback, Spot AEL Toggle, Soft Skin Effect, S&Q Frame Rate, AF Transition Speed, AF Subj. Shift Sens., Audio Level Display, Audio Signals, Marker Display, and Zoom). Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (preserves existing bundles, LCD calibration, and adjustments).

- **`v0.4.7`**: Added Page 3 (`Zoom Lever`) under the 7th tab so W and T can each be set to Stock Zoom, Disabled during shooting (playback zoom still works automatically), or any of 58 native shortcuts without affecting your existing custom buttons; also refined the list layout in `Manage LUT Packs` and `Zoom Lever` with a unified right-side active dot and wider labels so long names stay readable. Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (preserves existing bundles, LCD calibration, and adjustments).
- **`v0.4.6`**: Fixed a touch popup confirmation index bug that could invert or mis-select toggle options when tapping the active item, and improved custom LCD calibration refresh reliability across switch toggles, editor exit/cancel recovery, and in-editor brightness level switching. Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (preserves existing bundles, LCD calibration, and adjustments).
- **`v0.4.5`**: Fixed custom LCD calibration not automatically reapplying after automatic display sleep and shutter wake, and improved LCD calibration toggle reliability. Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (preserves existing bundles, LCD calibration, and adjustments).
- **`v0.4.4`**: Fixed an occasional reboot during automatic display sleep after using the Custom LUT or LCD calibration menu. Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (preserves existing bundles, LCD calibration, and adjustments).
- **`v0.4.3`**: Fixed Sunny Weather brightness detection in custom LCD calibration, and fixed Up/Down key wrap and horizontal swipe focus handling on Tab 7 Page 2. Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (preserves existing bundles, LCD calibration, and adjustments).
- **`v0.4.2`**: Fixed Contrast/Highlights/Shadows/Fade adjustments in Movie mode and optimized cold-boot startup speed ([#15](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/15)); fixed camera reboot when tapping native subpages such as Smartphone Connection ([#16](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/16)) and enabled menu touch by default. Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (preserves existing bundles, LCD calibration, and adjustments).
- **`v0.4.1`**: Added **full UTF-8 multilingual pack filename & look name support** (Simplified/Traditional Chinese, Japanese, Korean, and other Unicode `.bin` filenames can be imported directly from SD `ZVC/`, stored safely on `/setting` via transparent `%XX` encoding, and displayed with their original names in camera menus while staying 100% compatible with existing ASCII packs); updated `tools/install.py` to handle multilingual active packs. Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (preserves existing bundles and adjustments).
- **`v0.4.0`**: Added **6-level display-only LCD calibration** (with 4 practical presets, transparent View 32 live backlight preview, and auto-restore on boot), **1:1 stock-sized dynamic Custom LUT short-code icons** (with `OFF` and automatic refresh on pack switch), and **full touch support across main-menu tabs 1–7, popups, Fn 12-tile, and playback swipe**; upgraded the training pipeline to 3D second-order curvature smoothing and expanded the library to **11 single-brand preset bundles** (all pre-seeded automatically by `tools/install.py`); improved overall stability across cold boot, custom-key shortcut, menu state handling, and touch controls. Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (preserves existing bundles and adjustments).
- **`v0.3.4`**: Added **in-camera multi-pack management** and **batch / single SD card import** (same-name packs overwrite directly); built on native 6-row full-screen subpages with Left/Right paging, dynamic page numbers, and step-by-step `MENU` back navigation; the pack manager opens directly on the active pack, switching packs automatically restores each pack’s last selected look and saved adjustments, and deleting a pack cleanly clears its saved selection and adjustments; fixed a stale 5×9×9 grid on live view after switching from a LUT back to Off, PP, or PE. Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (automatically migrates existing bundles and adjustments).
- **`v0.3.3`**: Added an optional **Custom Key LUT** shortcut in the 7th tab (bind any physical custom key such as C1 to Creative Style to jump straight into Custom LUT, while the main menu and Fn keep stock behavior); active LUTs are **no longer affected by stock Creative Style settings** (e.g., B/W or Sepia still shoot full color and restore cleanly when LUT is turned off); **Picture Profile (PP) and Picture Effect** now automatically take priority without color-cast bleed and restore your LUT when turned off; the **SD card bundle list** now uses natural sorting with a `(12/N)` count when more than 12 packs are present; also refactored the underlying Gamma and UI architecture to improve overall stability and consistency across live view, stills, and video. Upgrading from `v0.3.0+` only requires re-running `tools/install.py` (preserves existing bundles and adjustments).
- **`v0.3.2`**: Hardware-verified the ZV-E10 5×9×9 nonlinear chroma grid response via 8-slot on-camera probes and unified the general training pipeline onto the nonlinear grid; fixed DNG 1.4 sRGB `LookTable` encoding and `BaselineExposureOffset` handling in `dcp_reader.py` and added `--base-dcp` scene-referred pairing to remove cross-camera `.dcp` blue-to-purple casts and brightness offsets; upgraded 33 preset looks (6 Ricoh, 12 Leica, 9 Kodak color, CineStill 800T, and 5 Fujifilm) and persisted factory sharpness in `zvc.cfg`. Existing `v0.3.0+` users can update looks directly via SD card hot-import.
- **`v0.3.1`**: Added automatic in-camera UI localization (Simplified Chinese / Traditional Chinese / English for all other languages, [#10](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/10)) and refined adjustment-bar icon layout; upgrading from `v0.3.0` only requires re-running `tools/install.py` (preserves existing bundles and adjustments).
- **`v0.3.0`**: Upgraded to the 24-coefficient dynamic chroma format (**not compatible with `v0.2.x` and earlier 8-coefficient bundles**), expanded to 6 preset bundles (adding Kodak, Leica, Ricoh, etc.), and improved SD card import & bundle switching.
- **`v0.2.2`**: Fixed Auto HDR in-camera compositing reboot ([#6](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/6)) by switching preview Gamma to a zero-net-stack (`+0 B`) trampoline for both LUT-off and LUT-on paths, relocating the photo Gamma cave to the zero-filled padding `0x63E2E474` with a `0 B` bypass tail-jump, slimming matrix/grid snapshots, and speeding up boot polling.
- **`v0.2.1`**: Retrained Fujifilm recipes using the measured `Cb/Cr` nonlinear chroma companding response ([#4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4)) and added the 12-look Fujifilm bundle.
- **`v0.2.0`**: Fixed still-JPEG Standard Gamma resampling and stock menu labels, and added fast single-shot upload.

</details>

## 🚀 Getting started

> [!WARNING]
> Install only on a camera you own or have the owner's permission to modify. Installation changes the startup configuration; errors can cause restarts or prevent the camera from starting normally. Before modifying the camera for the first time, use [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) to make one full raw eMMC backup (user area and B0/B1) and verify the hashes as your ultimate recovery safety net. One backup per camera is enough—subsequent upgrades or other plugins do not need a repeat backup.

The installer scripts handle verification and backups automatically. **If you are not comfortable with the command line**, clone this repository and point Codex, Claude Code, or another AI coding assistant to [AGENTS.md](AGENTS.md) (includes safety rules and a ready-to-copy install prompt) for guided setup.

1. Verify that the camera is an **ILCE-ZVE10** running firmware **2.02** (`30110_05.2025031501`) or **2.03** (`30110_06.2026060501`).
2. Set up [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) (**Windows** / **macOS**) and follow the [installation guide](docs/install.en.md) to back up, install, and verify (2.02 uses `terminal`; 2.03 uses `jiritsu`).
3. After a cold boot, press `MENU` → 7th tab (`Custom`); see the [SD import guide](docs/sd-update.en.md) to swap look bundles.

> Upgrading preserves valid 24-coefficient packs and saved adjustments. On first boot, the current pack is copied into the on-camera pack list. The installer backs up an older 8-coefficient bundle before replacing it with the updated default pack.

## 🎛️ In-camera controls & prerequisites

- **Menu entry and toggle**. Press `MENU` → seventh tab (`Custom`) → `Custom LUT` or `Import LUT from SD`. `Off` comes first, followed by up to 18 looks. `Off` restores stock rendering and preserves saved adjustments within the current bundle.
- **Custom Key LUT**. Assign any physical custom key (such as C1, Delete, or a directional button) to Creative Style in the Sony menu, then select `On (Creative Style key)` in the seventh tab to open the LUT selector directly with that key. The switch defaults to Off. Both the main menu and Fn menu (OK and dial) keep their factory behavior; Picture Profile and Picture Effect also leave the factory key action in charge.
- **Creative Style**. While a LUT is active, the ISP normalizes style processing to a Standard baseline without altering saved Sony settings (B/W and Sepia output full color and restore cleanly when LUT is turned Off). Only Sony's `Sunset` style under Auto White Balance (AWB) may still add a slight warm WB bias; fixed white balance is unaffected.
- **Picture Profile and Picture Effect**. These settings are mutually exclusive and both take priority over Custom LUT. While either is active, the Custom LUT row shows `Off`. Turn off that setting to resume the selected look and its adjustments.
- **Seven per-look adjustments**. Use the direction keys to adjust Contrast, Highlights, Shadows, Fade, Saturation, Sharpness, and Strength. Press `OK` to save, **half-press the shutter to save the current preview and exit**, or press `MENU` to cancel. `Off` restores stock sharpness.
- `Import LUT from SD` can import all packs or import and activate one pack. The camera stores up to 18 packs. Use `Manage LUT Packs` to switch between them or delete one. Adjustments and Strength are saved per look. [Pack management guide](docs/sd-update.en.md)
- **Menu touch scope (enabled by default)**. Menu touch is ported from the upstream open-source **Prism** project (see [PRISM-LICENSE.txt](src/menu_touch/PRISM-LICENSE.txt)) with ZV-E10 adaptations and stability fixes. It defaults to On after installation (toggleable on page 2 of the seventh tab) and supports **main-menu tabs 1–7, page switching, menu rows, secondary popups, seventh-tab subpages, the Fn 12-tile grid, and playback left/right swipe**. Independent native full-screen subpages launched from the menu (such as Smartphone Connection, Format confirmation, or Version info) safely ignore touch so you can use physical buttons; touch resumes automatically when returning to the main menu.
- **Double Exposure notes**. Under Page 3 (`Double Exposure`) of the seventh tab, select `Start Double Exposure` to return to live view ready to shoot (automatically disarms after Shot 2 or power-off unless `Continuous` is enabled; zero memory overhead while disarmed). Currently requires **Still Photo mode + JPEG-only + Single Shooting**; Movie/S&Q, Panorama, RAW/RAW+JPEG, Continuous/Bracket/Self-Timer, Interval Shooting, and Smile Shutter display a native Sony caution stating the specific reason and block arming. Shot 2 hardware compositing and thumbnail rebuild take ~3–4 seconds—wait for the card-access LED to turn off before entering playback. Slight live-view ghost flicker in **AF-C (Continuous AF)** mode or at the moment of half-shutter press/release is normal due to background live-view buffer switching and does not affect the final 24MP output (switching to AF-S / MF reduces flicker noticeably).
- **Zoom lever shortcuts & anti-misoperation**. Under Page 4 (`Zoom Lever`) of the seventh tab, W and T can each be assigned to Stock Zoom, Disabled during shooting, or any of 58 native shortcuts. To prevent accidental triggers while changing settings, custom lever shortcuts are active only in live shooting view and are automatically ignored inside the main menu and Fn menu; during photo playback, the lever automatically resumes stock zoom.

## Look accuracy & technical expectations

A PC-side workflow calibrates the ZV-E10 forward color model and fits target styles into native ISP hardware parameters packaged as `.zvelook` / `.bin`. Please keep these expectations in mind:

- **Gen-3 hardware limits**: BIONZ X uses a single static 3×3 color matrix, with fewer degrees of freedom than Gen-4 (BIONZ XR) hue-sector matrices.
- **Model-fitting approximation**: Preset looks are forward-model approximations; due to sensor, metering, and white-balance differences across brands, SOOC output will naturally differ from real Fujifilm/Ricoh bodies or target LUTs.
- **Custom training & mix-and-match packs**: Beyond the preset bundles, you can train your own `.cube`, `.dcp`, or 16-bit sRGB TIFF styles into `.zvelook` packs with the [4-pipeline training CLI](training/README.en.md), or curate and combine your favorite looks from multiple packs (including with an AI assistant) and drop them into `ZVC/` on an SD card for instant hot-swapping. See [Color Science, 4-Pipeline ISP, and Architecture](docs/technical.en.md) for ΔE00 metrics and Gen-3 vs. Gen-4 comparisons, or [BIONZ X imaging and menu notes](docs/bionz-x-dev-notes.en.md) for porting notes.

## Scope & known limitations

- **Supported firmware**: First-gen Sony ZV-E10 **2.02** (verified on `terminal` & `jiritsu`) and **2.03** (verified on `jiritsu` for install, 6-file readback, and Custom menu activation, [on-camera report](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/2#issuecomment-7221030003)).
- **Coexistence with [ZV-E10-5GHz-WiFi-Unlock](https://github.com/dino2048/ZV-E10-5GHz-WiFi-Unlock)**: Non-overlapping write paths; both install and uninstall independently.
- **Known limits**: The adjustment tiles reuse native placeholder icons and display parameter names when focused.
- **Cold boot & WBI**: Always **power off, remove and reinsert the battery, then restart** after installing, upgrading, or disabling. If the 7th tab does not appear, follow the [WBI guide](docs/wbi.en.md) to invalidate the Warm Boot Image and cold-boot again.

## 📚 Documentation

### For camera users (install, daily use, and recovery)

| Document | Description |
| --- | --- |
| [Installation guide](docs/install.en.md) | Step-by-step backup, installation, and cold-boot verification for 2.02 / 2.03 |
| [Warm Boot Image (WBI) guide](docs/wbi.en.md) | Standalone WBI check & invalidation if the 7th tab does not appear after reboot (no Wi-Fi edits required) |
| [SD card hot import and bundle packing](docs/sd-update.en.md) | Hot-swap bundles from an SD card and pack your own `.zvelook` recipes |
| [Disable, uninstall, and recover](docs/recovery.en.md) | Disable while keeping user data, remove preload, and `boot.guard` behavior |
| [Preset look bundles](looks/README.en.md) | Look lists, standalone downloads, and fit sources for all 11 preset bundles |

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
| Native menu & Fn touch | Prism (`MTF2`, license in [PRISM-LICENSE.txt](src/menu_touch/PRISM-LICENSE.txt)) | Upstream ZV-E10 native menu & Fn touch prototype, adapted here for Tab 7, custom popups, and boot preload |
| Community testing & feedback | [@hlpers9183-bit](https://github.com/hlpers9183-bit) | Hardware calibration of the 5×9×9 `Cb/Cr` nonlinear companding response used for look retraining ([#4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4)), and Auto HDR reboot report ([#6](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/6)) |

See [LICENSE](LICENSE) and [third-party notices](licenses/). Fitting target sources are listed in the [default bundle catalog](looks/README.en.md).
