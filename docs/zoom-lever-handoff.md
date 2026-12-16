# W/T 变焦拨杆与虚拟模式拨盘 — 架构实现、跨 OS 可复现构建与接续开发文档

> [!NOTE]
> 本文档面向在**另一台电脑（Windows / macOS Intel / macOS Apple Silicon / Linux）**接续推进本工作的开发者，完整记录当前已实现功能、底层架构与实现方式、跨 OS 字节级一致（bit-for-bit reproducible）构建方法及预期 SHA-256 哈希。
> 真机五阶段安全验收步骤与应急回退请配合阅读：[zoom-lever-debug-plan.md](zoom-lever-debug-plan.md)。

---

## 一、当前开发状态总览

| 项目 | 当前状态 |
| --- | --- |
| **开发分支** | `feat/zoom-lever-debug`（`main` 与 `prebuilt/` 保持原样未改动） |
| **目标机型与固件** | 第一代 Sony ZV-E10 **FW 2.03**（`/version.txt` = `30110_06.2026060501`，`jiritsu` 后端）；FW 2.02 暂缓 |
| **功能实现** | 已完成：虚拟模式拨盘（圆盘动画 + 防误触）、W/T 19 项快捷键重映射、第 7 标签菜单集成、四重安全防线 |
| **离线验证** | 已通过：宿主 C 单元测试（6/6）、RGBA4444 四态可视化渲染验收、安装器测试（18/18）、离线守卫/打包测试（release + flight-diag） |
| **跨 OS 一致性构建** | 已加固并通过连续干净双构建 + 宿主信息泄漏扫描，哈希锁定于 `tools/repro_hashes.json` |
| **待推进事项** | 1. FW 2.03 真机五阶段验证（见 [zoom-lever-debug-plan.md](zoom-lever-debug-plan.md)）<br>2. 根据真机 `zoom_diag.log` 核验/微调 FW 2.03 偏移与渲染<br>3. （可选）补充 FW 2.02 未导出符号签名<br>4. 全部验收通过后同步 `prebuilt/` 并合入 `main` |

---

## 二、跨 OS 字节级一致构建（核心安全保障）

为保证在 Windows、macOS（x86_64 / arm64）和 Linux（x86_64 / arm64）上编译出的 **10 个固件部署文件与 `manifest.json` 逐字节完全一致**，避免因编译器版本、宿主路径或架构字符串漂移引入未知风险或突破 `libzvc_preload.so` 64 KiB 限制，本分支已对构建链做了完整的确定性加固。

### 2.1 锁定工具链版本

请务必使用 **xPack GNU Arm Embedded GCC `15.2.1-1.1`**（不要混用系统 `apt`/`brew` 默认的 GCC 13/14）：

- 官方发布页：<https://github.com/xpack-dev-tools/arm-none-eabi-gcc-xpack/releases/tag/v15.2.1-1.1>
- 各平台对应压缩包：

| 操作系统 / 架构 | 下载包名 |
| --- | --- |
| Windows x64 | `xpack-arm-none-eabi-gcc-15.2.1-1.1-win32-x64.zip` |
| macOS Apple Silicon (M1–M4) | `xpack-arm-none-eabi-gcc-15.2.1-1.1-darwin-arm64.tar.gz` |
| macOS Intel | `xpack-arm-none-eabi-gcc-15.2.1-1.1-darwin-x64.tar.gz` |
| Linux x86_64 | `xpack-arm-none-eabi-gcc-15.2.1-1.1-linux-x64.tar.gz` |
| Linux ARM64 | `xpack-arm-none-eabi-gcc-15.2.1-1.1-linux-arm64.tar.gz` |

解压后将 `ZVC_ARM_TOOLCHAIN` 指向其 `bin/` 目录（无需全局安装）：

```bash
# macOS / Linux (bash / zsh)
export ZVC_ARM_TOOLCHAIN="$HOME/toolchains/xpack-arm-none-eabi-gcc-15.2.1-1.1/bin"
```

