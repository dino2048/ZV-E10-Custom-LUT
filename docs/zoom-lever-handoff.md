# W/T 变焦拨杆与虚拟模式拨盘 — 架构实现、跨 OS 可复现构建与接续开发文档

> [!NOTE]
> 本文档面向在**另一台电脑（Windows / macOS Intel / macOS Apple Silicon / Linux）**接续推进本工作的开发者，所有参数、偏移、魔数、尺寸与哈希均以当前分支实际源码和构建输出为唯一事实来源。
> 真机分阶段安全验证与回退操作请配合阅读：[zoom-lever-debug-plan.md](zoom-lever-debug-plan.md)。

---

## 一、当前开发状态总览（方案 B 加固后）

| 项目 | 当前状态 |
| --- | --- |
| **开发分支** | `feat/zoom-lever-debug`（`main` 与 `prebuilt/` 9 件稳定版保持原样未改动） |
| **目标机型与固件** | 实验功能**仅限**第一代 Sony ZV-E10 **FW 2.03**（`/version.txt` = `30110_06.2026060501`，`jiritsu` 后端）；稳定版 9 件套继续兼容 FW 2.02 与 2.03 |
| **关键安全架构（方案 B）** | ① `libzvc_preload.so` **零 Sony 输入符号导出**（已彻底移除 `LD_PRELOAD` 8 符号垫片），`zvc.disable` 与 `boot.guard` 可 100% 恢复原厂输入<br>② 构建默认输出稳定 9 件套；实验包需显式传 `--zoom-probe` 或 `--experimental-zoom-lever`，并在安装器与运行时双重锁死 FW 2.03<br>③ 菜单读文案与模块加载彻底解耦；`zoom_lever.guard` 全入口强制校验 + 连续 ≥30 帧且 ≥3 s + `unlink` 复核清除<br>④ 虚拟槽首期缩减为 **C4 单槽事务化**（先存盘备份→写→回读→失败回滚→保留恢复掩码→不覆盖用户手动修改，不触碰 Focus Hold）<br>⑤ 拨盘强制有效呈现才允许提交、拒接管未知曝光值、尊重外部模式切换、移除 15 ms 线程抑制、关闭全局 60 Hz 改写与槽 32 盲回退 |
| **离线验证状态** | 宿主 C 单测 9 组全绿（含全部安全边界回归）、`tools/test_install.py` 20/20 通过、离线守卫/SD 打包全档位通过、4 套构建双清重编 100% 一致且零泄漏 |
| **下一步（真机接续）** | **阶段 1 已就绪**：安装 `--zoom-probe` 零 Hook 只读探针获取 FW 2.03 8 个输入符号与 5 个精灵辅助的实机偏移与 16B 字节 → 再落地 `zvc_boot.elf` 字节门禁跳板进入阶段 2–4 |

---

## 二、跨 OS 字节级一致构建

### 2.1 锁定工具链版本

请统一使用 **xPack GNU Arm Embedded GCC `15.2.1-1.1`**：

- 官方发布页：<https://github.com/xpack-dev-tools/arm-none-eabi-gcc-xpack/releases/tag/v15.2.1-1.1>
- 各平台包名：
  - Windows x64：`xpack-arm-none-eabi-gcc-15.2.1-1.1-win32-x64.zip`
  - macOS Apple Silicon：`xpack-arm-none-eabi-gcc-15.2.1-1.1-darwin-arm64.tar.gz`
  - macOS Intel：`xpack-arm-none-eabi-gcc-15.2.1-1.1-darwin-x64.tar.gz`
  - Linux x86_64：`xpack-arm-none-eabi-gcc-15.2.1-1.1-linux-x64.tar.gz`
  - Linux ARM64：`xpack-arm-none-eabi-gcc-15.2.1-1.1-linux-arm64.tar.gz`

设置环境变量 `ZVC_ARM_TOOLCHAIN` 指向其 `bin/` 目录：

```bash
# macOS / Linux
export ZVC_ARM_TOOLCHAIN="$HOME/toolchains/xpack-arm-none-eabi-gcc-15.2.1-1.1/bin"
```

