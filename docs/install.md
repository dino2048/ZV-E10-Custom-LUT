# 安装指南

中文 | [English](install.en.md)

**默认安装**使用 `prebuilt/` 中的稳定版九件套，不含实验拨盘，也不启用诊断日志。需要虚拟拨盘时，请选用 [FW 2.03 拨盘常规版](zoom-lever-handoff.md#四跨-os-可复现构建测试与部署)。如果安装器提示 `diagnostic logging`，请换用常规包。

适用于 Sony ZV-E10 一代（ILCE-ZVE10），支持机身固件 **2.02**（`terminal` 后端）与 **2.03**（`jiritsu` 后端），两版固件均已通过实机安装与菜单激活验证。 [2.03 实机反馈](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/2#issuecomment-7221030003)

下面以 Windows PowerShell 为例（macOS / Linux 用户可按 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) 说明启动对应固件的会话，再用相同参数运行 `tools/install.py`）。

升级默认保留已有的有效 24 项滤镜包。首次启动时，若机内包列表为空，插件会迁移已有的活动包和微调。旧 8 项包会换成随附的默认包，安装器会先备份旧包。`--replace-bundle` 可主动替换当前包。

安装器会修改相机的开机加载配置。插件运行异常可能导致菜单崩溃、反复重启或无法正常启动。开始前请确认备份可用，并查看[停用与恢复步骤](recovery.md)。

## 1. 准备环境并连接

- 准备 Python 3.10 或更新版本、可靠的 USB 数据线和电量充足的相机。（**macOS 提示**：部分纯充电或 iPhone 原装 C-to-C 线可能无法正常识别或频繁断连，如多次连接/握手失败，请优先更换标准高速 USB-C 数据线或通过 USB-A 转接线直连。）
- 按 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) 的最新版说明准备工具和 USB 驱动。下例使用 `libusb` 后端。开始安装前，确认当前 toolkit 能在你的电脑上建立对应固件的会话（2.02 使用 `terminal`，2.03 使用 `jiritsu`）。
- 在相机上将 USB 连接模式设为「大容量存储」，连接电脑并开机。

在 toolkit 的 `linux/` 目录中运行，把会话目录换成新的本机目录。

**固件 2.02（`terminal` 后端）：**

```powershell
$session = 'C:\zve10\sessions\custom-lut-install'
.\.venv\Scripts\python.exe -B host\zve10_terminal_server.py serve `
  --session-dir $session --backend terminal --firmware 2.02 --driver libusb `
  --idle-timeout 900 --owner-authorized-write
```

**固件 2.03（`jiritsu` 后端）：**

```powershell
$session = 'C:\zve10\sessions\custom-lut-install'
.\.venv\Scripts\python.exe -B host\zve10_terminal_server.py serve `
  --session-dir $session --backend jiritsu --firmware 2.03 --driver libusb `
  --idle-timeout 900 --owner-authorized-exec --owner-authorized-write
```

等待会话的 `state.json` 显示 `"state": "ready"`、`"write_mode": true`。在另一个 PowerShell 窗口的 toolkit `linux/` 目录接入同一会话：

```powershell
.\.venv\Scripts\python.exe -B host\zve10_terminal_client.py --session-dir 'C:\zve10\sessions\custom-lut-install'
```

在客户端提示符执行 `cat /version.txt`，只有读到与所选固件一致的版本串（2.02 为 `30110_05.2025031501`，2.03 为 `30110_06.2026060501`）才继续。保留该客户端给核对步骤使用。在服务端会话关闭前保持相机通电及 USB 连接。

## 2. 备份并核对安装包

- **整机 eMMC 备份（强烈建议）**。同一台相机已有 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) 的完整备份时，核对用户区和 B0/B1 的备份文件与校验记录后即可复用。首次备份按 Toolkit 指南将这三个区域各读取两遍并核对哈希。
- **已装过 5GHz Wi-Fi 解锁的相机**：可直接安装本插件，二者修改范围完全不重叠（本插件不碰 `CautionConfig.so`、Backup 属性或 `/usr`），安装或卸载均不会影响 5GHz Wi-Fi 功能。
- 在电脑上保留 `/etc/ld.so.preload` 的原始内容，若文件不存在也记录下来。已有安装时另存 `/setting/zvc/` 中的组件、`zve10_looks.bin`、`zvc.cfg`、`packs/`、`last-sd-lut` 和 `look_adj.bin` 中已存在的文件。用读回的文件或哈希确认备份可用。
- 在仓库根目录按 `prebuilt/manifest.json` 校验九件套的大小和 SHA-256，同时检查是否混入诊断版。

