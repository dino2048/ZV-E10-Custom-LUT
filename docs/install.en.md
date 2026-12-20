# Installation Guide

[中文](install.md) | English

**Default installation** uses the nine files in `prebuilt/` without the experimental dial or diagnostic logging. The optional [FW 2.03 dial build](zoom-lever-handoff.en.md#4-reproducible-builds-tests-and-deployment) also ships with logging off. If the installer reports `diagnostic logging`, select the standard package.

For **first-generation Sony ZV-E10 (ILCE-ZVE10)** running firmware **2.02** (`terminal` backend) or **2.03** (`jiritsu` backend). Both firmware versions are verified on-device for installation and Custom menu activation. [2.03 on-camera report](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/2#issuecomment-7221030003)

The commands below use Windows PowerShell (macOS / Linux users can follow [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) to start the matching firmware session, then run `tools/install.py` with the same arguments).

Upgrading preserves a valid 24-coefficient pack. On first boot, the plugin migrates the active pack and its saved adjustments if the on-camera pack list is empty. The installer backs up and replaces an older 8-coefficient pack with the included defaults. Use `--replace-bundle` to explicitly replace the active pack.

The installer modifies the camera's startup preload configuration. Plugin errors can cause menu crashes, reboot loops, or failure to boot normally. Verify your backup before starting and read the [recovery guide](recovery.en.md).

## 1. Prepare the environment and connect

- Prepare Python 3.10+, a reliable USB data cable, and a well-charged battery. (**macOS tip**: some charging-only or Apple stock iPhone C-to-C cables may fail to enumerate or drop out—if connection/handshake fails repeatedly, try a standard high-speed USB-C data cable or a USB-A-to-C cable.)
- Follow the latest [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) instructions to set up the toolkit and USB driver. The examples below use the `libusb` backend. Verify that the toolkit can open a matching session on your machine before proceeding (`terminal` for 2.02; `jiritsu` for 2.03).
- Set the camera's USB Connection mode to **Mass Storage**, connect it to the PC, and power it on.

Run inside the toolkit's `linux/` directory, replacing `$session` with a fresh local folder.

**Firmware 2.02 (`terminal` backend):**

```powershell
$session = 'C:\zve10\sessions\custom-lut-install'
.\.venv\Scripts\python.exe -B host\zve10_terminal_server.py serve `
  --session-dir $session --backend terminal --firmware 2.02 --driver libusb `
  --idle-timeout 900 --owner-authorized-write
```

**Firmware 2.03 (`jiritsu` backend):**

```powershell
$session = 'C:\zve10\sessions\custom-lut-install'
.\.venv\Scripts\python.exe -B host\zve10_terminal_server.py serve `
  --session-dir $session --backend jiritsu --firmware 2.03 --driver libusb `
  --idle-timeout 900 --owner-authorized-exec --owner-authorized-write
```

Wait until `state.json` inside the session directory shows `"state": "ready"` and `"write_mode": true`. In a second PowerShell window inside the toolkit's `linux/` directory, attach to the same session:

```powershell
.\.venv\Scripts\python.exe -B host\zve10_terminal_client.py --session-dir 'C:\zve10\sessions\custom-lut-install'
```

At the client prompt, run `cat /version.txt`. Continue **only** if it matches the selected firmware (`30110_05.2025031501` for 2.02; `30110_06.2026060501` for 2.03). Keep this client open for post-install verification, and keep the camera powered and connected until the session closes.

## 2. Back up and verify the release payloads

- **Full eMMC system backup (strongly recommended)**. If you already have a complete [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) backup from this same camera, verify the user area and B0/B1 backup files against their checksum records and reuse them. For a first backup, follow the toolkit guide to read each region twice and verify the hashes.
- **Cameras with 5 GHz Wi-Fi Unlock installed**: You can install this plugin directly. The two projects touch completely disjoint targets (this plugin never modifies `CautionConfig.so`, Backup properties, or `/usr`), so installing or removing it will not affect 5 GHz Wi-Fi.
- Save the original contents of `/etc/ld.so.preload` on your PC, or note that the file does not exist. When upgrading, also back up the installed payloads and any existing `zve10_looks.bin`, `zvc.cfg`, `packs/`, `last-sd-lut`, and `look_adj.bin` under `/setting/zvc/`. Verify the backed-up files or their hashes.
- Verify the nine files against `prebuilt/manifest.json` from the repository root. This check also rejects diagnostic builds.

```powershell
python -B -c "import sys,pathlib; sys.path.insert(0,'tools'); from camera_install import read_payloads,reject_diagnostic_payloads; p=read_payloads(pathlib.Path('prebuilt')); reject_diagnostic_payloads(p); print('Verified',len(p),'payloads'); raise SystemExit(len(p)!=9 or 'zvc_zoom_lever.bin' in p)"
```

| File | Purpose |
| --- | --- |
| `libzvc_preload.so` | Userspace preload entry point |
| `zvc_boot.elf` | Startup loader |
| `zvc_fl4.ko` | Kernel module for the four imaging parameter groups |
| `lut_view.bin` | Look selector and adjustment panel |
| `style_menu.bin` | Seventh main-menu tab (`Custom`) |
| `zve10_looks.bin` | Bundled default 18-look package |
| `zvc_lcd_ui.bin` | LCD calibration interface |
| `zvc_lcd_icons.bin` | LCD interface icons |
| `zvc_menu_touch.bin` | Menu touch controls |

Before upgrading or rolling back a dial build, back up any existing `zoom_lever.cfg`, `zoom_keys.cfg` and `zoom_dial.cfg` in `/setting/zvc/`. If a legacy C4 assignment is still active, restore it with the FW 2.03 dial build before switching to upstream.

## 3. Install and verify

Run from the repository root, adjusting the paths to match your environment. Pass the toolkit's virtual environment interpreter to `--python` if required:

```powershell
python -B tools/install.py `
  --session-dir 'C:\zve10\sessions\custom-lut-install' `
  --toolkit-client 'C:\zve10\zv-e10-toolkit\linux\host\zve10_terminal_client.py' `
  --python 'C:\zve10\zv-e10-toolkit\linux\.venv\Scripts\python.exe'
```

The installer checks firmware, session state, and local SHA-256 hashes, backs up any on-camera files that will be replaced, stages and verifies each new file before atomic promotion, and re-verifies after promotion. The installer selects the transfer method advertised by the Toolkit session and verifies the MD5 readback. Existing entries in `/etc/ld.so.preload` are preserved.

After installation, run in the toolkit client prompt:

```sh
cd /setting/zvc && busybox md5sum zvc_fl4.ko style_menu.bin lut_view.bin zve10_looks.bin zvc_boot.elf libzvc_preload.so zvc_lcd_ui.bin zvc_lcd_icons.bin zvc_menu_touch.bin
cat /etc/ld.so.preload
```

The MD5 hashes of the newly written files should match `Get-ChildItem prebuilt -File -Exclude manifest.json | Get-FileHash -Algorithm MD5` locally. Compare a retained look pack against its pre-upgrade backup. `/etc/ld.so.preload` should contain `/setting/zvc/libzvc_preload.so`. If a disconnect, missing reply, or hash mismatch occurs, stop writing immediately. Keep the session open if still alive, inspect the live files and backup directory printed by the script, and follow the [recovery guide](recovery.en.md) if `zvc.disable` or `.maintenance-lock` remains.

Once verified, type `exit` in the toolkit client and confirm in `state.json` that the service session closed cleanly (when using the `jiritsu` backend, confirm both `loader_files_removed` and `service_returned` are `true`). Unplug USB, power off the camera, remove the battery for 5–10 seconds, reinsert it, and power back on. Open the seventh tab (`Custom`) in the main menu to find `Custom LUT` and `Import LUT from SD`. Select a look, confirm live-view changes, take a JPEG and verify playback. Test modifying an adjustment and canceling with `MENU`, then modify and save with a half-press of the shutter and reopen to confirm persistence. See the [recovery guide](recovery.en.md) to disable or remove the plugin.

> **If the 7th tab (`Custom`) does not appear after reboot (WBI Warm Boot Image)**
>
> If installation verified cleanly but the camera still shows only the 6 stock menu tabs after removing the battery, the factory **WBI (Warm Boot Image)** in `nflasha5` is likely still valid, causing `im.elf` to resume from hibernation without reading `/etc/ld.so.preload`.
> - **Cameras that already ran 5 GHz Wi-Fi Unlock** normally already have WBI invalidated and do not need this step.
> - **Stock LUT-only cameras** should first check the WBI status using the [WBI guide](wbi.en.md). If WBI is still valid, follow the guide, then remove and reinsert the battery, reboot, and check for the Custom tab. This workflow runs without a Wi-Fi patch.
