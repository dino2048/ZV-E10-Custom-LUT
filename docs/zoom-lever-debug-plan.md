# W/T 变焦拨杆与虚拟模式拨盘 — FW 2.03 真机安全验证与调试方案（Debug 版）

> [!WARNING]
> **当前为未经过实机验证的不稳定 Debug 版本**，仅面向 **第一代 Sony ZV-E10 固件 2.03**（`/version.txt` 为 `30110_06.2026060501`，`jiritsu` 后端）。
> 未完成全部阶段实机验收前，**不要覆盖仓库 `prebuilt/`**，也不要跳过前置备份和分阶段验证。
>
> 完整功能说明、架构实现、跨 OS 字节级一致构建环境配置与预期 SHA-256 哈希见：[zoom-lever-handoff.md](zoom-lever-handoff.md)。

---

## 一、固件安全边界与四重可恢复防线

### 为什么不会永久损坏固件？
1. **零只读分区改写**：整个方案只向 `/setting/zvc/` 写入模块文件与配置，不改写 `/usr` 只读固件分区、不改写 Bootloader、不改写内核镜像。
2. **零 NVRAM 持久化写入**：W/T 普通快捷键使用的 `C4` / `Focus Hold` 虚拟槽仅在 RAM 中通过 `Backup_write` 修改（**不调用 `Backup_sync_subsystem` 落盘**），断电拔电池即恢复原厂值；同时原厂值也会保存在 `/setting/zvc/zoom_lever.cfg` 中，切回原厂时立即恢复。
3. **严格字节签名门禁**：所有 FW 2.03 `viewUnified2.so` 未导出函数（曝光 getter/setter、Shoot Mode 提交、PP 虚表）均带完整机器码前缀校验，未命中则拒绝激活并保持原厂变焦。

### 仍然存在的真机风险
- **`im.elf` 进程崩溃/重启**：若 `zvc_zoom_lever.bin` 在渲染、心跳回调或原厂调用中出现越界/空指针，会导致相机 UI 进程崩溃并触发整机重启。
- **输入垫片异常**：`libzvc_preload.so` 通过 `LD_PRELOAD` 导出 `snd_InfraInputEvent_to_InputServant`、`InputService::callback_*`、`InputService::createEvent` 垫片。虽已同时实现 SysV `DT_HASH` 与 `DT_GNU_HASH` 两种内存 ELF 符号查找回退，但首次上机仍必须先以**默认关闭（零 Hook 激活）**状态验证所有物理按键与 USB 服务会话正常。

### 四重安全可恢复防线

| 防线 | 机制 | 作用范围 |
| --- | --- | --- |
| **防线 1：完整 eMMC 兜底** | 首次动刀前用 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) 完成一次 eMMC 完整备份（用户区 + B0/B1）并核对哈希 | 极端异常时的最终硬件级恢复兜底 |
| **防线 2：双层自动熔断** | 原有 `boot.guard`（连续 2 次启动异常禁用全插件）+ 新增 **`/setting/zvc/zoom_lever.guard`**（加载 `zvc_zoom_lever.bin` 前落盘，仅在 UI 线程稳定运行满 **3 秒**后自动删除） | 若新模块在启动或首帧崩溃，下次开机自动跳过 `zvc_zoom_lever.bin`，相机立即恢复正常开机，不会死循环 |
| **防线 3：模块级与全插件独立停用** | 仅停用变焦拨杆：创建 `/setting/zvc/zoom_lever.disable`；停用全插件：运行 `tools/uninstall.py`（创建 `/setting/zvc/zvc.disable`）或加 `--remove-preload` 移除 `/etc/ld.so.preload` 行 | 无需重刷，几秒内回退至稳定版或纯原厂 |
| **防线 4：默认静默安装** | 新装后 `zoom_lever.cfg` 不存在（`W=原厂, T=原厂`），`zvc_zoom_lever.bin` 开机根本不会 `mmap` 加载，只有手动进入第 7 标签修改后才激活 | 保证安装重启本身风险最低 |

---

## 二、构建带全链路日志的 Debug 调试包

