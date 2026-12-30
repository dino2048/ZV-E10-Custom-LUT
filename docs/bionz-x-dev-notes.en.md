# BIONZ X Imaging and Menu Development Notes

[中文](bionz-x-dev-notes.md) | English

These notes come from development and on-camera testing on the first-generation Sony ZV-E10 running firmware 2.02 (32-bit ARM, Linux 3.0; offline comparison confirmed that `av-cam.bin`, `viewUnified2.so`, and all six `libObj.so` entry points share identical offsets on firmware 2.03). All addresses, object layouts, and measurements apply specifically to this camera and firmware. Other BIONZ X models (A6400, A6100, A6600, A7 III, ZV-1) can reuse the verification methodology, but every firmware offset and call path must be verified independently.

---

## 1. Locating imaging parameters and menu entry points

Start by establishing file-to-VA address translation, then trace from known data tables to producers and commit points, and finally confirm which objects are live at runtime.

### 1. Automate file-offset ↔ runtime-VA conversion
- Read several known byte sequences in live memory and compare against `av-cam.bin` to establish the segment base. On ZV-E10 2.02: `VA = 0x635c6000 + file_offset`.
- Always compute addresses via script. One manual calculation missed 8 MiB, pointed at the wrong region, and temporarily produced a false conclusion that the curve was uninitialized.

### 2. Locate the coordinator and the Matrix / Coefficients / Grid paths
1. **Find candidate tables from known data.** Search for `9 × int16` (18 B) 3×3 matrices whose rows sum to `1024`, or known factory bank IDs (`0x30001` holds matrices and coefficients; `0x30006` is the grid source table selected by Vivid).
2. **Trace callers upward to the coordinator.** On ZV-E10 2.02 (file offsets):
   ```text
   Coordinator (0x822740)
     ├─ Coefficients producer (0x53aaa4)
     ├─ Matrix producer (0x53ba04)
     ├─ Grid / auxiliary (0x539918 / 0x539c98 / 0x822ec6)
     └─ Tail-call publisher (0x53c268)
   ```
3. **Verify live objects and fields read-only.** Log arguments before commit while switching Standard / Vivid / Portrait, inspecting descriptor `B[3]` and target object `T`:
   - **Active style identity**: `B[3]+0 / +1` (Standard `0/0`, Vivid `1/1`, Portrait `2/2`)
   - **Active matrix outputs**: `B[3]+0x50` and transposed `T+0xae`
   - **Active coefficient output**: `B[3]+0x36` (conditionally copied to `B[2]+0x6a`)
   - **Grid source pointer & flags**: `B[3]+0x64` (1,280 B runtime source pointer), `B[3]+4` (selector byte), `B[3]+0x68` (generation branch)

### 3. Verify live-view and still-photo 96-point Gamma separately
1. **Live-view path**:
   - Search firmware data for **96 monotonic 10-bit code values** (`8, 19, 30, …, 1023`, `0x180` = 384 B), followed at `+0x180` by **9 exponent values** (e.g. `2, 2, 4, 3, 4, 4, 3, 4, 3`) and a linear value table at `+0x330` (`8, 16, 24, …`).
   - Trace GOT / base-table references to locate the **96-point binary-search interpolator** (`0x619b74`) and **parameter-block copier** (`0x854982`, copying the `0x180` curve and 9 exponents to `+0x27c / +0x3fc`).
   - Observing `0x60 / 0x5f` (96 / 95) and state-block deltas across style switches provided the initial lead, later confirmed by entry counters and live-view darkening.
2. **Still-capture (CAP) adoption point**:
   - Filter coordinator callers for the capture chain triggered **once per shutter release** (`0x7c4976 → 0x537b54 → 0x82abca → coordinator → … → commit entry 0x8622f2`).
   - Confirm that the curve and exponents written by `0x63d6f8` are the exact same bytes passed at `S+0x3cc8 / S+0x3e48` when `0x8622f2` tail-calls `0x66902c`. Patching the aligned tail-call at `0x862338` produced a clear JPEG brightness drop while live view stayed unchanged.

