# W/T 变焦拨杆与虚拟模式拨盘 — FW 2.03 分阶段真机安全验证与回退方案（方案 B）

> [!NOTE]
> **阶段 11**　FW 2.03 常规拨盘版默认关闭诊断，机主反馈动画比之前明显流畅。日常安装请使用常规包，保留安装器的默认日志检查。
>
> **P3 更新**　阶段 8 将 W/T 合并为「拨杆功能」。机主确认四行菜单版本在一代 ZV-E10 固件 2.03 上工作正常。阶段 5–7 记录的是旧版六行菜单的实机结果。
>
> **实机验证状态（2026-12-16）**：本实验分支（`feat/zoom-lever-debug`）已在第一代 Sony ZV-E10 **固件 2.03**（`/version.txt` = `30110_06.2026060501`，`jiritsu` 后端）上完整通过 **阶段 0 → 阶段 1 → 阶段 2 → 阶段 3 → 阶段 4A → 阶段 4B → 阶段 4C** 全部实机验收。
> - 安装器已强制校验：含 `zvc_zoom_lever.bin` 或 `target_firmware == "2.03"` 的实验包在 FW 2.02 会话上会在**零写入前直接拒绝**。
> - 跨 OS 复验 `verify_repro_build.py --all` 与正式发版决策前，**保持 `prebuilt/`（稳定 9 件套）与 `main` 原样未改动**。
> - 架构说明、关键硬件约束、跨 OS 可复现构建与完整哈希锁定表见：[zoom-lever-handoff.md](zoom-lever-handoff.md)。

---

## 一、安全边界与真实风险声明

### 代码可证实的隔离边界
1. **不改写 `/usr` 只读固件分区**：部署仅写入 `/setting/zvc/` 与 `/etc/ld.so.preload`（沿用现有稳定版预加载入口，完整保留第三方预加载项如 `/setting/zvm/libzvm_preload.so`）。
2. **`libzvc_preload.so` 零 Sony 输入符号导出**：与稳定版 `v0.4.6` 一致，`.dynsym` 不导出任何 `snd_InfraInputEvent_to_InputServant` 或 `InputService::*` 符号。输入拦截通过 `zvc_boot.elf` 在 `im.elf` 冻结窗口内安装的字节门禁休眠跳板（`src/zoom_lever/zoom_lever_gates.S`）实现；这意味着 `zvc.disable`、`boot.guard`、`zoom_lever.disable`、默认关闭状态、FW 2.02 及非 `im.elf` 进程均 **100% 保持原厂输入路径**。
3. **浏览菜单不加载模块、不修改 `WidgetSystem`**：第 7 标签文案由宿主只读返回，不会绕过 `zoom_lever.guard` 或触发 `zvl_init()`。
4. **首期收敛高风险面**：
   - W/T 共用 **C4 单槽**（`ZVL_ENABLE_VSLOT_B = 0`，不触碰镜头实体 `Focus Hold`）。设置失败时提示「无法应用变焦拨杆设置」；
   - **虚拟模式拨盘默认仅在拍照（Still）模式下生效（`ZVL_DIAL_STILL_ONLY = 1`）**，选择虚拟模式拨盘后，W/T在视频与 S&Q 模式透传回原厂变焦；
   - **关闭全局 60 Hz 刷新率修改**（`ZVL_ENABLE_WS_60HZ = 0`，保持 30 Hz 原厂节拍）；
   - 5 个 `libObj.so` 精灵脏标辅助函数（`SPR[0..4]`）均锁定 FW 2.03 实机捕获的完整 16B/10B 机器码签名后启用（`ZVL_ENABLE_UNEXPORTED_SPRITE = 1`）。
5. **BIONZ X 硬件浮点约束（VFPv3-D16）**：ZV-E10 的 BIONZ X CPU 仅实现 **VFPv3-D16**（仅有 `d0..d15`，无 `d16..d31` 及 NEON）。`src/zoom_lever/build_zoom_lever.py` 已强制使用 `-mfpu=vfpv3-d16`，并在构建期通过 `objdump -d` 正则门禁自动拦截任何 `d16..d31` / `q0..q15` 指令，防止运行时触发 `SIGILL` 重启。