不要使用默认无日志发布包进行首次实机调试，请构建 `--flight-diag` 诊断套件（同时启用信号崩溃捕获 `crash.log`、`flight.log` 和变焦拨杆专属日志 `zoom_diag.log`）：

```powershell
$env:ZVC_ARM_TOOLCHAIN = "<你的 xPack arm-none-eabi-gcc bin 路径>"
python -B tools/build_release.py --flight-diag
```

生成的 10 文件调试套件位于：
`src/zvc_boot/build/lcd-ui-icons-release/flight-diag/manual-install/`

> [!NOTE]
> 请勿运行 `--sync-prebuilt`，避免将调试包写入 `prebuilt/`。

---

## 三、五阶段渐进式真机验证流程

每个阶段必须**验收通过后再进入下一阶段**；任何一步异常立即跳到第四节执行日志采集与回退。

### 阶段 0：前置核对与备份（只读 → 备份）
1. 确认相机已连接 FW 2.03 `jiritsu` 会话（`ready` 且 `write_mode: true`），保持满电电池。
2. 核对 `/version.txt` 为 `30110_06.2026060501`，确认本机已有经过哈希校验的 eMMC 完整备份（用户区 + B0/B1）。
3. 将相机现有的 `/setting/zvc/` 全部文件（含 `zvc.cfg`、`look_adj.bin`、`packs/`、`last-sd-lut`）和 `/etc/ld.so.preload` 备份到电脑。

### 阶段 1：默认静默安装与输入垫片透传验收（最高优先级！）
此阶段验证 `libzvc_preload.so` 导出的输入垫片在**未启用变焦拨杆**时是否 100% 正常透传所有原厂按键：
1. 使用 `--install-set` 指定调试包目录安装（不修改 `prebuilt/`）：
   ```powershell
   python -B tools/install.py `
     --session-dir "<你的 session-dir>" `
     --toolkit-client "<你的 toolkit-client>" `
     --python "<你的 toolkit python>" `
     --install-set "src/zvc_boot/build/lcd-ui-icons-release/flight-diag/manual-install"
   ```
2. 正常关闭 USB 会话 → 拔 USB → 关机拔电池冷启动。
3. **必测项目**：
   - 所有物理按键正常响应（`MENU`、`Fn`、方向键、中央 `OK` 键、`C1`、回放键、录像键、半按/全按快门、电源开关）；
   - `W/T` 变焦拨杆保持原厂行为（数字变焦/电动变焦正常）；
   - 第 7 标签第 1 页 LUT、第 2 页屏幕校色与菜单触控均正常；
   - 第 7 标签第 2 页第 6 行可见 **「变焦拨杆」**（此时先**不要**改动 W/T 设置）；
   - 再次连接 USB 确认 `jiritsu` 会话正常连上，检查 `/setting/zvc/` 无 `crash.log`。

### 阶段 2：菜单子页与模块初始化探针
1. 进入 `MENU → 第 7 标签 → 第 2 页 → 变焦拨杆`，核对能正常看到：
   - `W 端: 原厂默认(变焦)`
   - `T 端: 原厂默认(变焦)`
   - `拨盘转向: 默认(W逆/T顺)`
2. 此时 `zvc_zoom_lever.bin` 已首次热加载。等待 **5 秒**（确认 3 秒健康窗口正常清除 `zoom_lever.guard`），连 USB 读取 `/setting/zvc/zoom_diag.log` 与文件列表：
   - 确认 `/setting/zvc/zoom_lever.guard` **已被自动删除**；
   - 检查 `ZL_INIT` 与 `ZL_CAM` 四个标志位：
     - `ZL_CAM <exp_avail> <auto_avail> <pp_ok> <ticker_ok>`
     - 期望值：`00000001 00000001 00000001 00000001`（若某位为 `0`，说明对应符号/签名未命中，立刻记录日志，无需继续盲测）。

