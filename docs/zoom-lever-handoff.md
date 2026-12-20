# W/T 变焦拨杆与虚拟模式拨盘 — 架构、可复现构建与部署说明

中文 | [English](zoom-lever-handoff.en.md)

> [!NOTE]
> 本文档面向本分支（`feat/zoom-lever-debug`）的日常部署与跨 OS 复现开发。所有参数、偏移、尺寸与哈希均以当前源码及 [tools/repro_hashes.json](../tools/repro_hashes.json) 为唯一事实来源。安全边界、分阶段实机验收历史与分级回退流程见[安全验证与回退方案](zoom-lever-debug-plan.md)。

---

## 一、概览与实机验证状态

本分支完整合入上游 **v0.4.8** 的全部功能（含 24 项动态色度 LUT、6 档屏幕校色、原厂菜单/Fn/回看触控，以及第 7 标签第 3 页 W/T 独立 58 项原厂快捷键），并在 FW 2.03 十件套构建中保留可选的 **虚拟模式拨盘（Virtual Mode Dial）**：

- **稳定版九件套**（FW 2.02 / 2.03）：仓库 `prebuilt/` 保持与上游 v0.4.8 一致；从源码默认构建的九件套支持第 7 标签第 3 页 W、T 独立设置（原厂变焦 / 仅拍摄禁用 / 58 项原厂快捷键），快捷键在主菜单与 Fn 内自动屏蔽，在单张回放与放大回放中自动透传。
- **FW 2.03 常规十件套**（`--experimental-zoom-lever`）：在第 3 页顶部新增「虚拟模式拨盘」开关。关闭时显示 W / T 两项独立设置；开启时显示拨盘方向、旋转速度、确认速度，由虚拟拨盘接管拍照模式 W/T，关闭后自动恢复已保存的两端快捷键。
- **实机验收状态（2026-12-20）**：合并版 FW 2.03 常规十件套（`manifest.json` SHA-256 `b3c84f3c...fa25a`）已在第一代 Sony ZV-E10（FW `2.03` / `30110_06.2026060501`）完成全新部署、10 文件 MD5 全量回读校验、冷启动激活及全功能实机测试（LUT、第 3 页下键修复、独立 W/T 快捷键、菜单/Fn 屏蔽、回放透传、触控独立开关、虚拟模式拨盘开关与切换、预设 PP 恢复、视频/S&Q 原厂透传、休眠唤醒与冷启动持久化均通过）。离线端同时通过 Windows xPack GCC 6 档双清复现校验、`tools/test_install.py`（24/24）与 `src/zoom_lever/test_zoom_gates_offline.py`。

---

## 二、使用方式、配置边界与迁移

### 2.1 两种工作模式（第 7 标签第 3 页「变焦拨杆」）

| 虚拟模式拨盘 | 菜单项 | W/T 输入行为 |
| --- | --- | --- |
| **关** | 变焦拨杆 W、变焦拨杆 T（各 60 项） | 原厂变焦、仅拍摄禁用，或 58 项原厂 `FuncEvent` 快捷功能（主菜单/Fn 内屏蔽，回放透传，按事件定义配对释放） |
| **开**（仅 FW 2.03 十件套） | 拨盘方向、旋转速度、确认速度 | 拍照模式由虚拟拨盘接管 W/T；视频与 S&Q 模式透传原厂变焦；关闭后立即恢复已保存的 W/T 快捷键 |

- 菜单生成见 [sd_update.c](../src/zvc_boot/sd_update.c)，58 项事件表与原厂多语言资源编号见 [menu_touch_loader.c](../src/zvc_boot/menu_touch_loader.c)，拨盘宿主加载器见 [zoom_lever_loader.c](../src/zvc_boot/zoom_lever_loader.c)。
- 菜单触控开关与 W/T 快捷键完全独立，关闭「菜单触控」不影响 W/T 快捷键或虚拟拨盘工作。

### 2.2 虚拟模式拨盘交互与安全门禁

