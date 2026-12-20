# W/T 变焦拨杆与虚拟模式拨盘 — FW 2.03 安全边界、实机验收档案与回退方案

> [!NOTE]
> 架构说明、构建命令与配置迁移见[架构与构建说明](zoom-lever-handoff.md)（[English](zoom-lever-handoff.en.md)）。本文聚焦**安全边界声明、真机分阶段验收记录（含 2026-12-20 上游 v0.4.8 合并版验收）以及 L1–L3 分级回退步骤**。

---

## 一、安全边界与真实风险声明

### 代码可证实的隔离边界
1. **不改写 `/usr` 只读固件分区**：仅写入 `/setting/zvc/` 与 `/etc/ld.so.preload`（完整保留第三方预加载项如 `/setting/zvm/libzvm_preload.so`）。
2. **零 Sony 输入符号导出**：`libzvc_preload.so` 不导出任何 Sony 输入符号，确保 `zvc.disable`、`boot.guard`、默认关闭状态、FW 2.02 及非 `im.elf` 进程完全隔离。`InputService::createEvent` 由触控模块门禁单点安装，拨盘模块仅在 FW 2.03 十件套中启用。
3. **浏览菜单零副作用**：打开或浏览第 7 标签绝不加载 `zvc_zoom_lever.bin`，也不触碰 `WidgetSystem` 或绕过 `zoom_lever.guard`。
4. **运行期保守收敛**：
   - 新版 W/T 快捷键走原厂 `FuncEvent`，不再写入 C4；C4 逻辑仅保留用于恢复历史 Fork 配置；
   - 虚拟模式拨盘默认仅拍照模式启用（`ZVL_DIAL_STILL_ONLY = 1`），视频与 S&Q 透传原厂变焦；
   - 保持原厂 30 Hz UI 节拍（`ZVL_ENABLE_WS_60HZ = 0`）；
   - BIONZ X VFPv3-D16 硬件约束（`-mfpu=vfpv3-d16` + 链接后 `objdump -d` 门禁）与 5 处精灵辅助完整字节签名门禁（`spr_mask = 0x1f`）全部强制执行。

### 明确不作无证据承诺的风险点
- **不承诺“零 NVRAM 写入”或“拔电池必复原”**：曝光模式、`Shoot Mode`、PP 及历史 C4 恢复属于机身设置写入，原厂系统可能在关机或其他路径将其同步至 NVRAM。
- **不假设异常后必可进入 USB 服务会话**：若严重异常导致无法切入大容量存储或 `im.elf` 反复崩溃，最终兜底依赖完整 eMMC 双遍备份（用户区 + B0/B1）与 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) 恢复流程。

---

## 二、最新实机验收记录（合并上游 v0.4.8 + 虚拟模式拨盘）

### 阶段 12：上游 v0.4.8 共享 `createEvent` 合并版 FW 2.03 全量验收 — **实机 PASS（2026-12-20）**

- **目标机身**：一代 Sony ZV-E10（FW `2.03` / `30110_06.2026060501`），测试前恢复至未安装插件的原厂状态（`/etc/ld.so.preload` 为空，`/setting/zvc/` 不存在），复用已双遍校验通过的完整 eMMC 备份。
- **部署套件**：`zoom-lever-203/manual-install` 常规无日志十件套（`manifest.json` SHA-256 `b3c84f3ceba0f713308eb6e0290133a2e3337efe2e5abc8e943222e749cfa25a`，与 `tools/repro_hashes.json` 字节一致），同步预装 11 套预置滤镜包。
- **回读与会话核对**：10 个正式文件 MD5 全部与本地构建一致，`/etc/ld.so.preload` 准确为 `/setting/zvc/libzvc_preload.so`，无残留 `zvc.disable` / `.maintenance-lock` / `boot.guard`；`jiritsu` 会话正常关闭（`state=closed`、`loader_files_removed=true`、`service_returned=true`）。
- **实机功能验收**：拔电池冷启动后，机主确认以下全部功能正常：
  - 第 7 标签 3 页菜单、自定义 LUT 实时预览/直出/微调、11 套机内滤镜包切换；
  - 第 3 页「变焦拨杆」下键防跳回修复、W/T 独立 58 项原厂快捷键、主菜单与 Fn 内自动屏蔽、单张/放大回放透传、关闭菜单触控后快捷键独立生效；
  - 开启「虚拟模式拨盘」后拍照模式正常旋转/确认/取消与预设退出 PP 恢复、视频与 S&Q 原厂变焦透传、关闭拨盘后立即恢复原 W/T 快捷键、休眠唤醒与拔电池冷启动持久化。

---

