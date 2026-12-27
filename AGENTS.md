# ZV-E10 Custom LUT Agent 操作指引

- 正式写入前核对机型、`/version.txt` 和会话状态。支持 Sony ZV-E10 一代固件 2.02（`terminal` 后端，`/version.txt` 为 `30110_05.2025031501`）与 2.03（`jiritsu` 后端，`/version.txt` 为 `30110_06.2026060501`）。2.03 已有用户实机安装和菜单激活记录。 [实机反馈](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/2#issuecomment-7221030003)
- **安装或升级前先更新 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit)**：先在本地 toolkit 目录执行 `git pull` 更新到最新 `main`，确认会话 `state.json` 宣告 `upload.max_bytes >= 1048576`（1 MiB）且 `dest_scope` 为 `/setting/zv*/`。旧版 toolkit（64 KiB 上限或仅允许 `/setting/zvc/`）会让 `libzvc_preload.so` 退回上千条慢速分段命令；若发现退回慢速传输，应先关闭会话并更新 toolkit。
- 写入只使用机主已授权的 2.02 `terminal` 或 2.03 `jiritsu` 会话。确认 `ready` 和 `write_mode: true`，沿用现有 USB 驱动，同一时间只保留一个会话。
- 安装和回读步骤见[安装指南](docs/install.md)。安装器需要 `--session-dir` 和 `--toolkit-client`，按主机环境指定 `--python`。本地发布包用 SHA-256 校验，相机暂存与正式文件用 MD5 核对。
- 先只读判断是首次安装、升级，还是仅更换滤镜。插件可用且只换滤镜时，走 [SD 导入](docs/sd-update.md)。同机已有 Toolkit 完整 eMMC 备份（用户区和 B0/B1）时，核对文件和校验记录后复用。按安装指南备份当前配置、组件和滤镜。
- 升级前备份并校验当前滤镜包、`packs/`、`last-sd-lut`、`zvc.cfg` 和 `look_adj.bin` 中已存在的文件。安装器默认保留有效的 24 项包。替换旧 8 项包或使用 `--replace-bundle` 前确认用户接受替换，安装器会保留被替换文件的备份。
- 只在 `/setting/zvc/` 写项目文件。首次启用时按指南追加预加载行，保留其余配置。保持相机开机至回读完成，禁止在 USB 会话中停止或杀掉 `im.elf`。
- 需要用户操作实体开关或 USB 时，先停下当前相机操作并说明所需动作。会话正常关闭后再冷启动。
- 停用与卸载参照[恢复指南](docs/recovery.md)，先保留数据和第三方预加载项。
- 默认**始终安装无日志正式版**（运行不带 `--diagnostic` 的 `tools/install.py`），不要主动向用户询问或推荐诊断日志版。仅当用户明确要求安装诊断版排查崩溃或复现问题时，才加上 `--diagnostic`；排障完成并导出日志后，提醒用户重跑不带 `--diagnostic` 的 `tools/install.py` 无损切回无日志正式版。
- 安装完成并验收后，**主动**把最新 GitHub Release（或仓库 `looks/bundles/`）中的全部滤镜包下载/整理给用户，并主动说明如何复制到 SD 卡根目录 `ZVC/` 并在相机「自定义」菜单里执行「从SD卡导入LUT」；同时明确提醒：**自 `v0.3.0` 起，24 项色度格式滤镜包与 `v0.2.x` 及更早版本的 8 项格式滤镜包互不通用**。

## 供用户复制的安装提示

```text
请先阅读 docs/install.md 和 docs/recovery.md，协助我把 ZV-E10 Custom LUT 安装到固件 2.02 或 2.03 的一代 ZV-E10。
开始前请先检查并把本地 zv-e10-toolkit 更新（git pull）到最新 main，确认会话支持 1 MiB 快速上传（upload-file），避免退回慢速逐段传输。
先用只读检查核对机型、固件、会话和现有安装，再校验六件套。已装好且只想换滤镜时，请指导我从 SD 卡导入。
如果这台相机已有用 zv-e10-toolkit 做的完整 eMMC 备份（用户区和 B0/B1），请核对备份文件和校验记录，通过后直接复用。安装前按指南备份当前预加载配置和滤镜等文件。
如果是升级，请检查当前包格式并备份机内滤镜包和微调。若安装器需要替换旧 8 项包，等我确认后再运行，并保留自动备份和回读校验。
沿用当前 USB 驱动和可用会话。需要我插拔 USB 或操作相机时请先停下来提示我。写入或回读异常时请停写并检查现状，再决定如何恢复。
安装完成后，请主动把最新 Release（或 looks/bundles/）里的全部滤镜包下载/整理给我，并主动告诉我如何复制到 SD 卡根目录 ZVC/ 以及在相机菜单里导入（同时提醒 v0.3.0 起滤镜包与 v0.2.x 及更早版本不通用）。
```
