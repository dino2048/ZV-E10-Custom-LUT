# Sony BIONZ X (CXD90045) SA-DSP (`B4` / `0x3442`) Microarchitecture & ISA Research

[中文](sa-dsp-architecture.md) | English

This technical note documents the microarchitecture, container format, 16-bit Scalar RISC ISA, bidirectional ARM↔DSP MMIO bridge, and 192-bit `PE_VLIW3` vector engine of the **SA-DSP** coprocessor array inside Sony's 3rd-generation BIONZ X SoC (**CXD90045 "Astra"**). Findings are derived from offline analysis of all 47 `SABIN v5` microcode containers in ZV-E10 firmware 2.02 / 2.03, 5 cross-generation PlayMemories multi-frame modules (**46 `B4` / `0x3442` images + 6 `S4` / `0x3453` images**), `av-cam.bin` C++ RTTI symbol cross-references, and RAM-only hardware execution tests on ZV-E10. It also serves as the hardware architecture reference behind this repository's [24MP hardware Double Exposure engine](../src/fl4_kmod/de24_engine.c).

> **Compliance & Scope**: All findings are derived from offline structural comparison, static disassembly, and runtime logs. **No proprietary Sony firmware binaries, raw dumps, or copyrighted code are included.** Other BIONZ X bodies (A6400, A6100, A6600, A7 III, A7R III, A7C, ZV-1 / ZV-1M2) share the same silicon family, though firmware offsets should always be verified per body before hardware use.  
> **Evidence labels**: `[Static]` = direct binary / disassembly / RTTI proof; `[On-Camera]` = RAM-only ZV-E10 hardware verification; `[Open]` = remaining unclosed boundary.

---

## 1. Executive Summary

In existing public Sony camera emulators (e.g., `cxd90014_sa.c` in `qemu-a6400`), SA-DSP microcode has long been marked `"the SA program ISA is unknown"` and bypassed via high-level emulation (HLE). Differential analysis across 46 `B4` (`0x3442`) binaries closes six core architectural layers:

1. **16-bit `0x3442` (`B4`) Scalar RISC ISA & ABI (100% cross-verified with `ma1co/SA-DSP`) `[Static]`**:
   - The scalar control core is a **16-bit little-endian fixed-width RISC CPU** with 16 × 32-bit GPRs (`R0..R15`, `R15 = SP`), link register `LR` (`PR`), 1-bit condition flag `FR` (`T`), and native hardware single-precision IEEE-754 floating-point instructions (`0x34..0x39`: `fadd/fsub/fmul/fdiv/ftosi/fsito`). Destination registers are uniformly encoded in `bits[3:0]`. Branches and returns have **no hardware delay slot** (trailing `0x0000` `nop` halfwords are 4-byte alignment padding for literal pools).
   - Beyond `ma1co/SA-DSP`'s `dsp.slaspec` (which covers the 16-bit scalar decoder), this report documents the **`B4` DMA segment loader formats, multi-core 2 KB slave SRAM layout, `0x048xxx` ↔ ARM `0xF34x` bidirectional MMIO bridge, and the 192-bit `PE_VLIW3` vector engine**.
2. **Full Disassembly of `sa_mle_v5.bin` Parameter Validator (All 13 Error Codes + `sfr_mode` LiveView Path) `[Static + On-Camera]`**:
   - Disassembling `0x03a8..0x058c` maps every hardware error code `0xeeee0001..0xeeee000d` 1:1 to exact C predicates, matching on-camera ZV-E10 observations (`map=0 → 0xeeee0003`, `stride=0 → 0xeeee000b`), and confirms that `sfr_mode == 1` bypasses the DDR struct and reads live-view frame descriptors directly from DSP MMIO `0x000481d0`.
3. **Bidirectional MMIO Bridge: DSP `0x048xxx` ↔ ARM `0xF34A..0xF35Dxxxx` `[Static + On-Camera]`**:
   - Maps Inbound Mailbox (`0x48170` / `0x481d0` ↔ ARM `+0x110`), Outbound Status/Error Mailbox (`0x48188` ↔ ARM `+0x120`), completion/error IRQ factor triggers (`0x48030` / `0x48258` ↔ ARM `+0x104`), PE/DMA busy polling (`0x49804`), and core sleep handshake (`0x48208` + `0x0004` `wfi`).