```powershell
# Windows PowerShell
$env:ZVC_ARM_TOOLCHAIN = "C:\toolchains\xpack-arm-none-eabi-gcc-15.2.1-1.1\bin"
```

### 2.2 确定性构建加固项

1. 固定编译环境（`src/arm_toolchain.py`）：`LC_ALL=C`、`LANG=C`、`TZ=UTC`、`SOURCE_DATE_EPOCH=0`。
2. 消除宿主路径与 LTO 漂移（`build_boot.py`、`build_zoom_lever.py`）：统一使用 POSIX 相对路径 + `cwd` + `-frandom-seed` + `-ffile-prefix-map` + `-fdebug-prefix-map` + `-Wl,--build-id=none`。
3. 剥离宿主架构元数据：`zvc_boot.elf` 执行 `objcopy --strip-all --remove-section=.comment --remove-section=.ARM.attributes`，`libzvc_preload.so` 执行 `objcopy --strip-unneeded --remove-section=.comment --remove-section=.ARM.attributes`。
4. 统一 LF (`\n`) 行尾与 `prebuilt/zvc_fl4.ko` 复用哈希校验。
5. 自动门禁检查（`build_boot.py` + `verify_repro_build.py`）：断言 `libzvc_preload.so` 零 `NEEDED`、零重定位、**零 Sony 输入符号导出**。

### 2.3 构建与跨 OS 校验命令

```bash
# 一键验证全部 4 套构建（每套双清重编 + 零宿主泄漏 + 零输入导出 + 锁哈希比对）
python3 -B tools/verify_repro_build.py --all

# 1) 稳定 9 件套（FW 2.02 & 2.03）-> src/zvc_boot/build/lcd-ui-icons-release/manual-install/
python3 -B tools/build_release.py

# 2) 阶段 1 只读探针 10 件套（FW 2.03 only，零 Hook）
#    -> src/zvc_boot/build/lcd-ui-icons-release/zoom-probe-203/manual-install/
python3 -B tools/build_release.py --zoom-probe

# 3) 实验加固版 10 件套（FW 2.03 only）
#    -> src/zvc_boot/build/lcd-ui-icons-release/zoom-lever-203/manual-install/
python3 -B tools/build_release.py --experimental-zoom-lever

# 4) 实验加固 + Flight-Diag 10 件套（libzvc_preload.so > 64 KiB，安装时自动走分块上传+MD5 回读）
#    -> src/zvc_boot/build/lcd-ui-icons-release/zoom-lever-203/flight-diag/manual-install/
python3 -B tools/build_release.py --experimental-zoom-lever --flight-diag
```

### 2.4 锁定产物 SHA-256 对照表（`tools/repro_hashes.json`）

- 全部 4 套共享的 7 个基础/UI 文件（与 `prebuilt/manifest.json` 一致）：
  - `zvc_fl4.ko` (`19,572 B`): `f82feb63a363d0613f5133d49074aaf319e0e8d8aff3580c858395793c58f601`
  - `style_menu.bin` (`4,064 B`): `4c1d78b073faeda52f0497fd955092437dd0dcc35d6d187f062666f3943374ec`
  - `lut_view.bin` (`200 B`): `2fdb1afee19d3734af2f5c4950ab800516eeb9f048bb95cbc992a5148b9a8798`
  - `zve10_looks.bin` (`39,696 B`): `4373be48cb10f41605627239c4be3d5b46ba2c61308c09b9767705a9b7759773`
  - `zvc_lcd_ui.bin` (`6,564 B`): `65d4444e57fe09d48403d2f835963b069a7dcbbd83f964e8d4c12f736db5599c`
  - `zvc_lcd_icons.bin` (`17,692 B`): `0b12026f99cdc300cb890ec227f878bf81996ee0ebd8451acba72ccb3a59df10`
  - `zvc_menu_touch.bin` (`4,642 B`，非 diag): `7ee6054460fa69b34df77dc66046c0add70c8459fa940198d1c4c6c8cc69e065`
