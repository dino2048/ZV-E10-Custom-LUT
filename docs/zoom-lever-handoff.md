# W/T 变焦拨杆与虚拟模式拨盘 — 架构实现、跨 OS 可复现构建与接续开发文档

## 当前分支更新 · 上游 v0.4.8 与虚拟拨盘

以下说明优先于后文的历史阶段记录。新合并版已做离线验证，尚未做实机验收。

- 从源码构建的九件套支持第 7 标签第 3 页 W、T 独立设置，每端可选原厂变焦、仅拍摄禁用或 58 项快捷功能。快捷键走原厂事件，主菜单和 Fn 内屏蔽，单张回放与放大回放透传。仓库 `prebuilt/` 使用上游 v0.4.8 九件套。
- FW 2.03 常规十件套增加「虚拟模式拨盘」开关。关闭时显示 W/T 两项，开启时显示方向、旋转速度和确认速度。拨盘接管两端，关闭后恢复已保存的快捷键。拍照模式拨盘及预设退出时的 PP 恢复逻辑沿用原实现。
- `createEvent` 只由触控模块安装一次。拨盘启用时分发到原有 Thumb 适配入口，其余七处拨盘入口仍由十件套安装。触控开关与快捷键设置独立。请整套更新，避免混用旧版触控模块。
- 新快捷键保存在 `/setting/zvc/zoom_keys.cfg`，拨盘保存在 `/setting/zvc/zoom_dial.cfg`。缺少新文件时读取旧 `zoom_lever.cfg`，兼容上游文本和旧 Fork 二进制配置。旧文件保持原样，升级和回退前均应备份这三个文件中已存在的文件。
- 旧 Fork 的拨盘、方向、速度和禁用状态可沿用。旧 C4 快捷功能需要重新选择，默认回到原厂变焦。已有 C4 写入记录的机器应先用 FW 2.03 十件套完成恢复，再核对 C4 原设置。九件套不执行 C4 恢复。新快捷键不写 C4。
- 解压构建包后，通过 `--payload-dir` 指向包含 `manifest.json` 的目录，其他步骤见[安装指南](install.md)。
- 构建十件套后运行 `python -B src/zoom_lever/test_shared_gate_arm.py`，需要 Unicorn。测试使用编译产物和模拟视图，覆盖原厂透传、独立快捷键、菜单、回放、拨盘参数传递和切回。完整菜单测试另需原厂固件样本。
- 实机验收时检查不同的 W/T 功能、Fn 和回放、触控关闭、拨盘开关和重启持久化，再核对预设切换、PP 恢复及原 C4 设置。

---


> [!NOTE]
> 本文档面向在**另一台电脑（Windows / macOS Intel / macOS Apple Silicon / Linux）**复现或接续推进本工作的开发者，所有参数、偏移、魔数、尺寸与哈希均以当前 `feat/zoom-lever-debug` 分支实际源码与 [tools/repro_hashes.json](../tools/repro_hashes.json) 为唯一事实来源。
> 真机分阶段安全验证记录与回退操作请配合阅读：[zoom-lever-debug-plan.md](zoom-lever-debug-plan.md)。

---

## 一、验证范围

当前版本已在 Windows 上使用 xPack GCC 完成六种配置的双次构建比对。共用输入入口已通过 ARM 模拟，完整菜单模拟还需原厂固件样本。旧版拨盘的实机反馈见[阶段记录](zoom-lever-debug-plan.md)，不能用来证明合并版已在相机上通过验收。

## 二、实机验证沉淀的关键硬件与固件约束（复现必读）

以下 5 条约束均在 FW 2.03 真机调试中实证并已固化到构建脚本或运行时代码中，后续维护不可破坏：

1. **BIONZ X CPU 仅支持 VFPv3-D16（无 `d16..d31` 与 NEON）**：
   - 使用 `-mfpu=vfpv3` 时 GCC 会在三角/浮点布局函数（如 `zvl_dial_layout`）中生成 `d16..d22` 指令，在真机触发 `SIGILL` 立即黑屏重启。
   - `src/zoom_lever/build_zoom_lever.py` 已强制使用 **`-mfpu=vfpv3-d16 -mfloat-abi=softfp`**，并在链接后对 `objdump -d` 结果执行正则检查，若出现任何 VFP 指令引用 `d16..d31` 或 `q0..q15` 直接使构建失败。