4. **Physical SA Core SRAM Hierarchy & 2 KB Slave-Core Windows `[Static]`**:
   - The 4 physical SA cores expose **116 KB / 110 KB / 104 KB / 94 KB** on-chip SRAM windows; portable business modules target **94 KB (`0x17800`)**. In 6-core mode, the 5 slave cores occupy **2 KB (`0x800`)** private windows at `0x2000`, `0x2800`, `0x3000`, `0x8800`, and `0x9000`.
5. **192-bit `PE_VLIW3` SoA Layout, 128-Cycle (3 KB) IRAM Ceiling & Unit 2 Crossbar Decode `[Static]`**:
   - Confirmed across **38 / 46 `B4` modules** (100% of non-scalar-only modules): vector codebooks use a **3×64-bit SoA (Structure-of-Arrays)** layout capped at **128 cycles × 24 B = 3,072 B (3 KB)** per PE IRAM.
   - Unit 2 (64 bits) is fully decoded: **`bits[59:0]` encode 15 independent 4-bit Crossbar Muxes** (`0xF` = disconnected/idle, `0x0..0xD` = source select), and **`bits[63:60]` encode a 4-bit micro-sequencer opcode `SeqOp`** (`0x8` = Cycle-0 reset, `0xB` = normal step, `0x9` = `PE_RET` with a 2–4 cycle pipeline-drain tail).
6. **Complete On-Camera `sa_*.bin` Symbol Map & Cross-Model Audit (ZV-E10 vs ZV-1M2/ZV-1F) `[Static]`**:
   - Anchors every on-camera `sa_*.bin` module to `av-cam.bin` C++ RTTI symbols, explains the exact 44-identical / 13-compact / 4-Alpha split between ZV-E10 and ZV-1M2/ZV-1F, and audits the hidden `BK4 0x00bd` registry entry `slot[92] sa_bed.bin` (6-core, `func_id = 0x0044`).

---

## 2. SoC Architecture: SA-DSP Dataflow & Control Flow

```mermaid
flowchart TD
    CMOS["CMOS Sensor (IMX284)<br/>Line-by-line ADC readout"] -->|SLVS-EC| ISP["Fixed Hardware ISP (DFE / CamCore)<br/>Demosaic · WB · Gamma/LUT · HW Scaler"]
    ISP -->|AXI DMA| DDR["Shared DDR Image Pool (Diadem)<br/>Full-res RAW / YUV422 framebuffers"]
    DDR <-->|On-chip DMA double-buffer| SADSP["SA-DSP Array (ZMA0/1, SA0/1)<br/>0x3442 B4: 16-bit Scalar + 6x 192-bit VLIW3"]
    DDR <-->|On-chip DMA| ZIMA["ZIMA A/V Codec Cores<br/>0x3453 S4 + 0x3442 B4: H.264 / AAC / JPEG"]
    ZIMA -->|Bitstream| SD["SD Card"]
    RTOS["RTOS Host (av-cam.bin)<br/>MMIO 0xF34A..0xF35Dxxxx"] -.->|Write Mailbox + Assert GO| SADSP
    SADSP -.->|GIC IRQ 51..66 + Outbound Mailbox| RTOS
    RTOS <-->|IPC| LINUX["Linux App Core (Cortex-A5)<br/>UI Menu · USB/Wi-Fi · Filesystem"]
```

---

## 3. Physical Cores, Module Atlas & Cross-Model Comparison

### 3.1 Four Physical SA Cores & On-Chip SRAM Capacities `[Static + On-Camera]`

| Core | ARM MMIO Base | GIC IRQs (A/B/C) | Hardware ID (`+0x0F0`) | Boot Stub (`+0x08`) | On-Chip SRAM (`+0x28`) |
| :---: | :---: | :---: | --- | :---: | :---: |
| Core 0 | `0xF34A0000` | 51 / 52 / 53 | `ZMA0V1.0SA5_V1.0` | `0x20000002` (`SA_Z_ST0`) | **`0x1d000` (116 KB)** |
| Core 1 | `0xF34B0000` | 54 / 55 / 56 | `ZMA1V1.0SA5_V1.0` | `0x20000003` (`SA_Z_ST1`) | **`0x1b800` (110 KB)** |
| Core 2 | `0xF34C0000` | 61 / 62 / 63 | `SA0_V1.0SA5_V1.0` (`SA6_V1.0` on ZV-E10) | `0x20000001` (`SA_Z_MNS`) | **`0x1a000` (104 KB)** |
| Core 3 | `0xF35C0000` | 64 / 65 / 66 | `SA1_V1.0SA5_V1.0` (`SA6_V1.0` on ZV-E10) | `0x20000006` (`SA_Z_MN1`) | **`0x17800` (94 KB)** |