```powershell
# Windows (PowerShell)
$env:ZVC_ARM_TOOLCHAIN = "C:\toolchains\xpack-arm-none-eabi-gcc-15.2.1-1.1\bin"
```

> [!TIP]
> 仅依赖 Python 3.10+ 标准库（无需额外 `pip` 依赖即可完成编译与离线校验）；运行宿主 C 单元测试需本机任意 C 编译器（`gcc` / `clang`）。

### 2.2 已落地的跨 OS 确定性加固措施

1. **统一确定性环境**（`src/arm_toolchain.py`）：所有编译子进程强制注入 `LC_ALL=C`、`LANG=C`、`TZ=UTC`、`SOURCE_DATE_EPOCH=0`。
2. **消除绝对路径与 LTO 符号漂移**（`src/zvc_boot/build_boot.py`、`src/zoom_lever/build_zoom_lever.py`）：
   - 编译命令全部以仓库/模块根目录为 `cwd`，向 GCC 传入统一的 POSIX 相对路径（`/` 分隔）；
   - 传入 `-frandom-seed=<module>`、`-ffile-prefix-map=<repo>=.`、`-fdebug-prefix-map=<repo>=.`、`-Wl,--build-id=none`。
3. **剥离宿主架构元数据**：
   - `zvc_boot.elf` 链接后执行 `objcopy --strip-all --remove-section=.comment --remove-section=.ARM.attributes`，彻底清除 xPack GCC 写入 `.comment` 的宿主架构标识（`x86_64` vs `arm64`）；
   - `libzvc_preload.so` 执行 `objcopy --strip-unneeded --remove-section=.comment --remove-section=.ARM.attributes`；
   - `zvc_zoom_lever.bin` 等独立 PIC 模块通过链接脚本 `/DISCARD/` 丢弃 `.comment`、`.ARM.attributes`、`.ARM.exidx*`。
4. **统一行尾（LF）**：`manifest.json`、`release.json`、`boot_cfg.h`、`zl_dial_font.h` 均显式指定 `newline="\n"`，防止 Windows CRLF 与 Unix LF 差异。
5. **内核模块哈希绑定**：用户态构建通过 `--reuse-prebuilt-module` 复用 `prebuilt/zvc_fl4.ko` 并对照 `prebuilt/manifest.json` 校验 SHA-256。

### 2.3 一键构建与跨 OS 哈希验证命令

在任何新机器上拉取代码并配置 `ZVC_ARM_TOOLCHAIN` 后，先运行可复现性验证脚本：

```bash
# 验证 Release 与 --flight-diag 两套构建：
# 1) 校对 GCC 版本为 xPack 15.2.1
# 2) 每套各执行 2 次全清空重新编译，断言逐字节一致
# 3) 扫描全部 ELF/BIN 确认零 .comment / .ARM.attributes / 宿主路径 / 宿主架构泄漏
# 4) 与仓库锁定的 tools/repro_hashes.json 逐文件比对 SHA-256
python3 -B tools/verify_repro_build.py --all
```

日常单独构建：

```bash
# Compact Release 10 件套 -> src/zvc_boot/build/lcd-ui-icons-release/manual-install/
python3 -B tools/build_release.py

# 真机首次调试用 10 件套（启用 zoom_diag.log / flight.log / crash.log）
# -> src/zvc_boot/build/lcd-ui-icons-release/flight-diag/manual-install/
python3 -B tools/build_release.py --flight-diag
```

> [!NOTE]
> 修改源码后如需刷新哈希锁文件，在确认自测通过后运行：
> `python3 -B tools/verify_repro_build.py --all --update-lock`

### 2.4 当前锁定产物 SHA-256 对照表（`tools/repro_hashes.json`）

#### A. Compact Release（`tools/build_release.py`）

- `generation`: `e572995b5e1e57f31d047cd0`
- `manifest.json` SHA-256: `a6f817826384097afcb278f3264fd7596390ec0bffe1b96c70475335eceb0426`

