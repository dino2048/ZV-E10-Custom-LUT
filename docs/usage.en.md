# In-Camera Usage Guide & Notes

[中文](usage.md) · English · [Back to README](../README.en.md)

Detailed controls, mode prerequisites, compatibility notes, and color accuracy expectations for every feature in the 7th menu tab (`Custom`).

---

## Custom LUT & Adjustments (Tab 7, Page 1)

- **Menu entry & toggle**: Press `MENU` → 7th tab (`Custom`) → `Custom LUT` or `Import LUT from SD`. `Off` comes first, followed by up to 18 looks. `Off` restores stock rendering and preserves saved adjustments within the current bundle.
- **Custom Key LUT**: Assign any physical custom key (such as C1, Delete, or a directional button) to Creative Style in the Sony menu, then select `On (Creative Style key)` in Tab 7 to open the LUT selector directly with that key. Defaults to Off. Both the main menu and Fn menu keep their factory behavior; Picture Profile and Picture Effect also leave the factory key action in charge.
- **Creative Style**: While a LUT is active, the ISP normalizes style processing to a Standard baseline without altering saved Sony settings (B/W and Sepia output full color and restore cleanly when LUT is turned Off). Only Sony's `Sunset` style under Auto White Balance (AWB) may still add a slight warm WB bias; fixed white balance is unaffected.
- **Picture Profile & Picture Effect**: Mutually exclusive and both take priority over Custom LUT. While either is active, the Custom LUT row shows `Off`. Turn off that setting to resume the selected look and its adjustments.
- **Seven per-look adjustments**: Adjust Contrast, Highlights, Shadows, Fade, Saturation, Sharpness, and Strength per look. Use direction keys to adjust, press `OK` to save, **half-press the shutter to save the current preview and exit**, or press `MENU` to cancel. `Off` restores stock sharpness. The adjustment tiles reuse native placeholder icons and show parameter names when focused.
- **Multi-pack management & SD import**: `Import LUT from SD` can import all packs or import and activate a single pack. Up to 18 packs can be stored internally and switched/deleted in `Manage LUT Packs`. Adjustments and Strength are saved per look content. See the [SD import guide](sd-update.en.md).
- **EXIF LUT metadata & Playback badge**: `Record LUT in EXIF` (Tab 7 Page 1, On by default) saves the active look and adjustments into `.JPG` and `.ARW` EXIF metadata; switching single-photo playback (`DISP`) to the **Histogram screen** displays a compact short-code badge in the bottom-right corner.

## LCD Calibration & Menu Touch (Tab 7, Page 2)

