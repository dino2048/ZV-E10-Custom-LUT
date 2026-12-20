# W/T Zoom Lever & Virtual Mode Dial — Architecture, Reproducible Builds & Deployment

[中文](zoom-lever-handoff.md) | English

> [!NOTE]
> This guide documents the `feat/zoom-lever-debug` fork branch for daily deployment and cross-OS reproducible builds. All offsets, magic numbers, sizes, and hashes follow the current source tree and [tools/repro_hashes.json](../tools/repro_hashes.json). For safety boundaries, staged on-camera test records, and L1–L3 rollback procedures, see [zoom-lever-debug-plan.md](zoom-lever-debug-plan.md).

---

## 1. Overview & On-Camera Verification Status

This branch merges upstream **v0.4.8** in full (24-coefficient dynamic chroma LUTs, 6-level display-only LCD calibration, native menu/Fn/playback touch, and Tab 7 Page 3 independent W/T shortcuts with 58 native actions) while retaining the optional **FW 2.03 Virtual Mode Dial** in the 10-file build:

- **Stable 9-file build** (FW 2.02 / 2.03): `prebuilt/` remains identical to upstream v0.4.8. Building from source produces the 9-file set with independent W/T assignments on Tab 7 Page 3 (Stock Zoom, Disable during shooting, or 58 native shortcuts; automatically suppressed inside the main menu and Fn menu, and passed through in single/zoom playback).
- **FW 2.03 10-file dial build** (`--experimental-zoom-lever`): Adds a **Virtual Mode Dial** toggle at the top of Page 3. When Off, Page 3 shows independent W and T rows; when On, it shows Dial Direction, Rotation Speed, and Confirm Speed, taking over W/T in Still mode. Turning it Off immediately restores your saved W/T shortcuts.
- **Hardware verification (2026-12-20)**: The combined FW 2.03 standard 10-file build (`manifest.json` SHA-256 `b3c84f3c...fa25a`) was deployed to a clean first-generation Sony ZV-E10 (FW `2.03` / `30110_06.2026060501`), read back with 10/10 exact MD5 matches, cold-booted, and verified across all merged features (Custom LUTs, Page 3 Down-key wrap fix, independent W/T shortcuts, menu/Fn suppression, playback passthrough, touch-off independence, Virtual Mode Dial toggling and PP restoration, Movie/S&Q stock zoom passthrough, sleep/wake, and cold-boot persistence). Offline checks pass across all 6 cross-OS reproducible build profiles, `tools/test_install.py` (24/24), and `src/zoom_lever/test_zoom_gates_offline.py`.

---

## 2. Usage, Config Boundaries & Migration

### 2.1 Operating Modes (Tab 7, Page 3 — `Zoom Lever`)

| Virtual Mode Dial | Menu Rows | W/T Input Handling |
| --- | --- | --- |
| **Off** | Zoom Lever W, Zoom Lever T (60 options each) | Stock zoom, shoot-only disable, or 58 native `FuncEvent` shortcuts (suppressed in menu/Fn, passed through in playback, paired release when flagged) |
| **On** (FW 2.03 10-file only) | Dial Direction, Rotation Speed, Confirm Speed | Virtual mode dial takes over W/T in Still mode; Movie and S&Q pass through stock zoom; turning Off restores saved W/T shortcuts |

Menu generation lives in [sd_update.c](../src/zvc_boot/sd_update.c), the 58-entry shortcut table and Sony localization resource IDs live in [menu_touch_loader.c](../src/zvc_boot/menu_touch_loader.c), and the dial host loader lives in [zoom_lever_loader.c](../src/zvc_boot/zoom_lever_loader.c). Menu Touch is completely independent: disabling Menu Touch does not affect W/T shortcuts or the Virtual Mode Dial.

### 2.2 Virtual Mode Dial Controls & Safety Gates