### 3.2 On-Camera `sa_*.bin` Modules Mapped via `av-cam.bin` RTTI `[Static]`

| Module (`Tag`) | ISA / Core Mask | Size | `av-cam.bin` Symbols / External Tables | Hardware Role |
| --- | :---: | ---: | --- | --- |
| `sa_aed.bin` (`SA_AED__0x0E`) | `B4` / `0x3F` | 1,075 KB | `Camera::Minna::Aed::AedDrv` | Animal Eye Detection CNN (1 main + 8 overlays) |
| `sa_star.bin` (`SA_STAR_0x00`) | `B4` / `0x01` | 471 KB | `star_start_mbx.cha_mbx0..3`, `star_kernel_param.bin` | External-kernel vision/image operator (distinct from StarTrail) |
| `sa_apollo.bin` (`APOLLO_50x0B`) | `B4` / `0x01` | 241 KB | `ApolloNrBase`, `Stage_Apollo.cpp`, `PanoramaApollo` | Multi-Frame NR (MFNR) & Panorama Laplacian pyramid blend |
| `sa_dfdet.bin` (`ZITTOOLS0x03`) | `B4` / `0x3F` | 156 KB | `IMG:ZIT` (`ZIT_SaStart`, `ConvZ1C`, `ConvThin`) | 8-subimage front-end vision toolbox (thinning, histogram, defocus) |
| `sa_drt.bin` / `sa_udrt.bin` | `B4` / `0x01` | 113–114 KB | `Camera::Minna::Drt::DrtDrv`, `udrt_dic1/2.bin` | Face / generic object detector with external dictionary weights |
| `sa_bayes_tracker*.bin` | `B4` / `0x01` | 71–98 KB | `conf_bayes_map_avg`, `bayes_map_level` | Bayesian probability-map object tracker |
| `sa_zoom_nr.bin` (`MN_SAZNR0x00`) | `B4` / `0x05` | 94 KB | `ProcMsgSetZoomNrEeProc` | Digital zoom live noise reduction (non-contiguous Core 0+2) |
| `sa_staple.bin` (`SA_STPL_0x02`) | `B4` / `0x01` | 87 KB | `FC/Alg/fc_alg_staple.cpp`, `idt_staple_start` | STAPLE correlation-filter + color-histogram tracker |
| `sa_motionshot.bin` (`SA_MOTIO0x03`) | `B4` / `0x3F` | 85 KB | `sa_func_MOTIONSHOT_start` | Multi-frame motion-trajectory composite |
| `sa_smod.bin` (`SA_SMOD_0x21`) | `B4` / `0x3F` | 80 KB | `ReliabilitySmodGyroVector`, `gyro_smod_diff_buff` | Global scene motion-gradient & gyro-vector diff fusion |
| `sa_tbox.bin` (`SATBOX__0x01`) | `B4` / `0x3F` | 78 KB | `sa_func_TBOX_start`, `YC::api_YC_SetCapTbox` | Still-capture YC development pipeline TBOX stage |
| `sa_kknr.bin` (`DRECKKNR0x00`) | `B4` / `0x07` | 66 KB | `YC::set_param_seq_kknr`, `kk_map_fdist_p0` | 5-subimage focus-distance-aware bokeh denoising (`PRE/KK1..3/PST`) |
| `sa_frc2.bin` (`SA_FRC2_0x00`) | `B4` / `0x01` | 62 KB | `fc_sa_frc2_drv.cpp`, `fc_sa_frc2_mmu.cpp` | Focus-Control (FC) coprocessor with software MMU |
| `sa_aes_sha2.bin` (`SA_AESSH0x01`) | `B4` / `0x3F` | 54 KB | System security / firmware integrity | 6-core parallel AES & SHA-2 hardware accelerator |
| `sa_bdro2_bdex.bin` (`SA_BDRO20x01`) | `B4` / `0x1F` | 53 KB | `Stage_BDRO.cpp`, `JudgeBdroRslt` | 3-subimage Dynamic Range Optimizer Gen-2 (5 cores) |
| `sa_seg.bin` (`SA_SEG__0x01`) | `B4` / `0x01` | 53 KB | Subject segmentation | Foreground / subject segmentation |
| `sa_sftfcs.bin` (`SASFTFCS0x02`) | `B4` / `0x03` | 44 KB | `job_YC_CaptureDevelopResizeSftfcs`, `SoftFocus_Base` | Soft-focus picture effect (2 cores) |
| `sa_defect.bin` (`SADEFECT0x01`) | `B4` / `0x3F` | 37 KB | Sensor defect correction | 6-core static/dynamic dead-pixel compensation |
| `sa_cecil.bin` (`SA_CECIL0x00`) | `B4` / `0x01` | 36 KB | `SuperStableMovieSequenceStageExecTC_CECIL_IN/OUT` | Active/SuperStableMovie geometric warp engine |
| `sa_spica.bin` (`SA_SPICA0x00`) | `B4` / `0x01` | 23 KB | `ModuleSpica.cpp`, `spica_musashi_*_tap_*.bin` | 3-subimage (`PRE/MAP/POST`) multi-tap filter & spatial effect |
| `sa_lfnr_*.bin` (`SALFNRM0/1/Z0`) | `B4` / `0x3F` | 22 KB | `DFENR::job_YC_IsCapLfnrOn`, `CalcNrLfnr` | 6-core low-frequency chroma blotch noise reduction (LFNR) |
| `sa_nlap.bin` (`SA_NLAP_0x04`) | `B4` / `0x1F` | 22 KB | `YC::api_YC_NlapSetParam`, `SetMakerNoteNlap` | 5-core nonlinear Laplacian detail/NR (NLAP) |
| `sa_sweep_panorama.bin` | `B4` / `0x1F` | 19 KB | Sweep Panorama pipeline | 2-subimage (`STITCH` + `SROTATE`) real-time stitching |
| `sa_zphdefdet.bin` (`SA_ZPHD20x07`) | `B4` / `0x3F` | 18 KB | `IMG:ZphDetSA`, `ZitZphDefectBuffer` | Phase-detect AF pixel (ZPH) defect detection & offset recalculation |
| `sa_dcv.bin` (`SA_DCV__0x13`) | `B4` / `0x3F` | 18 KB | `Camera::CamCore::CamDcv`, `dcv_psf_table_*.bin` | Lens PSF optical deconvolution strip (Tanzaku) pre-processing |
| `sa_jpeg_enc/dec_*.bin` | `B4` / `0x01,0x03` | 10–22 KB | `ddl_jpeg_tanz_encode`, `dgi_jpeg` | Strip-based (Tanzaku) still/thumbnail JPEG codec |
| `sa_rotate90.bin` (`SA_ROT900x01`) | `B4` / `0x01` | 3.9 KB | `ddl_srotate.cpp`, `RotateDrvImpl` | Hardware 90° YUV422 image rotation |
| `sa_avce_*` / `sa_avcd_*` | `B4` + `S4` | 68–231 KB | `enc/zima_dv_enc_ctrl.cpp` | H.264 video codec (`B4` pixel core + `S4` entropy core) |
| `sa_aaclc*` / `sa_ac3*` / `sa_*lpcm*` | `S4` / `0x02` | 65–500 KB | Audio codec subsystem | AAC-LC / AC-3 / DD5.1 / LPCM pure-`S4` audio codecs |

