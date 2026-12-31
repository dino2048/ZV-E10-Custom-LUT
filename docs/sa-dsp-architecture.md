# Sony BIONZ X（CXD90045）SA-DSP（`B4` / `0x3442`）微架构与指令集研究

中文 | [English](sa-dsp-architecture.en.md)

本文基于 Sony 第三代微单（ZV-E10 固件 2.02 / 2.03，主控 SoC **CXD90045 "Astra"**）机内 `/usr/sabin/` 全量 47 个 `SABIN v5` 微码容器、跨代 PlayMemories 5 个硬件多帧微码（共 **46 个 `B4` / `0x3442` 样本 + 6 个 `S4` / `0x3453` 样本**），以及 ZV-E10 主控固件 `av-cam.bin` 符号交叉引用与纯 RAM 实机运行验证整理。这也是本仓库 [24MP 硬件双重曝光引擎](../src/fl4_kmod/de24_engine.c)（`SA6` 硬件调度）的底层微架构参考。

> **合规与范围说明**：本文全部结论来自离线结构对比、静态反汇编与实机运行日志，**不包含任何 Sony 专有固件二进制、原始 dump 或版权代码片段**。A6400、A6100、A6600、A7 III、A7R III、A7C、ZV-1 / ZV-1M2 等同代 BIONZ X 机型可参考本文方法与寄存器约定，实机调用前仍需核对各自固件偏移。  
> **证据分级**：`[实证/静态]` = 原始字节/反汇编/符号直证；`[实证/真机]` = ZV-E10 实机纯 RAM 运行验证；`[未闭环]` = 剩余待破译项。

---

## 1. 核心发现摘要

在既有公开的索尼相机模拟器（如 `qemu-a6400` 的 `cxd90014_sa.c`）中，SA-DSP 微码长期被标注为 `"the SA program ISA is unknown"`，只能依赖高层模拟（HLE）绕过。通过对 46 个同架构 `B4`（`0x3442`）样本的差分分析与交叉验证，本文闭合了以下 6 项核心发现：

1. **`0x3442`（`B4`）16-bit 标量控制核指令集与 ABI（与 `ma1co/SA-DSP` 交叉核验 100% 闭合）`[实证/静态]`**：
   - 标量控制核是一颗 **16 位小端定长 RISC 处理器**，拥有 16 个 32 位通用寄存器（`R0..R15`，`R15 = SP`）、链接寄存器 `LR`（`PR`）与 1-bit 条件标志 `FR`（`T`），内置硬件单精度浮点运算指令（`0x34..0x39`：`fadd/fsub/fmul/fdiv/ftosi/fsito`），所有目的寄存器统一编码在 `bits[3:0]`。分支与返回指令无硬件延迟槽（跳转后常见的 `0x0000` `nop` 为 32 位常量池的 4 字节对齐填充）。
   - 相较仅覆盖 16-bit 标量指令译码的 `ma1co/SA-DSP` `dsp.slaspec`，本文进一步完整揭示了 **`B4` DMA 段表装载协议、片上多核 2 KB SRAM 划分、`0x048xxx` ↔ ARM `0xF34x` 双向 MMIO 桥接，以及 192-bit `PE_VLIW3` 并行向量引擎微架构**。
2. **`sa_mle_v5.bin` 参数校验器全反汇编：13 个错误码与 `sfr_mode` 硬件通路 `[实证/静态 + 实证/真机]`**：
   - 完整反汇编主控代码 `0x03a8..0x058c`，将 `0xeeee0001..0xeeee000d` 共 13 个硬件报错码 1:1 还原为等价 C 条件，与 ZV-E10 真机实测（`map=0` 报 `0xeeee0003`、`stride=0` 报 `0xeeee000b`）完全吻合；并证实 `sfr_mode == 1`（实时取景）时微码直接从片上硬件寄存器 `0x000481d0` 拉取实时流帧地址与尺寸。
3. **首次打通“DSP 内部 `0x048xxx` ↔ ARM 主控 `0xF34A..0xF35Dxxxx`”双向 MMIO 桥接表 `[实证/静态 + 实证/真机]`**：
   - 锁定 Inbound Mailbox（`0x48170` / `0x481d0` ↔ ARM `+0x110`）、Outbound 状态/错误 Mailbox（`0x48188` ↔ ARM `+0x120`）、完成/错误中断触发（`0x48030` / `0x48258` ↔ ARM `+0x104`）、PE/DMA 忙轮询位（`0x49804`）及核心休眠握手（`0x48208` + `0x0004` `wfi`）。