| 文件 | 大小 (B) | SHA-256 | 备注 |
| --- | ---: | --- | --- |
| `zvc_fl4.ko` | 19,572 | `f82feb63a363d0613f5133d49074aaf319e0e8d8aff3580c858395793c58f601` | 复用 `prebuilt/` |
| `style_menu.bin` | 4,064 | `4c1d78b073faeda52f0497fd955092437dd0dcc35d6d187f062666f3943374ec` | 与 `prebuilt/` 一致 |
| `lut_view.bin` | 200 | `2fdb1afee19d3734af2f5c4950ab800516eeb9f048bb95cbc992a5148b9a8798` | 与 `prebuilt/` 一致 |
| `zve10_looks.bin` | 39,696 | `4373be48cb10f41605627239c4be3d5b46ba2c61308c09b9767705a9b7759773` | 24 项 v2 默认包 |
| `zvc_boot.elf` | 29,352 | `e89130d233c7d9786e920f17ae46d219dfa40ce22a28170811029050d79e1f03` | 已剥离 `.comment` / 符号表 |
| `libzvc_preload.so` | 64,912 | `fdbe6cfdd5e5e37a1e5f888b130f6c7378d408a71c259830d0a2db07c6fdcb50` | 低于 65,536 B 上限（余量 624 B） |
| `zvc_lcd_ui.bin` | 6,564 | `65d4444e57fe09d48403d2f835963b069a7dcbbd83f964e8d4c12f736db5599c` | 与 `prebuilt/` 一致 |
| `zvc_lcd_icons.bin` | 17,692 | `0b12026f99cdc300cb890ec227f878bf81996ee0ebd8451acba72ccb3a59df10` | 与 `prebuilt/` 一致 |
| `zvc_menu_touch.bin` | 4,642 | `7ee6054460fa69b34df77dc66046c0add70c8459fa940198d1c4c6c8cc69e065` | 与 `prebuilt/` 一致 |
| `zvc_zoom_lever.bin` | 28,288 | `e92581e28d1019d28de911cfd08e7535e2b79eaea543c743f690629498a09f63` | `ZVZL` ABI v1 纯 PIC |

#### B. Flight-Diag Debug（`tools/build_release.py --flight-diag`）

- `generation`: `e572995b5e1e57f31d047cd0`
- `manifest.json` SHA-256: `215d8ed3ab9f3a4cc678fa25cf63d8546f3d64add620c74a5ed59de8fc5417fb`
- 与 Release 存在差异的 4 个诊断产物：

| 文件 | 大小 (B) | SHA-256 |
| --- | ---: | --- |
| `zvc_boot.elf` | 29,352 | `1946dddd728804307cfd0789ca1bed7eb40e0548d89ae615ca675b7c5afb4676` |
| `libzvc_preload.so` | 68,608 | `dc109451ab78cbf0e328e53ce3630defa35d707c6e87a45ab9f538383cc23b21` |
| `zvc_menu_touch.bin` | 4,834 | `74bd1d9eb7a68efc6c030f1c0d46fc29f85c21f92932de46fae51eeafac45f37` |
| `zvc_zoom_lever.bin` | 28,752 | `a413b26a6422e3ae9c713638f4e105957f99d97e992446f9e333d990779a3f24` |

---

## 三、已实现功能说明

本功能参考并移植了 [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin)（GPLv3）的变焦拨杆定制与虚拟模式拨盘交互逻辑，并完全适配到本项目无 `libc`/无 `libdl`/无 `LVGL` 的 freestanding 架构中。

### 3.1 虚拟模式拨盘（Virtual Mode Dial）

- **8 档位布局**（360° 均分 45°/档）：
  - `0: P` (`PROGRAM`)、`1: A` (`APERTURE`)、`2: S` (`SHUTTER`)、`3: M` (`MANUAL`)
  - `4: 1` (`M + PP OFF`)、`5: 2` (`M + PP7`)、`6: 3` (`M + PP8`)、`7: AUTO` (`IAUTO`)