- 各档位专属产物：

| 档位 | `zvc_boot.elf` | `libzvc_preload.so` | `zvc_zoom_lever.bin` | `manifest.json` SHA-256 |
| --- | --- | --- | --- | --- |
| `stable-release` (9 件) | `29,352 B`<br>`ceaf3a74c59d0dc2...` | `60,412 B` (余量 5,124 B)<br>`793a685158cb8ccd...` | — | `8f0feff10adfc3736681590185682739f3222437941591ec575ec40db1c5ddef` |
| `zoom-probe-203` (10 件, `2.03`) | `29,340 B`<br>`55a043261a065e93...` | `64,156 B` (余量 1,380 B)<br>`9daccfb69940b91b...` | `26,700 B`<br>`a7434997377b0881...` | `f7e5221996afb5fdbfe02a32f51960b7c61ee48eeb1f5392308b1629d842c106` |
| `zoom-lever-203` (10 件, `2.03`) | `29,352 B`<br>`73cda60efc3425e3...` | `64,468 B` (余量 1,068 B)<br>`da638bccd07e8c0e...` | `26,816 B`<br>`0acc85ee058b7a2d...` | `d615ef91ad5232aa5578076e91e227c0f3557d13f6caf98330c8336b7c0c2c2d` |
| `zoom-lever-203-diag` (10 件, `2.03`) | `29,360 B`<br>`f8ed7d717242fd04...` | `68,164 B` (分块传输)<br>`6be96e16e2a17921...` | `27,272 B`<br>`9220604d47e2ea36...` | `69c5600d57b223f4159bbaccc3b1f6df22433fc788d909ea1eac00fe8b095d76` |

完整 64 位 SHA-256 见 `tools/repro_hashes.json`。

---

## 三、已实现功能与精确规格（与源码逐项对齐）

### 3.1 W/T 功能枚举（见 `src/zoom_lever/zoom_lever.h`）

| 枚举值 | 名称 | FuncID | 备注 |
| ---: | --- | --- | --- |
| `0` | 原厂默认(变焦) / Stock (Zoom) | — | 原厂行为 |
| `1` | 虚拟模式拨盘 / Virtual Mode Dial | — | 8 档圆盘 |
| `2` | 禁用变焦拨杆 / Disable Lever | — | 屏蔽变焦 |
| `3` | 放大对焦 / Focus Magnifier | `0x1D` | C4 虚拟槽 |
| `4` | 白平衡 / White Balance | `0x0B` | C4 虚拟槽 |
| `5` | AE锁定 / AEL Toggle | `0x13` | C4 虚拟槽 |
| `6` | AF/MF切换 / AF/MF Toggle | `0x18` | C4 虚拟槽 |
| `7` | 峰值 / Peaking | `0xA9` | C4 虚拟槽 |
| `8` | 斑马纹 / Zebra | `0xA8` | C4 虚拟槽 |
| `9` | ISO感光度 / ISO | `0x08` | C4 虚拟槽 |
| `10` | 曝光补偿 / Exposure Comp | `0x01` | C4 虚拟槽 |
| `11` | 测光模式 / Metering Mode | `0x09` | C4 虚拟槽 |
| `12` | 驱动模式 / Drive Mode | `0x02` | C4 虚拟槽 |
| `13` | 创意风格 / Creative Style | `0x0D` | 可联动自定义键启动 LUT |
| `14` | 图像配置文件 / Picture Profile | `0x61` | C4 虚拟槽 |
| `15` | 对焦模式 / Focus Mode | `0x04` | C4 虚拟槽 |
| `16` | 对焦区域 / Focus Area | `0x05` | C4 虚拟槽 |
| `17` | 人脸检测 / Face Detect | `0x07` | C4 虚拟槽 |
| `18` | 对象跟踪 / Lock-on AF | `0x16` | C4 虚拟槽 |