4. **物理 SA 核心 SRAM 梯队与从核 2 KB 私有内存布局 `[实证/静态]`**：
   - 4 颗物理 SA 核的片上 SRAM 窗口依次为 **116 KB / 110 KB / 104 KB / 94 KB**，通用微码统一按 **94 KB（`0x17800`）** 对齐；6 核模式下 5 个从核各分得 **2 KB（`0x800`）** 私有 SRAM（`0x2000`、`0x2800`、`0x3000`、`0x8800`、`0x9000`）。
5. **破译 192-bit `PE_VLIW3` 三体 SoA 结构、128 拍 IRAM 上限与 Unit 2 交叉开关编码 `[实证/静态]`**：
   - 证实 38/46 个 `B4` 模块（除纯标量模块外 100%）均采用 **3×64-bit SoA** 向量微码，单核 PE 指令 RAM（IRAM）物理上限精确为 **128 拍 × 24 B = 3,072 B（3 KB）**。
   - 完整解开第 3 路 64-bit（Unit 2）位域：**低 60 位（`bits[59:0]`）为 15 路独立 4-bit 交叉开关选择器（Crossbar Mux，`0xF` = 断开/不写，`0x0..0xD` = 选通输入源）**；**高 4 位（`bits[63:60]`）为硬件微程序序列器控制码**（`0x8` = 复位入口，`0xB` = 常规单步，`0x9` = 带 2~4 拍流水线排空延迟槽的子核返回 `PE_RET`）。
6. **全机内 `sa_*.bin` 符号归属与跨机型（ZV-E10 vs ZV-1M2）审计 `[实证/静态]`**：
   - 通过 `av-cam.bin` C++ RTTI 符号坐实全部机内 `sa_*.bin` 职责，并结合 `BK4 0x00bd` 106 槽平台注册表核清 ZV-E10 与 ZV-1M2/ZV-1F 的打包差异及隐藏槽位 `slot[92] sa_bed.bin`。

---

## 2. SoC 宏观定位：SA-DSP 在 BIONZ X 中的数据流与控制流

在 CXD90045 SoC 中，实时传感器像素流与协处理器控制流严格分离：

```mermaid
flowchart TD
    CMOS["CMOS 传感器 (IMX284)<br/>逐行 ADC 读出"] -->|SLVS-EC| ISP["固定硬件 ISP (DFE / CamCore)<br/>去马赛克 · 白平衡 · Gamma/LUT · 硬件缩放"]
    ISP -->|AXI DMA| DDR["共享 DDR 图像大内存池 (Diadem)<br/>全尺寸 RAW / YUV422 帧缓冲"]
    DDR <-->|片上 DMA 双缓冲| SADSP["SA-DSP 阵列 (ZMA0/1, SA0/1)<br/>0x3442 B4: 16-bit 标量核 + 6x 192-bit VLIW3"]
    DDR <-->|片上 DMA| ZIMA["ZIMA 音视频编解码核<br/>0x3453 S4 + 0x3442 B4: H.264 / AAC / JPEG"]
    ZIMA -->|压缩码流| SD["SD 存储卡"]
    RTOS["RTOS 实时主控 (av-cam.bin)<br/>MMIO 0xF34A..0xF35Dxxxx 调度 SA-DSP"] -.->|写 Mailbox + 置位 GO| SADSP
    SADSP -.->|GIC IRQ 51..66 + Outbound Mailbox| RTOS
    RTOS <-->|核间通信| LINUX["Linux 应用核 (Cortex-A5)<br/>UI 菜单 · USB/Wi-Fi · 文件系统"]
```

---

## 3. 四颗物理核心、机内模块图谱与跨机型对比

### 3.1 四颗物理 SA 核心的硬件身份与片上 SRAM 容量 `[实证/静态 + 实证/真机]`

| 核心索引 | ARM 侧 MMIO 基址 | GIC 中断号 (A/B/C) | 硬件 ID 字符串 (`+0x0F0`) | 启动微码 `+0x08` | 片上 SRAM 总窗口 (`+0x28`) |
| :---: | :---: | :---: | --- | :---: | :---: |
| Core 0 | `0xF34A0000` | 51 / 52 / 53 | `ZMA0V1.0SA5_V1.0` | `0x20000002` (`SA_Z_ST0`) | **`0x1d000`（116 KB）** |
| Core 1 | `0xF34B0000` | 54 / 55 / 56 | `ZMA1V1.0SA5_V1.0` | `0x20000003` (`SA_Z_ST1`) | **`0x1b800`（110 KB）** |
| Core 2 | `0xF34C0000` | 61 / 62 / 63 | `SA0_V1.0SA5_V1.0`（ZV-E10 实机读出 `SA6_V1.0`） | `0x20000001` (`SA_Z_MNS`) | **`0x1a000`（104 KB）** |
| Core 3 | `0xF35C0000` | 64 / 65 / 66 | `SA1_V1.0SA5_V1.0`（ZV-E10 实机读出 `SA6_V1.0`） | `0x20000006` (`SA_Z_MN1`) | **`0x17800`（94 KB）** |