## 三、历史分阶段真机验收档案（合并前，FW 2.03）

| 阶段 | 构建 / 变更内容 | 关键发现与真机结果 |
| --- | --- | --- |
| **阶段 0** | 离线基线与 eMMC 备份 | 锁定 xPack GCC `15.2.1-1.1` 双清复现；完成同机 `nflasha` + `B0/B1` 双遍备份（16 分区 0 差异）与机内文件基线快照 |
| **阶段 1** | `--zoom-probe` 只读探针 | 实机捕获 `libObj.so` 8 处输入点 `INP[0..7]`、5 处精灵辅助 `SPR[0..4]`、`WidgetBase::onAnimate` 与 `CAM` 桥接；实证 FW 2.03 `Backup_read` 成功返回 `1` 并修正回滚判定；`GUARD_CLEARED=1` |
| **阶段 2** | `--zoom-passthrough` 转发计数 | 落地 `zoom_lever_gates.S`（404 B 休眠门控）；实机记录 2,623 次转发调用，全按键零丢键零延迟，`GUARD_CLEARED=1` |
| **阶段 3** | `--zoom-dial-dryrun` 显示演练 | 定位并根治 BIONZ X VFPv3-D16 `SIGILL` 重启、画布 `pitch=1280` 与 `spr_mask=0x1f` 签名、以及 Suspend-to-RAM 电源唤醒恢复（改为 `1000 ms` 非锁死静默窗）；实机 526 次 blit 零写入通过 |
| **阶段 4** | `--experimental-zoom-lever` 4A/4B/4C | 4A C4 事务恢复、4B 拨盘拍照写入与 `ZVL_DIAL_STILL_ONLY=1` 定型、4C `zoom_lever.disable` L1 应急停用与恢复全部实机通过 |
| **阶段 5–6** | P0 总禁用/确认速度 + P1 旋转速度 | 三档确认速度（300/600/900 ms）、三档旋转速度与跨圈吸附实机通过 |
| **阶段 7** | P2 退出预设恢复原 PP（方案 C） | 实机 7 条切换路径（含 `A→2→3→S`、`M(PP6)→3→1→M`、手动改 PP4 保留、经 `AUTO` 返回及普通档互切）全部符合预期 |
| **阶段 8** | P3 统一拨杆菜单 | 统一菜单与旧分向兼容配置在 FW 2.03 实机升级通过 |
| **阶段 9–11** | 动画流畅度与无日志常规版 | 空闲预热、153 KiB 静态盘面缓存、16×16 脏块恢复、10 ms 过密回调合并与 33 ms 参考步长平滑；常规无日志模块（28,882 B，MD5 `1a6926aff86df50c4e0b4573c7226056`）实机反馈明显流畅 |

---

## 四、异常分级与回退原则

- **严禁事项**：切勿在 USB 会话中停止或杀掉 `im.elf`；写入或回读结果不明时保持供电与 USB 连接，先只读核对；插拔 USB 或开关机前必须确认 `jiritsu` 会话正常关闭且 `state.json` 中 `loader_files_removed=true`、`service_returned=true`。
- **L1（仅停用拨杆模块，相机可正常连接 `jiritsu`）**：
  1. 先运行 `tools/diagnose.py` 留存只读报告（若有诊断日志另存 `/setting/zvc/zoom_diag.log`、`flight.log`、`crash.log`）；
  2. 写入停用标记（保留 LUT / 屏幕校色 / 触控，已在 4C 实机验证）：
     ```sh
     : > /setting/zvc/zoom_lever.disable && sync
     ```
  3. 正常关闭会话后拔电池冷启动；如需重新启用，删除该标记并冷启动即可。
- **L2（回退至上游稳定版或移除插件，仍可连接 `jiritsu`）**：
  1. 备份 `/setting/zvc/` 中现有配置（含 `zoom_keys.cfg`、`zoom_dial.cfg`、`zoom_lever.cfg`）与滤镜包；
  2. 使用仓库 `prebuilt/`（上游 v0.4.8 稳定九件套）重跑 `tools/install.py --no-seed-packs` 回退；或运行 `tools/uninstall.py --remove-preload`（保留 `/etc/ld.so.preload` 其他条目与用户数据，详见[恢复指南](recovery.md)）；
  3. 确认备份完整后，可按需手动清理 `/setting/zvc/zvc_zoom_lever.bin`、`zoom_dial.cfg`、`zoom_keys.cfg`、`zoom_lever.guard`。
- **L3（无法开机或无法建立 USB 服务会话）**：停止反复拔插电池重试，保留完整 eMMC 双遍备份，按 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) 的硬件恢复流程处理。