### 明确不作无证据承诺的风险点
- **不能保证“零 NVRAM 写入”或“拔电池必然复原”**：本模块代码不显式调用 `Backup_sync_subsystem`，但原厂系统正常关机或其他模块可能将内存中的 Backup 值同步至 NVRAM；曝光模式、`Shoot Mode`、PP 及 C4 快捷槽（`Backup_write`）均属于机身设置写入。实机验证中已对写前、写后、切回原厂与冷启动后的实际读回值完成核验。
- **不能假设崩溃后一定能进 USB 服务会话**：若异常导致无法切入大容量存储或 `im.elf` 反复崩溃，软件停用标记可能无法写入，最终硬件恢复兜底依赖阶段 0 的完整 eMMC 备份（用户区 + B0/B1）与 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) 恢复流程。
- **`jiritsu` 64 KiB 输出上限运维提示**：使用 `zv-e10-toolkit` 的 `jiritsu` 后端只读备份相机文件时，单条 shell 命令输出不得超过 `65,536 B`（否则 `base64` 大于 ~32 KiB 的文件会触发协议响应超限）。需按 24 KiB 分块 `dd | busybox base64` 读取，详见 [jiritsu-64k-output-limit.md](jiritsu-64k-output-limit.md)。

---

## 二、构建档位说明（全部 6 档均纳入 `verify_repro_build.py --all` 锁定）

| 构建命令 | 输出目录（`src/zvc_boot/build/lcd-ui-icons-release/...`） | `libzvc_preload.so` 尺寸与传输 | 用途与实机状态 |
| --- | --- | --- | --- |
| `python3 -B tools/build_release.py` | `manual-install/`（9 件） | `60,412 B`（余量 `5,124 B`） | 源码稳定版基线（FW 2.02 & 2.03），按本次构建清单核验 |
| `python3 -B tools/build_release.py --zoom-probe` | `zoom-probe-203/manual-install/`（10 件） | `64,144 B`（余量 `1,392 B`） | **阶段 1 只读探针**（零输入 Hook、零写入）— 基线实机通过 |
| `python3 -B tools/build_release.py --zoom-passthrough` | `zoom-passthrough-203/manual-install/`（10 件） | `64,296 B`（余量 `1,240 B`） | **阶段 2 仅转发计数**（字节门禁跳板、零消费、零写入）— 基线实机通过 |
| `python3 -B tools/build_release.py --zoom-dial-dryrun` | `zoom-dial-dryrun-203/manual-install/`（10 件） | `64,296 B`（余量 `1,240 B`） | **阶段 3 仅拨盘显示演练**（30 Hz 渲染、零机身写入）— 基线实机通过 |
| `python3 -B tools/build_release.py --experimental-zoom-lever` | `zoom-lever-203/manual-install/`（10 件） | `64,664 B`（余量 `872 B`） | **正式实验版**（单槽 C4、拍照专用虚拟拨盘、独立旋转与确认速度）— P3 实机通过 |
| `python3 -B tools/build_release.py --experimental-zoom-lever --flight-diag` | `zoom-lever-203/flight-diag/manual-install/`（10 件） | `68,360 B`（自动分块上传） | 带 `flight.log` / `crash.log` / `zoom_diag.log` 诊断版 |

---

## 三、分阶段隔离验证流程与实机验收记录（FW 2.03）

### 阶段 0：离线验证与只读基线核对 — **PASS**
1. 主机配置 xPack GNU Arm Embedded GCC `15.2.1-1.1`（`ZVC_ARM_TOOLCHAIN`），通过 `verify_repro_build.py --all`、宿主 C 单测（9/9）、`tools/test_install.py`（20/20）与 `test_zoom_gates_offline.py`。
2. 核对单一授权 FW 2.03 `jiritsu` 会话（`ready`、`write_mode: true`、`/version.txt` = `30110_06.2026060501`）。
3. 核对同机双遍校验通过的完整 eMMC 备份（`nflasha`、`nflashaB0`、`nflashaB1`，16 分区 0 差异）与 WBI 失效状态。
4. 只读备份相机 `/etc/ld.so.preload` 与 `/setting/zvc/` 全部 26 个文件并核对 MD5，留存 `tools/diagnose.py` 基线。

### 阶段 1：纯只读能力探针（`--zoom-probe`） — **实机 PASS**
- **实机拉回结果**（`zoom_probe.log`）：
  - 全部 8 个输入符号 `INP[0..7]` 均定位在 `libObj.so`，捕获完整偏移与前 16B 机器码；
  - `WidgetBase::onAnimate` 定位在 `libObj.so + 0x62C8AB`；
  - 5 个精灵辅助函数 `SPR[0..4]` 均在 `libObj.so` 捕获完整 16B/10B 机器码；
  - `CAM exp=1 auto=1 pp=1`、`C4 still_rc=1 val=0x3B / movie_rc=1 val=0xA2`（实测发现 FW 2.03 `Backup_read` 成功返回值为字节数 `1` 而非 `0`，已据此修正 `zl_input.c` 回滚校验判断为 `>= 0`）；
  - `GUARD_CLEARED=00000001`，所有按键与原有功能 100% 正常。