> [!NOTE]
> 通用业务微码在头部 `+0x28` 统一声明 `0x00017800`（94 KB）以适配容量最小的 `SA1` 核，这使得二代机（A7R II `Musashi`）的 `B4` 微码无需修改内部地址即可在三代机 `SA6` 核上原速运行。

### 3.2 `av-cam.bin` 符号实锤的机内 SA-DSP 模块功能总表 `[实证/静态]`

| 微码文件 (`Tag`) | ISA / 核掩码 | 大小 | `av-cam.bin` 关联符号 / 外部参数表 | 真实硬件功能 |
| --- | :---: | ---: | --- | --- |
| `sa_aed.bin` (`SA_AED__0x0E`) | `B4` / `0x3F` | 1,075 KB | `Camera::Minna::Aed::AedDrv` | 动物眼部检测 CNN（1 主 + 8 嵌套 overlay） |
| `sa_star.bin` (`SA_STAR_0x00`) | `B4` / `0x01` | 471 KB | `star_start_mbx.cha_mbx0..3`、`star_kernel_param.bin` | 外挂核参数视觉/图像算子（非星轨 `SA_STRT`） |
| `sa_apollo.bin` (`APOLLO_50x0B`) | `B4` / `0x01` | 241 KB | `ApolloNrBase`、`Stage_Apollo.cpp`、`PanoramaApollo` | 多帧合成降噪（MFNR）与全景拉普拉斯金字塔融合 |
| `sa_dfdet.bin` (`ZITTOOLS0x03`) | `B4` / `0x3F` | 156 KB | `IMG:ZIT` (`ZIT_SaStart`、`ConvZ1C`、`ConvThin`) | 8 子镜像前端图像工具箱（取景抽稀、直方图、离焦检测） |
| `sa_drt.bin` / `sa_udrt.bin` | `B4` / `0x01` | 113~114 KB | `Camera::Minna::Drt::DrtDrv`、`udrt_dic1/2.bin` | 人脸/通用目标检测器（配外挂字典权重） |
| `sa_bayes_tracker*.bin` | `B4` / `0x01` | 71~98 KB | `conf_bayes_map_avg`、`bayes_map_level` | 贝叶斯概率图目标追踪器（含边缘增强版） |
| `sa_zoom_nr.bin` (`MN_SAZNR0x00`) | `B4` / `0x05` | 94 KB | `ProcMsgSetZoomNrEeProc` | 数码变焦实时画面降噪（使用非连续核 Core 0+2） |
| `sa_staple.bin` (`SA_STPL_0x02`) | `B4` / `0x01` | 87 KB | `FC/Alg/fc_alg_staple.cpp`、`idt_staple_start` | STAPLE 实时相关滤波 + 色彩直方图物体追踪 |
| `sa_motionshot.bin` (`SA_MOTIO0x03`) | `B4` / `0x3F` | 85 KB | `sa_func_MOTIONSHOT_start` | 动作轨迹连拍多帧抠图合成 |
| `sa_smod.bin` (`SA_SMOD_0x21`) | `B4` / `0x3F` | 80 KB | `ReliabilitySmodGyroVector`、`gyro_smod_diff_buff` | 全局场景运动梯度估计与陀螺仪矢量差分融合 |
| `sa_tbox.bin` (`SATBOX__0x01`) | `B4` / `0x3F` | 78 KB | `sa_func_TBOX_start`、`YC::api_YC_SetCapTbox` | 静态照片抓拍 YC 显影管线 TBOX 处理模块 |
| `sa_kknr.bin` (`DRECKKNR0x00`) | `B4` / `0x07` | 66 KB | `YC::set_param_seq_kknr`、`kk_map_fdist_p0` | 5 子镜像景深/对焦距离感知分级降噪（`PRE/KK1..3/PST`） |
| `sa_frc2.bin` (`SA_FRC2_0x00`) | `B4` / `0x01` | 62 KB | `fc_sa_frc2_drv.cpp`、`fc_sa_frc2_mmu.cpp` | 对焦控制（FC）子系统带软 MMU 特征协处理模块 |
| `sa_aes_sha2.bin` (`SA_AESSH0x01`) | `B4` / `0x3F` | 54 KB | 系统安全/固件校验模块 | 6 核并行 AES 加解密与 SHA-2 哈希加速 |
| `sa_bdro2_bdex.bin` (`SA_BDRO20x01`) | `B4` / `0x1F` | 53 KB | `Stage_BDRO.cpp`、`JudgeBdroRslt` | 3 子镜像 DRO 动态范围优化二代（5 核并行） |
| `sa_seg.bin` (`SA_SEG__0x01`) | `B4` / `0x01` | 53 KB | 识别辅助分割 | 前景/主体图像分割 |
| `sa_sftfcs.bin` (`SASFTFCS0x02`) | `B4` / `0x03` | 44 KB | `job_YC_CaptureDevelopResizeSftfcs`、`SoftFocus_Base` | 照片柔焦特效（2 核并行） |
| `sa_defect.bin` (`SADEFECT0x01`) | `B4` / `0x3F` | 37 KB | 传感器坏点校正 | 6 核静态/动态坏点补偿 |
| `sa_cecil.bin` (`SA_CECIL0x00`) | `B4` / `0x01` | 36 KB | `SuperStableMovieSequenceStageExecTC_CECIL_IN/OUT` | 视频超级防抖（SuperStableMovie）帧几何变换引擎 |
| `sa_spica.bin` (`SA_SPICA0x00`) | `B4` / `0x01` | 23 KB | `ModuleSpica.cpp`、`spica_musashi_*_tap_*.bin` | 3 子镜像（`PRE/MAP/POST`）多抽头滤波缩放与空间特效 |
| `sa_lfnr_*.bin` (`SALFNRM0/1/Z0`) | `B4` / `0x3F` | 22 KB | `DFENR::job_YC_IsCapLfnrOn`、`CalcNrLfnr` | 6 核低频彩噪/斑块降噪（LFNR） |
| `sa_nlap.bin` (`SA_NLAP_0x04`) | `B4` / `0x1F` | 22 KB | `YC::api_YC_NlapSetParam`、`SetMakerNoteNlap` | 5 核非线性拉普拉斯细节增强/降噪（NLAP） |
| `sa_sweep_panorama.bin` | `B4` / `0x1F` | 19 KB | 全景扫描管线 | 2 子镜像（`STITCH` + `SROTATE`）全景实时拼接 |
| `sa_zphdefdet.bin` (`SA_ZPHD20x07`) | `B4` / `0x3F` | 18 KB | `IMG:ZphDetSA`、`ZitZphDefectBuffer` | 传感器相位对焦点（ZPH）坏点检测与偏移重算 |
| `sa_dcv.bin` (`SA_DCV__0x13`) | `B4` / `0x3F` | 18 KB | `Camera::CamCore::CamDcv`、`dcv_psf_table_*.bin` | 镜头 PSF 光学反卷积条带（Tanzaku）预处理 |
| `sa_jpeg_enc/dec_*.bin` | `B4` / `0x01,0x03` | 10~22 KB | `ddl_jpeg_tanz_encode`、`dgi_jpeg` | 静态照片/缩略图条带（Tanzaku）JPEG 硬编解码 |
| `sa_rotate90.bin` (`SA_ROT900x01`) | `B4` / `0x01` | 3.9 KB | `ddl_srotate.cpp`、`RotateDrvImpl` | 硬件 90° YUV422 图像旋转 |
| `sa_avce_*` / `sa_avcd_*` | `B4` + `S4` | 68~231 KB | `enc/zima_dv_enc_ctrl.cpp` | H.264 视频硬编解码（`B4` 像素核 + `S4` 熵编码核） |
| `sa_aaclc*` / `sa_ac3*` / `sa_*lpcm*` | `S4` / `0x02` | 65~500 KB | 音频编解码子系统 | AAC-LC / AC-3 / DD5.1 / LPCM 纯 `S4` 音频硬编解码 |

