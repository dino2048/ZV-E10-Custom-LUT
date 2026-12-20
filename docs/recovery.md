# 停用与恢复

中文 | [English](recovery.en.md)

## 暂停使用滤镜

在「自定义」的滤镜列表中选第一项「关闭 LUT」。适合临时切回原厂成像，已保存的调节仍可在下次选中滤镜时使用。

## 停用整个插件并保留数据

按[安装指南](install.md)连接一代 ZV-E10 固件 2.02 或 2.03，确认持久会话为可写。在仓库根目录运行停用工具，使用[安装指南](install.md)中的同一组客户端及解释器路径：

```powershell
python -B tools/uninstall.py --session-dir 'C:\zve10\sessions\custom-lut-install' --toolkit-client 'C:\zve10\zv-e10-toolkit\linux\host\zve10_terminal_client.py' --python 'C:\zve10\zv-e10-toolkit\linux\.venv\Scripts\python.exe'
```

确认 `/setting/zvc/zvc.disable` 存在后，正常关闭会话。拔 USB 后关机并取下、装回电池，再开机确认「自定义」标签已消失。需要重新启用时，删除这一个标记文件并再次冷启动。

## 移除开机入口

先把活动包 `zve10_looks.bin`、机内包 `packs/`、当前包名 `last-sd-lut`、`zvc.cfg`、`look_adj.bin` 和预加载配置备份到电脑。停用命令加上 `--remove-preload` 时，会另外备份预加载文件并移除以下完整一行，保留其他预加载项：

```text
/setting/zvc/libzvc_preload.so
```

重新读取文件核对，再关闭会话并冷启动验证。保留 `/setting/zvc/` 可用于恢复原有滤镜包和设置。如果确实要清除插件数据，在核对电脑上的备份以后，再逐项清理确认属于本项目的文件。

安装中断若留下 `/setting/zvc/.maintenance-lock`，先确保没有仍在运行的安装器，并核对备份和正式文件。确认状态后，可用 `busybox rmdir /setting/zvc/.maintenance-lock` 清理空目录。

## 收集只读诊断信息

遇到“开机未出现自定义标签”“滤镜未生效”或需要提交 Issue 排障时，可在只读或可写会话下运行以下只读诊断脚本（不会向相机写入任何字节）：

```powershell
python -B tools/diagnose.py --session-dir 'C:\zve10\sessions\custom-lut-install' --toolkit-client 'C:\zve10\zv-e10-toolkit\linux\host\zve10_terminal_client.py' --python 'C:\zve10\zv-e10-toolkit\linux\.venv\Scripts\python.exe' --output zvc-diag.json
```

### 按需启用诊断日志版（仅排障使用）

常规安装默认使用**无日志正式版**，不会写入运行或崩溃日志。如果遇到可复现的重启或异常、需要向 Issue 提供详细事件与崩溃记录，可在可写会话下手动加 `--diagnostic` 临时安装诊断版（日志写入 `/setting/zvc/flight.log`、`crash.log`、`touch_diag.log`，单个文件上限 64 KiB 自动回卷）：

```powershell
python -B tools/install.py --diagnostic --session-dir 'C:\zve10\sessions\custom-lut-install' --toolkit-client 'C:\zve10\zv-e10-toolkit\linux\host\zve10_terminal_client.py' --python 'C:\zve10\zv-e10-toolkit\linux\.venv\Scripts\python.exe'
```

复现问题后重新连接并运行上方的 `tools/diagnose.py --output zvc-diag.json`，报告会自动附带最近的运行与崩溃日志。排障完成后，直接重跑**不带 `--diagnostic`** 的 `tools/install.py` 即可无损切回无日志正式版（滤镜包、屏幕校色与微调均自动保留）。

## 启动保护

`boot.guard` 记录进入插件启用阶段后尚未完成的启动。累计两次未完成时，后续启动会跳过插件启用。该机制要求加载器能运行并读写记录。未进入插件启用阶段的故障，以及插件启用成功后发生的崩溃，不计入这两次。如果相机仍无法开机或进入服务模式，应先保留现有备份，按 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) 的恢复文档检查。
