# Build and Offline Verification

[中文](CONTRIBUTING.md) | English

Run all commands from the repository root. Requires Python 3.10+ and the ARM GNU Toolchain (`arm-none-eabi`). Reference release builds use xPack 15.2.1-1.1. Add the toolchain `bin` directory to `PATH` or point `ZVC_ARM_TOOLCHAIN` to it.

```powershell
# Reuse the prebuilt kernel module
python -B tools/build_release.py

# Optional FW 2.03 dial, logging disabled
python -B tools/build_release.py --experimental-zoom-lever
```

The stable nine-file package and SHA-256 manifest are in `src/zvc_boot/build/lcd-ui-icons-release/manual-install/`. The optional FW 2.03 package adds the dial under `zoom-lever-203/manual-install/`. Both builds reject diagnostic log paths. Use `--sync-prebuilt` only for an intentional stable release update.

To convert an archived fixed bundle, use `tools/pack_bundle.py --upgrade-v1-bundle <old> -o <new>`. This uses the ZV-E10 2.02 reference correction and zero deltas.

Every entry uses `zve10-look/2`. The `coef24` field holds eight base values followed by two groups of eight deltas. The simplified capture path computes fallback chroma using the current camera correction. Camera import rejects legacy fixed and mixed bundles.

Set `ZVC_TEST_INSTALL_SET` to `src/zvc_boot/build/lcd-ui-icons-release/manual-install` to verify a locally built install set.

After building the FW 2.03 dial package, run `python -B src/zoom_lever/test_shared_gate_arm.py` with Unicorn to exercise both input paths without firmware fixtures.

## Offline tests

```powershell
python -B tools/test_install.py
python -B src/zvc_boot/test_guard_offline.py
python -B src/zvc_boot/test_sd_update_offline.py
python -B src/zoom_lever/test_analyze_frames.py
python -B src/zoom_lever/test_zoom_gates_offline.py
python -B tools/verify_repro_build.py --all
```

ARM emulation requires Unicorn. Point `ZVC_ARM_FIXTURES` to your local ZV-E10 2.02 fixtures containing `ui/viewUnified2.so`, `ui/libObj.so`, and `av-cam.bin`. The tests generate regression looks and read the public default bundle from `ZVC_TEST_INSTALL_SET`, which defaults to `prebuilt/`. Emulation uses the `src/` build tree by default. Set `ZVC_ARM_BUILD` to use another matching build tree.

```powershell
python -B src/lut_view/test_lang_arm.py
python -B src/zvc_boot/test_boot_arm.py
python -B src/zvc_boot/test_fl4_arm.py
python -B src/zvc_boot/test_sd_update_arm.py
```

## Toolkit compatibility

Use the latest [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit). The installer invokes the client via structured requests. Compatibility covers CLI arguments, `write_mode`/`backend`/`firmware` in `state.json`, and `exit_code`/`output` in shell replies. Re-run installer tests whenever these interfaces change. Before publishing a release, verify installation, cold boot, deactivation, and recovery on a target camera (firmware 2.02 / 2.03) following the [installation guide](docs/install.en.md) and [recovery guide](docs/recovery.en.md).