### 3.3 跨机型横向对比：ZV-E10 vs ZV-1M2 / ZV-1F 与 `sa_bed.bin` 槽位核查 `[实证/静态]`

对比同属 CXD90045 平台的 **ZV-E10 v2.03**（48 个 `sa_*.bin`）与 **ZV-1M2 v2.01 / ZV-1F v2.01**（各 57 个 `sa_*.bin`，两者 57/57 逐字节一致），并核对 ZV-E10 `BK4 0x00bd` 106 项全局注册表：

1. **核心算子 100% 同源**：ZV-E10 与 ZV-1M2 共有的 **44 个同名 `sa_*.bin` 逐字节完全一致**（SHA-256 100% 相同）。
2. **ZV-1M2 多出的 13 个文件属于黑卡（Cyber-shot）分支打包遗留，与 Creative Look 无关**：全部 13 个文件名均已预登记在 ZV-E10 的 `BK4 0x00bd` 注册表中，其中 6 个（`sa_camdsp_bayer`、`sa_contplus`、`sa_bfnr`、`sa_yknr`、`sa_boks`、`sa_nflash2`）在 ZV-E10 `av-cam.bin` 内已有现成 C++ 驱动符号；其余 7 个为反差对焦/卡片机辅助模块（`sa_dm_af_dirdet`、`sa_motionvideo_u0/u1`、`sa_one_shot_3d`、`sa_test_intr_c0a`、`sa_gm`、`sa_iro`）。ZV-E10 独有的 4 个文件（`sa_defect`、`sa_aes_sha2`、`sa_fec_enc32`、`sa_pcmcc`）则是 Alpha 可换镜头微单分支的打包取舍。
3. **隐藏槽位 `slot[92] sa_bed.bin` 核查**：
   - 解码 `BK4 0x00bd0002`（150 × 8 B）证实每项由 `(category << 16) | slot_idx` 与 `(core_count << 16) | func_id` 组成。
   - 在 `slot[90] sa_aed.bin`（6 核，`func_id = 0x003e`）与 `slot[91] sa_udrt.bin`（1 核，`0x003f`）之后，登记有 **`slot[92] sa_bed.bin`（6 核，`func_id = 0x0044`，Bird Eye Detection）**。
   - 核查证实无任何零售版 CXD90045 相机随附 `sa_bed.bin`，ZV-E10 `av-cam.bin` 也无 `BedDrv` 代码残留；但 `slot[92]` 标注的 6 核规格侧面证实 CXD90045 算力足以运行鸟眼网络——在三代机上复现鸟眼识别的可行路线仍是复用现成 `slot[90] sa_aed.bin` + `AedDrv` 通路重训定点权重（A7R3A 为 `0x0C` 版，ZV-E10 / A6400 为 `0x0E` 版 `1,075,588 B`，需对齐 overlay 权重偏移）。