### 阶段 3：普通 W/T 快捷键重映射验收（C4 / Focus Hold 虚拟槽）
1. 在「变焦拨杆」子页设置：`W 端 = 放大对焦`，`T 端 = 白平衡`（验证双槽分配：C4 + Focus Hold）。
2. 退出菜单回到拍摄取景界面：
   - 拨 `W` → 触发原厂放大对焦，且不触发原厂变焦；
   - 拨 `T` → 打开原厂白平衡选择，且不触发原厂变焦；
   - 进入**照片回放** → 拨 `W/T` 自动恢复原厂照片放大/缩略图索引；
   - 测试联动 LUT：将 `W 端` 改为 `创意风格`（并开启第 7 标签「自定义键启动LUT」），验证拨 `W` 能否一键直达自定义 LUT 列表；
   - 测试禁用：`W/T` 均设为 `禁用变焦拨杆`，确认取景与回放均无变焦动作；
   - 测试还原：将 `W/T` 改回 `原厂默认(变焦)`，确认原厂变焦恢复正常。

### 阶段 4：虚拟模式拨盘动画与防误触验收
1. 在「变焦拨杆」子页将 `W 端` 和 `T 端` 均设为 **「虚拟模式拨盘」**。
2. 回到静态拍照待机取景界面，逐项测试：
   - **防误触轻碰**：轻拨一下 `T`（< 200 ms）立刻松手 → 出现半透明圆盘略微转动后平滑回弹回原档，等待 600 ms 自动收起，机身曝光模式**不变**；
   - **按住旋转 + 过半吸附 + 600 ms 自动确认**：按住 `T` 约 0.5 秒跨过半档后松手 → 吸附到下一档（如 `P → A`），等待 600 ms 圆盘自动收起；再等待 ~500 ms 确认左上角原厂模式图标同步更新为 `A`；
   - **提前确认与取消**：
     - 转动选到新档位松手后，600 ms 内按 **中央 `OK` 键** → 立即收起并切换；
     - 转动选到新档位松手后，600 ms 内按 **`MENU`** → 立即取消收起，不改模式；
     - 转动选到新档位松手后，600 ms 内**半按/全按快门** → 立即取消拨盘，同时正常对焦/拍照；
   - **数字档（M + PP）与 AUTO**：
     - 切到 `1`（`M + PP Off`）、`2`（`M + PP7`）、`3`（`M + PP8`），核对曝光变为 `M` 且 PP 同步生效；
     - 切到 `AUTO` 并从 `AUTO` 切回 `A/M`，核对引擎切换稳定无误报；
   - **视频 / S&Q 类别切换**：按机身顶部的静止/视频/S&Q 键切换类别，核对 S&Q 下 `AUTO` 自动灰显且转动时自动跨过；录制视频中拨动 `W/T` 不弹出拨盘；
   - **拔电池冷启动持久性**：关机拔电池重开，确认设置保留、开机无重启、无 `zoom_lever.guard` 残留。

---

## 四、异常日志采集与应急回退

### 出现崩溃、卡死、按键失效或功能异常时
1. **不要连续反复重试**。先插 USB 进入服务会话，把以下诊断文件拉回电脑保存：
   - `/setting/zvc/zoom_diag.log`（模块初始化、FW 2.03 桥接命中位、画布创建、前 64 条按键事件）
   - `/setting/zvc/flight.log` 与 `/setting/zvc/crash.log`（如发生信号崩溃，含 `PC`/`LR`/寄存器与进程内存映射）
   - `/setting/zvc/kmsg.log`（如有）
   - 运行只读诊断：`python -B tools/diagnose.py --session-dir ... --toolkit-client ... --output zvc-diag.json`
2. **仅停用变焦拨杆模块（保留 LUT / 屏幕校色 / 菜单触控）**：
   在可写会话执行：
   ```sh
   : > /setting/zvc/zoom_lever.disable && sync
   ```
   然后关闭会话、拔电池冷启动即可恢复原厂变焦拨杆。
3. **完全回退至稳定发布版**：
   直接用仓库 `prebuilt/` 重跑 `tools/install.py`（不带 `--install-set`），或运行 `tools/uninstall.py`（需要彻底移除入口时加 `--remove-preload`），详见 [docs/recovery.md](recovery.md)。
