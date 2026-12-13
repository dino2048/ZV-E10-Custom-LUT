# Standalone ZV-E10 menu touch draft

The optional ARM image handles main-menu tab taps and single-tap row focus on stock tabs 1–5. Tab 6 can be selected at the top bar. Its rows and editor keep native input. Tab 7 can be selected when the active root owns the Custom LUT node. The existing Custom LUT browser handles its rows. No actions are synthesized for page dots, swipes, popups, Fn, or sliders.

## Build and test

Run `python -B src/menu_touch/build_touch.py` with the repository ARM toolchain. It emits `src/menu_touch/build/zvc_menu_touch.bin` and `manifest.json`. No LUT release files are used as build outputs. For ARM replay, use the existing LUT boot fixture environment and set `ZVT_TEST_FIRMWARE` to `202` or `203`, then run `python -B src/menu_touch/test_touch_arm.py`. Use the matching `ZVC_ARM_FIXTURES` and set both `ZVC_ARM_BOOT_BUILD` and `ZVC_TEST_INSTALL_SET` to the existing LUT diagnostic build and its manual-install directory.

The tests mount the actual Custom LUT seventh node in the existing ARM harness. The exposure fixture models an independently expanded 12-page Tab 1 with page 12 active. Both cameras' original `Widget::isHit` and `getMousePosInFramebuffer` run in Unicorn with initialized widget geometry, test vtables and a bound coordinate GOT slot. The remainder of native dispatch and the host selection callback are modeled. This verifies the gesture, trampoline, hit boundaries and menu graph invariants. Camera event delivery and the final host adapter still need integration.

## Image and host contract

1. After the existing boot patch and native UI readiness, the host verifies the image length, SHA-256, ABI, entry bounds and binding slots in the manifest. It verifies the body/firmware and executable segment, then reads the configuration from an allowlisted file such as `/setting/zvc/menu_touch.cfg`. Only the exact line `menu_touch=1` followed by LF enables the draft. Missing, unavailable and malformed config select the stock path. The first integration should read config at activation.
2. Allocate and zero `state_bytes` of aligned RW memory. Copy the image into private writable memory. Bind its three data slots to the RW state address and to the two native Thumb resume addresses below. Seal the image RX and synchronize the instruction cache. The image has no ELF relocations, dynamic dependencies, or constructors.
3. Call `prepare` with `ZvtHost` from [the ABI header](menu_touch.h). Return values other than 1 leave both stock hooks untouched. The host supplies `main_menu` and `select`. The former verifies the native UI thread, view ownership, drawable widget range, live tree and browse state. Its epoch must change when the view, logical page or focus context is rebuilt. The latter revalidates the target and uses the host's native selection and redraw path. It must let the existing LUT browser own Tab 7 page state.
4. Only after validation, publish both native hooks as one transaction while relevant threads are quiescent. Recheck original bytes immediately before publication. If installation fails, restore any already-written site and resume stock execution. Use the existing LUT lifecycle for installation, with a distinct optional transaction. An unavailable module leaves base LUT activation on its existing path. Any future uninstallation must detach both hooks and drain active callbacks before releasing RX code or RW state.

Neither the image nor its test runner is a camera installer. A runtime loader and the two UI host callbacks are later integration work. No access to the loader from `DT_INIT` is required.

## Firmware and geometry

Both verified fixture images agree at these `libObj.so` RVAs. Thumb calls set bit 0.

| Entry | RVA | Original 12 bytes |
|---|---:|---|
| Mouse press dispatcher | `0x61810c` | `2d e9 f0 47 88 b0 4f f0 14 09 01 22` |
| Mouse release dispatcher | `0x618000` | `2d e9 f0 47 88 b0 4f f0 14 08 01 22` |
| `Widget::isHit` | `0x613334` | `b0 b5 86 b0 02 af 3b 1c 04 46 00 93` |
| `WidgetSystem::getMousePosInFramebuffer` | `0x6172cc` | `08 48 90 b5 78 44 08 4c 00 af 00 59` |

Resume at `libObj + 0x618119` and `libObj + 0x61800d`. Both veneers replay the original prologue and preserve native dispatch and its return value. Coordinate retrieval uses the system object supplied by the dispatcher and the native getter. The dispatcher's mouse index is at message offset `0x14`.

The active menu root is at menu offset `0x186ac`. The stock tree has six entries and the LUT mount appends its node at index 6. The tab widgets start at `menu + 0x0b9c` with stride `0x220`. Both fixtures use six rectangles of 91 × 66 at x positions 17 through 447 with stride 86. The existing LUT boot patch gives the seventh entry x=533 in both rectangle tables. A coordinate contained by two actual widget bounds is ignored. The runtime calls the native hit test on each visible widget. It does not use these fixture rectangles as runtime touch constants.

The port was written in this repository using the [Prism ZV-E10 MenuTouchFull implementation](https://github.com/AlphaPrism-dev/prism-research/tree/b2f05303f8e47cf377480076286fa75de2b742a8/tools/native_camera/zve10) as a reference for the native dispatch boundaries and layout. The reference's [MIT notice](https://github.com/AlphaPrism-dev/prism-research/blob/b2f05303f8e47cf377480076286fa75de2b742a8/LICENSE) is retained alongside the draft.