### 3.3 Cross-Model Audit: ZV-E10 vs ZV-1M2 / ZV-1F & `slot[92] sa_bed.bin` `[Static]`

- **44 byte-identical shared modules**: All 44 shared `sa_*.bin` files between ZV-E10 v2.03 (48 files) and ZV-1M2 / ZV-1F v2.01 (57 files, 57/57 identical to each other) have identical SHA-256 hashes.
- **13 extra compact-branch modules**: Every one of the 13 extra files on ZV-1M2/ZV-1F is already pre-registered in ZV-E10's `BK4 0x00bd` 106-module platform registry (6 already have C++ driver symbols in ZV-E10 `av-cam.bin`: `sa_camdsp_bayer`, `sa_contplus`, `sa_bfnr`, `sa_yknr`, `sa_boks`, `sa_nflash2`; the other 7 are compact-camera/CDAF carryovers such as `sa_dm_af_dirdet`, `sa_one_shot_3d`, `sa_test_intr_c0a`, `sa_motionvideo_u0/u1`, `sa_gm`, `sa_iro`). None of them implement Creative Look.
- **Hidden `slot[92] sa_bed.bin` (Bird Eye Detection)**: Decoding `BK4 0x00bd0002` (150 × 8 B) reveals `slot[92] sa_bed.bin` (**6 cores**, `func_id = 0x0044`) immediately after `slot[90] sa_aed.bin` (6 cores, `0x003e`). No retail CXD90045 camera ships `sa_bed.bin` and ZV-E10 `av-cam.bin` has no `BedDrv` class, confirming that repurposing the existing `slot[90] sa_aed.bin` + `AedDrv` path with retrained weights is the only practical route for Bird Eye AF on Gen-3 BIONZ X bodies.