### 阶段 2：仅输入透传转发（`--zoom-passthrough`） — **实机 PASS**
- **落地实现**：基于阶段 1 数据编写 `src/zoom_lever/zoom_lever_gates.S`（404 B Thumb-2 休眠门控 + 8 个原序言 thunk + 11 字常量池，由 `zvc_boot.elf` 装入 `viewUnified2.so` 代码洞 `lv_base + 0x1300`，支持 `4k` 8B 与 `4k+2` 10B 跳板，异常全量回滚）。
- **实机验收结果**（`zoom_stage2.log`）：
  - `zoom lever gates installed dormant`，实测记录 **2,623 次转发调用**（`SND=743`、`callback_convert=218`、`callback_direct_nu=504`、`CREATE=1158`）；
  - 全按键（W/T、快门、录像、MENU、Fn、回放、电源开关）零丢键、零重复、零延迟，`GUARD_CLEARED=1`。

### 阶段 3：仅虚拟拨盘显示演练（`--zoom-dial-dryrun`） — **实机 PASS**
- **实机定位并解决的 3 个关键问题**：
  1. **BIONZ X VFPv3-D16 `SIGILL` 重启**：初始 `-mfpu=vfpv3` 在 `zvl_dial_layout()` 中生成了 `d16..d22` 指令导致拨动 W/T 立即黑屏重启。改为 `-mfpu=vfpv3-d16` 并在 `build_zoom_lever.py` 增加 `objdump -d` 自动门禁后彻底消除。
  2. **画布步幅（pitch）与精灵脏标**：当 `GRM_bitmapGetRowPixelCount` 返回有效值时直接使用，移除 `detect_bmp_pitch` 的盲目虚表解引用；`SPR[0..4]` 全部升级为阶段 1 实测完整签名并开启 `ZVL_ENABLE_UNEXPORTED_SPRITE = 1`。
  3. **电源开关 OFF→ON 休眠唤醒恢复**：实测确认 ZV-E10 拨动电源开关为 Suspend-to-RAM（`im.elf` 常驻不重启），原先一次性锁死标志 `power_off_seen` 会导致唤醒后永久回退原厂。改为非锁死的 `1000 ms` 静默窗口 `power_quiet_until_ms`（`ZVL_POWER_QUIET_MS = 1000`）并重置按住状态，休眠关机零干扰、唤醒后立即可用。
- **实机验收结果**（`zoom_stage3.log`）：
  - `TICKER ready=1 slot=0x20 frames=114 guard_cleared=1`；
  - `CANVAS ready=1 pitch=1280 res_id=01000543 spr_mask=0x1f`；
  - `LIVE exp_ok=1 raw=2 cat=1 pp=0 sh=0x10`，`blits=526`，`dry_raw=13`，机身设置 0 写入，拨盘位置/动画/透明度/休眠唤醒均符合预期。