- **6-level LCD calibration**: Display-only color calibration (never alters photos or video) with 4 practical presets, 6 independent brightness profiles, transparent View 32 live backlight preview, and automatic restore on boot.
- **Menu touch scope (enabled by default)**: Main-menu and Fn touch builds on the early **Prism** prototype (see [PRISM-LICENSE.txt](../src/menu_touch/PRISM-LICENSE.txt)), reworked here into a boot-preloaded module with Tab 7, custom popups, playback left/right swipe, and zoom-lever remapping, plus fixes for upstream issues including native full-screen subpage reboots ([#16](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/16)), scrolled popup confirmation mismatch, and unrefreshed live values/grey-out states on tab/page jumps.
  - Defaults to On after installation (toggleable on Tab 7 Page 2) and supports **main-menu tabs 1–7, page switching, menu rows, secondary popups, 7th-tab subpages, the Fn 12-tile grid, and playback left/right swipe**.
  - Independent native full-screen subpages launched from the menu (such as Smartphone Connection, Format confirmation, or Version info) safely ignore touch so you can use physical buttons; touch resumes automatically when returning to the main menu.

## Double Exposure (Tab 7, Page 3)

- Drives the camera's native SA hardware compositing engine directly for full 24MP SOOC JPEG output with hardware-rebuilt playback screenNail and EXIF thumbnail, supporting all 7 native Sony blend modes (Mean, Add, Lighten, Darken, Screen, Multiply, Weighted Mean) and optional continuous shooting.
- Live-view ghost framing supports all 4 aspect ratios (`3:2`, `16:9`, `4:3`, `1:1`).
- **Prerequisites**: Requires **Still Photo + JPEG-only + Single Shooting** with Interval Shooting and Smile Shutter off (displays the exact blocking reason if incompatible).
- **Notes**: Shot 2 saves in ~3–4 seconds—wait for the card LED to turn off before entering playback. Slight live-view ghost flicker in AF-C mode is normal and does not affect the final 24MP output (switching to AF-S / MF reduces flicker noticeably).

## Focus Bracketing (Tab 7, Page 4)

- Supports `A->B Range (Step)`, `A->B Range (Shots)`, and `Standard (to Inf)` with independent per-mode settings.
- **Prerequisites**: Requires an electronic AF lens in single still shooting mode (compatible with JPEG, RAW, and RAW+JPEG).
- **Workflow**: For `A->B` modes, select `Set Focus Range`, focus on the near and far points and press `OK` to lock `A` and `B` (submenus such as `C1`/`Fn` automatically yield `OK`; half-press shutter to resume). Once parked at `A` (`READY`), **press the shutter once** to shoot the entire sequence.

## Zoom Lever (Tab 7, Page 5)

- Set W and T independently to Stock Zoom, Disabled during shooting, or 58 native shortcuts (including **AWB Lock Toggle** on Page 6, item 3, pairing with [ZV-E10-Mods](https://github.com/dino2048/ZV-E10-Mods) `v0.3.5+`).
- Active only in live shooting view, guarded against accidental touches in menus/Fn, and automatically restores stock zoom in playback.

## Look Accuracy & Technical Expectations

A PC-side workflow calibrates the ZV-E10 forward color model and fits target styles into native ISP hardware parameters packaged as `.zvelook` / `.bin`. Please keep these expectations in mind:

- **Native 4-pipeline ISP rendering**: Drives all four native BIONZ X hardware color stages (3×3 color matrix, 96-node EC Gamma, 24-term dynamic chroma, and 5×9×9 color grid) directly in-camera.
- **Cross-brand fitting expectations**: Preset looks are fitted via the forward physical model; normal minor differences relative to original Fujifilm/Ricoh bodies or desktop LUTs can still occur due to sensor, metering, and white-balance pipeline differences across brands.
- **Custom training & mix-and-match packs**: Train your own `.cube`, `.dcp`, or 16-bit sRGB TIFF styles into `.zvelook` packs with the [4-pipeline training CLI](../training/README.en.md), or combine your favorite looks into custom packs on an SD card (`ZVC/`). See [Color Science, 4-Pipeline ISP, and Architecture](technical.en.md) for ΔE00 metrics and [BIONZ X notes](bionz-x-dev-notes.en.md) for porting details.

## Compatibility, Upgrades & Cold Boot

- **Supported firmware**: First-gen Sony ZV-E10 **2.02** (`30110_05.2025031501`) and **2.03** (`30110_06.2026060501`).
- **Coexistence**: Non-overlapping write paths with [ZV-E10-Mods](https://github.com/dino2048/ZV-E10-Mods) and [ZV-E10-5GHz-WiFi-Unlock](https://github.com/dino2048/ZV-E10-5GHz-WiFi-Unlock); each installs and uninstalls independently.
- **Upgrades**: Re-run `tools/install.py` from `v0.3.0+` to preserve valid 24-coefficient packs, LCD calibration, and saved adjustments (older 8-coefficient bundles are backed up before replacement).
- **Cold boot & WBI**: Always **power off, remove and reinsert the battery, then restart** after installing, upgrading, or disabling. If the 7th tab does not appear, follow the [WBI guide](wbi.en.md) to invalidate the Warm Boot Image and cold-boot again.