- **防误触物理交互**：
  - **按住持续旋转**：按住 `W` 或 `T` 期间以 **90°/s** 匀速转动圆盘（支持菜单内切换转向：`默认 W逆/T顺` 或 `反转 W顺/T逆`）。
  - **按当前显示位姿过半吸附**：松手瞬间按当前视觉角度（而非逻辑目标）就近吸附到相邻档位（动画时长 150–240 ms）；轻碰未过半自动平滑弹回原档，不触发任何机身设置写入。
  - **600 ms 停留自动确认**：吸附到位后停留 600 ms 自动提交并静默收起（晚松手不足 300 ms 时自动补足至 300 ms 确认窗口）。
  - **提前确认与取消**：停留期间按中央 **`OK` 键**立即确认提交；按 **`MENU` 键**立即取消且不改模式；**半按/全按快门**立即取消拨盘并放行快门事件正常对焦/拍摄。
- **异步提交、回读校验与类别适配**：
  - 写入通过异步状态机执行，提交后持续回读机身当前曝光模式与 PP 状态；超时未生效时在圆盘底部显示橙色 **`NOT SET`** 警告，若随后延迟生效则自动恢复为绿色已同步状态。
  - 预设档 `1 / 2 / 3` 先切换到 `M` 并确认回读后再写入对应 PP（`OFF / PP7 / PP8`）。
  - 切换机身顶部静止/视频/S&Q 按钮时自动感知类别：**S&Q 下自动灰显并跳过 `AUTO`**；**视频录制期间屏蔽拨盘弹出**。

### 3.2 普通 W/T 快捷键重映射（19 项可选）

- 每端（`W` 与 `T`）独立支持 19 项设置：
  - `0` 原厂默认(变焦)、`1` 虚拟模式拨盘、`2` 禁用变焦拨杆
  - `3..18` 共 16 项 Sony 原厂 Custom Key FuncID（放大对焦、曝光补偿、ISO、白平衡、对焦模式、对焦区域、人脸/眼部 AF、峰值、斑马线、创意风格、图片配置文件、静默拍摄、背景虚化、商品展示、对焦保持、AE 锁定）
  - 当映射为「创意风格」并配合本项目第 7 标签「自定义键启动 LUT」时，可一键由变焦拨杆直达自定义 LUT 列表。
- **双虚拟槽与零 NVRAM 写入**：
  - 优先复用 **`C4` (`0x150103A0`)** 槽；当 `W` 和 `T` 均配置为不同普通快捷键时，第二端自动按需占用 **`Focus Hold` (`0x150103B0`)** 槽。
  - 仅调用 `Backup_write` 修改内存备份值，**绝不调用 `Backup_sync_subsystem` 写回 NVRAM**，断电拔电池自动回归原厂；原厂旧值同时保存于 `/setting/zvc/zoom_lever.cfg`，切回原厂立即还原。
  - **回放模式自动透传**：检测到照片回放界面时，普通快捷键自动交还原厂 `W/T` 缩放与缩略图索引（纯禁用模式仍拦截）。

### 3.3 原生第 7 标签菜单集成

- 入口位于：`MENU → 第 7 标签（自定义）→ 第 2 页（屏幕校色与触控）→ 第 6 行「变焦拨杆 / Zoom Lever」`。
- 子页提供 3 行设置：`W 端`、`T 端`、`拨盘转向`（完整中/英双语），调整后即时写入 `/setting/zvc/zoom_lever.cfg`（魔数 `ZVZL` + 版本 + CRC32）并热生效，无需重启。

### 3.4 四重安全可恢复防线