2. **Sony ZV-E10 电源开关 OFF→ON 为 Suspend-to-RAM（`im.elf` 常驻）**：
   - 拨动电源开关关机再开机不会重启 `im.elf`。不可在收到电源键事件后设置永久性单向停用标志；`src/zoom_lever/zl_main.c` 使用非锁死的 **`ZVL_POWER_QUIET_MS = 1000`** 静默窗口（`power_quiet_until_ms`）并清空按住态，既保证关机流程零干扰，又保证唤醒后立即恢复。
3. **FW 2.03 `Backup_read` 成功返回值为字节数 `1`**：
   - 真机实测 C4 静/视属性（`0x01070C15` / `0x010719A7`）均为 1 字节（实机原值 `0x3B` / `0xA2`），`Backup_read` 成功返回 `1` 而非 `0`。`src/zoom_lever/zl_input.c` 的回滚校验已对齐 `>= 0` 语义（宿主机单测 `test_zoom_lever_host.c` 同步覆盖）。
4. **虚拟模式拨盘默认仅拍照模式启用（`ZVL_DIAL_STILL_ONLY = 1`）**：
   - `src/zoom_lever/zl_main.c` 默认定义 `ZVL_DIAL_STILL_ONLY = 1`，仅在 `category == ZVL_DIAL_CATEGORY_STILL && !sh.movie_mode` 时拦截 W/T 弹出虚拟波轮；选择虚拟模式拨盘时，视频与 S&Q 模式透传原生变焦，规避视频模式叠加层动画卡顿并保留拍视频时的电动变焦手感。
5. **安装包边界**：上游九件套、Fork 源码九件套和拨盘十件套分别使用各自的 `manifest.json`。上游将快捷键写入 `zoom_lever.cfg`，切回上游前请核对 C4 已恢复并保存旧配置。

## 三、跨 OS 字节级一致构建

### 3.1 锁定工具链版本

请统一使用 **xPack GNU Arm Embedded GCC `15.2.1-1.1`**：

