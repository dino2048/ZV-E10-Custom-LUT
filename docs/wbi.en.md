# Warm Boot Image (WBI) Check & Invalidation

[中文](wbi.md) | English

## When is this step needed?

- **Only if needed**: If the 7th main-menu tab (`Custom`) already appears after following the [installation guide](install.en.md) and doing a battery-pull reboot, **skip this page**.
- **Typical symptom**: `tools/install.py` succeeded, `/etc/ld.so.preload` and all six files in `/setting/zvc/` match, yet after removing the battery for 30–60 s the camera still shows only the 6 stock menu tabs, and `tools/diagnose.py` reports `WARMBOOT` / `liro resume (WBI)` in `warmboot_dmesg`.
- **Cause**: Factory ZV-E10 cameras store a 60 MiB **Warm Boot Image (`WBI1`)** in eMMC partition `nflasha5`. While this image is `valid`, even pulling the battery still resumes `im.elf` from the hibernate snapshot instead of re-executing it, so `im.elf` never reads `/etc/ld.so.preload`.
- **Cameras with 5 GHz Wi-Fi Unlock already installed**: If you already invalidated WBI using [ZV-E10-5GHz-WiFi-Unlock](https://github.com/dino2048/ZV-E10-5GHz-WiFi-Unlock), your WBI is normally already invalid and you do **not** need to repeat this step.
- **No Wi-Fi modifications required**: `tools/wbi.py` is ported from the verified 5 GHz Wi-Fi Unlock implementation with all Wi-Fi library and Backup-property prerequisites removed, specifically for LUT-only cameras.

> **Risk notice**
> This workflow runs Sony's `ud_wbi_drop.elf` (extracted offline from the official 2.03 updater, verified on both 2.02 and 2.03) to **zero only the first 512 bytes of `nflasha5`**, leaving the remaining 62,914,048 bytes untouched. Because it writes to internal eMMC, **keep a full two-pass eMMC backup and understand the [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) Pico Fastboot recovery path before proceeding**. Never run `wbi-drop` when `wbi-status` is already `already-invalid`.

---

## 1. Extract `ud_wbi_drop.elf` offline

Obtain Sony's official `Update_ZVE10V203.exe` from Sony Support (**do not run the updater**). The extracted 6,200-byte `ud_wbi_drop.elf` works on both **2.02** and **2.03** without upgrading camera firmware. Using [fwtool.py](https://github.com/ma1co/fwtool.py) pinned at `cdba742b73eed5981480c326aeb30033aabf0223` (`expand.exe` on Windows, `cabextract` on macOS/Linux):

```powershell
git clone https://github.com/ma1co/fwtool.py.git vendor\fwtool
git -C vendor\fwtool checkout --detach cdba742b73eed5981480c326aeb30033aabf0223
python -m pip install pycryptodomex PyYAML
python -B tools\extract_sony_wbi.py `
  --exe C:\path\to\Update_ZVE10V203.exe `
  --fwtool vendor\fwtool `
  --work-dir private\sony-extract `
  --out private\sony-wbi\ud_wbi_drop.elf
```

The script verifies the SHA-256 of the EXE, CAB, DAT, and final ELF (`f2a5b27a0c11d55a612d61e61e82c55278efb744052ecb8ec2cbbd8851d0ea6e`) and never executes extracted files.

---

## 2. Start a WBI session and query `wbi-status` (read-only)

Close any other toolkit session first. From the **repository root**, start the server with your toolkit virtual environment Python:

**Firmware 2.02 (`terminal` backend):**

```powershell
$env:ZVE10_TOOLKIT = 'C:\zve10\zv-e10-toolkit'
$py = 'C:\zve10\zv-e10-toolkit\linux\.venv\Scripts\python.exe'
$session = 'C:\zve10\sessions\wbi-01'
& $py -B tools\wbi.py serve --session-dir $session --backend terminal --firmware 2.02 --driver libusb --idle-timeout 900 --owner-authorized-write
```

**Firmware 2.03 (`jiritsu` backend):**

```powershell
$env:ZVE10_TOOLKIT = 'C:\zve10\zv-e10-toolkit'
$py = 'C:\zve10\zv-e10-toolkit\linux\.venv\Scripts\python.exe'
$session = 'C:\zve10\sessions\wbi-01'
& $py -B tools\wbi.py serve --session-dir $session --backend jiritsu --firmware 2.03 --driver libusb --idle-timeout 900 --owner-authorized-exec --owner-authorized-write
```

Once `state.json` shows `"state": "ready"`, query `wbi-status` from a second terminal:

```powershell
$env:ZVE10_TOOLKIT = 'C:\zve10\zv-e10-toolkit'
$py = 'C:\zve10\zv-e10-toolkit\linux\.venv\Scripts\python.exe'
$session = 'C:\zve10\sessions\wbi-01'
New-Item -ItemType Directory -Force private | Out-Null
@{ action = 'wbi-status' } | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath private\req.json -Encoding UTF8
& $py -B tools\wbi.py request --session $session --request-file private\req.json
```

If `"status"` is `"already-invalid"`, stop here and do not write. If `"status"` is `"valid"`, continue to Step 3.

---

## 3. Double-backup and prepare (`wbi-prepare`, read-only)

Set `displayed_firmware` to your camera's actual firmware (`2.02` or `2.03`), with at least 400 MiB of free disk space:

```powershell
@{
  action = 'wbi-prepare'
  model = 'ZV-E10'
  displayed_firmware = '2.02'
  sony_tool = 'private/sony-wbi/ud_wbi_drop.elf'
} | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath private\req.json -Encoding UTF8
& $py -B tools\wbi.py request --session $session --request-file private\req.json
```

This step does **not** write to the camera. It verifies `/version.txt`, `/usr/lib/libObj.so`, and `/dev/nflasha5` geometry, reads the 60 MiB WBI partition twice, verifies byte-for-byte equality, and returns a one-time `token` and `confirmation` string (`INVALIDATE WBI <sha256>`).

---

## 4. Confirm eMMC write and run once (`wbi-drop`)

After reviewing the backup hashes and confirming recovery readiness, substitute `PREPARED_TOKEN` and `CONFIRMATION_STRING`:

```powershell
@{
  action = 'wbi-drop'
  prepared = 'PREPARED_TOKEN'
  sony_tool = 'private/sony-wbi/ud_wbi_drop.elf'
  confirm_emmc_write = 'CONFIRMATION_STRING'
  recovery_ready = $true
} | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath private\req.json -Encoding UTF8
& $py -B tools\wbi.py request --session $session --request-file private\req.json
```

The tool re-verifies identity and backups, consumes the one-time token, uploads and readback-verifies `ud_wbi_drop.elf` and `partinf.conf`, runs it once, reads back the entire 60 MiB partition to confirm **only the first 512 bytes are zeroed and the remaining 62,914,048 bytes are unchanged**, and removes its temporary files.

---

## 5. Close session and cold-boot

1. If you previously created `/setting/zvc/zvc.disable`, remove it when you are ready to enable the plugin.
2. Close the service session cleanly (`state: closed`, `service_returned: true`, and `loader_files_removed: true` on 2.03).
3. Unplug USB, power off, wait for the access LED to go out, remove the battery for 5–10 seconds, reinsert it, and power on.
4. The camera now performs a true cold boot, `im.elf` loads `/etc/ld.so.preload`, and the 7th menu tab (`Custom`) appears.

If any error occurs during write or readback, **stop immediately and do not retry blindly**; keep all `wbi-*.bin` and `*-result.json` files in the session directory for inspection or Fastboot recovery.