---

## 4. `0x3442`（`B4`）16-bit 标量 RISC 指令集与 ABI

### 4.1 寄存器约定（ABI）`[实证/静态]`

`B4` 标量控制核采用 **小端序 16 位定长指令集**，编程模型与 Renesas SuperH（SH-2）相近，所有目的寄存器 `Rd` 统一编码在 `bits[3:0]`：

- **通用寄存器（32-bit × 16）**：`R0`（返回值/临时）、`R1..R3`（Caller-saved 临时）、`R4..R7`（前 4 个入参）、`R8..R14`（Callee-saved 局部变量）、`R15`（满递减栈指针 `SP`）。
- **专用寄存器**：`LR`（返回地址）、`FR`（1-bit 条件标志位）。
- **硬件浮点与无延迟槽**：原生支持单精度浮点四则运算与整浮互转（`0x34..0x39`）；分支与返回指令无硬件延迟槽（已与 `ma1co/SA-DSP` `dsp.slaspec` 逐条交叉印证）。

### 4.2 指令编码总表（100% 闭合）`[实证/静态]`

| 十六进制模板 | 助记符 | 精确语义 |
| :---: | --- | --- |
| `0000` / `0001` / `0002` | `nop` / `cfr` / `sfr` | 空操作 / 清标志 `FR=0` / 置标志 `FR=1` |
| `0003` / `0004` | `ret` / `wfi` | 子程序返回 `PC = LR` / 核心休眠等待外部复位 |
| `00a{d}` / `00b{d}` | `b r{d}` / `bl r{d}` | 寄存器间接跳转 / 子程序调用（`LR = PC+2; PC = Rd`） |
| `00c{d}` / `00d{d}` | `ldr lr,[r{d}],#4` / `str lr,[r{d},#-4]!` | `LR` 出栈（`00cf`） / `LR` 压栈（`00df`） |
| `01..09{s}{d}` | `ldrsb` / `ldrb` / `ldrh` | 字节/有符号字节/半字读取（`[Rs]`、`[Rs,R0]`、`[Rs],#1/2`） |
| `0a..0c{s}{d}` | `ldr r{d},[r{s}]` / `[r{s},r0]` / `[r{s}],#4` | 32 位间接/变址/后自增读取（`0cf8..0cfe` = `pop r8..r14`） |
| `0d..14{s}{d}` | `strb` / `strh` | 字节/半字写入（`[Rd]`、`[Rd,R0]`、`[Rd],#1/2`、`[Rd,#-1/-2]!`） |
| `15..18{s}{d}` | `str r{s},[r{d}]` / `[r{d},r0]` / `,#4` / `#-4!` | 32 位间接/变址/后自增/前自减写入（`188f..18ef` = `push r8..r14`） |
| `19..1d{s}{d}` | `sxtb/sxth/mov/uxtb/uxth` | 符号/零扩展与寄存器拷贝（`1b{s}{d}` = `mov Rd, Rs`） |
| `1e..22{s}{d}` | `add/adcs/sub/sbcs/mul` | 32 位整数加、带进位加、减、带借位减、乘法 |
| `23..2b{s}{d}` | `and/orr/mvn/eor/neg/ngcs/lsl/lsr/asr` | 按位逻辑运算与寄存器移位 |
| `2e..33{s}{d}` | `cmp.eq/geu/ges/gtu/gts/nand` | 6 种整数比较置 `FR`（`33` = `(Rd & Rs) == 0`） |
| `34..39{s}{d}` | `fadd/fsub/fmul/fdiv/ftosi/fsito` | 硬件单精度浮点四则运算与整浮互转 |
| `4{ii}{d}` / `5{ii}{d}` | `ldrh` / `ldr r{d},[pc,#imm]` | PC 相对半字 / 32 位常量池读取（`5`: `((PC & ~3) + 4) + ii*4`） |
| `6{i}{s}{d}` / `7{i}{s}{d}` | `ldr` / `str` `[r,#i*4]` | 带 4 位字偏移（`0..60 B`）结构体 32 位读写 |
| `8{ii}{d}` / `9{ii}{d}` / `a{ii}{d}` | `cmp.eq` / `mov` / `add r{d},#imm8s` | 8 位有符号立即数比较、赋值、加法 |
| `b{iii}` / `c{iii}` / `d{iii}` | `b` / `bfs` / `bfc pc+4+sext12*2` | 12 位相对无条件跳转 / `FR==1` 跳转 / `FR==0` 跳转 |
| `f0..f5` (`op7=0x78..7a`) | `lsl` / `lsr` / `asr r{d},#imm5` | 5 位立即数移位（`0..31` bits） |

