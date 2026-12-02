<h1 align="center">📸 ZV-E10 Custom LUT</h1>

<p align="center">中文 · <a href="README.en.md">English</a></p>

<p align="center">
  <strong>为第一代 Sony ZV-E10（固件 2.02 / 2.03）提供机内自定义滤镜</strong><br>
  实时取景预览 · JPEG 直出 · SD 卡切换滤镜包 · 支持 Windows / macOS 安装
</p>

<p align="center">
  <img alt="支持机型" src="https://img.shields.io/badge/Camera-ZV--E10-2563eb?style=flat-square">
  <a href="LICENSE"><img alt="GPLv3" src="https://img.shields.io/badge/License-GPLv3-16a34a?style=flat-square"></a>
  <a href="https://github.com/dino2048/ZV-E10-Custom-LUT/stargazers"><img alt="GitHub Stars" src="https://img.shields.io/github/stars/dino2048/ZV-E10-Custom-LUT?style=flat-square"></a>
  <a href="https://github.com/dino2048/ZV-E10-Custom-LUT/issues"><img alt="GitHub Issues" src="https://img.shields.io/github/issues/dino2048/ZV-E10-Custom-LUT?style=flat-square"></a>
</p>

<p align="center"><a href="docs/install.md">安装指南</a> · <a href="looks/README.md">滤镜包</a></p>

- **入口位置**：主菜单第 7 个标签「自定义」；原厂「创意风格」入口保留。
- **创意风格**：开启自定义滤镜时会覆盖原厂创意风格，**请保持在标准 / 鲜艳 / 肖像 / 风景等前四项，不要设为黄昏 / 黑白 / 棕褐色**；切回「关闭 LUT」后原厂创意风格恢复生效。
- **与 PP 互斥**：使用自定义滤镜时请将 **图片配置文件（PP）设为关**；需要使用 PP 时请先切回 **「关闭 LUT」**，不要同时开启。

> **安装前请读**
> 这是面向一代 ZV-E10 固件 2.02 / 2.03 的非官方插件，与索尼无隶属关系。请仅在自己的相机或经机主同意的相机上安装。安装会修改开机加载配置，异常时可能导致重启或无法正常启动。请先按[安装指南](docs/install.md)备份，并阅读[停用与恢复](docs/recovery.md)。
>
> **本项目免费开源，作者不提供有偿代刷服务，也未授权任何个人或商家以作者或索尼官方名义收费、宣传或担保。**

## ✨ 核心特性

- 🎨 **四类硬件参数共同作用**：3×3 矩阵、24 项色度配方、96 点预览／照片 Gamma 和 5×9×9 色彩网格。机身按拍摄状态计算当次生效的 8 项色度。
- 🎛️ **原生菜单与七项独立微调**：列表容纳 18 款滤镜与第一项「关闭 LUT」，支持 UTF-8 名称和稳定的 `look_id`，每款滤镜独立保存微调值。
- 💾 **SD 卡多包热切换**：SD 卡根目录 `ZVC/` 可放多个主题包，在原生弹窗中选择并导入，支持只读 FAT32 访问与 exFAT 解析。[SD 导入指南](docs/sd-update.md)
- 📦 **六个预置包**：随附默认 18 款，另有索尼 10 款、富士 12 款、理光 GR III 6 款、柯达胶片 14 款和徕卡 12 款可通过 SD 卡导入。[预置滤镜清单](looks/README.md)

## 🆕 近期更新