### 阶段 4：受控机身写入（`--experimental-zoom-lever`） — **4A / 4B / 4C 全部实机 PASS**
- **安装命令**（保留机内已有 24 项滤镜包与配置）：
  ```powershell
  python -B tools/install.py `
    --session-dir "<你的 session-dir>" `
    --toolkit-client "<你的 toolkit-client>" `
    --python "<你的 toolkit python>" `
    --payload-dir "src/zvc_boot/build/lcd-ui-icons-release/zoom-lever-203/manual-install" `
    --no-seed-packs
  ```
- **4A（C4 单槽快捷键与菜单交互）— PASS**：
  - 第 7 标签「变焦拨杆」菜单、C4 单槽放大对焦、回放透传、创意风格联动 LUT、电源开关休眠唤醒、切回原厂全部通过；
  - 单槽保护拒绝第二不同快捷键时，弹出专用提示 `ZVC_TXT_ZOOM_FAILED`（「无法应用变焦拨杆设置(仅支持单快捷键)」）；
  - 事务恢复核验：切回拨盘/原厂后实读 `/setting/zvc/zoom_lever.cfg`，确认 `bk_orig = [0x3B, 0xA2]`、`bk_written_mask = 0x00`、`bk_applied = 0`。
- **4B（虚拟模式拨盘写入与策略定型）— PASS**：
  - 静态 `P/A/S/M`、预设 `1/2/3`（`M + PP OFF/7/8`）、静态 `AUTO` 进出、轻碰不写、MENU/快门取消不写、外部切模式保留、休眠唤醒与拔电池冷启动持久性全部通过；
  - 实机观察到视频模式下叠加层动画较卡顿且视频拍摄优先需要原生变焦，定型采用 **`ZVL_DIAL_STILL_ONLY = 1`**：拍照（Still）模式启用虚拟模式拨盘，**视频与 S&Q 模式 W/T 直接透传原生变焦**（已实机二次刷写复测通过）。
- **4C（L1 应急停用与恢复验收）— PASS**：
  - 写入 `/setting/zvc/zoom_lever.disable` 并拔电池冷启动：拍照模式 W/T **100% 退回原厂变焦**，原有自定义 LUT、屏幕校色、触控菜单与第 7 标签均正常；
  - 删除 `/setting/zvc/zoom_lever.disable` 并冷启动：虚拟模式拨盘完整恢复；机内阶段 1–3 遗留日志已清理，`/etc/ld.so.preload` 完整保留 `/setting/zvc/libzvc_preload.so` 与 `/setting/zvm/libzvm_preload.so`。
- **二期可选（未纳入首轮）**：`Focus Hold` 双槽（`ZVL_ENABLE_VSLOT_B`）与全局 60 Hz 节拍（`ZVL_ENABLE_WS_60HZ`）保持默认关闭，后续视需求独立评估。

---

### 阶段 5：P0 禁用拨杆与确认速度（核心功能实机通过）

机主确认启动正常、禁用和确认速度有效、重启后运行正常。安装前后 35 个文件中仅三个组件变化。下表保留专项覆盖范围，未单独反馈的场景不视为通过。

Windows 离线记录：宿主 12 组、安装器 20 项、FW 2.03 跳板 8 处通过。六档各两次干净构建一致，稳定版哈希未变。实机使用 `zoom-lever-203` 正式实验包，按阶段 0 重新核对授权会话、同机备份和机内现状，额外备份 `zoom_lever.cfg`，按阶段 4 安装、回读、关闭会话后冷启动。不要用强制拨盘中档的阶段 3 包验收设置。

| 项目 | 验收方法与预期 | 结果 |
| --- | --- | --- |
| 升级 | 原 W/T、方向和滤镜不变，禁用关、确认中。检查中英文标签及触摸、按键操作 | 未逐项确认 |
| 总禁用 | 双端原厂和双端拨盘各测试一次。开启后拍照、视频待机与录制、S&Q、回放均不响应 W/T，快门、MENU、录像、电源正常 | 禁用正常，场景未逐项确认 |
| 恢复 | 关闭总禁用后各方向恢复。单端快捷键在开关前后保持映射，双端拨盘在视频与 S&Q 恢复原厂变焦 | 未逐项确认 |
| 确认速度 | 拍照 P 档拨至 A，分别记录松手至提交的时间，快约 300、中约 600、慢约 900 ms，另计帧间隔与机身响应。旋转速度不变 | 功能正常，未计时 |
| 中断 | 慢档等待中再拨重计时，OK 提前确认，MENU 或半按快门取消。检查快档吸附及 iAuto 进出 | 未逐项确认 |
| 持久化 | 禁用开、确认慢，冷启动后检查两项和原映射，再关闭禁用复验。检查 LUT、触控和正常回放 | 重启正常，未逐项确认 |

出现误切模式、卡键、重启或校验异常时停止后续测试，记录档位、场景和操作顺序，按下节处理。

### 阶段 6：P1 旋转速度与六行菜单（实机通过）

2026-12-17，第一代 ZV-E10 在 FW 2.03 上由 P0 升级至 P1。机主冷启动测试后反馈全部功能正常。以下转速和等待时间为设计值，未记录逐帧计时。

- 使用 `zoom-lever-203` 十件套，`manifest.json` 的 SHA-256 为 `49525e6cdd73b6ba3278c7033e570a15586f3c43d3cd85ce92750163bf75293f`。
- 升级前后核对 35 个文件，仅 `zvc_boot.elf`、`libzvc_preload.so` 和 `zvc_zoom_lever.bin` 发生变化。三个正式文件匹配本地 P1 包，机内回退副本匹配 P0。配置、滤镜包、微调及预加载文件的 MD5 保持不变。
- 正常关闭唯一的 `jiritsu` 会话，确认 `state=closed`、`loader_files_removed=true`、`service_returned=true` 后再进行实机测试。

Windows 离线验证通过。宿主 13 组覆盖三档双向转动、多圈、显示吸附和九种速度组合。另核验 35 对双语文案、安装器 20 项和 8 处跳板。六档各两次干净构建一致。

复测时按阶段 5 的检查和升级流程保留当前配置、组件和滤镜。完成回读、正常关闭会话并冷启动后执行以下测试。

1. 确认禁用开关、W/T、方向和确认速度沿用 P0，旋转速度默认中。检查中英文菜单及第六行的触摸、方向键操作。
2. 关闭总禁用，双端选模式拨盘，在拍照 P 档固定确认中。持续向 T 拨动，观察转一周用时约为中 4 秒、快 3 秒、慢 6 秒。用 MENU 取消，向 W 重复，试反转方向和跨圈松手。
3. 快转慢确认、慢转快确认各一次。检查吸附以最后可见帧为准、OK 提交、MENU 和半按快门取消。检查视频和 S&Q 原厂透传及总禁用优先级。
4. 设定两个不同的非默认档位，关机重启验证持久化，并检查 LUT、回放和正常拍摄。记录异常发生前的档位及动作。

### 阶段 7：P2 预设 PP 恢复（实机通过）

宿主模拟共 16 组通过，新增覆盖 PP OFF 至 PP10、预设连切、同曝光 M 档、手动改 PP、恢复被拒、延迟回读、菜单中断、取消及拍摄类别切换。Windows 六档双次构建一致，安装器 20 项和跳板 8 处通过。详见[交接文档第 4.3 节](zoom-lever-handoff.md)。

从 P1 升级至 P2 后，回读核对的 24 个文件中仅 `zvc_zoom_lever.bin` 发生变化。正式文件与 P2 测试包一致，回退副本与 P1 原文件一致。机主确认以下七项实机检查均符合预期。

| 切换路径 | 最终 PP |
| --- | --- |
| A（OFF）→ 2 → A | OFF |
| P（OFF）→ 2 → 3 → S | OFF |
| A（PP6）→ 3 → A | PP6 |
| M（PP6）→ 3 → 1 → M | PP6 |
| 2 → 手动改为 PP4 → A | PP4 |
| A（OFF）→ 3 → AUTO → P | OFF |
| A（PP6）→ S → M | PP6 |

#### 复测步骤

按阶段 5 的备份、安装、回读和冷启动流程升级。记下原有 PP，将「拨杆功能」设为虚拟模式拨盘。每步等模式生效后在机身菜单检查 PP 编号，测试结束后还原拍摄设置。

1. A 档设 PP OFF，依次选 2、3、P，预期 PP7 → PP8 → OFF。分别切回 A、S 复测。
2. M 档设 PP6，依次选 3、1、M，预期 PP8 → OFF → PP6。再在普通档间切换，确认 PP6 保留。
3. 进入 2 后手动改为 PP4，切到 A，确认保留 PP4。另测进入 3 后只打开菜单再返回，未改 PP 时应仍能恢复。
4. 从 3 经 AUTO 回到 P，记录各步 PP。回 P 后若仍为预设 PP，应恢复原值；若机身已改为其他值，插件保留该值。
5. 在预设档滚动至普通档后按 MENU 或半按快门取消，确认未提前恢复。检查录像、S&Q 不触发恢复。

### 阶段 8：P3 统一拨杆功能（实机通过）

一代 ZV-E10 固件 2.03 从 P2 升级至 P3，机主反馈工作正常。升级前 W/T 均为虚拟模式拨盘，转向默认、旋转慢、确认中。旧版分向映射的兼容性由宿主测试覆盖，本次实机未使用分向配置。

- 测试包 `zoom-lever-203` 的 `manifest.json` SHA-256 为 `d4baf5499a24bcda47a17525eab9e4080aff6d96dfd904756d1f6822c9473e99`。
- 升级前后核对 24 个文件的 MD5，仅 `zvc_boot.elf` 和 `libzvc_preload.so` 发生变化。两份正式文件与 P3 包匹配，回退副本与 P2 原文件匹配。拨杆配置、滤镜、微调及预加载配置保持不变。
- `jiritsu` 会话正常关闭，已确认临时加载文件清理完毕且服务已返回。

Windows 离线验证已通过 17 组宿主测试、20 项安装器测试、8 处跳板和菜单双语文案检查。六档各两次干净构建一致，稳定版哈希未变。

#### 复测步骤

沿用阶段 5 的备份、安装、回读和冷启动流程。保留升级前的 `zoom_lever.cfg`，尤其是原来两端映射不同的配置。

1. 检查四行菜单及触摸、按键操作。旧总禁用应显示禁用；旧分向设置应继续生效，取消选择不改变原映射。
2. 进入「拨杆功能」检查 19 个选项、四页翻页和当前选项星标。选 ISO 后分别拨 W/T，均应触发 ISO。再直接改为放大对焦，检查两端都生效。
3. 选择「禁用变焦拨杆」检查拍照、视频及回放。选择原厂变焦，检查两端和回放放大缩小恢复正常。
4. 选择虚拟模式拨盘，复验拨盘转向、两项速度设置的独立性和阶段 7 的 PP 恢复。重启后核对选中功能与三项拨盘设置。

### 阶段 9–11：动画稳定性与无日志版实机反馈

本轮在一代 ZV-E10 固件 2.03 上保持原厂 UI 节拍，未启用全局 60 Hz。阶段 9 将初始化提前到拍照待机空闲期，缓存静态盘面并局部重绘。阶段 10 移除按键线程的同步日志，按回调记录各段耗时。

阶段 10 的 6 组实机记录中，第三组只采到前 112 个可见回调。样本内共 277 个连续持拨提交间隔，25 个超过 50 ms，其中 18 个紧接着出现不足 15 ms 的提交。最长间隔 136.265 ms，当次回调耗时 4.208 ms。回调之间的耗时仍需进一步定位。

阶段 11 合并过密的回调并平滑角度步长。按阶段 10 的回调时间和耗时离线回放，短于 15 ms 的间隔从 69 次降至 4 次，超过 50 ms 的从 25 次增至 39 次，超过 80 ms 的仍为 14 次。合并会拉长部分提交间隔。回放没有模拟减少绘制对机身负载的影响。

**实机结果**　普通旋转和确认速度下，机主反馈阶段 11 比之前明显流畅。部署的是常规无日志模块，大小 28,882 B，暂存与正式回读 MD5 均为 `1a6926aff86df50c4e0b4573c7226056`。上面的帧间隔统计来自回放，阶段 11 常规版没有采集逐帧数据。

**分发**　日常安装使用默认稳定版，或选用 `zoom-lever-203/manual-install/` 常规拨盘包。探针、转发计数、显示演练及计时包仅供开发者使用，安装时必须显式指定 `--allow-diagnostics`。常规构建不会清除此前已生成的日志。

## 四、异常分级与回退原则

- **严禁事项**：切勿在 USB 会话中停止或杀掉 `im.elf`；写入/回读结果不明时保持供电与 USB 连接，先只读核对；插拔 USB 或开关机前必须先确认 `jiritsu` 会话正常关闭且 `state.json` 中 `loader_files_removed=true`、`service_returned=true`。
- **L1（模块内部异常，相机可正常连接 `jiritsu`）**：
  1. 先用 `tools/diagnose.py` 获取只读报告。仅在有诊断日志时另存 `/setting/zvc/zoom_diag.log`、`flight.log`、`crash.log`；
  2. 仅停用拨杆模块（保留 LUT/校色/触控，已在 4C 实机验证）：
     ```sh
     : > /setting/zvc/zoom_lever.disable && sync
     ```
  3. 正常关闭会话后拔电池冷启动。
- **L2（怀疑预加载库或跳板异常，仍可连接 `jiritsu`）**：
  1. 先拉日志与文件清单；
  2. 用仓库稳定版 `prebuilt/`（9 件套）重跑 `tools/install.py --no-seed-packs` 回退；或运行 `tools/uninstall.py --remove-preload`（保留 `/etc/ld.so.preload` 第三方条目与用户滤镜数据，详见 [recovery.md](recovery.md)）；
  3. 若需清理残留实验文件，确认已备份后再手动删除 `/setting/zvc/zvc_zoom_lever.bin`、`zoom_lever.cfg`、`zoom_lever.guard`（重装稳定版不会主动删除，也不会加载它们）。
- **L3（无法开机或无法建立 USB 服务会话）**：停止反复拔插电池重试，保留阶段 0 的完整 eMMC 备份，按 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) 的硬件恢复流程处理。