1. **零 `/usr` / 零 NVRAM 改写**：所有代码与配置都在 `/setting/zvc/` 下。
2. **模块级 3 秒自动熔断**：加载 `zvc_zoom_lever.bin` 前落盘 `/setting/zvc/zoom_lever.guard`，仅在 UI 线程稳定运行满 **3 秒** 后自动删除；若新模块首帧崩溃，下次开机自动跳过加载。
3. **独立停用开关**：存在 `/setting/zvc/zoom_lever.disable` 时完全跳过加载，不影响 LUT/校色/触控功能。
4. **默认静默安装**：首次安装无 `zoom_lever.cfg`（双端均为原厂默认），`zvc_zoom_lever.bin` 不会 `mmap` 加载，只有在菜单中启用后才热加载。

---

## 四、底层架构与实现方式

### 4.1 整体调用链路

```mermaid
flowchart TD
    IM["im.elf (Sony 主 UI 进程)"]
    PRE["libzvc_preload.so (LD_PRELOAD, <= 64 KiB)"]
    SHIM["输入符号垫片: snd_InfraInputEvent / InputService::callback_* / createEvent"]
    LOADER["zoom_lever_loader.c (宿主状态 + 3s 熔断 + ELF 内存符号查找)"]
    MOD["zvc_zoom_lever.bin (ZVZL 纯 PIC, mmap RX, 无 .data/.bss/.got)"]
    UI["sd_update.c (Tab 7 Page 2 Row 6 菜单子页)"]
    CFG["/setting/zvc/zoom_lever.cfg (CRC32)"]
    SONY["Sony 原厂库: libObj.so / viewUnified2.so / libinfra.so"]

    IM --> PRE
    PRE --> SHIM
    PRE --> UI
    UI <--> CFG
    UI --> LOADER
    SHIM --> LOADER
    LOADER -->|"ZVZL 入口表 + zvl_state_slot"| MOD
    MOD -->|"GEN_CacheInsImg + WidgetBase::onAnimate"| SONY
    MOD -->|"FW 2.03 签名门禁直调曝光/ShootMode/PP"| SONY
    SHIM -->|"DT_HASH / DT_GNU_HASH 转发原厂符号"| SONY
```

### 4.2 关键技术设计细节

1. **零 `libdl` 的 `LD_PRELOAD` 输入垫片（`src/zvc_boot/zoom_lever_loader.c`）**
   - `libzvc_preload.so` 是 `-nostdlib` freestanding 共享库（零 `NEEDED` 依赖，不能调用 `dlsym(RTLD_NEXT, ...)`）。
   - 我们导出了 8 个原厂输入符号（`snd_InfraInputEvent_to_InputServant`、6 个 `InputService::callback_*`、`InputService::createEvent`）。
   - 首次调用时扫描 `/proc/self/maps`，跳过自身映射，遍历其余已加载 `.so` 的内存 ELF `PT_DYNAMIC`，**同时支持 SysV `DT_HASH` 与 GNU `DT_GNU_HASH`**（并解析 Thumb 奇偶地址）找到真正的原厂函数地址并缓存；在变焦拨杆未启用时直接零开销透传。
2. **`libzvc_preload.so` 64 KiB 硬上限管理**
   - `tools/camera_install.py` 的快速上传通道与 `build_boot.py` 对 Release `libzvc_preload.so` 设定了严格的 `65,536 B` 上限（当前 `64,912 B`，余量 `624 B`）。
   - 为守住体积预算：
     - 19 个快捷键名称与变焦子页文案全部存放在 `zvc_zoom_lever.bin` 中，由 `zvl_func_name()` 按语言返回指针；
     - `menu_touch_loader.c` 与 `zoom_lever_loader.c` 共享 `zvc_map_rw` / `zvc_read_exact` / `zvc_find_so_base` 帮助函数；
     - loader 辅助函数使用 `__attribute__((target("thumb")))` 压缩指令密度；
     - `--flight-diag` 调试构建包含崩溃堆栈/日志代码，仅在 `--flight-diag` 下将上限放宽至 `81,920 B`（当前 `68,608 B`）。