- **`v0.3.1`**：新增机内多语言自动适配，修复非中文界面下文字显示为方块的问题（[#10](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/10)）——支持**简体中文**、**繁體中文**，其余所有界面语言自动显示**英文**（切换语言即时生效，无需重启；SD 卡导入的滤镜名保持原样）；同步优化微调栏图标排列使其更对称整齐。从 `v0.3.0` 升级只需重跑 `tools/install.py`（自动保留机内现有滤镜包与微调）。
- **`v0.3.0`**：滤镜包从 8 项升级为 24 项色度格式（8 项基础色度 + 2 组动态修正），复用原厂动态色度计算链路，提升不同白平衡／光照及强度、饱和度调节下的色彩表现；**因此自 `v0.3.0` 起与 `v0.2.x` 及更早版本的 8 项格式滤镜包互不通用**。新版默认 18 款按品牌排列，新增 Leica M9 Standard 以及 Portra 400、Gold 200、Kodak 2383 和 CineStill 800T，另提供完整索尼 10 款、富士 12 款、理光 GR III 6 款、柯达胶片 14 款和徕卡 12 款。SD 导入隐藏旧包和混装包，记住上次成功导入的文件，并改进连续换包时的网格缓冲管理。[SD 导入指南](docs/sd-update.md)
- **`v0.2.2`**：修复自动 HDR 机内合成重启（[#6](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/6)），预览 Gamma 改为开/关双 `+0 B` 零净栈跳板，拍照 Gamma 迁至全零对齐空洞 `0x63E2E474` 并改为关闭 `0 B` 尾跳，矩阵/网格快照瘦身，冷启动轮询提速；升级只需重跑 `tools/install.py`（自动保留机内现有滤镜包与微调）。
- **`v0.2.1`**：按 [#4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4) 实测的 `Cb/Cr` 非线性色度压扩模型重训富士配方，新增 12 款纯富士包。
- **`v0.2.0`**：修复静态拍照 Gamma 重采样、原厂菜单标签，支持单次快速上传。

## 免刷固件、不改原厂系统文件

**不需要刷写魔改固件，也不会改动相机原本的任何固件文件。** 安装过程只做两件事：把插件放进独立的 `/setting/zvc/` 文件夹，再往 `/etc/ld.so.preload` 加一行开机入口。相机开机后，按这行配置加载插件，菜单和成像改动在运行内存（RAM）中生效。

| 写入位置 / 文件 | 作用 |
| --- | --- |
| `/etc/ld.so.preload` | 仅追加一行插件开机入口，保留你原有的其他配置 |
| `libzvc_preload.so` | 开机入口：仅在相机主界面启动时拉起加载器，同时负责 SD 卡热导入 |
| `zvc_boot.elf` | 启动加载器：核对文件完整后，在内存中加载成像模块与自定义菜单 |
| `zvc_fl4.ko` | 成像模块：把选中的滤镜参数应用到实时取景与直出 JPEG |
| `style_menu.bin` | 菜单模块：在主菜单里加上第 7 个「自定义」标签 |
| `lut_view.bin` | 交互面板：提供滤镜选择、实时预览和七项微调界面 |
| `zve10_looks.bin` | 滤镜包：存放首次安装自带的 18 款默认滤镜 |

运行停用工具或移除插件的预加载行后，冷启动可恢复原厂菜单和成像行为。若插件连续两次进入启用阶段但未完成，`boot.guard` 会在后续启动时跳过插件启用。[停用与恢复](docs/recovery.md)

## 🚀 快速开始

> **安装前备份建议**
> 首次修改相机前，建议先用 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) 对本机 eMMC 用户区和 B0/B1 各读取两遍并校验哈希，留作最终恢复兜底。

1. 确认机型为 **ILCE-ZVE10**，机身固件为 **2.02**（`/version.txt` 为 `30110_05.2025031501`）或 **2.03**（`/version.txt` 为 `30110_06.2026060501`）。
2. 准备 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit)（支持 **Windows** 与 **macOS**），按[安装指南](docs/install.md)完成备份、安装与冷启动验收（2.02 走 `terminal` 后端，2.03 走 `jiritsu` 后端）。
3. 开机后进入主菜单第 7 个「自定义」标签即可使用；需要更换主题包时按 [SD 导入指南](docs/sd-update.md)操作。

**升级会用随附的默认 18 款覆盖机内当前的自定义滤镜包，包括从 SD 卡导入的包。** 升级前请将旧包备份到电脑。安装器也会在相机上备份被替换的包。

### 用 AI Agent 协助安装

如果你使用 Codex 或 Claude Code，克隆本仓库后在目录内发送以下提示词，即可让 Agent 按[安装指南](docs/install.md)和 [AGENTS.md](AGENTS.md) 的安全约束协助完成备份、校验与安装：

```text
请先阅读 docs/install.md、docs/recovery.md 和 AGENTS.md，协助我把 ZV-E10 Custom LUT 安装到固件 2.02 或 2.03 的一代 ZV-E10。
先用只读检查核对机型、固件、会话和现有安装，再校验六件套。已装好且只想换滤镜时，请指导我从 SD 卡导入。
如果这台相机已有用 zv-e10-toolkit 做的完整 eMMC 备份（用户区和 B0/B1），请核对备份文件和校验记录，通过后直接复用。安装前按指南备份当前预加载配置和滤镜等文件。
如果是升级，请先告诉我随附默认 18 款会覆盖机内当前滤镜包，包括从 SD 卡导入的包。等我确认后再运行安装器，保留它的自动备份和回读校验。
沿用当前 USB 驱动和可用会话。需要我插拔 USB 或操作相机时请先停下来提示我。写入或回读异常时请停写并检查现状，再决定如何恢复。
安装完成后，请主动把最新 Release（或 looks/bundles/）里的全部滤镜包下载/整理给我，并主动告诉我如何复制到 SD 卡根目录 ZVC/ 以及在相机菜单里导入（同时提醒 v0.3.0 起滤镜包与 v0.2.x 及更早版本不通用）。
```

## 🎛️ 机内操作速查

- **打开自定义滤镜**：按 `MENU` → 切换到第 7 个标签「自定义」→ 选择滤镜入口（「自定义 LUT」）或「从SD卡导入LUT」。插件注入的机内文案支持运行期自动跟随相机界面语言（简体中文 / 繁體中文 / 其余语言统一回退纯英文，热切换无需重启；SD 卡导入的自定义滤镜名保持原样）。
- **选择与临时关闭**：列表第 1 项为「关闭 LUT」，其后为最多 18 款滤镜。启用任意自定义滤镜时，原厂「创意风格」会被覆盖（**请保持在标准 / 鲜艳 / 肖像 / 风景等前四项常规风格，不要设为黄昏 / 黑白 / 棕褐色等后三项**）；需要用回原厂「创意风格」时，切回「关闭 LUT」即可恢复，且各款自定义滤镜已保存的微调会继续保留。
- **七项独立微调**：每款滤镜支持独立调整对比度、高光、阴影、褪色、饱和度、锐度和强度。用方向键选择与修改，按 `OK` 或**半按快门**保存，按 `MENU` 取消本次修改。
- **图片配置文件（PP）互斥**：自定义滤镜与「图片配置文件（PP）」请勿同时开启——使用自定义滤镜时请将 PP 设为**关**；需要使用 PP（如 S-Log / HLG）时，请先将自定义滤镜切回**「关闭 LUT」**（各款滤镜已保存的微调会继续保留）。
- **SD 卡热导入后**：导入成功后会自动选中「关闭 LUT」，并将新包内各款滤镜的六项微调归零、强度恢复为 100%，重启后保持生效。

## 工作原理与滤镜效果说明

相机并不是在机内加载 `.cube` 文件运行软件滤镜。本项目在电脑端先标定 ZV-E10 的前向色彩模型，再将目标风格拟合为相机原有 ISP 硬件可直接读取的四类参数（3×3 色彩矩阵、24 项色度系数、96 点 Gamma 曲线和 5×9×9 色彩网格），封装为 `.zvelook` / `.bin` 供原生硬件管线实时处理。

关于还原度请合理预期：

- **硬件上限**：三代机（BIONZ X）可调的原生色彩管道维度有限，整体表达能力弱于四代机（BIONZ XR），尤其是色彩矩阵仅有一组静态 3×3 矩阵（四代机桌面资料 `0x780f` 具备 3 端点 × 16 个色相节点、可插值展开为 `1024×18` 表的分区扩展矩阵）。
- **拟合近似与机内差异**：默认 18 款滤镜由前向模型拟合得到，本身只是对目标风格的近似；再加上不同品牌机身传感器、测光、白平衡与图像管线完全不同，实际直出观感与真正的原厂富士、理光相机以及目标 LUT 必然存在误差，无法做到 100% 完全一致。
- **自行训练**：如果你对特定风格还原度或个人偏好有更高要求，可直接用仓库自带的四管道训练流水线（[training/README.md](training/README.md)），输入自己的 3D `.cube`、`.dcp` 或调色软件导出的配对 16 位 sRGB TIFF，一键拟合生成 `.zvelook` 配方，再用 `tools/pack_bundle.py` 打包并通过 SD 卡导入。

完整的六组件启动架构、四管道原理、三代机／四代机参数对照和拟合误差指标，见[色彩科学、硬件四管道与插件架构](docs/technical.md)；面向其他 BIONZ X 机型开发者的底层研究与实现笔记，见[BIONZ X 成像与菜单开发笔记](docs/bionz-x-dev-notes.md)。

## 支持范围、兼容性与已知限制

- 支持 **Sony ZV-E10 一代固件 2.02 与 2.03**：
  - **2.02（`30110_05.2025031501`）**：已完成完整实机验证（`terminal` 与 `jiritsu` 两种后端的诊断、卸载、安装与冷启动激活均已实测通过）。
  - **2.03（`30110_06.2026060501`）**：已支持通过 `jiritsu` 后端实机安装与激活（完整实机安装、六文件回读校验及「自定义」菜单激活均已验证通过）。 [实机反馈](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/2#issuecomment-7221030003)
- **与 [ZV-E10-5GHz-WiFi-Unlock](https://github.com/dino2048/ZV-E10-5GHz-WiFi-Unlock) 完全共存**：5GHz Wi-Fi 解锁仅修改 `/usr/lib/CautionConfig.so` 与 3 个 Backup 属性，本项目仅写入 `/setting/zvc/` 与 `/etc/ld.so.preload` 并在 RAM 中挂钩，二者互不冲突；已解锁 5GHz 的相机可直接安装，卸载本插件时使用 `tools/uninstall.py --remove-preload` 也只会移除本插件那一行，不影响其他配置。
- Fn 菜单和自定义按键的独立滤镜入口暂未提供。
- 微调页面复用原生占位图标，聚焦时会显示参数名称。
- 首次启用、升级或停用后，按指南**关机、拔电池再开机**。如果重启后没有出现第 7 个「自定义」标签，先按[WBI 指引](docs/wbi.md)检查暖启动镜像状态。若 WBI 仍有效，按指引处理后再次冷启动。

## 📚 文档导览

### 给相机用户（安装、使用与恢复）

| 文档 | 说明 |
| --- | --- |
| [安装指南](docs/install.md) | 2.02 / 2.03 环境准备、备份、安装与冷启动验收步骤 |
| [暖启动镜像（WBI）处理](docs/wbi.md) | 装完重启未出现「自定义」标签时的独立 WBI 检查与失效步骤（无需改 Wi-Fi） |
| [SD 卡热更新与自由拼包](docs/sd-update.md) | 用 SD 卡多包热切换滤镜，以及用 `.zvelook` 打包自己的滤镜包 |
| [停用、卸载与恢复](docs/recovery.md) | 保留数据停用插件、移除预加载配置与 `boot.guard` 启动保护说明 |
| [预置滤镜包](looks/README.md) | 查看默认 18、完整索尼 10 和完整富士 12 的清单、单独下载及拟合来源 |

### 给色彩科学爱好者与开发者（原理、底层实现与构建）

| 文档 | 说明 |
| --- | --- |
| [色彩科学、硬件四管道与插件架构](docs/technical.md) | 对色彩科学、BIONZ X 四管道原理、三代／四代机差异与 LUT 拟合误差感兴趣的读者可以看 |
| [四管道滤镜训练与前向标定流水线](training/README.md) | 完整的 ZV-E10 四管道标定与 `.cube` / `.dcp` / 调色图 → `.zvelook` 训练工具（纯 NumPy/SciPy，不含照片素材） |
| [BIONZ X 成像与菜单开发笔记](docs/bionz-x-dev-notes.md) | 面向想了解固件底层实现细节，或计划移植到 A6400 / A7 III 等其他 BIONZ X 机型的开发者 |
| [构建与离线验证](CONTRIBUTING.md) | 从源码编译六件套、运行离线单测与 ARM 仿真测试的方法 |

### 给 AI Agent（辅助安装规范）

| 文档 | 说明 |
| --- | --- |
| [Agent 协作指引](AGENTS.md) | 供 Codex / Claude Code 等 AI 助手在帮你安装或维护时遵守的安全规则与操作红线 |

## 第三方集成与移植项目（Third-party Integrations）

本仓库的自定义 LUT 成像方案已被以下第三方社区项目集成或移植：

| 项目 | 目标机型 | 集成 / 移植内容 |
| --- | --- | --- |
| [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin) | ZV-E10 | LUT 内核成像模块、滤镜控制协议及预置滤镜包 |
| [harrisonzhenghanyu-web/a7c-look-picker](https://github.com/harrisonzhenghanyu-web/a7c-look-picker) | α7C | LUT 内核成像模块及滤镜控制体系的跨机型移植 |

以上项目均由各自作者独立维护。

## 致谢与许可证

| 类别 | 项目 / 贡献者 | 参考与贡献 |
| --- | --- | --- |
| 基础通道与协议 | [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) | 2.02 / 2.03 USB 服务会话、备份与部署通道 |
| 基础通道与协议 | [Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) | 索尼固件和 USB 服务协议研究 |
| 色彩科学与成像管线 | [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) | 索尼色彩科学、成像管线步骤及 `0x780f` / `0x7800` 矩阵路径对照 |
| 三代机色彩管道 | [ivica00/bionz-x-research](https://github.com/ivica00/bionz-x-research) | BIONZ X（A6400）96 点 Gamma 结构、色彩模块与调试方法参考 |
| 三代机色彩管道 | [robinshie/Sony_A7M3](https://github.com/robinshie/Sony_A7M3) | A7 III（BIONZ X）色彩管线与 3D 网格刷新机制对照 |
| 四代机机内 LUT | [Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) | A7 IV 四管道接入、强度混合和参数生命周期参考 |
| 四代机机内 LUT | [QAQLeonard/a7c2-tools](https://github.com/QAQLeonard/a7c2-tools) | A7C II 网格编解码与前向拟合方法参考 |
| 四代机机内 LUT | [Hearts-Ace/sony-a7r5-custom-firmware](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware) | A7R V 原生外观交互、原子配置存储及滤镜包结构参考 |
| 桌面成像与矩阵 | [Jannchie/llr](https://github.com/Jannchie/llr) | A7 IV 桌面成像及分区矩阵研究 |
| 三代机菜单与生态 | [PCIEARIA/A6400-Extra-Menu](https://github.com/PCIEARIA/A6400-Extra-Menu) | A6400（BIONZ X）原生主菜单第 7 标签扩展与 UI 注入参考 |
| 社区实测与反馈 | [@hlpers9183-bit](https://github.com/hlpers9183-bit) | 实测标定 5×9×9 网格 `Cb/Cr` 非线性压扩模型用于滤镜重训（[#4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4)），并反馈自动 HDR 合成重启问题（[#6](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/6)） |

项目代码许可和第三方声明见 [LICENSE](LICENSE) 与 [licenses/](licenses/)。拟合目标来源见[默认滤镜清单](looks/README.md)。
