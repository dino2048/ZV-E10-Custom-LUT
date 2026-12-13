# Standalone LCD brightness badges

The six brightness labels (-2, -1, 0, +1, +2 and Sun) have gray unselected and orange selected variants. Artwork uses the native 70 ? 35 proportions, measured frame and sparkle coordinates, and outlined strokes before resampling into 64 ? 40 linear RGBA4444 with a 128-byte stride. The build writes `preview_70x35_4x.png`. If the SHA-256-verified `202-image_cmn_43.uxc` is available under `src/lcd_icons/build/stock/`, it also decodes the original Std., Vivid, Clear and Deep rows for `compare_stock_vs_custom_4x.png`. The original resources are used for comparison only.

## Build and replay

Run `python -B src/lcd_icons/build_icons.py`. The isolated build directory contains `zvc_lcd_icons.bin` and its entry-offset manifest. The image has no external symbols, relocations, or constructors. `test_icons_arm.py` replays it and reads the gate signatures from the matching fixture. Set `ZVC_ARM_FIXTURES` to the fixture directory and `ZVI_TEST_FIRMWARE` to 202 or 203.

## Host interface

- After UI readiness, verify firmware identity and call `zvi_supported`. The probe checks the resolver at `viewUnified2+0x8B7C28` and the record lookup at `libObj+0x85EDB0`. It writes neither hook. The loader owns the full fingerprint and patch transaction.
- Reserve twelve consecutive unused resource IDs in the 26-bit space. Pass their start and verified widget dimensions to `zvi_build`. It expands runs of the original RGBA4444 words into an immutable 61,636-byte bank.
- Bind the LCD editor's exact belt base and six verified logical-index-to-brightness mappings with `zvi_scope`. The native resolver receives the index in r1 and saves it into r8. The adapter forwards the original value for other belts, out-of-range indices, null IDs and the missing-image sentinel. Clear the scope before replacing or destroying the belt.
- Use `zvi_lookup` only for the reserved range, then return the supplied RecordPtr on success. Its aux=0 pointer borrows the original buffer. Keep the records live until the widgets release them. Other IDs use the native lookup.

## View 32 diagnostic kit

Build from the project root with the same ARM toolchain as the other LCD kits.

```powershell
python -B src/zvc_boot/build_boot.py --lcd-ui-icons --reuse-prebuilt-module --bundle src/zvc_boot/build/lcd-write-trace/manual-install/zve10_looks.bin
```

Use the eight payloads and manifest in [manual-install](../zvc_boot/build/lcd-ui-icons-boot-gated/manual-install/). The first install updates the boot payload and preload once. With an existing writable toolkit session, use `python -B tools/install.py --session-dir "<session>" --toolkit-client "<client>" --payload-dir src/zvc_boot/build/lcd-ui-icons-boot-gated/manual-install`. Close that session before restarting the camera.

The runtime module uses a `ZVIC` ABI 4 header with length and CRC32. Install the matching boot payload, preload and module together when upgrading from ABI 3. Boot checks the module and five native gate signatures and the first-frame belt and caption helpers before writing dormant Thumb gates while the UI process is stopped. The stock trampolines replay the displaced instructions, and the optional patch journal restores the stock sites if a write fails.

The preload maps the module RX through the LCD editor path and pins it for the process lifetime. Entry validates the firmware and belt type. It reads the View 32 belt pointer, the embedded vptr and both resolver slots with read-only `/proc/self/mem` probes. An open failure, short read or mismatched pointer leaves the native belt active. After validation it expands the 61,636-byte image bank in anonymous RW memory, and enables substitution only for the active belt. Unselected rows use `0x0205FF70..75`. Selected rows use `0x0205FF76..7B`. Both the single-row refresh at `viewUnified2+0x8B785A` and the full-grid bind at `+0x8B8076` invoke native vtable slot `+0x1B4`. Both paths reach `PAS_Icon::setImage`, which stores the resource ID at `this+0x1D8` and binds it to the visible `GEN_Icon` at `this+0x1DC`. Selected rows use the separate resolver at `viewUnified2+0x8B7C28`, vtable slot `+0x1B8`. The record lookup borrows immutable images. The PAS_Icon size call keeps the stock resource when the 64 ? 40 canvas cannot be measured or does not fit. After first-frame layout the host initializes the native belt, activates the icon bridge against the initialized belt, then rebinds the cached list and synchronizes the stock caption. The LCD renderer reapplies its own labels afterward. Exit clears the scope and dormant gates forward native calls.

The installed module always uses the linear layout. The bank is built once per process so a native renderer holding a borrowed RecordPtr keeps valid storage. Removing `zvc_lcd_icons.bin` and restarting returns to the native belt. The installed image is independent of the calibration and filter configuration.

In `/setting/zvc/lcd_view.log`, `lcd PAS_Icon resid this w h fit measured` reports the actual widget dimensions as IEEE 754 bit patterns, followed by whether the canvas fits and the native 64 ? 40 measurement succeeded. `lcd icon RecordPtr resid out record aux ret wh` records the first borrowed binding in the session, including both output and return pointers. `lcd icon bank first address` records the first resource ID and bank address. The standalone builder and tests still support the original bare draft.


Run `test_icons_runtime_arm.py` with `ZVC_ARM_BOOT_BUILD` pointed at the diagnostic or release build directory. It replays the assembly gates produced by the actual boot transaction and checks CRC and native-signature rejection, partial-write rollback, allocation failure, scoping, and native fallbacks. It also replays LCD calibration, two LUT packs, and return to calibration. The LUT size path reads 64 × 40 from the published record before the native image cache is populated. It falls back to the stock resource if the image cannot fit.

The LUT view keeps Off on the stock path. The module builds a fresh immutable bank for each new pack fingerprint and renderer image, then publishes it through the existing runtime. It retains prior banks for native readers until process exit. Reopening the same pack with the same renderer reuses its bank.

The preload checks for replacement at editor entry. ABI 4 modules can be replaced atomically at the existing path. The preload validates the full image, makes it RX, flushes the instruction cache and keeps prior code pages mapped for in-flight callbacks. A failed replacement keeps the running image.

The diagnostic build enables `ZVC_LCD_WRITE_TRACE` for the icon module. The entry log records the View 32 and bridge addresses, the native memory probe results, both Thumb targets, the firmware match, and the allocation and expansion stages. `test_boot_arm.py` drives the camera preload entry with the real icon module, then compares all twelve records and every pixel in its RW bank.