---

## 4. `0x3442` (`B4`) 16-bit Scalar RISC ISA & ABI

### 4.1 Programming Model `[Static]`

- **16 × 32-bit GPRs**: `R0` (return/scratch), `R1..R3` (caller-saved), `R4..R7` (arguments 0–3), `R8..R14` (callee-saved), `R15` (full-descending `SP`).
- **Special registers**: `LR` (return address), `FR` (1-bit condition flag).
- **Encoding**: 16-bit little-endian, destination register `Rd` always in `bits[3:0]`; hardware single-precision FP (`0x34..0x39`); no branch delay slots (100% aligned with `ma1co/SA-DSP` `dsp.slaspec`).

### 4.2 Opcode Table `[Static]`

| Hex Pattern | Mnemonic | Semantics |
| :---: | --- | --- |
| `0000` / `0001` / `0002` | `nop` / `cfr` / `sfr` | No-op / Clear `FR=0` / Set `FR=1` |
| `0003` / `0004` | `ret` / `wfi` | Return (`PC = LR`) / Core sleep until external reset |
| `00a{d}` / `00b{d}` | `b r{d}` / `bl r{d}` | Indirect branch / call (`LR = PC+2; PC = Rd`) |
| `00c{d}` / `00d{d}` | `ldr lr,[r{d}],#4` / `str lr,[r{d},#-4]!` | Pop `LR` (`00cf`) / Push `LR` (`00df`) |
| `01..09{s}{d}` | `ldrsb` / `ldrb` / `ldrh` | Byte / signed-byte / halfword loads (`[Rs]`, `[Rs,R0]`, `[Rs],#1/2`) |
| `0a..0c{s}{d}` | `ldr r{d},[r{s}]` / `[r{s},r0]` / `[r{s}],#4` | 32-bit loads (`0cf8..0cfe` = `pop r8..r14`) |
| `0d..14{s}{d}` | `strb` / `strh` | Byte / halfword stores |
| `15..18{s}{d}` | `str r{s},[r{d}]` / `[r{d},r0]` / `,#4` / `#-4!` | 32-bit stores (`188f..18ef` = `push r8..r14`) |
| `19..1d{s}{d}` | `sxtb/sxth/mov/uxtb/uxth` | Sign/zero extend & register move (`1b{s}{d}` = `mov Rd, Rs`) |
| `1e..22{s}{d}` | `add/adcs/sub/sbcs/mul` | 32-bit integer arithmetic |
| `23..2b{s}{d}` | `and/orr/mvn/eor/neg/ngcs/lsl/lsr/asr` | Bitwise logic & register shifts |
| `2e..33{s}{d}` | `cmp.eq/geu/ges/gtu/gts/nand` | 6 integer comparisons updating `FR` (`33`: `(Rd & Rs) == 0`) |
| `34..39{s}{d}` | `fadd/fsub/fmul/fdiv/ftosi/fsito` | Hardware single-precision FP arithmetic & int↔float conversion |
| `4{ii}{d}` / `5{ii}{d}` | `ldrh` / `ldr r{d},[pc,#imm]` | PC-relative literal pool loads (`5`: `((PC & ~3) + 4) + ii*4`) |
| `6{i}{s}{d}` / `7{i}{s}{d}` | `ldr` / `str` `[r,#i*4]` | 32-bit struct field load/store (`0..60 B`) |
| `8{ii}{d}` / `9{ii}{d}` / `a{ii}{d}` | `cmp.eq` / `mov` / `add r{d},#imm8s` | 8-bit signed immediate compare, move, add |
| `b{iii}` / `c{iii}` / `d{iii}` | `b` / `bfs` / `bfc pc+4+sext12*2` | 12-bit signed PC-relative branch (unconditional / `FR==1` / `FR==0`) |
| `f0..f5` (`op7=0x78..7a`) | `lsl` / `lsr` / `asr r{d},#imm5` | 5-bit immediate shift (`0..31` bits) |