- **生效范围（`ZVL_DIAL_STILL_ONLY = 1`）**：仅在**拍照（Still）模式**下响应 W/T 弹出虚拟拨盘；视频与 S&Q 模式直接透传原厂变焦，避免视频叠加层掉帧并保留电动变焦手感。
- **8 个档位**：`P` / `A` / `S` / `M` / `1`（`M + PP OFF`） / `2`（`M + PP7`） / `3`（`M + PP8`） / `AUTO`。
- **操作手感**：按住按所选旋转速度连续转动；松手按最后实际提交帧的位姿过半吸附（150–240 ms）；按确认速度自动提交（中 600 ms / 快 300 ms / 慢 900 ms，若处理末条松手事件时已过期则额外留出 300 ms）；`OK` 立即确认，`MENU` 取消，快门 `S1/S2` 取消候选并无条件放行拍摄。
- **硬性安全门禁**：
  - **未有效呈现绝不提交**：本次手势内仅当 `zvl_canvas_blit_tile()` 返回 `true` 并标记呈现后，才允许写入机身模式。
  - **未知模式绝不猜测**：当前曝光值既非 `P/A/S/M` 也非精确匹配的 `AUTO` 时，`zvl_dial_driver_read()` 直接返回 `false`，不弹盘、不回落为 `AUTO`。
  - **尊重外部状态变化**：提交前复读当前模式并与手势起始 `start_mode` 比对；若等待期间被机身或外部切换，立即取消并保留新模式。
  - **精准事件过滤与休眠唤醒**：`createEvent` 仅过滤精确 `(keycode, edge)`，电源与快门始终放行；电源键触发 `1000 ms` 非锁死静默窗口（`power_quiet_until_ms`），保证 Suspend-to-RAM 关机零干扰且唤醒即恢复。

### 2.3 退出预设时恢复原 PP（方案 C）

虚拟拨盘仅在拍照模式下追踪由拨盘切换预设引入的 PP 变化：首次确认进入 `1` / `2` / `3` 前记录当前 PP（含 `PP OFF`），预设回读成功后保留该原值；连续在预设间切换只更新当前预设，保留最初原值。

| 切换路径 | 预期 PP 结果 |
| --- | --- |
| `A（PP OFF）→ 2 → 3 → P` | 依次切换 `PP7`、`PP8`，回 `P` 后自动恢复 `PP OFF` |
| `M（PP6）→ 3 → 1 → M` | 依次切换 `PP8`、`PP OFF`，回 `M` 后恢复 `PP6`（即使曝光始终为 `M`） |
| `2（PP7）→ 手动改 PP4 → S` | 检测到手动改动，放弃旧记录并保留 `PP4` |
| `P → A → S → M` | 无待恢复记录，不触碰 PP |
| `3 → AUTO → A` | `AUTO` 下不写 PP，回 `A` 后核对当前 PP 再决定是否恢复 |

- **规则说明**：仅通过虚拟拨盘确认 `P/A/S/M` 且目标曝光回读成功后才触发检查；`MENU`/快门取消不触发；记录保存在运行内存中，不改配置文件，若在预设档直接断电则冷启动后无法追溯断电前原值。实现见 [zl_dial_driver.c](../src/zoom_lever/zl_dial_driver.c)。

### 2.4 配置文件与跨版本迁移

| 文件 | 格式与用途 |
| --- | --- |
| `/setting/zvc/zoom_keys.cfg` | 10 字节文本（`w=NN\nt=NN\n`，LF 结尾，编号 `00–59`），保存 W/T 独立快捷键 |
| `/setting/zvc/zoom_dial.cfg` | 32 字节二进制（魔数 `ZVLC` `0x434C565A`，v1，含 `bk_written_mask`、`bk_orig[4]`、`bk_applied[4]` 与 IEEE CRC32），保存虚拟拨盘开关、方向、速度及旧 C4 恢复日志 |
| `/setting/zvc/zoom_lever.cfg` | 历史文件（只读回退，绝不覆写）：缺少新配置时，快捷键加载器兼容上游 10B 文本与旧 Fork 禁用态，拨盘加载器兼容旧 Fork 拨盘设置与 C4 恢复日志 |

> [!IMPORTANT]
> - 升级或回退前请备份 `/setting/zvc/` 下已存在的 `zoom_lever.cfg`、`zoom_keys.cfg` 与 `zoom_dial.cfg`。
> - 新版快捷键直接发送原厂 `FuncEvent`，不再占用 C4。若从曾占用 C4 的旧 Fork 升级，请先使用 FW 2.03 十件套完成 C4 自动恢复并核对原 C4 设置，再视需要切回上游九件套（九件套不执行 C4 恢复）。
> - 请整套更新，勿混用旧版 `zvc_menu_touch.bin`（`ZVMT` ABI 已升级至 `2`）。

---

## 三、硬件约束与底层架构（FW 2.03 实机锚点）