3. **`zvc_zoom_lever.bin`（`ZVZL` ABI v1）纯 PIC 模块格式**
   - 头部 16 字节：`magic="ZVZL"`、`abi=1`、`body_len`、`crc32(body)`；
   - `body` 前 28 字节为 7 个 `uint32_t` 偏移表：`init`、`apply_config`、`on_snd`、`on_cb`、`on_create`、`func_name`（以上带 Thumb bit `| 1`）、`state_slot`（`entry.S` 中 4 字节对齐的零槽，由宿主写入 `ZvlHostState*`）；
   - 链接脚本强制 `ASSERT(SIZEOF(.other) == 0)`，确保零 `.data`/`.bss`/`.got`、零 `R_ARM_*` 重定位、零未定义符号；所有结构体常量（如字体表 `ZvlFont`、驱动回调表 `ZvlDialDriverOps`）均通过内联函数在栈上构造，避免产生 `.data.rel.ro`。
4. **零 LVGL 纯 C RGBA4444 渲染管线（`zl_dial_render.c` + `zl_canvas.c` + `gen_dial_font.py`）**
   - `ZVE10-Plugin` 原版依赖 LVGL，而本项目固件环境极简，因此我们完全重写了纯 C **160×160 RGBA4444** 软光栅渲染器：
     - 复用 `src/lcd_icons/lut_font.py` 的矢量笔画，由 `gen_dial_font.py` 离线下采样生成 3 套 4-bit 抗锯齿字体（26px 主标 + 深色外描边、17px `AUTO`、11px 底部状态说明），编译进 `zl_dial_font.h`；
     - 支持抗锯齿圆环、切向旋转刻度、选中档橙色高光与顶部指针、S&Q 灰显 `AUTO`、底部胶囊状态条（`SETTING` / 橙色 `NOT SET` / 绿色同步名）；
     - 画布托管复用 Sony 原厂 `GEN_CacheInsImg`（与 `ZVE10-Plugin` 一致的 `C2DImg` 像素内存直写），并通过 Hook `WidgetBase::onAnimate`（30 Hz 节拍）辅以驱动内插实现平滑 60 Hz 动画帧率。
5. **FW 2.03 未导出函数字节签名表（`src/zoom_lever/zl_camera_203.c`）**
   - 全部 6 个 `viewUnified2.so` 未导出函数偏移在运行时**先校验前导机器码字节**，任何一项不匹配则对应能力自动降级为不可用（不会误跳崩溃）：

| 能力 | `viewUnified2.so` 偏移（FW 2.03） | 校验字节前缀（8 B） |
| --- | --- | --- |
| Exposure Getter | `0x00496808` | `2d e9 f0 41 b0 b0 82 46` |
| Exposure Setter | `0x00495434` | `2d e9 f0 47 85 b0 1c 46` |
| Shoot Mode Commit | `0x004988ec` | `f0 b5 85 b0 14 46 8c f8` |
| Auto Mode Setter | `0x0002d73c` | `70 b5 85 b0 06 46 0d 46` |
| PP Getter | `0x004a57bc` | `00 22 09 68 00 29 03 d0` |
| PP Setter | `0x004a5b58` | `2d e9 f0 41 05 46 1c 46` |

### 4.3 文件结构索引