### 4. Locate native UI menu and popup entry points
- Start from Creative Style symbols, `openLevel2Popup`, and `GEN_Label` inside `viewUnified2.so` / `libObj.so` to find list builders, focus callbacks, and label renderers.
- Cross-check widget coordinates against read-only live dumps of stock layouts.

---

## 2. Four lessons from imaging verification

### 1. Runtime coefficient index differs from static tables
Static recipe tables suggested Vivid used coefficient slot 5, whereas runtime diagnostics showed it actually used **index 1**. Always verify the live group and index before concluding a parameter is bypassed.

### 2. Live-view darkening does not prove JPEG adoption
On ZV-E10, preview and still 96-point Gamma are adopted separately:
- Replacing the curve at preview entry points darkened live view while leaving still JPEGs within noise.
- Still capture uses a separate submission buffer. Always verify A/B/A still JPEGs under locked scene, exposure, ISO, and white balance.

### 3. Valid tables and active calls still require JPEG confirmation
- A bank of `15 × 1024 B` monotonic 8-bit Creative Style tables matched firmware byte-for-byte in RAM, yet replacing all 15 with gamma 2.0 changed neither live view nor JPEGs (and its copier had zero static references).
- Some PQD curve entries ran once per shutter release and wrote hardware fields, yet replacing their four input floats produced no visible JPEG change.

### 4. 5×9×9 3D grid odd-address alignment and refresh trigger
- The runtime pointer `B[3]+0x64` to the 1,280 B grid source table can be **odd-aligned (byte-aligned only)**. Never assume 4-byte alignment or hardcode its address; always dereference and verify before writing.
- Modifying the source table in place does not take effect until a style switch triggers regeneration; restoring the original table also requires a style switch.

---

## 3. ARM32 / Linux 3.0 kernel hooking

### 1. Check Thumb-2 instruction alignment before patching
Many BIONZ X Thumb-2 sites are only halfword-aligned:
- Multi-instruction patches at halfword-aligned sites use `stop_machine` to pause other cores and flush caches before resuming.
- Still-photo Gamma uses a 4-byte-aligned `b.w`: write and flush the trampoline in an unreferenced code cave first, then atomically overwrite the single 32-bit branch instruction.

### 2. Preserve `LR` in function-entry trampolines
Using `blx` in a function-entry trampoline clobbered `LR` and caused a kernel panic. Switching to `bx` (or replacing a tail-call `b.w` and calling the original target normally from C) avoided the issue.

### 3. ZV-E10 2.02 ARM module build requirements
1. Align `struct module` with `.balign 16` and explicitly export `__this_module`.
2. The camera's module loader rejects Thumb `MOVW/MOVT` relocations (types 47/48). Compile with `-march=armv5te` ARM code and verify only `ABS32 / CALL / JUMP24` relocations are emitted.
3. The kernel does not export `v7_flush_*`; clean D-cache with inline `DCCMVAC` and invalidate I-cache via `on_each_cpu(ICIALLU)`.
4. Modules that stay latched in RAM omit `module_exit` so code is never freed while another core could still execute it. Deactivation and branch restoration are handled separately, and original bytes are checked with `probe_kernel_read` beforehand.

---

## 4. Native menu extension and SD card import

### 1. Pausing `im.elf` can stall USB service sessions
Stopping `im.elf` with `SIGSTOP` during an active USB service session can stall the session. Prefer read-only inspection while keeping `im.elf` running during USB operations.

### 2. Native level-2 popup item count and text alignment
- `PAS_MenuListTab::openLevel2Popup` requires `child_count >= 2`; with only one item, pressing OK does not open the popup. The SD importer appends `取消` when one bundle is found, or a notice plus `取消` when none are found.
- `GEN_Label::setHorizontalAlign` expects a native resource ID (such as `0x02066025`); passing `0` makes text disappear.
- Reuse the icon-free list item layout for text-only popup rows so text does not shift right to reserve icon space.