```powershell
python -B -c "import sys,pathlib; sys.path.insert(0,'tools'); from camera_install import read_payloads,reject_diagnostic_payloads; p=read_payloads(pathlib.Path('prebuilt')); reject_diagnostic_payloads(p); print('Verified',len(p),'payloads'); raise SystemExit(len(p)!=9 or 'zvc_zoom_lever.bin' in p)"
```

| 文件 | 用途 |
| --- | --- |
| `libzvc_preload.so` | 用户态预加载入口 |
| `zvc_boot.elf` | 启动加载器 |
| `zvc_fl4.ko` | 四类成像参数的内核模块 |
| `lut_view.bin` | 滤镜选择与微调面板 |
| `style_menu.bin` | 主菜单「自定义」标签 |
| `zve10_looks.bin` | 随附的默认 18 款滤镜包 |
| `zvc_lcd_ui.bin` | 屏幕校色界面 |
| `zvc_lcd_icons.bin` | 屏幕界面图标 |
| `zvc_menu_touch.bin` | 菜单触控 |

升级或回退拨盘版前，请备份 `/setting/zvc/` 下已有的 `zoom_lever.cfg`、`zoom_keys.cfg` 和 `zoom_dial.cfg`。若旧版仍占用 C4，先通过 2.03 拨盘版恢复并核对原设置，再切回上游。

## 3. 安装并验收

在本仓库根目录运行，将两处路径替换为实际路径。若 toolkit 客户端需要其虚拟环境，在 `--python` 中填入对应解释器。

```powershell
python -B tools/install.py `
  --session-dir 'C:\zve10\sessions\custom-lut-install' `
  --toolkit-client 'C:\zve10\zv-e10-toolkit\linux\host\zve10_terminal_client.py' `
  --python 'C:\zve10\zv-e10-toolkit\linux\.venv\Scripts\python.exe'
```

脚本先检查固件、会话和整套文件的 SHA-256，再备份将被替换的文件，通过暂存回读后才替换正式文件，并再次回读。安装器根据 Toolkit 会话声明的能力上传文件，并回读核对 MD5。安装会保留已有的预加载项。安装后，在 toolkit 客户端的相机提示符执行：

```sh
cd /setting/zvc && busybox md5sum zvc_fl4.ko style_menu.bin lut_view.bin zve10_looks.bin zvc_boot.elf libzvc_preload.so zvc_lcd_ui.bin zvc_lcd_icons.bin zvc_menu_touch.bin
cat /etc/ld.so.preload
```

已写入的正式文件的 MD5 应与本地 `Get-ChildItem prebuilt -File -Exclude manifest.json | Get-FileHash -Algorithm MD5` 一致。升级时保留的有效滤镜包应与升级前备份一致。预加载文件中应出现 `/setting/zvc/libzvc_preload.so`。遇到断连、未收到结果或哈希不符，先停止写入。会话仍可用时保持连接，核对正式文件与脚本输出的备份目录，再决定是否重试。中断可能保留 `zvc.disable` 和 `.maintenance-lock`。确认旧版或新版文件齐全后，再按[恢复指南](recovery.md)处理。

校验通过后，在 toolkit 客户端提示符输入 `exit`，确认 `state.json` 显示会话正常关闭（使用 `jiritsu` 后端时，确认 `loader_files_removed` 和 `service_returned` 均为 `true`）。拔掉 USB，关机，取下电池 5–10 秒再装回后开机。在主菜单第 7 个「自定义」标签中找到滤镜选择和「从SD卡导入LUT」。选一款滤镜，查看实时取景并拍一张 JPEG，确认回放中可见对应效果。用方向键选择微调项，试改一项后按 MENU 取消。再修改并半按快门保存，重新打开滤镜确认值。需要停用时，参阅[恢复指南](recovery.md)。

> **重启后如果没有出现第 7 个「自定义」标签（WBI 暖启动镜像）**
>
> 如果安装校验全部通过，但拔电池重启后主菜单仍只有原厂 6 个标签，通常是因为相机 `nflasha5` 分区中的原厂 **WBI（暖启动休眠镜像）** 仍为有效状态，导致开机未重新启动 `im.elf`（不会读取 `/etc/ld.so.preload`）。
> - **以前做过 5GHz Wi-Fi 解锁的相机**一般 WBI 已经失效，无需处理。
> - **纯原厂相机**先按 [WBI 指引](wbi.md)检查状态。若 WBI 仍有效，按指引处理后再次拔电池冷启动，检查「自定义」标签是否出现。这个流程不需要安装 Wi-Fi 补丁。
