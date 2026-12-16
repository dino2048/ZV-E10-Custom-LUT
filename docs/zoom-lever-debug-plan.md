# W/T 变焦拨杆与虚拟模式拨盘 — FW 2.03 分阶段真机安全验证与回退方案（方案 B）

> [!WARNING]
> **当前为尚未经过实机验证的实验分支**，仅面向 **第一代 Sony ZV-E10 固件 2.03**（`/version.txt` = `30110_06.2026060501`，`jiritsu` 后端）。
> - 安装器已强制校验：含 `zvc_zoom_lever.bin` 或 `target_firmware == "2.03"` 的实验包在 FW 2.02 会话上会在**零写入前直接拒绝**。
> - 未完成全部阶段实机验收前，**禁止覆盖 `prebuilt/`**，也不要合入 `main`。
> - 架构说明、跨 OS 可复现构建与哈希锁定表见：[zoom-lever-handoff.md](zoom-lever-handoff.md)。

---

## 一、安全边界与真实风险声明

### 代码可证实的隔离边界
1. **不改写 `/usr` 只读固件分区**：部署仅写入 `/setting/zvc/` 与 `/etc/ld.so.preload`（沿用现有稳定版预加载入口）。
2. **`libzvc_preload.so` 零 Sony 输入符号导出**：与稳定版 `v0.4.6` 一致，`.dynsym` 不导出任何 `snd_InfraInputEvent_to_InputServant` 或 `InputService::*` 符号。这意味着 `zvc.disable`、`boot.guard`、默认关闭状态、FW 2.02 及非 `im.elf` 进程均 **100% 保持原厂输入路径**。
3. **浏览菜单不加载模块、不修改 `WidgetSystem`**：第 7 标签文案由宿主只读返回，不会绕过 `zoom_lever.guard` 或触发 `zvl_init()`。
4. **首期缩减高风险面**：首轮虚拟快捷槽仅允许 **C4 单槽**（不触碰镜头实体 `Focus Hold`），并**关闭全局 60 Hz 刷新率修改**与未验证 2 字节精灵辅助函数。

### 明确不作无证据承诺的风险点
- **不能保证“零 NVRAM 写入”或“拔电池必然复原”**：本模块代码不显式调用 `Backup_sync_subsystem`，但原厂系统正常关机或其他模块可能将内存中的 Backup 值同步至 NVRAM；曝光模式、`Shoot Mode`、PP 及视频 AUTO 路径（`Bkup_Write`）均属于机身设置写入。因此任何写操作阶段都必须记录改前/改后/恢复后/冷启动后的实际读回值。
- **不能假设崩溃后一定能进 USB 服务会话**：若异常导致无法切入大容量存储或 `im.elf` 反复崩溃，软件停用标记可能无法写入，最终硬件恢复兜底依赖阶段 0 的完整 eMMC 备份（用户区 + B0/B1）与 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) 恢复流程。

---

## 二、当前构建档位说明

| 构建命令 | 输出目录（`src/zvc_boot/build/lcd-ui-icons-release/...`） | 用途与当前可执行状态 |
| --- | --- | --- |
| `python3 -B tools/build_release.py` | `manual-install/`（9 件） | 稳定版基线（支持 FW 2.02 & 2.03） |
| `python3 -B tools/build_release.py --zoom-probe` | `zoom-probe-203/manual-install/`（10 件，`libzvc_preload.so` = 64,156 B ≤ 64 KiB） | **阶段 1 专用只读探针**（零输入 Hook、零虚表修改、零机身写入）——**当前已就绪** |
| `python3 -B tools/build_release.py --experimental-zoom-lever` | `zoom-lever-203/manual-install/`（10 件，`libzvc_preload.so` = 64,468 B ≤ 64 KiB） | 已加固的运行时模块（等待阶段 1 实测字节接入 `zvc_boot.elf` 输入跳板） |
| `python3 -B tools/build_release.py --experimental-zoom-lever --flight-diag` | `zoom-lever-203/flight-diag/manual-install/`（10 件，`libzvc_preload.so` = 68,164 B） | 带 `flight.log` / `crash.log` / `zoom_diag.log` 诊断版（>64 KiB 自动走 gzip+base64 分块上传+MD5 回读，耗时较长） |