---

## 5. 双向 MMIO 桥接表与 `sa_mle_v5.bin` 13 项错误码

### 5.1 DSP 内部 `0x048xxx` ↔ ARM 主控 `0xF34Cxxxx` 寄存器桥接 `[实证/静态 + 实证/真机]`

| DSP 内部 MMIO 地址 | 语料命中率 | ARM 主控侧对应偏移 (`Base + off`) | 双向硬件功能 |
| :---: | :---: | :---: | --- |
| `0x00048170` | 42/46 | `+0x110` (`SA_MBOX_A` 入站) | **Host → SA Mailbox A**：读取 ARM 传入的参数结构体物理地址 |
| `0x000481d0` | 15/46 | 实时流硬件 SFR / Mailbox | **`sfr_mode == 1`（LiveView）专用入参寄存器**：硬件取景管线直喂帧地址与尺寸 |
| `0x00048188` | 20/46 | `+0x120` (`mbox_out_a[0]` 出站) | **SA → Host Mailbox A**：DSP 写入返回状态或 `0xeeee0001..000d` 错误码 |
| `0x00048030` / `0x00048258` | 46/46 | `+0x104` (`factor[0]` 中断因子) | **SA → Host 完成/错误中断触发**：正常写 `0x01`，参数错写 `0x04`，硬件异常或上 `0x20` |
| `0x00049804` | 46/46 | （片上内部状态） | **PE / 片上 DMA 忙标志**：主核触发完成中断前必轮询 `while (*(0x49804) != 0);` |
| `0x00048020` | 46/46 | （片上总线同步） | 写缓冲排空 / AXI 总线栅栏 |
| `0x00048208` | 46/46 | `+0x004` (`SA_GO` 内部清零) | **核心运行状态清零位**：主核与从核在执行 `0x0004` (`wfi`) 前均向其写 `0` |
| `0x00048174` / `0x00049c00` | 42/46 | （片上错误状态） | 片上 DMA / 硬件错误检测位：非零时向中断因子或上 `0x20` |
| `0x00049d00` / `0x00049e00` | 46/46 | （片上加载 DMA） | 引导头专用的片上代码 / `PE_VLIW3` 代码本搬运 DMA 控制器 |