> **首期单槽约束**：`ZVL_ENABLE_VSLOT_B = 0`（默认关闭 `Focus Hold` 槽），仅使用无实体键的 `C4` (`0x150103A0`，静 `0x01070C15` / 视 `0x010719A7`)。支持“一端拨盘/禁用/原厂 + 另一端 C4 快捷键”或“两端同一快捷键共享 C4”；若两端选择不同快捷键将安全拒绝，绝不触碰镜头实体 `Focus Hold` 键。

### 3.2 虚拟模式拨盘与安全交互约束

- **8 档位**：`P` / `A` / `S` / `M` / `1` (`M + PP OFF`) / `2` (`M + PP7`) / `3` (`M + PP8`) / `AUTO`。
- **交互与防误触**：按住 90°/s 旋转、按最后实际显示位姿过半吸附（150–240 ms）、松手后 600 ms 停留自动确认（晚松手 300 ms 保底）、OK 提前确认、MENU 取消、快门（S1/S2）取消候选且无条件放行正常拍摄、S&Q 自动灰显并跳过 `AUTO`、录像中禁止弹盘。
- **硬性安全门禁**：
  - **无有效呈现绝不提交**：只有本次手势内 `zvl_canvas_blit_tile()` 返回 `true` 并调用 `zvl_dial_note_presented()` 后，才允许提交机身设置。
  - **未知模式绝不猜测**：若当前曝光值既不是 `P/A/S/M` 也不是精确匹配的 `AUTO`，`zvl_dial_driver_read()` 直接返回 `false`，不弹盘、不映射为 `AUTO`。
  - **尊重外部状态变化**：确认前比对当前实读模式与手势起始 `start_mode`；若等待期间机身被外部切换，直接取消并保留外部新模式。
  - **精准事件过滤**：已移除线程级 15 ms 无差别抑制，`createEvent` 仅过滤精确 `(keycode, edge)`，电源与快门永远放行；回放切换时保持按住态成对结束。

---

## 四、底层架构与代码精确锚点

### 4.1 二进制格式与存储边界

- **配置文件**：`/setting/zvc/zoom_lever.cfg`，魔数 **`ZVLC`** (`0x434C565A`)，版本 `1`，固定 `32 B`（含 `bk_written_mask`、`bk_orig[4]`、`bk_applied[4]` 与 IEEE CRC32）。
- **独立 PIC 模块**：`/setting/zvc/zvc_zoom_lever.bin`，魔数 **`ZVZL`** (`0x4C5A565A`)，ABI `1`，总长下限 `48 B`、上限 **`98,348 B`**（16 B 外头 + 28 B 入口表 + 最多 98,304 B 代码）。主机 `camera_install.py` 与设备 `zoom_lever_loader.c` 均校验：CRC32、6 个入口 Thumb 位与代码边界、`slot_state` 4 字节对齐且防溢出且全零、文件精确 EOF。
- **渲染区域**：在 Sony 原生 `640×480` RGBA4444 `GEN_CacheInsImg` 透明覆盖层上局部绘制 **`272×288`** 瓦片（双缓冲差分上传，使用统一校验后的 `bmp_pitch`，默认保持 30 Hz 原厂节拍，`ZVL_ENABLE_WS_60HZ = 0`）。

### 4.2 FW 2.03 `viewUnified2.so` 桥接签名表（精确摘自 `src/zoom_lever/zl_camera_203.c`）

| 能力 | 符号 / `viewUnified2.so` 偏移 | 运行时校验门禁 |
| --- | --- | --- |
| Exposure Getter | `_ZN33CmnViewModelWrpCameraExposureMode21getExposureModeActValEv` @ `0x0044121C` (Thumb `+1`) | 符号地址精确匹配 + **64 字节**机器码全比对 |
| Exposure Setter | 未导出 @ `0x004412B0` (Thumb `+1`) | **70 字节**机器码全比对 |
| Shoot Mode Commit（P/A/S/M & AUTO） | 未导出 @ `0x006DEC6C` (Thumb `+1`) | **20 字节**机器码全比对 |
| Category / RecMode BackupRead | `_ZN21CmnViewModelIfWrapper10backupReadEiPv` @ `0x006C9126` (Thumb `0x6C9127`) | 符号地址精确匹配 |
| PP Manager Util & Vtable | `CmnViewRemoteDataMgrUtil::C1/D1` @ `0x005CF938` / `0x005CF8E0`，vtable @ `0x00BAF6B8` | 构造/析构符号地址匹配 + 运行时 vtable 指针与 `vt[3]`/`vt[17]` 三重匹配 |
| PP Getter / Setter | 未导出 @ `0x0048DAE8` / `0x0048D8CE` (Thumb `+1`) | 各 **24 字节**机器码全比对 |