---

## 三、分阶段隔离验证流程

### 阶段 0：离线验证与只读基线核对（前置必做）
1. 在主机确认 `python3 -B tools/verify_repro_build.py --all`、宿主 C 单元测试与 `tools/test_install.py` 全部通过。
2. 确认满电、单一授权 FW 2.03 `jiritsu` 会话（`ready` 且 `write_mode: true`），核对 `/version.txt` = `30110_06.2026060501`。
3. 核对本机已有经哈希校验的完整 eMMC 备份（用户区 + B0/B1）。
4. 只读备份相机当前的 `/etc/ld.so.preload` 与 `/setting/zvc/` 全部文件（含 `zvc.cfg`、`look_adj.bin`、`packs/`、`last-sd-lut`），核查是否存在旧 `zoom_lever.cfg`、`zoom_lever.guard`、`zoom_lever.disable`、`.maintenance-lock`；记录当前机身曝光模式、PP 与自定义键基线。
5. 运行 `tools/diagnose.py` 留存安装前基线报告。

### 阶段 1：纯只读能力探针（**当前已就绪，首轮唯一允许安装的实验包**）
- **允许能力**：仅在 `im.elf` UI 启动时运行一次只读探针，扫描 `/proc/self/maps` 全部 `r-xp` (offset 0) `.so`，定位 8 个输入符号的真实所属库、偏移与前 16 字节机器码，记录 5 个精灵辅助偏移前 16 字节、Backup 接口与 C4 静/视当前值、曝光/ShootMode/PP/拍摄状态读回值，写入 `/setting/zvc/zoom_probe.log` 并验证清除 `zoom_lever.guard`。
- **明确禁止**：零输入符号导出、零输入跳板、零虚表/画布创建、零菜单配置项、零机身设置写入。
- **安装命令**（注意参数为 `--payload-dir`，建议加 `--no-seed-packs` 避免额外写入预设滤镜包）：
  ```powershell
  python -B tools/install.py `
    --session-dir "<你的 session-dir>" `
    --toolkit-client "<你的 toolkit-client>" `
    --python "<你的 toolkit python>" `
    --payload-dir "src/zvc_boot/build/lcd-ui-icons-release/zoom-probe-203/manual-install" `
    --no-seed-packs
  ```
- **操作与验收**：
  1. 核对写入后的正式文件 MD5（共 10 文件，以 `manifest.json` 为准，不再沿用旧文档固定 6 件脚本）。
  2. 正常关闭 `jiritsu` 会话并确认 `state.json` 中 `loader_files_removed=true` 且 `service_returned=true` → 拔 USB → 关机拔电池冷启动。
  3. **PASS 判据**：
     - 所有物理按键（W/T 变焦、快门 S1/S2、MENU、OK、Fn、C1、回放、录像、电源）与原有 LUT/校色/触控 100% 正常；
     - 重新建立 `jiritsu` 会话拉回 `/setting/zvc/zoom_probe.log`：完整包含 `=== ZVL_PROBE_START ...` 至 `=== ZVL_PROBE_END ===`、8 个 `INP[0..7]` 的 `.so` 名/偏移/16B 字节、`CAM`/`C4`/`READ` 读回结果，且 `GUARD_CLEARED=00000001`、`/setting/zvc/zoom_lever.guard` 不存在。
  4. **STOP 判据**：任何按键异常、出现重启/崩溃、无法重连 `jiritsu` 或 `zoom_probe.log` 缺失/不完整 → 立即停止并回退。

### 阶段 2：仅输入透传转发（需待阶段 1 数据落地 `zvc_boot.elf` 输入跳板后开启）
- **前置条件**：根据阶段 1 `zoom_probe.log` 确认全部目标输入入口的 `.so`、偏移与前导字节，在 `zvc_boot.elf` 中实现带原始字节门禁与原子回滚的输入跳板（`zvc.disable` 与 `boot.guard` 可 100% 撤回）。
- **允许 / 禁止**：仅转发原厂并按入口统计计数；严禁消费/重映射任何按键、严禁建画布/ticker、严禁写入机身设置。
- **PASS 判据**：逐键核对按下/松开（含快门、录像、电源、回放、USB 重连与冷启动），无丢键/重复/延迟。

### 阶段 3：仅虚拟拨盘显示演练（待阶段 2 通过后开启）
- **允许 / 禁止**：经验证的 `onAnimate` ticker + RGBA4444 画布（仅 30 Hz 原厂节拍）+ W/T 消费驱动动画；**严禁调用 `exp_set`/`shoot_commit`/`pp_set`/`Backup_write`/`Bkup_Write`、严禁 60 Hz 改写**。
- **PASS 判据**：拨盘位置/透明度/步幅无撕裂错位；连续 ≥30 帧且 ≥3 s 后 `zoom_lever.guard` 验证清除；睡眠唤醒、反复进出菜单、切回放/录像屏蔽均稳定，机身模式 0 变化。

### 阶段 4：受控机身写入（逐项单变量解锁）
1. **4A（仅 C4 单槽快捷键）**：先测放大对焦、再测创意风格联动 LUT、测回放透传、切回原厂与冷启动后复核 C4 静/视原值。
2. **4B（拨盘逐项写入）**：依次单独测试 ① P/A/S/M → ② 数字档 1/2/3（M+PP）→ ③ 静态 AUTO → ④ 视频模式/视频 AUTO → ⑤ S&Q 跳档 → ⑥ 休眠唤醒与冷启动持久性（每项均核验轻碰不写、MENU/快门取消不写、外部切模式不被回写）。
3. **4C（停用与降级恢复）**：实测 `zoom_lever.disable`、`tools/uninstall.py`、重装稳定 9 件套，确认原厂变焦与 C4 原值完全恢复。
4. **二期可选（不纳入首轮）**：`Focus Hold` 双槽与全局 60 Hz 节拍仅在阶段 4A–4C 全部稳定闭环后再独立评估。

---

## 四、异常分级与回退原则

- **严禁事项**：切勿在 USB 会话中停止或杀掉 `im.elf`；写入/回读结果不明时保持供电与 USB 连接，先只读核对；插拔 USB 或开关机前必须先确认 `jiritsu` 会话正常关闭且 `loader_files_removed=true`、`service_returned=true`。
- **L1（模块内部异常，相机可正常连接 `jiritsu`）**：
  1. 先只读拉取 `/setting/zvc/zoom_probe.log`、`zoom_diag.log`、`flight.log`、`crash.log` 及 `tools/diagnose.py` 报告；
  2. 仅停用拨杆模块（保留 LUT/校色/触控）：
     ```sh
     : > /setting/zvc/zoom_lever.disable && sync
     ```
  3. 正常关闭会话后拔电池冷启动。
- **L2（怀疑预加载库或跳板异常，仍可连接 `jiritsu`）**：
  1. 先拉日志与文件清单；
  2. 用仓库稳定版 `prebuilt/`（9 件套）重跑 `tools/install.py --no-seed-packs` 回退；或运行 `tools/uninstall.py --remove-preload`（保留 `/etc/ld.so.preload` 第三方条目与用户滤镜数据，详见 [recovery.md](recovery.md)）；
  3. 若需清理残留实验文件，确认已备份后再手动删除 `/setting/zvc/zvc_zoom_lever.bin`、`zoom_lever.cfg`、`zoom_lever.guard`、`zoom_probe.log`（重装稳定版默认不会主动删除它们，稳定版也不会加载它们）。
- **L3（无法开机或无法建立 USB 服务会话）**：停止反复拔插电池重试，保留阶段 0 的完整 eMMC 备份，按 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) 的硬件恢复流程处理。