### 3. Read-only SD import across FAT32 and exFAT
When the SD card is already mounted, the importer opens the directory read-only. When unmounted, it first reads the partition device using a 64-bit-offset exFAT parser, and falls back to a temporary read-only `vfat` mount for FAT32. Offline ARM emulation tests cover 128 GB exFAT images and offsets above 4 GiB. See the [SD import guide](sd-update.en.md).

### 4. Payloads and `boot.guard`
Payloads live under `/setting/zvc/` and are launched via `/etc/ld.so.preload`. The loader increments `boot.guard` before entering activation and clears it once active; two consecutive unfinished attempts disable automatic activation on subsequent boots. See [Disable, uninstall, and recover](recovery.en.md).

### 5. `CamCore` 3D-LUT 60 Hz MMIO Contention in 1080p 120fps & Native Pulse Semantics (`v0.7.0`)
- In `avcam-203.bin`, the sole downstream consumer of `GRID_VA (0x63dec4a8)` is `0x63c2f28c`, which calls `0x63d122bc` whenever `dest[0x18] != 0 && dest+0x14 != 0`. `0x63d122bc` writes `CamCore + 0x15d40 = 1` to switch 3D-LUT SRAM ownership to the CPU, synchronously copies `1,620` bytes via `LDM/STMIA` across 8 uncached MMIO ranges (`CamCore + 0x17000..+0x17800`, ~15–30 µs, no DMA and no VBLANK wait), then clears `+0x15d40 = 0`.
- Stock firmware (`0x63aff918`) uses a 4-state machine to pulse `enabled = 1` only when style/color settings change, clearing `enabled = 0` once acknowledged because hardware SRAM persists across frames.
- In 1080p 120fps, the sensor runs at 120 Hz while `VD_Pre`/`SetDevPrm` runs at 60 Hz (every even frame). Unconditionally forcing `enabled = 1` causes the 15–30 µs CPU MMIO copy to land mid-scanout (`y = 332..566`, 2–4 scanlines) on every even frame. `v0.7.0` distinguishes Still/Develop callers from the 60 Hz LiveView/Movie caller (`0x63afeb56`), restoring upload-on-change pulse semantics on the 60 Hz path and caching `movie_gamma_copy`'s 96-point resampling — reducing even-frame scanline hits on real FW 2.03 1080p 120fps footage from `286/300` to `0/300`.

### 6. 24MP Double Exposure `rcrt_Resize` Callback ABI & `g_pa_lv` Staging (`v0.7.0`)
- Disassembly of FW 2.02 `av-cam.bin` and FW 2.03 `avcam-203.bin` (`0x63a4b274` → `0x63a3c4c4` → `0x63a3d450`, byte-identical) confirmed that `rcrt_Resize` invokes its callback as `de_rc_cb(int err, uint32_t cb_id)` with `r0 = err` (`0` on success) and `r1 = [obj + 0x170]` (not `[obj + 0x16c]`), resolving Shot 1 timeout and re-entry stalls.
- Shot 1 ghost decoding expands `screenNail` staging to 2 MiB inside idle `g_pa_lv` ring slots 1–4 (`>= 2.25 MiB` in-bounds), preventing `576 KB` truncation on high-detail frames.

### 7. Content-Digest Bundle Identity & 32-Slot Lock-Free EXIF Queue (`v0.7.0`)
- Replaced outer-CRC32 bundle identity with full-content `zvc_bundle_fingerprint()` so same-slot-count packs (e.g. 12-slot `03/04/06` and 6-slot `09/10`) always reload cleanly on hot-swap.
- Upgraded the EXIF writer queue from 4 slots to a 32-slot lock-free CAS ring to prevent drops during high-speed RAW+JPEG bursts.