- **Still-only scope (`ZVL_DIAL_STILL_ONLY = 1`)**: Intercepts W/T only in **Still** mode; **Movie** and **S&Q** pass through native power zoom.
- **8 detents**: `P` / `A` / `S` / `M` / `1` (`M + PP OFF`) / `2` (`M + PP7`) / `3` (`M + PP8`) / `AUTO`.
- **Gesture behavior**: Holding W/T rotates at the selected speed; releasing snaps across half-detents using the last presented frame (150–240 ms) and commits after the confirm delay (Normal 600 ms / Fast 300 ms / Slow 900 ms, with a 300 ms grace floor if the release arrives late). `OK` commits immediately; `MENU` cancels; shutter `S1/S2` cancels the candidate and always passes through to shoot.
- **Hard safety gates**:
  - **No commit without presentation**: Camera writes are permitted only after `zvl_canvas_blit_tile()` succeeds and records presentation for the current gesture.
  - **No guessing unknown modes**: If the live exposure mode is neither `P/A/S/M` nor an exact `AUTO` match, `zvl_dial_driver_read()` returns `false` and does not open the dial.
  - **Respect external changes**: Re-reads the live mode before committing and cancels if the body changed externally since gesture start.
  - **Exact event filtering & sleep recovery**: `createEvent` filters only exact `(keycode, edge)` pairs, always passing power and shutter events; power events open a non-latching `1000 ms` quiet window (`power_quiet_until_ms`) so Suspend-to-RAM wake resumes immediately.

### 2.3 Original Picture Profile Restore on Preset Exit

In Still mode, entering preset `1`, `2`, or `3` for the first time records the current PP (including `PP OFF`) once the preset readback succeeds. Switching between presets preserves that original PP. Confirming `P`/`A`/`S`/`M` restores the recorded PP if the camera is still on the previous preset's PP; any manual PP change by the user is respected and clears the pending restore. `AUTO`, cancellations, Movie, and S&Q never trigger a restore. State is RAM-only (see [zl_dial_driver.c](../src/zoom_lever/zl_dial_driver.c)).

### 2.4 Configuration Files & Migration

| File | Format & Role |
| --- | --- |
| `/setting/zvc/zoom_keys.cfg` | 10-byte LF text (`w=NN\nt=NN\n`, indices `00–59`) for independent W/T shortcuts |
| `/setting/zvc/zoom_dial.cfg` | 32-byte binary (`ZVLC` magic `0x434C565A`, v1, with `bk_written_mask`, `bk_orig[4]`, `bk_applied[4]`, and IEEE CRC32) for Virtual Mode Dial state, direction, speeds, and legacy C4 recovery |
| `/setting/zvc/zoom_lever.cfg` | Legacy file (read-only fallback, never overwritten): imported when new files are absent, supporting both upstream 10-byte text and legacy fork binary configs |

> [!IMPORTANT]
> - Back up any existing `zoom_lever.cfg`, `zoom_keys.cfg`, and `zoom_dial.cfg` under `/setting/zvc/` before upgrading or rolling back.
> - New W/T shortcuts emit native `FuncEvent` codes and never touch C4. If upgrading from an older fork build that wrote C4, let the FW 2.03 10-file build restore C4 and verify your original C4 assignment before switching back to an upstream 9-file build.
> - Always update the full package together; `zvc_menu_touch.bin` uses `ZVMT` ABI `2`.

---

## 3. Hardware Constraints & Low-Level Architecture (FW 2.03)