| 路径 | 职责 |
| --- | --- |
| `src/zoom_lever/zoom_lever.h` | 宿主与模块共享 ABI：`ZvlConfig`、`ZvlHostState`、`ZvlFuncId`（19 项）、`ZvlCallbacks` |
| `src/zoom_lever/entry.S` | `zvl_state_slot` 绑定槽与 PC 相对 `zvl_host_state()` 访问汇编 |
| `src/zoom_lever/zl_main.c` | 模块入口（`zvl_init`/`apply_config`/`on_snd`/`on_cb`/`on_create`/`func_name`）与 19 项双语文案 |
| `src/zoom_lever/zl_elf.c` | 模块内只读 ELF 符号解析与字节签名校验器 |
| `src/zoom_lever/zl_input.c` | W/T 按键拦截、回放透传、`C4`/`Focus Hold` RAM 虚拟槽同步与 `createEvent` 过滤 |
| `src/zoom_lever/zl_dial.c` | 8 档模式定义、类别感知、异步提交与回读校验状态机 |
| `src/zoom_lever/zl_dial_layout.c` | 圆盘角度/坐标几何与 S&Q 跳档计算 |
| `src/zoom_lever/zl_dial_driver.c` | 90°/s 按住旋转、过半吸附动画、600 ms 停留确认与 60 Hz 步进 |
| `src/zoom_lever/zl_dial_render.c` | 纯 C 160×160 RGBA4444 抗锯齿软光栅渲染器 |
| `src/zoom_lever/gen_dial_font.py` & `zl_dial_font.h` | 4-bit 抗锯齿字体生成器与生成头文件 |
| `src/zoom_lever/zl_canvas.c` | Sony `GEN_CacheInsImg` 透明覆盖画布与 `WidgetBase::onAnimate` 心跳桥接 |
| `src/zoom_lever/zl_camera_203.c` | FW 2.03 曝光模式 / Shoot Mode / PP / 类别 / 录像状态桥接与签名门禁 |
| `src/zoom_lever/build_zoom_lever.py` | 独立 `zvc_zoom_lever.bin` (`ZVZL`) 确定性构建脚本 |
| `src/zoom_lever/test_zoom_lever_host.c` | 宿主 C 单元测试（6 组核心交互与状态机测试） |
| `src/zoom_lever/render_preview.py` | 调用真 C 渲染器输出 4 状态 RGBA4444 可视化 PNG 预览图 |
| `src/zvc_boot/zoom_lever_loader.h/.c` | `libzvc_preload.so` 侧 `LD_PRELOAD` 垫片、3 秒熔断、配置文件读写、热加载器 |
| `src/zvc_boot/sd_update.c` & `src/lut_view/zvc_lang.h` | Tab 7 Page 2 Row 6「变焦拨杆」入口与 W/T/转向子页交互 |
| `src/zvc_boot/libzvc_preload.c` & `menu_touch_loader.c` | `DT_INIT` 启动接入与公共内存/映射工具复用 |
| `src/arm_toolchain.py`、`src/zvc_boot/build_boot.py`、`tools/build_release.py` | 跨 OS 确定性构建链 |
| `tools/verify_repro_build.py` & `tools/repro_hashes.json` | 跨 OS 双构建一致性校验脚本与 SHA-256 锁定表 |
| `tools/camera_install.py` | 将 `zvc_zoom_lever.bin` 纳入可选发布组件安装与回读核验 |
| `docs/zoom-lever-debug-plan.md` | FW 2.03 五阶段真机安全验收与应急回退手册 |
| `licenses/ZVE10-Plugin-GPLv3-Notice.txt` | GPLv3 源码归属与许可声明 |

---

## 五、在另一台电脑上接续工作指南

### 5.1 拉取代码并一键验通全部构建与离线测试

```bash
git clone <你的远端仓库地址> ZV-E10-Custom-LUT
cd ZV-E10-Custom-LUT
git checkout feat/zoom-lever-debug

# 1. 设置 xPack GNU Arm Embedded GCC 15.2.1-1.1 路径
export ZVC_ARM_TOOLCHAIN="<你的 xpack-arm-none-eabi-gcc-15.2.1-1.1/bin>"

# 2. 验证跨 OS 可复现构建（必须全部 PASS 且与 tools/repro_hashes.json 100% 匹配）
python3 -B tools/verify_repro_build.py --all

# 3. 运行宿主 C 单元测试（6/6 PASS）
gcc -Wall -Wextra -Isrc/zoom_lever \
  src/zoom_lever/test_zoom_lever_host.c \
  src/zoom_lever/zl_input.c \
  src/zoom_lever/zl_dial.c \
  src/zoom_lever/zl_dial_layout.c \
  src/zoom_lever/zl_dial_driver.c \
  src/zoom_lever/zl_dial_render.c \
  -lm -o /tmp/test_zl && /tmp/test_zl

# 4. 运行安装器与离线守卫/打包测试
python3 -B tools/test_install.py
python3 -B tools/build_release.py
ZVC_ARM_BOOT_BUILD=src/zvc_boot/build/lcd-ui-icons-release \
ZVC_TEST_INSTALL_SET=src/zvc_boot/build/lcd-ui-icons-release/manual-install \
  python3 -B src/zvc_boot/test_guard_offline.py
ZVC_ARM_BOOT_BUILD=src/zvc_boot/build/lcd-ui-icons-release \
ZVC_TEST_INSTALL_SET=src/zvc_boot/build/lcd-ui-icons-release/manual-install \
  python3 -B src/zvc_boot/test_sd_update_offline.py

# 5. （可选）生成 4 状态圆盘 RGBA4444 渲染预览图，直观检查 UI 外观
python3 -B src/zoom_lever/render_preview.py --out /tmp/dial_preview.png
```