> **待阶段 1 真机 `zoom_probe.log` 核实后补充**：
> 1. 8 个输入入口（`snd_InfraInputEvent_to_InputServant`、6 个 `InputService::callback_*`、`InputService::createEvent`）的真实所属 `.so`、偏移与前 16 字节机器码（用于阶段 2 在 `zvc_boot.elf` 实现字节门禁输入跳板）；
> 2. 5 个 `libObj.so` 精灵脏标辅助偏移（`0x624DD4` / `0x624EB4` / `0x62798A` / `0x8646F0` / `0x6427C8`）的完整 16 字节机器码（当前默认 `ZVL_ENABLE_UNEXPORTED_SPRITE = 0` 关闭）。

---

## 五、在另一台电脑上接续推进步骤

```bash
git clone <你的远端仓库地址> ZV-E10-Custom-LUT
cd ZV-E10-Custom-LUT
git checkout feat/zoom-lever-debug

# 1. 配置 xPack GNU Arm Embedded GCC 15.2.1-1.1
export ZVC_ARM_TOOLCHAIN="<xpack-arm-none-eabi-gcc-15.2.1-1.1/bin>"

# 2. 跨 OS 可复现构建校验（4 套构建 + 零泄漏 + 零输入符号导出 + 锁哈希比对）
python3 -B tools/verify_repro_build.py --all

# 3. 宿主 C 单元测试（9 组全量安全回归）
gcc -std=c11 -DZVL_HOST_TEST -Wall -Wextra -Isrc/zoom_lever \
  src/zoom_lever/test_zoom_lever_host.c \
  src/zoom_lever/zl_input.c src/zoom_lever/zl_dial.c \
  src/zoom_lever/zl_dial_layout.c src/zoom_lever/zl_dial_driver.c \
  src/zoom_lever/zl_dial_render.c src/zoom_lever/zl_elf.c \
  src/zoom_lever/zl_canvas.c -lm -o /tmp/test_zl && /tmp/test_zl

# 4. 安装器与 FW 2.02/2.03 门禁测试（20 项）
python3 -B tools/test_install.py

# 5. 构建阶段 1 真机只读探针包，然后按 docs/zoom-lever-debug-plan.md 执行阶段 0 -> 阶段 1
python3 -B tools/build_release.py --zoom-probe
```

拿到真机阶段 1 产出的 `/setting/zvc/zoom_probe.log` 后，即可按以下顺序无痛推进：
1. 依据 `zoom_probe.log` 中的 `INP[0..7]` 精确 `.so`、偏移与 16B 机器码，仿照 `src/menu_touch/menu_touch_gates.S` 编写 `zvc_boot.elf` 输入字节门禁跳板；
2. 依据 `SPR[0..4]` 16B 字节升级 `zl_canvas.c` 的精灵脏标签名；
3. 按 [zoom-lever-debug-plan.md](zoom-lever-debug-plan.md) 依次完成阶段 2（仅转发）→ 阶段 3（仅显示）→ 阶段 4A（C4 单槽）→ 阶段 4B（逐项拨盘写入）→ 阶段 4C（停用与降级恢复）；
4. 全部验收通过并跨至少两个操作系统复验 `verify_repro_build.py --all` 后，再同步 `prebuilt/` 并合入 `main`。

---

## 六、开源许可说明

本模块移植参考了 GPLv3 许可的 [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin)，版权与许可声明见 [licenses/ZVE10-Plugin-GPLv3-Notice.txt](../licenses/ZVE10-Plugin-GPLv3-Notice.txt)。