### 5.2 `sa_mle_v5.bin`（双重曝光）全部 13 个硬件报错码等价逻辑 `[实证/静态 + 实证/真机]`

主控代码 `0x03b6..0x0546` 将 `MleSAParam` 拷入片上 SRAM `0x9800` 后逐项校验，失败则向 `0x00048188` 写入错误码并返回 `R0 = 2`（触发 ARM `int_fact = 0x04`）：

| 错误码 | 常量池地址 | 触发地址 | 精确触发条件（等价 C 逻辑） | 真机验证 |
| :---: | :---: | :---: | --- | --- |
| `0xeeee0001` | `+0x0550` | `0x0408` | `input0_axi_addr` 转换失败或 `<= 7` | — |
| `0xeeee0002` | `+0x055c` | `0x045e` | `input1_axi_addr <= 7` | — |
| **`0xeeee0003`** | `+0x0560` | `0x0478` | `weight_mean_flag != 0` 时，`map_axi_addr` 为空/无效 | ZV-E10 实机复现（`map=0`） |
| `0xeeee0004` | `+0x0564` | `0x048e` | `blend_mode > 7` | — |
| `0xeeee0005` | `+0x0568` | `0x04a4` | `blend_mode == 6`（`WEIGHT_MEAN`）时权重模式参数不匹配 | — |
| `0xeeee0006` | `+0x056c` | `0x04b6` | `width <= 7`（不满足 8 像素向量对齐粒度） | — |
| `0xeeee0007` | `+0x0570` | `0x04c8` | `(height & 1) != 0`（图像高度为奇数） | — |
| `0xeeee0008` | `+0x0574` | `0x04dc` | `input0_stride <= 3` | — |
| `0xeeee0009` | `+0x0578` | `0x04ee` | `input1_stride <= 3` | — |
| `0xeeee000a` | `+0x057c` | `0x04fe` | `output_stride <= 3` | — |
| **`0xeeee000b`** | `+0x0580` | `0x050c` | `input0_stride < width`（含填 `0` 的情形） | ZV-E10 实机复现（`stride=0`） |
| `0xeeee000c` | `+0x0584` | `0x051c` | `input1_stride < width` | — |
| `0xeeee000d` | `+0x0588` | `0x052c` | `output_stride < width` | — |

---

## 6. 192-bit `PE_VLIW3` 并行向量引擎位域与微序列器

### 6.1 覆盖率与 128 拍（3 KB）物理 IRAM 上限 `[实证/静态]`

以 `Unit 0` 硬件空闲码 `dc3ee1f7_1f70fb87` 扫描全部 46 个 `B4` 模块证实：
- **38 / 46 个 `B4` 模块（除纯标量模块外 100%）** 均采用同一套 **3×64-bit SoA（Structure-of-Arrays）** 向量微码：`Bank 0 (Unit 0, 8N B)` + `Bank 1 (Unit 1, 8N B)` + `Bank 2 (Unit 2, 8N B)`。
- 所有模块单次装入 `0x04000000..0x04005000`（`PE0..PE5`）的代码本均满足 $N \le 128$ 拍（最大 128 拍 = `3,072 B`），证实单核 PE 指令 RAM 物理容量精确为 **3 KB（128 × 192 bit）**。

### 6.2 Unit 2（15 路 Crossbar Mux + 4-bit 微序列器）位域结构 `[实证/静态]`

```text
Unit 2 (64-bit):
┌───────────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┬──────┐
│ bits 63:60│ 59:56│ 55:52│ 51:48│ 47:44│ 43:40│ 39:36│ 35:32│ 31:28│ 27:24│ 23:20│ 19:16│ 15:12│ 11:8 │  7:4 │  3:0 │
│  SeqOp(4b)│Mux14 │Mux13 │Mux12 │Mux11 │Mux10 │ Mux9 │ Mux8 │ Mux7 │ Mux6 │ Mux5 │ Mux4 │ Mux3 │ Mux2 │ Mux1 │ Mux0 │
└───────────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┴──────┘
  复位 = 0x8  └──────────────────── 15 路独立的 4-bit 交叉开关选择器 (0xF = 断开/不写, 0x0..0xD = 选通数据源) ───────────────────┘
  单步 = 0xB
  返回 = 0x9 (触发后经 2~4 拍流水线排空延迟即结束当前子核)
```