### 3.1 不可破坏的 5 条硬件与固件约束

1. **BIONZ X 仅支持 VFPv3-D16（无 `d16..d31` 与 NEON）**：`src/zoom_lever/build_zoom_lever.py` 强制 `-mfpu=vfpv3-d16 -mfloat-abi=softfp`，并在链接后对 `objdump -d` 执行正则门禁，出现任何 `d16..d31` / `q0..q15` 指令立即中断构建。
2. **电源开关 OFF→ON 为 Suspend-to-RAM（`im.elf` 常驻）**：不可在收到电源键后设置永久锁死停用标志；`zl_main.c` 使用非锁死 `ZVL_POWER_QUIET_MS = 1000` 静默窗口并清理按住态。
3. **FW 2.03 `Backup_read` 成功返回字节数 `1`**：C4 静/视属性（`0x01070C15` / `0x010719A7`）均为 1 字节，`zl_input.c` 回滚校验按 `>= 0` 判定。
4. **虚拟拨盘默认仅拍照模式启用（`ZVL_DIAL_STILL_ONLY = 1`）**：视频与 S&Q 透传原厂变焦。
5. **安装包与 `createEvent` 单点门禁边界**：上游九件套、源码九件套与 FW 2.03 拨盘十件套各自维护 `manifest.json`；`InputService::createEvent`（`libObj.so + 0x11C89A`）仅由触控模块门禁安装一次，拨盘启用时通过 `zvc_select_dial_gate()` 切至 `zvl_gate_create` 适配器，关闭时切回触控模块快捷键入口或休眠透传。

### 3.2 模块格式与渲染区域

- **独立 PIC 模块** `/setting/zvc/zvc_zoom_lever.bin`：魔数 `ZVZL`（`0x4C5A565A`）、ABI `1`，总长 `48 B – 98,348 B`（16 B 外头 + 28 B 入口表 + ≤ 98,304 B 代码）。主机 [camera_install.py](../tools/camera_install.py) 与设备 [zoom_lever_loader.c](../src/zvc_boot/zoom_lever_loader.c) 双端校验 CRC32、6 个 Thumb 入口边界、`slot_state` 对齐且全零、以及精确 EOF。
- **叠加层渲染**：在 Sony 原生 `640×480` RGBA4444 `GEN_CacheInsImg` 上局部双缓冲绘制 `272×288` 瓦片（使用 `GRM_bitmapGetRowPixelCount` 返回的实测 `pitch=1280`，保持 30 Hz 原厂节拍 `ZVL_ENABLE_WS_60HZ = 0`）。

### 3.3 FW 2.03 跳板与运行时签名锚点

`zvc_boot.elf` 在 `im.elf` `SIGSTOP` 冻结窗口内逐字节校验原始序言后写入跳板，休眠门控代码（404 B）装载于 `viewUnified2.so` 代码洞 `lv_base + 0x1300`（`ZVL_CAVE_OFFSET`，紧接 `touch_gates` 之后，编译期断言防重叠），任一校验失败全量回滚。

| 类别 | 符号 / 用途 | 模块偏移 | 门禁与处理 |
| --- | --- | --- | --- |
| `INP[0]` | `snd_InfraInputEvent_to_InputServant` | `libObj + 0x11C62C` | 8B (`4k`)，恢复至 `+0x11C635` |
| `INP[1]` | `InputService::callback_panel` | `libObj + 0x11FAE0` | 8B (`4k`)，回填 `libObj + 0x11FB98` 常量至 `zvl_lit_panel` |
| `INP[2]` | `InputService::callback_direct` | `libObj + 0x11FD46` | 10B (`4k+2`)，改写 `bl` 为 `blx zvl_target_direct` |
| `INP[3]` | `InputService::callback_convert` | `libObj + 0x11FE50` | 8B (`4k`)，改写 `bl` 为 `blx zvl_target_convert` |
| `INP[4]` | `InputService::callback_direct_not_user_operation_and_not_reload_mss` | `libObj + 0x11FCF4` | 10B (`4k`)，尾跳至 `zvl_target_direct` |
| `INP[5]` | `InputService::callback_convert_cap` | `libObj + 0x11F32C` | 8B (`4k`)，恢复至 `+0x11F335` |
| `INP[6]` | `InputService::callback_convert_focus_mag` | `libObj + 0x11E650` | 8B (`4k`)，恢复至 `+0x11E659` |
| `INP[7]` | `InputService::createEvent` | `libObj + 0x11C89A` | 10B (`4k+2`)，由触控门禁统一安装，拨盘适配器恢复至 `+0x11C8A5` |
| `SPR[0..4]` | `sprite_set_img` / `sprite_invalidate` / `element_invalidate` / `element_mark_dirty` / `gfximg_set_dirty` | `libObj + 0x624DD4` / `0x624EB4` / `0x62798A` / `0x8646F0` / `0x6427C8` | 16B / 16B / 16B / 16B / 10B 运行时机器码全比对（`spr_mask = 0x1f`） |
| `CAM` | Exposure Getter / Setter / Shoot Mode Commit | `viewUnified2 + 0x44121C` / `0x4412B0` / `0x6DEC6C` | 64B / 70B / 20B 机器码全比对 |
| `CAM` | Category `backupRead` / PP Util & Vtable / PP Getter & Setter | `viewUnified2 + 0x6C9126` / `0x5CF938` (`0x5CF8E0`, vt `0xBAF6B8`) / `0x48DAE8` / `0x48D8CE` | 符号匹配 + 虚表三重匹配 + 各 24B 机器码全比对 |