---

## 5. Bidirectional MMIO Bridge & `sa_mle_v5.bin` Error Codes

### 5.1 DSP `0x048xxx` ↔ ARM `0xF34Cxxxx` MMIO Map `[Static + On-Camera]`

| DSP MMIO Address | Corpus Hits | ARM Offset (`Base + off`) | Hardware Function |
| :---: | :---: | :---: | --- |
| `0x00048170` | 42/46 | `+0x110` (`SA_MBOX_A` in) | **Host → SA Mailbox A**: physical address of parameter struct |
| `0x000481d0` | 15/46 | LiveView HW SFR | **`sfr_mode == 1` LiveView stream registers** (frame ptr + dimensions) |
| `0x00048188` | 20/46 | `+0x120` (`mbox_out_a[0]`) | **SA → Host Mailbox A**: status / `0xeeee0001..000d` error code |
| `0x00048030` / `0x00048258` | 46/46 | `+0x104` (`factor[0]`) | **SA → Host IRQ trigger**: `0x01` done, `0x04` param error, `| 0x20` HW error |
| `0x00049804` | 46/46 | (internal) | **PE / on-chip DMA busy**: polled until `0` before raising completion IRQ |
| `0x00048020` | 46/46 | (internal) | Write-buffer drain / AXI bus fence |
| `0x00048208` | 46/46 | `+0x004` (`SA_GO` clear) | **Core run-state clear**: written `0` immediately before `0x0004` (`wfi`) |
| `0x00048174` / `0x00049c00` | 42/46 | (internal) | On-chip DMA / HW error flags (OR `0x20` into IRQ factor if non-zero) |
| `0x00049d00` / `0x00049e00` | 46/46 | (internal) | Bootloader on-chip code & `PE_VLIW3` loader DMA controllers |

### 5.2 `sa_mle_v5.bin` (Double Exposure) 13 Hardware Error Codes `[Static + On-Camera]`

| Error Code | Literal Addr | Trigger PC | Equivalent C Predicate | On-Camera Verification |
| :---: | :---: | :---: | --- | --- |
| `0xeeee0001` | `+0x0550` | `0x0408` | `input0_axi_addr` invalid or `<= 7` | — |
| `0xeeee0002` | `+0x055c` | `0x045e` | `input1_axi_addr <= 7` | — |
| **`0xeeee0003`** | `+0x0560` | `0x0478` | `weight_mean_flag != 0` with invalid `map_axi_addr` | Verified on ZV-E10 (`map=0`) |
| `0xeeee0004` | `+0x0564` | `0x048e` | `blend_mode > 7` | — |
| `0xeeee0005` | `+0x0568` | `0x04a4` | `blend_mode == 6` (`WEIGHT_MEAN`) weight-mode mismatch | — |
| `0xeeee0006` | `+0x056c` | `0x04b6` | `width <= 7` (8-pixel vector alignment minimum) | — |
| `0xeeee0007` | `+0x0570` | `0x04c8` | `(height & 1) != 0` (odd height) | — |
| `0xeeee0008` | `+0x0574` | `0x04dc` | `input0_stride <= 3` | — |
| `0xeeee0009` | `+0x0578` | `0x04ee` | `input1_stride <= 3` | — |
| `0xeeee000a` | `+0x057c` | `0x04fe` | `output_stride <= 3` | — |
| **`0xeeee000b`** | `+0x0580` | `0x050c` | `input0_stride < width` (including `0`) | Verified on ZV-E10 (`stride=0`) |
| `0xeeee000c` | `+0x0584` | `0x051c` | `input1_stride < width` | — |
| `0xeeee000d` | `+0x0588` | `0x052c` | `output_stride < width` | — |

