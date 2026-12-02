# 暖启动镜像（WBI）检查与失效处理

中文 | [English](wbi.en.md)

## 什么时候需要做这一步？

- **按需执行**：按[安装指南](install.md)完成安装、拔电池重启后，如果主菜单已经正常出现第 7 个「自定义」标签，**不需要**执行本页操作。
- **常见触发场景**：安装校验通过、`/etc/ld.so.preload` 与 `/setting/zvc/` 六个文件全部正常，但拔电池 30～60 秒重启后仍然只有原厂 6 个标签，且 `tools/diagnose.py` 的 `warmboot_dmesg` 出现 `WARMBOOT` / `liro resume (WBI)`。
- **原因**：原厂相机的 eMMC `nflasha5` 分区保存有一份 60 MiB 的 **WBI（暖启动休眠镜像，`WBI1`）**。只要该镜像处于有效（`valid`）状态，即使拔掉电池断电，开机时系统依然会从休眠镜像恢复 `im.elf`，导致 `im.elf` 不会重新读取 `/etc/ld.so.preload`。
- **做过 5GHz Wi-Fi 解锁的相机**：之前在 [ZV-E10-5GHz-WiFi-Unlock](https://github.com/dino2048/ZV-E10-5GHz-WiFi-Unlock) 中已经使 WBI 失效的相机，通常不会遇到此问题，也**不需要**重复执行。
- **无需修改 Wi-Fi**：本仓库内置的 `tools/wbi.py` 移植自 5GHz Wi-Fi 项目的同源实现，但移除了 Wi-Fi 补丁与 Backup 属性检查，专供只安装 Custom LUT 的相机独立使用。

> **风险提示**
> 本流程通过 Sony 原厂 2.03 更新包中的 `ud_wbi_drop.elf`（已在 2.02 与 2.03 实机验证）**仅清零 `nflasha5` 的首 512 字节**，其余 62,914,048 字节保持不变。但由于操作写入内部 eMMC，**执行前请务必先保留本机完整 eMMC 备份，并了解 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) 的 Pico Fastboot 硬件恢复条件**。WBI 已经失效（`already-invalid`）时禁止重复写入。

---

## 1. 离线提取 Sony 原厂工具（`ud_wbi_drop.elf`）

`ud_wbi_drop.elf`（6,200 字节）来自 **Sony ZV-E10 2.03 官方更新包**，在机身固件 **2.02 和 2.03** 上均可使用，提取过程不需要升级相机。本仓库不分发 Sony 专有文件，需自行从 Sony 支持官网下载 `Update_ZVE10V203.exe`（**不要运行升级器**）。