### 5.2 下一步：FW 2.03 真机验证与调试

严格按 [docs/zoom-lever-debug-plan.md](zoom-lever-debug-plan.md) 的五阶段流程推进：

1. 使用 `python3 -B tools/build_release.py --flight-diag` 构建带诊断日志的 10 件套；
2. 用 `tools/install.py --install-set src/zvc_boot/build/lcd-ui-icons-release/flight-diag/manual-install` 安装（切勿覆盖 `prebuilt/`）；
3. 依次完成：
   - **阶段 1**：默认静默态验证所有物理按键、原厂变焦与 `jiritsu` 会话透传；
   - **阶段 2**：进入第 7 标签第 2 页第 6 行「变焦拨杆」触发首次热加载，等待 5 秒后检查 `/setting/zvc/zoom_lever.guard` 已清除，并核对 `/setting/zvc/zoom_diag.log` 中 `ZL_CAM` 四个能力位是否为 `1 1 1 1`；
   - **阶段 3**：验证 W/T 快捷键重映射（双虚拟槽 C4 + Focus Hold、回放透传、联动 LUT）；
   - **阶段 4**：验证虚拟模式拨盘动画、轻碰回弹、过半吸附、600 ms 自动确认、OK/MENU/快门交互、1/2/3+PP、AUTO、S&Q 跳档与冷启动持久性。

### 5.3 真机调优与后续里程碑

- **如果阶段 2 `ZL_CAM` 某一位为 `0`**：说明真机 FW 2.03 对应符号名或 `viewUnified2.so` 偏移/机器码前缀与 `src/zoom_lever/zl_camera_203.c` / `zl_canvas.c` 存在差异，直接对照 `zoom_diag.log` 与本机 dump 出的 `viewUnified2.so` 校准即可，期间相机会自动回退原厂变焦，不会死机。
- **如果画布位置或帧率需要微调**：画布坐标在 `src/zoom_lever/zl_canvas.c`，圆盘视觉配色/尺寸在 `src/zoom_lever/zl_dial_render.c`，可先用 `render_preview.py` 在电脑上秒级预览后再上机。
- **未来扩展 FW 2.02 支持**：从 FW 2.02 的 `viewUnified2.so` 中提取上述 6 个未导出函数偏移与字节前缀，在 `zl_camera_203.c` 中加入 `2.02` 签名表分支即可（无需改动 `libzvc_preload.so` ABI）。
- **全部真机验收通过后的收尾**：
  1. 重新运行 `python3 -B tools/verify_repro_build.py --all --update-lock` 锁定最终版哈希；
  2. 运行 `python3 -B tools/build_release.py --sync-prebuilt` 同步 Release 10 件套到 `prebuilt/`；
  3. 合并 `feat/zoom-lever-debug` 到 `main`。

---

## 六、开源许可说明

本模块移植参考了 GPLv3 许可的 [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin)，相关版权与许可声明保存在 [licenses/ZVE10-Plugin-GPLv3-Notice.txt](../licenses/ZVE10-Plugin-GPLv3-Notice.txt)。