---

## 四、跨 OS 可复现构建、测试与部署

### 4.1 锁定工具链与确定性构建

统一使用 **xPack GNU Arm Embedded GCC `15.2.1-1.1`**（[发布页](https://github.com/xpack-dev-tools/arm-none-eabi-gcc-xpack/releases/tag/v15.2.1-1.1)），设置 `ZVC_ARM_TOOLCHAIN` 指向其 `bin/` 目录：

```powershell
# Windows PowerShell
$env:ZVC_ARM_TOOLCHAIN = "C:\Users\<你>\toolchains\xpack-arm-none-eabi-gcc-15.2.1-1.1\bin"
```

```bash
# macOS / Linux
export ZVC_ARM_TOOLCHAIN="$HOME/toolchains/xpack-arm-none-eabi-gcc-15.2.1-1.1/bin"
```

构建脚本（[arm_toolchain.py](../src/arm_toolchain.py)、[build_boot.py](../src/zvc_boot/build_boot.py)、[build_zoom_lever.py](../src/zoom_lever/build_zoom_lever.py)）已固定 `LC_ALL=C`、`TZ=UTC`、`SOURCE_DATE_EPOCH=0`、POSIX 相对路径前缀映射、`-frandom-seed`、`--build-id=none`，剥离 `.comment` 与 `.ARM.attributes`，并自动断言零 `NEEDED`、零重定位、零 Sony 输入符号导出与零 VFPv3-D32/NEON 指令。

### 4.2 六档构建命令一览

常规构建会自动拒绝任何包含 `/setting/zvc/*.log` 的诊断文件；`tools/install.py` 默认同样拒绝诊断包（开发者采集日志需显式传 `--allow-diagnostics`）。各档精确大小与 SHA-256 锁定在 [tools/repro_hashes.json](../tools/repro_hashes.json)。

| 档位 | 构建命令 | 输出目录（`src/zvc_boot/build/lcd-ui-icons-release/...`） | 用途 |
| --- | --- | --- | --- |
| 1 | `python -B tools/build_release.py` | `manual-install/`（9 件） | 稳定版（FW 2.02 & 2.03，独立 W/T 快捷键） |
| 2 | `python -B tools/build_release.py --zoom-probe` | `zoom-probe-203/manual-install/`（10 件） | FW 2.03 阶段 1 只读探针（零跳板） |
| 3 | `python -B tools/build_release.py --zoom-passthrough` | `zoom-passthrough-203/manual-install/`（10 件） | FW 2.03 阶段 2 仅输入转发计数 |
| 4 | `python -B tools/build_release.py --zoom-dial-dryrun` | `zoom-dial-dryrun-203/manual-install/`（10 件） | FW 2.03 阶段 3 仅拨盘显示演练（零机身写入） |
| 5 | `python -B tools/build_release.py --experimental-zoom-lever` | `zoom-lever-203/manual-install/`（10 件） | **日常推荐**：FW 2.03 独立快捷键 + 虚拟模式拨盘（无日志） |
| 6 | `python -B tools/build_release.py --experimental-zoom-lever --flight-diag` | `zoom-lever-203/flight-diag/manual-install/`（10 件） | FW 2.03 拨盘 + 帧计时诊断日志（仅排查用） |

### 4.3 离线验证套组

```bash
# 1. 全 6 档跨 OS 可复现构建校验（每档双清重编 + 零宿主泄漏 + 锁哈希比对）
python3 -B tools/verify_repro_build.py --all

# 2. 宿主 C 单元测试（20 组回归）
gcc -std=c11 -DZVL_HOST_TEST -Wall -Wextra -Isrc/zoom_lever \
  src/zoom_lever/test_zoom_lever_host.c \
  src/zoom_lever/zl_input.c src/zoom_lever/zl_dial.c \
  src/zoom_lever/zl_dial_layout.c src/zoom_lever/zl_dial_driver.c \
  src/zoom_lever/zl_dial_render.c src/zoom_lever/zl_elf.c \
  src/zoom_lever/zl_canvas.c -lm -o /tmp/test_zl && /tmp/test_zl

# 3. 安装器、日志分析与离线跳板校验
python3 -B tools/test_install.py
python3 -B src/zoom_lever/test_analyze_frames.py
python3 -B tools/build_release.py --experimental-zoom-lever
python3 -B src/zoom_lever/test_zoom_gates_offline.py
python3 -B src/zoom_lever/test_shared_gate_arm.py  # 需要 Unicorn
```

### 4.4 部署到 FW 2.03 真机

确保已有同机完整 eMMC 备份（用户区 + B0/B1）并已建立单一授权 `jiritsu` 可写会话（详见[安装指南](install.md)）：

```powershell
python -B tools/install.py `
  --session-dir "<你的 session-dir>" `
  --toolkit-client "<你的 toolkit-client>" `
  --python "<你的 toolkit python>" `
  --payload-dir "src/zvc_boot/build/lcd-ui-icons-release/zoom-lever-203/manual-install"
```

- 升级时若不需重灌预置包可附加 `--no-seed-packs`（默认自动保留已有 24 项活动包与微调）。
- 安装后执行 `tools/diagnose.py` 或回读 10 个文件 MD5 与 `/etc/ld.so.preload`，确认全部一致后再正常关闭会话（核对 `state.json` 中 `state=closed`、`loader_files_removed=true`、`service_returned=true`），最后拔 USB、关机并取下电池 5–10 秒冷启动。

---

## 五、动画节拍、帧计时分析与开源许可

### 5.1 动画节拍与绘制优化

沿用原厂 30 Hz UI 回调节拍。启动保护通过且首个动画回调过去 3.5 秒后，在已启用拨盘的拍照待机空闲期预热隐藏画布（提前拨动仍可按需初始化）。静态盘面缓存额外占用 153 KiB（分配失败时退回完整绘制）；每帧仅恢复旧文字/标记覆盖的 16×16 块并与显存影子差分上传。

在连续持拨期间，若距上次成功提交不足 10 ms 且无新输入，主动合并多余回调并保留经过时间（松手、反向、确认、取消立即处理）。持拨首步上限 16 ms，后续步长以 33 ms 为参考按剩余时间差值的 1/3 平滑调节（上限 46 ms，最多预留 33 ms 不透支）；松手吸附、确认与超时均按真实时间执行。

### 5.2 诊断采样与离线分析

使用 `python -B src/zoom_lever/build_zoom_lever.py --flight-diag`（或第 6 档构建）启用采样：动画期间在内存中采集，收起后一次性追加到 `/setting/zvc/zoom_diag.log`（每次启动最多 6 组，每组前 112 个可见回调）。常规构建完全不含日志代码。

取回日志后运行 `python -B src/zoom_lever/analyze_frames.py zoom_diag.log`：
- `#` 头行（9 个 8 位十六进制字段）：组号、采样数、可见回调数、首次提交延迟 ms、初始化 µs、缓存可用、提交数、写位图失败数、事件至首轮处理间隔 ms。
- `@` 采样行（9 个 8 位十六进制字段）：回调入口时间、入口间隔、原厂函数耗时、状态与事件耗时、绘制耗时、显示与提交耗时、回调总耗时（均 µs）、高 8 位标志（位 0 持拨 / 位 1 成功提交 / 位 2 写位图失败 / 位 3 主动合并）+ 低 24 位有符号毫度角、线程 CPU 时间 µs（不可用时 `ffffffff`）。

### 5.3 开源许可说明

本模块移植参考了 GPLv3 许可的 [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin)，版权与许可声明见 [licenses/ZVE10-Plugin-GPLv3-Notice.txt](../licenses/ZVE10-Plugin-GPLv3-Notice.txt)。
