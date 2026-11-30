# ZV-E10 Custom LUT Agent 操作指引

- 正式写入前核对机型、`/version.txt` 和会话状态。支持 Sony ZV-E10 一代固件 2.02（`terminal` 后端，`/version.txt` 为 `30110_05.2025031501`）与 2.03（`jiritsu` 后端，`/version.txt` 为 `30110_06.2026060501`）。2.03 已有用户实机安装和菜单激活记录。 [实机反馈](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/2#issuecomment-7221030003)
- 写入只使用机主已授权的 2.02 `terminal` 或 2.03 `jiritsu` 会话。确认 `ready` 和 `write_mode: true`，沿用现有 USB 驱动，同一时间只保留一个会话。
- 安装和回读步骤见[安装指南](docs/install.md)。安装器需要 `--session-dir` 和 `--toolkit-client`，按主机环境指定 `--python`。本地发布包用 SHA-256 校验，相机暂存与正式文件用 MD5 核对。
- 安装前备份原有预加载配置与调色数据。纯 24 项安装套件升级时自动安装随附滤镜包，微调配置保留。旧版套件的包替换由 `--replace-bundle` 控制。
- 只在 `/setting/zvc/` 写项目文件。首次启用时按指南追加预加载行，保留其余配置。保持相机开机至回读完成，禁止在 USB 会话中停止或杀掉 `im.elf`。
- 需要用户操作实体开关或 USB 时，先停下当前相机操作并说明所需动作。会话正常关闭后再冷启动。
- 停用与卸载参照[恢复指南](docs/recovery.md)，先保留数据和第三方预加载项。

## 供用户复制的安装提示

```text
请先阅读 docs/install.md 和 docs/recovery.md，协助我把 ZV-E10 Custom LUT 安装到固件 2.02 或 2.03 的一代 ZV-E10。
先核对固件和会话，备份预加载配置及现有滤镜，校验六件套，再安装并回读。
需要我插拔 USB 或操作相机时请先停下来提示我。沿用当前 USB 驱动。
```