1. **BIONZ X is VFPv3-D16 only (no `d16..d31` or NEON)**: `src/zoom_lever/build_zoom_lever.py` enforces `-mfpu=vfpv3-d16 -mfloat-abi=softfp` and runs an `objdump -d` gate that fails the build if any `d16..d31` or `q0..q15` instruction appears.
2. **Power switch OFF→ON is Suspend-to-RAM (`im.elf` stays resident)**: Never latch a permanent disable flag on power events; use the non-latching `ZVL_POWER_QUIET_MS = 1000` quiet window.
3. **FW 2.03 `Backup_read` returns byte count `1` on success**: Rollback validation in `zl_input.c` checks `>= 0`.
4. **Still-only Virtual Mode Dial (`ZVL_DIAL_STILL_ONLY = 1`)**: Movie and S&Q pass through native zoom.
5. **Single shared `createEvent` hook**: Only `install_menu_touch_gates()` in `zvc_boot.c` patches `libObj.so + 0x11C89A`. `install_zoom_lever_gates()` patches the other 7 `libObj.so` input sites into `viewUnified2.so` cave `lv_base + 0x1300` (404 B dormant gates, compile-time checked against `touch_gates`) and publishes `cave + ZOOM_GATE_CREATE + 1` in `ZvlBridge.create_gate`. `zvc_select_dial_gate()` switches `zvc_touch_bridge.create_event` dynamically between the shortcut handler and the dial adapter.

- **Module format** (`/setting/zvc/zvc_zoom_lever.bin`): `ZVZL` magic (`0x4C5A565A`), ABI `1`, `48 B – 98,348 B`, verified on both host and camera for CRC32, 6 Thumb entries, aligned zeroed `slot_state`, and exact EOF.
- **Overlay**: Double-buffered `272×288` dirty-tile blits onto Sony's `640×480` RGBA4444 `GEN_CacheInsImg` (measured `pitch=1280`, stock 30 Hz cadence `ZVL_ENABLE_WS_60HZ = 0`).
- **Verified FW 2.03 anchors**: All 8 `libObj.so` input sites (`0x11C62C`, `0x11FAE0`, `0x11FD46`, `0x11FE50`, `0x11FCF4`, `0x11F32C`, `0x11E650`, `0x11C89A`), 5 `libObj.so` sprite helpers (`0x624DD4`, `0x624EB4`, `0x62798A`, `0x8646F0`, `0x6427C8`, `spr_mask = 0x1f`), and 6 `viewUnified2.so` exposure/PP bridges (`0x44121C`, `0x4412B0`, `0x6DEC6C`, `0x6C9126`, `0x5CF938`/`0x5CF8E0`/vt `0xBAF6B8`, `0x48DAE8`/`0x48D8CE`) are byte-signature gated at boot or runtime.

---

## 4. Reproducible Builds, Tests, and Deployment

### 4.1 Pinned Toolchain