- 官方发布页：<https://github.com/xpack-dev-tools/arm-none-eabi-gcc-xpack/releases/tag/v15.2.1-1.1>
- 各平台包名：
  - Windows x64：`xpack-arm-none-eabi-gcc-15.2.1-1.1-win32-x64.zip`（SHA-256：`bae6a3d1667697ce750c3b13d6d26d80973ecedc2cc87bf04869e83447fd93ea`）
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
$env:ZVC_ARM_TOOLCHAIN = "C:\Users\<你>\toolchains\xpack-arm-none-eabi-gcc-15.2.1-1.1\bin"
```

### 3.2 确定性构建加固项

1. 固定编译环境（`src/arm_toolchain.py`）：`LC_ALL=C`、`LANG=C`、`TZ=UTC`、`SOURCE_DATE_EPOCH=0`。
2. 消除宿主路径与 LTO 漂移（`build_boot.py`、`build_zoom_lever.py`）：统一使用 POSIX 相对路径 + `cwd` + `-frandom-seed` + `-ffile-prefix-map` + `-fdebug-prefix-map` + `-Wl,--build-id=none`。
3. 剥离宿主架构元数据：`zvc_boot.elf` 执行 `objcopy --strip-all --remove-section=.comment --remove-section=.ARM.attributes`，`libzvc_preload.so` 执行 `objcopy --strip-unneeded --remove-section=.comment --remove-section=.ARM.attributes`。
4. 统一 LF (`\n`) 行尾与 `prebuilt/zvc_fl4.ko` 复用哈希校验。
5. 自动门禁检查（`build_boot.py`、`build_zoom_lever.py`、`verify_repro_build.py`）：断言 `libzvc_preload.so` 零 `NEEDED`、零重定位、**零 Sony 输入符号导出**；断言 `zvc_zoom_lever.bin` 零未解析符号、零重定位、**零 VFPv3-D32/NEON 指令**。

### 3.3 构建与跨 OS 校验命令

日常使用拨盘请选择下方第 5 个构建，安装命令见第六节。构建器会检查稳定版和拨盘常规版中的诊断日志路径。`tools/install.py` 默认在访问相机前拒绝包含 `/setting/zvc/*.log` 路径的程序文件，包括单独替换了计时模块的包。只有开发者明确要收集日志时才使用 `--allow-diagnostics`，固件门禁及文件校验仍然生效。

```bash
# 一键验证全部 6 套构建（每套双清重编 + 零宿主泄漏 + 零输入导出 + 锁哈希比对）
python3 -B tools/verify_repro_build.py --all

# 1) 稳定 9 件套（FW 2.02 & 2.03）-> src/zvc_boot/build/lcd-ui-icons-release/manual-install/
python3 -B tools/build_release.py

# 2) 阶段 1 只读探针 10 件套（FW 2.03 only，不安装独立拨盘跳板）
#    -> src/zvc_boot/build/lcd-ui-icons-release/zoom-probe-203/manual-install/
python3 -B tools/build_release.py --zoom-probe

# 3) 阶段 2 仅输入转发计数 10 件套（FW 2.03 only）
#    -> src/zvc_boot/build/lcd-ui-icons-release/zoom-passthrough-203/manual-install/
python3 -B tools/build_release.py --zoom-passthrough

# 4) 阶段 3 仅拨盘显示演练 10 件套（FW 2.03 only，零机身写入）
#    -> src/zvc_boot/build/lcd-ui-icons-release/zoom-dial-dryrun-203/manual-install/
python3 -B tools/build_release.py --zoom-dial-dryrun

# 5) 阶段 4 正式加固实验版 10 件套（FW 2.03 only，含 ZVL_DIAL_STILL_ONLY=1）
#    -> src/zvc_boot/build/lcd-ui-icons-release/zoom-lever-203/manual-install/
python3 -B tools/build_release.py --experimental-zoom-lever

# 6) 正式加固 + Flight-Diag 10 件套
#    -> src/zvc_boot/build/lcd-ui-icons-release/zoom-lever-203/flight-diag/manual-install/
python3 -B tools/build_release.py --experimental-zoom-lever --flight-diag
```

### 3.4 构建校验

各配置的文件大小、SHA-256 和清单哈希见 [tools/repro_hashes.json](../tools/repro_hashes.json)。上游预编译包单独使用 [prebuilt/manifest.json](../prebuilt/manifest.json)。

## 四、拨杆与拨盘

### 4.1 两种工作方式

| 虚拟模式拨盘 | 可设置的项目 | 输入处理 |
| --- | --- | --- |
| 关 | W 和 T 各 60 个选项 | 原厂变焦、仅拍摄禁用或 58 个原厂事件。按下去重，按事件定义配对释放 |
| 开 | 方向、旋转速度、确认速度 | 两端共同控制拨盘，原快捷键设置保留 |

菜单在 [sd_update.c](../src/zvc_boot/sd_update.c) 中生成。事件表和语言资源编号见 [menu_touch_loader.c](../src/zvc_boot/menu_touch_loader.c)。[zoom_lever_loader.c](../src/zvc_boot/zoom_lever_loader.c) 只接受原厂和虚拟拨盘两种新配置。旧版 `ZvlFunc` 枚举仍用于解析历史记录，不可直接当作快捷键下标。

### 4.2 虚拟模式拨盘与安全交互约束

- **生效范围（`ZVL_DIAL_STILL_ONLY = 1`）**：仅在**拍照（Still）模式**下响应 W/T 唤起虚拟模式拨盘；视频模式与 S&Q 模式下 W/T 直接透传回原生变焦。
- **8 档位**：`P` / `A` / `S` / `M` / `1` (`M + PP OFF`) / `2` (`M + PP7`) / `3` (`M + PP8`) / `AUTO`。
- **交互与防误触**：按住按所选速度连续旋转、按最后实际显示位姿过半吸附（150–240 ms）、松手后按确认速度自动提交（中 600 ms、快 300 ms、慢 900 ms）。若处理最后一条松手事件时已过确认期限，重新留出 300 ms。OK 提前确认、MENU 取消、快门（S1/S2）取消候选且无条件放行正常拍摄。
- **硬性安全门禁**：
  - **无有效呈现绝不提交**：只有本次手势内 `zvl_canvas_blit_tile()` 返回 `true` 并调用 `zvl_dial_note_presented()` 后，才允许提交机身设置。
  - **未知模式绝不猜测**：若当前曝光值既不是 `P/A/S/M` 也不是精确匹配的 `AUTO`，`zvl_dial_driver_read()` 直接返回 `false`，不弹盘、不映射为 `AUTO`。
  - **尊重外部状态变化**：确认前比对当前实读模式与手势起始 `start_mode`；若等待期间机身被外部切换，直接取消并保留外部新模式。
  - **精准事件过滤与休眠恢复**：`createEvent` 仅过滤精确 `(keycode, edge)`，电源与快门永远放行；电源事件触发 `1000 ms` 非锁死静默窗口（`power_quiet_until_ms`），确保关机无干扰、Suspend-to-RAM 唤醒后立即恢复。

---

### 4.3 P2 退出预设时恢复原 PP（方案 C）

虚拟拨盘只在拍照模式下管理这次预设使用的 PP。首次确认进入 1、2、3 任一档时，插件在改变曝光前读取当前 PP，待预设回读成功后保留原值。PP OFF 也是有效原值。连续换预设只更新当前预设，保留第一次记录。

| 操作 | 结果 |
| --- | --- |
| A（PP OFF）→ 2 → 3 → P | 依次使用 PP7、PP8，回 P 后恢复 PP OFF |
| M（PP6）→ 3 → 1 → M | 依次使用 PP8、PP OFF，回 M 后恢复 PP6，即使曝光一直是 M |
| 2（PP7）→ 手动改为 PP4 → S | 读到手动改动后放弃旧记录，保留 PP4 |
| P → A → S → M | 没有待恢复记录时不改 PP |
| 3 → AUTO → A | AUTO 中不写 PP，回 A 后核对当前 PP 再决定是否恢复 |

- **恢复条件**　通过虚拟拨盘确认 P/A/S/M，且目标曝光回读正确后，再读 PP。若仍是上个预设的值，恢复原值并回读；已经等于原值时省略写入。若读到其他 PP，尊重当前值并清除旧记录。判断依据是 PP 编号，无法识别同号重选或配置文件内部参数的变化。
- **取消与失败**　滚动候选、MENU 或快门取消不触发恢复。若恢复失败且仍能确认上个预设的 PP，保留记录，下一次通过拨盘确认普通档时再尝试。后台轮询不主动写 PP。视频与 S&Q 不执行这项恢复。
- **生命周期**　记录只在插件运行内存中保存，不增加菜单项，不改拨盘配置。如果在预设档直接断电，冷启动后无法恢复断电前的原值。升级前已残留的 PP 也无法追溯，请先在普通档手动选择所需 PP。

代码见 [zl_dial_driver.c](../src/zoom_lever/zl_dial_driver.c) 的 `dispatch()`、`advance()`、`finish()` 和 `zvl_dial_driver_read()`。

---

## 五、底层架构与 FW 2.03 实机验证锚点

### 5.1 二进制格式与存储边界

- **快捷键配置**保存在 `/setting/zvc/zoom_keys.cfg`，共 10 字节，两行分别为 `w=NN`、`t=NN`，均以 LF 结尾，编号范围 00–59。
- **拨盘配置**：`/setting/zvc/zoom_dial.cfg`，魔数 **`ZVLC`** (`0x434C565A`)，版本 `1`，固定 `32 B`（含 `bk_written_mask`、`bk_orig[4]`、`bk_applied[4]` 与 IEEE CRC32）。
- **独立 PIC 模块**：`/setting/zvc/zvc_zoom_lever.bin`，魔数 **`ZVZL`** (`0x4C5A565A`)，ABI `1`，总长下限 `48 B`、上限 **`98,348 B`**（16 B 外头 + 28 B 入口表 + 最多 98,304 B 代码）。主机 `camera_install.py` 与设备 `zoom_lever_loader.c` 均校验：CRC32、6 个入口 Thumb 位与代码边界、`slot_state` 4 字节对齐且防溢出且全零、文件精确 EOF。
- **渲染区域**：在 Sony 原生 `640×480` RGBA4444 `GEN_CacheInsImg` 透明覆盖层上局部绘制 **`272×288`** 瓦片（双缓冲差分上传，使用 `GRM_bitmapGetRowPixelCount` 返回的实测 `pitch=1280`，保持 30 Hz 原厂节拍 `ZVL_ENABLE_WS_60HZ = 0`）。

### 5.2 FW 2.03 `libObj.so` 字节门禁输入跳板表（实机捕获并验收，见 `src/zoom_lever/zoom_lever_gates.S` 与 `zvc_boot.c`）

全部 8 个输入入口均位于 `libObj.so`，由 `zvc_boot.elf` 在 `im.elf` 冻结窗口内逐字节核对原始序言后写入跳板，休眠门控代码（404 B）装载于 `viewUnified2.so` 代码洞 `lv_base + 0x1300`（`ZVL_CAVE_OFFSET`）；若 `zvc_zoom_bridge.{on_snd,on_cb,on_create} == 0` 直接跳回原序言 thunk，任意一处校验失败全量原子回滚：

| 序号 | 符号（均位于 `libObj.so`） | 偏移 | 补丁长度与对齐 | 特殊重定位处理 |
| --- | --- | --- | --- | --- |
| `INP[0]` | `snd_InfraInputEvent_to_InputServant` | `0x11C62C` | 8B (`4k`) | 恢复至 `+0x11C635` |
| `INP[1]` | `InputService::callback_panel` | `0x11FAE0` | 8B (`4k`) | 原始 PC 相对常量（`libObj + 0x11FB98`）读出并回填 `zvl_lit_panel` |
| `INP[2]` | `InputService::callback_direct` | `0x11FD46` | 10B (`4k+2`, NOP+`ldr.w pc`) | 原始 `bl libObj+0x11FBBC` 改写为 `blx zvl_target_direct` |
| `INP[3]` | `InputService::callback_convert` | `0x11FE50` | 8B (`4k`) | 原始 `bl libObj+0x11FD58` 改写为 `blx zvl_target_convert` |
| `INP[4]` | `InputService::callback_direct_not_user_operation_and_not_reload_mss` | `0x11FCF4` | 10B (`4k`) | 整函数尾调用跳转至 `zvl_target_direct`（`libObj+0x11FBBC`） |
| `INP[5]` | `InputService::callback_convert_cap` | `0x11F32C` | 8B (`4k`) | 恢复至 `+0x11F335` |
| `INP[6]` | `InputService::callback_convert_focus_mag` | `0x11E650` | 8B (`4k`) | 恢复至 `+0x11E659` |
| `INP[7]` | `InputService::createEvent` | `0x11C89A` | 10B (`4k+2`, NOP+`ldr.w pc`) | 触控模块统一安装，拨盘适配器恢复至 `+0x11C8A5` |

### 5.3 FW 2.03 `libObj.so` 精灵脏标辅助签名表（实机捕获并启用，见 `src/zoom_lever/zl_canvas.c`）

`ZVL_ENABLE_UNEXPORTED_SPRITE = 1`，全部 5 个未导出偏移在运行时必须逐字节匹配阶段 1 真机捕获的机器码签名（实机 `spr_mask = 0x1f` 全中）：

| 编号 | 用途 | `libObj.so` 偏移 | 运行时签名校验长度 |
| --- | --- | --- | --- |
| `SPR[0]` | `sprite_set_img` | `0x624DD4` | 16 字节 |
| `SPR[1]` | `sprite_invalidate` | `0x624EB4` | 16 字节 |
| `SPR[2]` | `element_invalidate` | `0x62798A` | 16 字节 |
| `SPR[3]` | `element_mark_dirty` | `0x8646F0` | 16 字节 |
| `SPR[4]` | `gfximg_set_dirty` | `0x6427C8` | 10 字节 |

### 5.4 FW 2.03 `viewUnified2.so` 桥接签名表（精确摘自 `src/zoom_lever/zl_camera_203.c`）

| 能力 | 符号 / `viewUnified2.so` 偏移 | 运行时校验门禁 |
| --- | --- | --- |
| Exposure Getter | `_ZN33CmnViewModelWrpCameraExposureMode21getExposureModeActValEv` @ `0x0044121C` (Thumb `+1`) | 符号地址精确匹配 + **64 字节**机器码全比对 |
| Exposure Setter | 未导出 @ `0x004412B0` (Thumb `+1`) | **70 字节**机器码全比对 |
| Shoot Mode Commit（P/A/S/M & AUTO） | 未导出 @ `0x006DEC6C` (Thumb `+1`) | **20 字节**机器码全比对 |
| Category / RecMode BackupRead | `_ZN21CmnViewModelIfWrapper10backupReadEiPv` @ `0x006C9126` (Thumb `0x6C9127`) | 符号地址精确匹配 |
| PP Manager Util & Vtable | `CmnViewRemoteDataMgrUtil::C1/D1` @ `0x005CF938` / `0x005CF8E0`，vtable @ `0x00BAF6B8` | 构造/析构符号地址匹配 + 运行时 vtable 指针与 `vt[3]`/`vt[17]` 三重匹配 |
| PP Getter / Setter | 未导出 @ `0x0048DAE8` / `0x0048D8CE` (Thumb `+1`) | 各 **24 字节**机器码全比对 |

---

## 六、在另一台电脑上完整复现步骤

```bash
git clone <你的远端仓库地址> ZV-E10-Custom-LUT
cd ZV-E10-Custom-LUT
git checkout feat/zoom-lever-debug

# 1. 配置 xPack GNU Arm Embedded GCC 15.2.1-1.1
export ZVC_ARM_TOOLCHAIN="<xpack-arm-none-eabi-gcc-15.2.1-1.1/bin>"

# 2. 跨 OS 可复现构建校验（全部 6 套构建 + 双清一致 + 零泄漏 + 零输入导出 + VFPv3-D16 + 锁哈希比对）
python3 -B tools/verify_repro_build.py --all

# 3. 宿主 C 单元测试（20 组宿主回归）
gcc -std=c11 -DZVL_HOST_TEST -Wall -Wextra -Isrc/zoom_lever \
  src/zoom_lever/test_zoom_lever_host.c \
  src/zoom_lever/zl_input.c src/zoom_lever/zl_dial.c \
  src/zoom_lever/zl_dial_layout.c src/zoom_lever/zl_dial_driver.c \
  src/zoom_lever/zl_dial_render.c src/zoom_lever/zl_elf.c \
  src/zoom_lever/zl_canvas.c -lm -o /tmp/test_zl && /tmp/test_zl

# 4. 安装器与 FW 2.02/2.03 门禁测试
python3 -B tools/test_install.py
python3 -B src/zoom_lever/test_analyze_frames.py

# 5. 构建最终 FW 2.03 正式加固实验包并执行离线跳板门禁校验
python3 -B tools/build_release.py --experimental-zoom-lever
python3 -B src/zoom_lever/test_zoom_gates_offline.py
python3 -B src/zoom_lever/test_shared_gate_arm.py  # 需要 Unicorn
```

### 部署到 FW 2.03 真机（确保已有完整 eMMC 备份并启动已授权 `jiritsu` 会话）

```bash
python3 -B tools/install.py \
  --session-dir "<你的 session-dir>" \
  --toolkit-client "<你的 toolkit-client>" \
  --python "<你的 toolkit python>" \
  --payload-dir "src/zvc_boot/build/lcd-ui-icons-release/zoom-lever-203/manual-install" \
  --no-seed-packs
```

安装完成后按 [zoom-lever-debug-plan.md](zoom-lever-debug-plan.md) 执行 10 项文件 MD5 回读、核对 `/etc/ld.so.preload`、安全关闭会话（确认 `state.json` 中 `loader_files_removed=true` 且 `service_returned=true`），再拔 USB、拔电池冷启动即可使用。

---

## 七、拨盘动画与实机计时

沿用原厂 UI 回调节拍。启动保护通过且首个动画回调已过去 3.5 秒后，在已启用拨盘的拍照待机空闲期预热隐藏画布。提前拨动仍可按需初始化。静态盘面缓存额外占用 153 KiB，分配失败时沿用完整绘制。每帧恢复旧文字与标记覆盖的 16×16 块，在新旧范围内对比显存影子。锁定失败保留待更新范围，解锁失败则下一帧全量同步。

Stage 11 在上次成功提交后 10 ms 内合并没有新输入的持拨或回弹回调，保留持拨经过的时间。松手、反向、确认和取消立即处理。持拨首步上限为 16 ms，后续步长以 33 ms 为参考，每步调整剩余时间与参考周期差值的三分之一，上限 46 ms。最多留 33 ms 给后续帧，不预支时间。例如 45、22 ms 交替时，步长为 37、30 ms。持续超时会降低转速。松手参考已提交画面，回弹曲线、确认和超时按真实时间执行。

使用 `python -B src/zoom_lever/build_zoom_lever.py --flight-diag` 构建计时模块。Stage 10 去掉输入线程的按键日志，动画期间在内存采样，收起后一次追加到 `/setting/zvc/zoom_diag.log`。每次启动最多 6 组，每组取前 112 个可见回调。常规构建不记录。若日志超过客户端单次读取上限，分块取回并校验后再运行 `python -B src/zoom_lever/analyze_frames.py zoom_diag.log`。

每行包含标记与 9 个 8 位十六进制字段。分析脚本输出毫秒，忽略旧版汇总行。只统计持续持拨期间的相邻提交，松手后静止等待不计入分位数。

- `#` 依次记录组号、采样数、可见回调数、首次提交延迟 ms、初始化 µs、缓存可用、提交数、写位图失败数，以及事件到首轮处理时刻的间隔 ms。事件时间经过队列校正，首轮处理时刻在原厂函数之后。
- `@` 依次记录回调入口时间、入口间隔、原厂函数耗时、状态与事件处理耗时、绘制耗时、显示与提交耗时、入口到采样末尾耗时、标志与角度、线程 CPU 时间。时间均为 µs，CPU 时钟不可用时为 `ffffffff`。标志在高 8 位，位 0、1、2 分别为持拨、成功提交、写位图失败。低 24 位为上次提交角度的有符号毫度数。

Stage 11 增加标志位 3，表示主动合并。对超过 50 ms 的间隔，查看 `slow` 内同一段的耗时与 `coalesced` 次数。回调间未覆盖的时间含系统等待、其他 UI 任务及采样开销。结合入口间线程 CPU 增量与实际经过时间来判断线程是否持续运行。仅凭未覆盖时间无法归因于某个原厂组件。同转速对比 `under_15`、`over_80` 和相邻提交角度步长标准差 `angle_step_sd_deg`。

在同一拍照档位和转速下，分别测开机待机 5 秒后的第一次、连续呼出、菜单返回和反向拨动。持拨约 2 秒后按 MENU 取消。比较首帧延迟与长间隔次数。提交时间只反映软件调用完成，LCD 实际显示需观察机身。

## 八、开源许可说明

本模块移植参考了 GPLv3 许可的 [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin)，版权与许可声明见 [licenses/ZVE10-Plugin-GPLv3-Notice.txt](../licenses/ZVE10-Plugin-GPLv3-Notice.txt)。