- **低 60 位（`Mux0..Mux14`）**：75%~94% 周期为 `0xF`（断开/不写）；激活时仅取 `0x0..0xD`（从不出现 `0xE`），对应 15 个目标功能端口从上游运算输出中选通数据的硬件 Crossbar。
- **高 4 位（`SeqOp`）**：`0x8` 仅出现在 Cycle 0 复位拍（`ffffffff_8fffffff`）；`0xB` 为常规流水线步进（占 94.3% 活跃拍）；`0x9` 为带 2~4 拍流水线排空延迟槽的子核返回触发位（`PE_RET`）。例如在 120 拍的 `sa_mle_v5.bin` 中，`0x9` 精确出现在 `t = 11, 22, 35, 48, 61, 68, 81, 95, 115`，标量核按 `blend_mode (0..6)` 将 PE 起始 PC 指向不同偏移，运行至对应的 `SeqOp == 0x9` 即自动停机。

---

## 7. 逆向覆盖度版图与离线解析工具

### 7.1 量化逆向进度

| 研究子层 | 掌握度 | 已闭环核心证据 | 剩余边界 `[未闭环]` |
| --- | :---: | --- | --- |
| 容器与加载层（`SABIN v5` + `B4` 头 + DMA 段表） | **98%** | 无签名校验、内存直传 `'Q'` 模式、Format A/B 段表与 `+0x400` 偏移规律 | 极少数多子镜像特殊标志位 |
| 全平台模块图谱（106 槽总表 + 跨机型对比） | **95%** | 47 机内模块 C++ 符号归属、ZV-E10 vs ZV-1M2 差异解密、`sa_bed.bin` 槽位核查 | `sa_gm` / `sa_iro` 在新机固件中的具体调用点 |
| 内外硬件寄存器桥接（ARM `0xF34x` ↔ DSP `0x048x`） | **90%** | Inbound/Outbound Mailbox A、中断因子、忙轮询 `0x49804`、`sfr_mode` 寄存器 | Source B/C 辅助邮箱通道的业务消费者 |
| `0x3442` 16-bit 标量核指令集（Scalar RISC ISA） | **100%** | 独立差分破译并与 `ma1co/SA-DSP` 交叉印证闭合（含硬件单精度浮点） | 已闭合 |
| 192-bit `PE_VLIW3` 并行像素引擎 | **55%** | 3 KB / 128 拍 IRAM 上限、3×64-bit SoA、Unit 2（15×4b Crossbar + 4b `SeqOp`） | Unit 0（ALU/MAC）与 Unit 1（AGU）逐位真值表 |
| `0x3453`（`S4`）音视频熵编码核 | **10%** | 容器拆解、固定 `core_mask = 0x02`、与 `B4` 双子镜像配合关系 | `S4` 内部专用指令集 |

### 7.2 配套离线解析工具：`tools/sa_dsp_inspect.py`

本仓库附带了零依赖的纯 Python 3 静态分析工具 [tools/sa_dsp_inspect.py](../tools/sa_dsp_inspect.py)（不含任何固件二进制），可用于解析用户自行提取的 `SABIN v5` 或裸 `B4` 微码：

```bash
# 查看容器头部、DMA 段表、MMIO 桥接命中与 PE_VLIW3 代码本概览
python3 -B tools/sa_dsp_inspect.py /path/to/sa_module.bin --segments --vliw3

# 反汇编主标量核指定区间（自动解析 PC 相对常量池并标注 0x048xxx MMIO）
python3 -B tools/sa_dsp_inspect.py /path/to/sa_module.bin --disasm --start 0x03a8 --end 0x0424

# 输出结构化 JSON 供脚本批处理
python3 -B tools/sa_dsp_inspect.py /path/to/sa_module.bin --json
```

### 7.3 工程落地参考

- **跨代整包微码调用**：本仓库的 [de24_engine.c](../src/fl4_kmod/de24_engine.c) 已在 ZV-E10 `SA6` 硬件上完整打通二代机 `sa_mle_v5.bin` 的 24MP 全像素硬件混合与全画幅比实时取景叠影。
- **同构 CNN 权重替换**：社区（`3D6P-awa` 等）基于 A7R3A `sa_aed.bin`（`0x0C` 版）保持 DSP 指令不变、重训 95 个定点张量实现鸟眼识别；移植至 ZV-E10 / A6400 需对应对齐 `0x0E` 版（`1,075,588 B`）容器偏移。
