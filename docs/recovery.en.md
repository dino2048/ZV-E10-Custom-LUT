# Disable, Uninstall, and Recover

[中文](recovery.md) | English

## Pause custom looks

Select the first entry (`Off`) in the look list under the `Custom` tab. This immediately returns to factory rendering while keeping your saved per-look adjustments for later use.

## Disable the entire plugin while keeping user data

Connect your first-generation ZV-E10 (firmware 2.02 or 2.03) and start a writable session as described in the [installation guide](install.en.md). From the repository root, run the disable tool with the same client and Python paths:

```powershell
python -B tools/uninstall.py --session-dir 'C:\zve10\sessions\custom-lut-install' --toolkit-client 'C:\zve10\zv-e10-toolkit\linux\host\zve10_terminal_client.py' --python 'C:\zve10\zv-e10-toolkit\linux\.venv\Scripts\python.exe'
```

Verify that `/setting/zvc/zvc.disable` exists, close the session cleanly, unplug USB, power off, remove and reinsert the battery, and power back on. Confirm that the `Custom` tab is gone. To re-enable later, remove `/setting/zvc/zvc.disable` and perform another cold boot.

## Remove the startup preload entry

First back up the active pack `zve10_looks.bin`, the stored `packs/` directory, the active pack name in `last-sd-lut`, `zvc.cfg`, `look_adj.bin`, and `/etc/ld.so.preload` to your PC. Running `tools/uninstall.py` with `--remove-preload` creates a backup of `/etc/ld.so.preload` and removes only this exact line, preserving any other preload entries:

```text
/setting/zvc/libzvc_preload.so
```

Read back `/etc/ld.so.preload` to confirm, close the session, and cold boot to verify. Keeping `/setting/zvc/` preserves your look bundle and saved adjustments. If you want to delete plugin data completely, verify your PC backups first and then remove only files confirmed to belong to this project.

If an interrupted install left `/setting/zvc/.maintenance-lock`, confirm that no installer is still running and inspect the backups and live files. Once verified, remove the empty lock directory with `busybox rmdir /setting/zvc/.maintenance-lock`.

## Collect read-only diagnostics

If the `Custom` tab does not appear, looks do not apply, or you need to report an issue, run the read-only diagnostic script (works in read-only or writable sessions and writes nothing to the camera):

```powershell
python -B tools/diagnose.py --session-dir 'C:\zve10\sessions\custom-lut-install' --toolkit-client 'C:\zve10\zv-e10-toolkit\linux\host\zve10_terminal_client.py' --python 'C:\zve10\zv-e10-toolkit\linux\.venv\Scripts\python.exe' --output zvc-diag.json
```

### Optional diagnostic logging build (troubleshooting only)

Normal installation always installs the **clean no-log release**. If you hit a reproducible crash or reboot and want to attach detailed event and crash logs to a GitHub issue, opt in explicitly with `--diagnostic` in a writable session (logs write to `/setting/zvc/flight.log`, `crash.log`, and `touch_diag.log`, each capped at 64 KiB with automatic rollover):

```powershell
python -B tools/install.py --diagnostic --session-dir 'C:\zve10\sessions\custom-lut-install' --toolkit-client 'C:\zve10\zv-e10-toolkit\linux\host\zve10_terminal_client.py' --python 'C:\zve10\zv-e10-toolkit\linux\.venv\Scripts\python.exe'
```

After reproducing the issue, reconnect and run `tools/diagnose.py --output zvc-diag.json` above to capture the latest logs automatically. Once troubleshooting is done, re-run `tools/install.py` **without `--diagnostic`** to switch cleanly back to the no-log release (all look packs, LCD calibration, and adjustments are preserved).

## Boot guard

`boot.guard` tracks startup attempts that entered the plugin activation phase without completing. After two consecutive incomplete attempts, subsequent boots skip plugin activation automatically. This protection requires the loader to run and read/write the guard file; failures before activation starts, or crashes after activation succeeds, do not increment the counter. If the camera still cannot boot or enter service mode, keep your backups intact and consult the recovery documentation in [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit).