使用固定提交 `cdba742b73eed5981480c326aeb30033aabf0223` 的 [fwtool.py](https://github.com/ma1co/fwtool.py)（Windows 使用系统自带 `expand.exe`，macOS / Linux 需安装 `cabextract`）：

```powershell
git clone https://github.com/ma1co/fwtool.py.git vendor\fwtool
git -C vendor\fwtool checkout --detach cdba742b73eed5981480c326aeb30033aabf0223
python -m pip install pycryptodomex PyYAML
python -B tools\extract_sony_wbi.py `
  --exe C:\path\to\Update_ZVE10V203.exe `
  --fwtool vendor\fwtool `
  --work-dir private\sony-extract `
  --out private\sony-wbi\ud_wbi_drop.elf
```

脚本会逐层校验 EXE、CAB、DAT 与最终 ELF 的 SHA-256（期望值 `f2a5b27a0c11d55a612d61e61e82c55278efb744052ecb8ec2cbbd8851d0ea6e`），绝不执行提取内容。

---

## 2. 启动 WBI 服务会话并只读查询 `wbi-status`

先确认已关闭其他占用相机的 toolkit 会话。在**本仓库根目录**运行（将 `ZVE10_TOOLKIT` 设为你的 `zv-e10-toolkit` 目录，并用 toolkit 的虚拟环境 Python 运行）：

**固件 2.02（`terminal` 后端）：**

```powershell
$env:ZVE10_TOOLKIT = 'C:\zve10\zv-e10-toolkit'
$py = 'C:\zve10\zv-e10-toolkit\linux\.venv\Scripts\python.exe'
$session = 'C:\zve10\sessions\wbi-01'
& $py -B tools\wbi.py serve --session-dir $session --backend terminal --firmware 2.02 --driver libusb --idle-timeout 900 --owner-authorized-write
```

**固件 2.03（`jiritsu` 后端）：**

```powershell
$env:ZVE10_TOOLKIT = 'C:\zve10\zv-e10-toolkit'
$py = 'C:\zve10\zv-e10-toolkit\linux\.venv\Scripts\python.exe'
$session = 'C:\zve10\sessions\wbi-01'
& $py -B tools\wbi.py serve --session-dir $session --backend jiritsu --firmware 2.03 --driver libusb --idle-timeout 900 --owner-authorized-exec --owner-authorized-write
```

等待 `state.json` 显示 `"state": "ready"` 后，在第二个 PowerShell 窗口执行只读查询：

```powershell
$env:ZVE10_TOOLKIT = 'C:\zve10\zv-e10-toolkit'
$py = 'C:\zve10\zv-e10-toolkit\linux\.venv\Scripts\python.exe'
$session = 'C:\zve10\sessions\wbi-01'
New-Item -ItemType Directory -Force private | Out-Null
@{ action = 'wbi-status' } | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath private\req.json -Encoding UTF8
& $py -B tools\wbi.py request --session $session --request-file private\req.json
```

- 若返回 `"status": "already-invalid"`，说明 WBI 已经失效，**不要继续执行写入**，直接关闭会话并按[恢复指南](recovery.md)或 `tools/diagnose.py` 排查其他原因。
- 若返回 `"status": "valid"`，继续第 3 步。

---

## 3. 双备份并准备（`wbi-prepare`，只读）

将 `displayed_firmware` 改为相机实际屏幕版本（`2.02` 或 `2.03`），确保本机至少预留 400 MiB 磁盘空间：

```powershell
@{
  action = 'wbi-prepare'
  model = 'ZV-E10'
  displayed_firmware = '2.02'
  sony_tool = 'private/sony-wbi/ud_wbi_drop.elf'
} | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath private\req.json -Encoding UTF8
& $py -B tools\wbi.py request --session $session --request-file private\req.json
```

此步骤**不会写入相机**。它会两次核对 `/version.txt`、校验 `/usr/lib/libObj.so` 指纹和 `/dev/nflasha5` 几何参数（61,440 KiB / 起始扇区 180224 / 长度 122880），将 60 MiB WBI 分区连续读取两遍并逐字节核对一致，最后返回一次性 `token` 与 `confirmation` 字符串（形如 `INVALIDATE WBI <sha256>`）。

---

## 4. 明确确认后执行一次（`wbi-drop`）

审阅第 3 步返回的双备份哈希与风险提示，确认已有完整恢复准备后，将 `PREPARED_TOKEN` 和 `CONFIRMATION_STRING` 替换为第 3 步返回的精确值：

```powershell
@{
  action = 'wbi-drop'
  prepared = 'PREPARED_TOKEN'
  sony_tool = 'private/sony-wbi/ud_wbi_drop.elf'
  confirm_emmc_write = 'CONFIRMATION_STRING'
  recovery_ready = $true
} | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath private\req.json -Encoding UTF8
& $py -B tools\wbi.py request --session $session --request-file private\req.json
```

工具会重新核对设备身份与双备份、消耗一次性令牌、通过 `SET_FILE2` 上传并 `GET_FILE` 逐字节回读校验工具与固定配置，只执行一次 `ud_wbi_drop.elf`，随后完整读回 60 MiB 分区，验证**仅首 512 字节清零且其余 62,914,048 字节完全不变**，并清理 `/tmp/jiritsu/zve10-wbi-*` 临时目录。

---

## 5. 关闭会话并真正冷启动

1. 若之前创建过 `/setting/zvc/zvc.disable` 临时停用插件，确认在准备启用前按[恢复指南](recovery.md)将其移除。
2. 正常关闭服务会话（在 toolkit 客户端或按常规方式结束，确认 `state.json` 为 `closed`、`service_returned=true`，2.03 同时确认 `loader_files_removed=true`）。
3. 拔掉 USB、关机等待访问灯熄灭、取下电池 5–10 秒再装回开机。
4. 此时系统会执行真正的冷启动，`im.elf` 将加载 `/etc/ld.so.preload`，主菜单会出现第 7 个「自定义」标签。

如写入或回读过程中出现任何异常，**立即停止，不要盲目重试**，保留会话目录中的 `wbi-*-read1.bin`、`read2.bin`、`prewrite.bin`、`after.bin` 与 `*-result.json` 证据文件以供排查或 Fastboot 恢复。