Install **xPack GNU Arm Embedded GCC `15.2.1-1.1`** ([release page](https://github.com/xpack-dev-tools/arm-none-eabi-gcc-xpack/releases/tag/v15.2.1-1.1)) and point `ZVC_ARM_TOOLCHAIN` to its `bin/` directory:

```powershell
# Windows PowerShell
$env:ZVC_ARM_TOOLCHAIN = "C:\Users\<you>\toolchains\xpack-arm-none-eabi-gcc-15.2.1-1.1\bin"
```

```bash
# macOS / Linux
export ZVC_ARM_TOOLCHAIN="$HOME/toolchains/xpack-arm-none-eabi-gcc-15.2.1-1.1/bin"
```

### 4.2 Build Profiles

Standard builds reject any `/setting/zvc/*.log` paths automatically; `tools/install.py` also blocks diagnostic builds unless `--allow-diagnostics` is explicitly passed. Pinned SHA-256 hashes for all 6 profiles live in [tools/repro_hashes.json](../tools/repro_hashes.json).

| # | Command | Output (`src/zvc_boot/build/lcd-ui-icons-release/...`) | Purpose |
| --- | --- | --- | --- |
| 1 | `python -B tools/build_release.py` | `manual-install/` (9 files) | Stable release (FW 2.02 & 2.03, W/T shortcuts) |
| 2 | `python -B tools/build_release.py --zoom-probe` | `zoom-probe-203/manual-install/` (10 files) | FW 2.03 Phase 1 read-only probe |
| 3 | `python -B tools/build_release.py --zoom-passthrough` | `zoom-passthrough-203/manual-install/` (10 files) | FW 2.03 Phase 2 input passthrough counter |
| 4 | `python -B tools/build_release.py --zoom-dial-dryrun` | `zoom-dial-dryrun-203/manual-install/` (10 files) | FW 2.03 Phase 3 display-only dial dry-run |
| 5 | `python -B tools/build_release.py --experimental-zoom-lever` | `zoom-lever-203/manual-install/` (10 files) | **Recommended daily dial build** (FW 2.03, no logging) |
| 6 | `python -B tools/build_release.py --experimental-zoom-lever --flight-diag` | `zoom-lever-203/flight-diag/manual-install/` (10 files) | FW 2.03 dial with buffered frame timing trace |

### 4.3 Offline Verification

```bash
# Verify all 6 reproducible profiles (double clean rebuild + zero host leaks + pinned hashes)
python3 -B tools/verify_repro_build.py --all

# Host C unit tests (20 regression suites)
gcc -std=c11 -DZVL_HOST_TEST -Wall -Wextra -Isrc/zoom_lever \
  src/zoom_lever/test_zoom_lever_host.c \
  src/zoom_lever/zl_input.c src/zoom_lever/zl_dial.c \
  src/zoom_lever/zl_dial_layout.c src/zoom_lever/zl_dial_driver.c \
  src/zoom_lever/zl_dial_render.c src/zoom_lever/zl_elf.c \
  src/zoom_lever/zl_canvas.c -lm -o /tmp/test_zl && /tmp/test_zl

# Installer, frame trace analyzer, gate alignment, and ARM Unicorn shared-gate tests
python3 -B tools/test_install.py
python3 -B src/zoom_lever/test_analyze_frames.py
python3 -B tools/build_release.py --experimental-zoom-lever
python3 -B src/zoom_lever/test_zoom_gates_offline.py
python3 -B src/zoom_lever/test_shared_gate_arm.py  # requires Unicorn
```

### 4.4 Deploy to FW 2.03 Camera

With a verified full eMMC backup (user area + B0/B1) and an owner-authorized writable `jiritsu` session (see [install.en.md](install.en.md)):

```powershell
python -B tools/install.py `
  --session-dir "<your session-dir>" `
  --toolkit-client "<your toolkit-client>" `
  --python "<your toolkit python>" `
  --payload-dir "src/zvc_boot/build/lcd-ui-icons-release/zoom-lever-203/manual-install"
```

Add `--no-seed-packs` when upgrading if you do not need to re-seed preset packs. After verifying all 10 MD5 hashes and `/etc/ld.so.preload`, close the `jiritsu` session cleanly (`state=closed`, `loader_files_removed=true`, `service_returned=true`), unplug USB, power off, and remove the battery for 5–10 seconds before restarting.

---

## 5. Animation Pacing, Frame Trace & License

- **Rendering & pacing**: Pre-warms the hidden dial canvas in Still standby 3.5 s after boot guard clearance (153 KiB static face cache; falls back to full draw on allocation failure), restores dirty 16×16 tiles against a shadow buffer, coalesces redundant held/settle callbacks within 10 ms of the last commit, and smooths angular step pacing around a 33 ms reference frame (capped at 46 ms) while keeping release snap and settle deadlines in wall-clock time.
- **Timing diagnostics**: Build with `--flight-diag` to capture up to 6 gestures (112 visible callbacks each) in RAM and flush to `/setting/zvc/zoom_diag.log` on dismiss; analyze with `python -B src/zoom_lever/analyze_frames.py zoom_diag.log`. Standard builds emit zero log files.
- **License**: Adapted from GPLv3-licensed [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin); see [licenses/ZVE10-Plugin-GPLv3-Notice.txt](../licenses/ZVE10-Plugin-GPLv3-Notice.txt).