---

## 6. 192-bit `PE_VLIW3` Vector Engine

- **SoA Layout & 3 KB IRAM Ceiling `[Static]`**: Confirmed across 38/46 `B4` modules (100% of pixel/vision modules), each codebook is stored as 3 contiguous 64-bit banks (`Bank 0 / Unit 0`, `Bank 1 / Unit 1`, `Bank 2 / Unit 2`, 8N bytes each) with $N \le 128$ cycles (**3,072 B / 3 KB** physical PE IRAM per core).
- **Unit 2 Bit Layout (`15 × 4-bit Crossbar Muxes` + `4-bit SeqOp`) `[Static]`**:

```text
Unit 2 (64-bit):
┌───────────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┐
│ bits 63:60│ 59:56│ 55:52│ 51:48│ 47:44│ 43:40│ 39:36│ 35:32│ 31:28│ 27:24│ 23:20│ 19:16│ 15:12│ 11:8 │  7:4 │  3:0 │
│  SeqOp(4b)│Mux14 │Mux13 │Mux12 │Mux11 │Mux10 │ Mux9 │ Mux8 │ Mux7 │ Mux6 │ Mux5 │ Mux4 │ Mux3 │ Mux2 │ Mux1 │ Mux0 │
└───────────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┘
  0x8=RESET   └──────────────────── 15 independent 4-bit Crossbar Muxes (0xF = idle/disconnected, 0x0..0xD = source) ───────────┘
  0xB=STEP
  0x9=PE_RET  (halts PE after a 2–4 cycle pipeline drain)
```

In `sa_mle_v5.bin` (120 cycles), `SeqOp == 0x9` (`PE_RET`) lands precisely at `t = 11, 22, 35, 48, 61, 68, 81, 95, 115`, partitioning the single 120-cycle codebook into per-`blend_mode` micro-subroutines dispatched by the scalar core.

---

## 7. Coverage Summary & Standalone Inspector CLI

| Layer | Coverage | Closed Evidence | Open Boundary `[Open]` |
| --- | :---: | --- | --- |
| Container & DMA Loader (`SABIN v5` / `B4`) | **98%** | Unsigned `'Q'` RAM load, Format A/B descriptors, `+0x400` offsets | Rare multi-subimage flags |
| Platform Module Atlas (106-slot + ZV-1M2 diff) | **95%** | All 47 ZV-E10 modules mapped via RTTI; ZV-1M2 diff & `sa_bed.bin` audited | `sa_gm` / `sa_iro` caller sites on ZV-1M2 |
| ARM ↔ DSP MMIO Bridge | **90%** | Mailbox A in/out, IRQ triggers, `0x49804` busy poll, `sfr_mode` | Source B/C secondary mailbox consumers |
| `0x3442` 16-bit Scalar RISC ISA | **100%** | Full decoder verified against `ma1co/SA-DSP` (including HW single-precision FP) | Closed |
| 192-bit `PE_VLIW3` Vector Engine | **55%** | 3 KB / 128-cycle IRAM limit, 3×64-bit SoA, Unit 2 Crossbar + `SeqOp` | Unit 0 (ALU/MAC) & Unit 1 (AGU) bit-level truth tables |
| `0x3453` (`S4`) Audio/Entropy Core | **10%** | Container framing, fixed `core_mask = 0x02`, dual-subimage pairing | `S4`-specific ISA |

### Offline Inspector CLI: `tools/sa_dsp_inspect.py`

This repository includes a zero-dependency Python 3 inspector, [tools/sa_dsp_inspect.py](../tools/sa_dsp_inspect.py) (contains no firmware binaries), for inspecting user-supplied `SABIN v5` or raw `B4` files:

```bash
# Summary, DMA segment table, MMIO hits, and PE_VLIW3 Unit 2 decode
python3 -B tools/sa_dsp_inspect.py /path/to/sa_module.bin --segments --vliw3

# Disassemble a range of the main 16-bit scalar core with literal-pool & MMIO annotations
python3 -B tools/sa_dsp_inspect.py /path/to/sa_module.bin --disasm --start 0x03a8 --end 0x0424

# Emit structured JSON for batch analysis
python3 -B tools/sa_dsp_inspect.py /path/to/sa_module.bin --json
```
