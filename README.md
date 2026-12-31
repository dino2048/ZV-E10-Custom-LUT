<h1 align="center">📸 ZV-E10 Custom LUT</h1>

<p align="center">中文 · <a href="README.en.md">English</a></p>

<p align="center">
  <strong>第一代 Sony ZV-E10（固件 2.02 / 2.03）原生菜单机内自定义 LUT 与拍摄扩展套件</strong><br>
  原厂第 7 标签集成 · 硬件四管道直出 · 双重曝光 · 对焦包围 · 屏幕校色与全触控 · 免刷固件随时还原
</p>

<p align="center">
  <img alt="支持机型" src="https://img.shields.io/badge/Camera-ZV--E10%20(2.02%20%7C%202.03)-2563eb?style=flat-square">
  <img alt="原生菜单" src="https://img.shields.io/badge/UI-Native%20Menu-059669?style=flat-square">
  <img alt="机内语言" src="https://img.shields.io/badge/Language-%E7%AE%80%E4%B8%AD%20%7C%20%E7%B9%81%E4%B8%AD%20%7C%20EN-0ea5e9?style=flat-square">
  <a href="LICENSE"><img alt="GPLv3" src="https://img.shields.io/badge/License-GPLv3-16a34a?style=flat-square"></a>
  <a href="https://github.com/dino2048/ZV-E10-Custom-LUT/stargazers"><img alt="GitHub Stars" src="https://img.shields.io/github/stars/dino2048/ZV-E10-Custom-LUT?style=flat-square"></a>
  <a href="https://github.com/dino2048/ZV-E10-Custom-LUT/issues"><img alt="GitHub Issues" src="https://img.shields.io/github/issues/dino2048/ZV-E10-Custom-LUT?style=flat-square"></a>
</p>

<p align="center">
  <a href="https://dino2048.github.io/ZV-E10-Custom-LUT/">
    <img alt="在线预览 14 套机内滤镜" src="https://img.shields.io/badge/%F0%9F%8E%A8_%E7%AB%8B%E5%8D%B3%E5%9C%A8%E7%BA%BF%E9%A2%84%E8%A7%88_14_%E5%A5%97%E6%9C%BA%E5%86%85%E6%BB%A4%E9%95%9C_%26_%E8%87%AA%E9%80%89%E6%8B%BC%E5%8C%85-f59e0b?style=for-the-badge&logoColor=white">
  </a><br>
  <sub>装机前先试效果：拖入你的 ZV-E10 照片（JPG / ARW），浏览器本地 1:1 模拟机内四管道直出（不上传服务器）</sub>
</p>

<p align="center">
  <a href="#-快速开始">快速开始</a> ·
  <a href="docs/install.md">安装指南</a> ·
  <a href="docs/usage.md">使用指南与须知</a> ·
  <a href="https://dino2048.github.io/ZV-E10-Custom-LUT/">在线滤镜预览</a> ·
  <a href="looks/README.md">14 套预置滤镜包</a> ·
  <a href="docs/changelog.md">更新日志</a> ·
  <a href="docs/recovery.md">停用与恢复</a>
</p>

> [!TIP]
> **装机前先在线试滤镜**：直接打开 **[ZV-E10 在线四管道滤镜预览器](https://dino2048.github.io/ZV-E10-Custom-LUT/)**，拖入你的 ZV-E10 照片（支持 `ST` JPG 与 `ARW` 自动识别 EXIF），即可实时预览全部 **14 套 / 137 款**机内滤镜、调节 6 项机内滑块，并把喜欢的风格自由拼成 `.bin` 滤镜包拷入 SD 卡使用。

> [!IMPORTANT]
> 本项目**免费开源**，与索尼无隶属关系，作者不提供有偿代刷服务，也未授权任何个人或商家以作者或索尼名义收费、宣传或担保。仅适用于一代 ZV-E10（固件 2.02 / 2.03），安装前请先阅读[安装指南](docs/install.md)与[停用与恢复](docs/recovery.md)。

## ✨ 核心特性

- **🎛️ 原厂第 7 标签 · 多语言适配**：直接融入索尼主菜单，支持简中 / 繁中 / 英文实时切换。
- **🎨 硬件四管道 LUT · EXIF 与回放徽章**：取景与 JPEG 直出所见即所得，支持 18 款滤镜、7 项微调与动态短码图标；可选写入 EXIF 并在回放直方图页显示滤镜短码。
- **📦 11 套默认品牌包 + 3 套可选扩展包 · SD 卡热切换**：默认预装 11 套经典品牌包（留足用户自建空间），安装时可自选加装 3 套扩展包（2 套光谱暗房相纸 + 1 套富士官方 GFX Eterna 55 补充包，共 14 套 / 137 款独立风格），支持从 SD 卡 `ZVC/` 随时热导入（机内最多存 18 包）。
- **🖥️ 6 档独立屏幕校色与水平仪叠加直方图**：校色仅作用于机背 LCD（6 档亮度独立记忆与实时预览）；扩展工具内置原生**水平仪叠加直方图**（拍照与视频/S&Q 通用，拨轮提示自动避让）。
- **👆 菜单、Fn 与回看全触控**：补全主菜单 1–7 标签、翻页、二级弹窗、Fn 12 宫格、照片回放**四角度旋转感知滑图**与**双指连续缩放**。
- **🎞️ 2400 万像素双重曝光**：支持 `3:2` / `16:9` / `4:3` / `1:1` 全画幅取景实时叠影、7 种原厂混合模式与连续叠加，直出全像素合成 JPEG。
- **🎯 机内对焦包围**：支持 `A→B 按步长`、`A→B 按张数`、`标准拍至 ∞`，取景两点打点自动归位，一键按快门拍完整组。
- **🎚️ 变焦拨杆防误触与快捷键重映射**：W / T 两端可独立设为原厂变焦、仅拍摄禁用（回放保留缩放）或 58 项原厂快捷功能。
- **🛠️ 自带 PC 训练工具 · 免刷固件随时还原**：支持将 `.cube` / `.dcp` / TIFF 转为机内滤镜包；不改原厂系统文件，异常自动保护（`boot.guard`），可随时无损卸载。

<details>
<summary>展开查看写入位置与九个核心组件说明</summary>

| 写入位置 / 文件 | 作用 |
| --- | --- |
| `/etc/ld.so.preload` | 仅追加一行插件开机入口，保留你原有的其他配置 |
| `libzvc_preload.so` | 常驻底座：启动加载器、LUT 选择/微调、EXIF 原位记录与回放徽章、对焦包围引擎、同步 OSD 浮窗、SD 卡换包、6 档屏幕校色引擎与模块加载 |
| `zvc_boot.elf` | 启动加载器：核对文件完整后，在内存中加载成像模块、自定义菜单与休眠门禁 |
| `zvc_fl4.ko` | 成像模块：把选中的滤镜参数应用到实时取景与直出 JPEG，并承载全纵横比 24MP 硬件双重曝光引擎 |
| `style_menu.bin` | 菜单模块：在主菜单里加上第 7 个「自定义」标签（LUT + 屏幕校色与触控 + 双重曝光 + 对焦包围 + 扩展工具） |
| `lut_view.bin` | 交互面板：提供滤镜选择、实时预览和七项微调界面 |
| `zvc_lcd_ui.bin` | 校色界面模块：View 32 双页 8 项校色渲染与切档实时背光预览 |
| `zvc_lcd_icons.bin` | 图标模块：View 32 左侧 6 档校色图标 + 自定义 LUT 1:1 原厂尺寸动态短码图标（含 `OFF`） |
| `zvc_menu_touch.bin` | 菜单触控与拨杆模块：原厂主菜单 1–7 标签、弹窗、Fn 12 宫格、照片回看四角度滑图与双指连续缩放，以及变焦拨杆 W/T 防误触与快捷键重映射 |
| `zve10_looks.bin` | 滤镜包：存放首次安装自带的 18 款默认滤镜 |

</details>

## 🆕 近期更新

- **`v0.7.3`**：修复老富士数码包（`03-fuji-digital-12.bin` 及 `01-default-18.bin` 共享 6 款）中 10 款彩色富士因上游历史导出自带偏洋红前置白平衡误差（`W_err ≈ [1.068, 1.0, 1.025]`）导致的偏红/偏洋红问题（[#21](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/21)、[#28](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/28)），在输入侧做无泄漏白平衡逆补偿并用 `lut129` 重抛光网格，中性灰 `a*` 从 `+2.0～+4.9` 回归中性、留出测试集 ΔE00 全面下降 `0.6～0.9`，旧包支持 `tools/install.py` 一键无损升级。
- **`v0.7.2`**：新增照片回放**双指连续缩放**（`1.10×` 温和起步、1:1 比例跟手放大缩小、防误退阻尼与退出自动重置）及**四角度实时旋转感知滑图**（0°/90°/180°/270° 始终顺着人眼看到的左右方向切图）；新增安装器**两层无损官方滤镜升级**（未改动官方包整包刷新 + 自定义拼包内官方滤镜原地换芯，保留包名/顺序/中文名与自训滤镜，并自动清理已知官方旧包备份）；新增 **BIONZ X（CXD90045）SA-DSP 微架构白皮书与离线反汇编工具**（[sa-dsp-architecture.md](docs/sa-dsp-architecture.md)）。
- **`v0.7.1`**：修复回放连续删除多张照片触发「正在修复数据库」并重启的问题；修复自定义滤镜低强度（`1–9`）过渡起点未对齐原厂标准（`ST`）的问题。
- **`v0.7.0`**：新增原生**「水平仪叠加直方图」**（第 7 标签第 5 页「扩展工具」第 3 行，支持拍照与视频/S&Q 且自动避让拨轮提示，[#22](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/22)）与只读**插件版本号**显示（[#17](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/17)）；基于实机标定的 `still_sub1` Gamma 轴与全档位单色消色门禁全面升级训练器并重训全部 **11 套品牌包**，同时新增 **2 套光谱暗房相纸包（32 款，`spektrafilm` CC BY-SA 4.0）** 与 **1 套富士官方 GFX Eterna 55 补充包（10 款）**；修复 **1080p 120fps 开 LUT 偶发 60Hz 横线**、**双重曝光高细节无叠影与二次进入卡死**（[#23](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/23)），以及同槽数包内容指纹识别、中文包名校验、老版用户包迁移与 18 包上限防挤占、对焦包围/双重曝光互斥及 32 槽 EXIF 并发队列等稳定性问题（[#24](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/24)、[#25](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/25)）。
- **`v0.6.6`**：新增双重曝光设置持久化（自动记住混合模式与连续拍摄开关）；修复对焦包围 `A→B` 选点向导 Bit 6 掩码，并将 `fb.cfg` / `exif.cfg` 升级为断电安全原子写入。
- **`v0.6.5`**：修复双重曝光与对焦包围左上角 OSD 浮窗在部分菜单切换后因原厂粘滞状态位（Bit 6）被误屏蔽的问题；升级**对焦包围 V2 线性步进控制模型**，彻底消除近距/跨距拍摄的过冲回拉与焦点漂移。

> 从 `v0.3.0+` 升级只需重跑 `tools/install.py`（自动保留现有滤镜包、屏幕校色与微调）。完整历史见 **[更新日志（v0.2.0 – v0.7.3）](docs/changelog.md)**。

## 🚀 快速开始

> [!WARNING]
> 请仅在自己的相机或经机主同意的相机上安装。首次修改前，建议先用 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) 备份一次本机 eMMC（用户区和 B0/B1）并校验哈希，留作最终恢复兜底；同一台相机只需备份一次，后续升级或安装其他插件无需重复备份。

安装由脚本自动引导并完成校验与备份；不熟悉命令行的用户也可以让 Codex / Claude Code 等 AI 助手读取 [AGENTS.md](AGENTS.md) 全程协助。

1. 确认机型为 **ILCE-ZVE10**，固件为 **2.02**（`30110_05.2025031501`）或 **2.03**（`30110_06.2026060501`）。
2. 准备 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit)（支持 **Windows** 与 **macOS**），按[安装指南](docs/install.md)完成备份、安装与冷启动验收。
3. **关机抠电池冷重启**后，按 `MENU` 进入第 7 标签「自定义」即可使用（若未出现第 7 标签，按 [WBI 指引](docs/wbi.md) 处理暖启动镜像）。

> 详细的机内操作步骤、模式前提（双重曝光 / 对焦包围 / 触控让位 / 与 PP、PE、创意风格的交互）以及色彩还原度预期，请见 **[机内操作指南与使用须知](docs/usage.md)**。

## 📚 文档导览

### 给相机用户（安装、使用与恢复）

| 文档 | 说明 |
| --- | --- |
| [机内操作指南与使用须知](docs/usage.md) | 第 7 标签全部功能的操作步骤、模式前提、触控范围、兼容共存与色彩预期 |
| [安装指南](docs/install.md) | 2.02 / 2.03 环境准备、备份、安装与冷启动验收步骤 |
| [SD 卡热更新与自由拼包](docs/sd-update.md) | 用 SD 卡多包热切换滤镜，以及用 `.zvelook` 打包自己的滤镜包 |
| [在线滤镜预览与拼包](https://dino2048.github.io/ZV-E10-Custom-LUT/) | 纯本地浏览器四管道模拟：浏览全部 14 套预置包、拖入 ZV-E10 照片（自动识别 EXIF/创意风格/已套 LUT）、对比外部 `.cube` 并自选拼包导出 `.bin` |
| [预置滤镜包](looks/README.md) | 查看 14 套预置滤镜包清单、单独下载及拟合来源 |
| [暖启动镜像（WBI）处理](docs/wbi.md) | 装完重启未出现「自定义」标签时的独立 WBI 检查与失效步骤 |
| [停用、卸载与恢复](docs/recovery.md) | 保留数据停用插件、移除预加载配置与 `boot.guard` 启动保护说明 |
| [完整更新日志](docs/changelog.md) | `v0.2.0` 至 `v0.7.3` 历次功能新增与问题修复记录 |

### 给色彩科学爱好者与开发者

| 文档 | 说明 |
| --- | --- |
| [色彩科学、硬件四管道与插件架构](docs/technical.md) | BIONZ X 四管道原理、三代／四代机差异与 LUT 拟合误差 |
| [四管道滤镜训练流水线](training/README.md) | `.cube` / `.dcp` / 调色图 → `.zvelook` 训练工具（纯 NumPy/SciPy） |
| [BIONZ X 成像与菜单开发笔记](docs/bionz-x-dev-notes.md) | 固件底层实现与跨机型移植参考（A6400 / A7 III 等） |
| [BIONZ X SA-DSP（`B4`）微架构与指令集研究](docs/sa-dsp-architecture.md) | CXD90045 SA-DSP 16-bit 标量核 ISA、ARM↔DSP MMIO 桥接、192-bit `PE_VLIW3` 与 [离线解析工具](tools/sa_dsp_inspect.py) |
| [构建与离线验证](CONTRIBUTING.md) | 从源码编译与运行离线单测 / Unicorn ARM 仿真测试 |
| [Agent 协作指引](AGENTS.md) | 供 AI 助手辅助安装或维护时遵守的安全规则与操作红线 |

## 第三方集成与移植项目（Third-party Integrations）

| 项目 | 目标机型 | 集成 / 移植内容 |
| --- | --- | --- |
| [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin) | ZV-E10 | LUT 内核成像模块、七项微调、SD 卡热导入及预置滤镜包 |
| [edwardvon/a7c_custom_lut](https://github.com/edwardvon/a7c_custom_lut) | α7C | 四条成像管道、原生菜单、七项微调与滤镜格式的跨机型衍生 |
| [harrisonzhenghanyu-web/a7c-look-picker](https://github.com/harrisonzhenghanyu-web/a7c-look-picker) | α7C (2.00) | LUT 内核成像模块、悬浮滤镜菜单与 18 款滤镜移植 |
| [waisiwei17/sony-a7c-open-plugin](https://github.com/waisiwei17/sony-a7c-open-plugin) | α7C (2.00) | 参考并二次集成成像内核与色彩控制协议的综合插件 |
| [chanhf/sony-a7c-look-picker-2.0.3](https://github.com/chanhf/sony-a7c-look-picker-2.0.3) | α7C (2.03) | 基于 `a7c-look-picker` 的 α7C 2.03 新固件适配研究（开发中） |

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
| 原生菜单与 Fn 触控 | Prism（`MTF2`，许可见 [PRISM-LICENSE.txt](src/menu_touch/PRISM-LICENSE.txt)） | ZV-E10 原厂菜单与 Fn 触控早期原型参考；本项目在此基础上重构为开机预加载模块，适配第 7 标签与自定义弹窗，新增照片回看滑动与变焦拨杆重映射，并修复原生子页重启（[#16](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/16)）、弹窗确认错位及切页未刷新实时值/灰显等问题 |
| 光谱胶片与暗房模型 | [andreavolpato/spektrafilm](https://github.com/andreavolpato/spektrafilm)（Andrea Volpato，[CC BY-SA 4.0](looks/bundles/SPEKTRAFILM_LICENSE.txt)） | 12 / 13 两套光谱暗房相纸扩展包的物理乳剂、相纸印相与反转片直扫光谱模拟来源 |
| 社区实测与反馈 | [@hlpers9183-bit](https://github.com/hlpers9183-bit) | 实测标定 5×9×9 网格 `Cb/Cr` 非线性压扩模型用于滤镜重训（[#4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4)），反馈自动 HDR 合成重启（[#6](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/6)）与非 `3:2` 纵横比双重曝光取景叠影问题（[#20](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/20)），并系统梳理了旧版包迁移、双重曝光、对焦包围与训练链路问题清单（[#24](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/24)、[#25](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/25)） |
| 社区实测与反馈 | [@2662368304](https://github.com/2662368304) | 定量排查并定位上游富士历史导出（10 款彩色模拟）的前置偏洋红白平衡误差根因，提出无测试集泄漏的输入侧白平衡逆补偿方案（[#28](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/28)） |

项目代码许可和第三方声明见 [LICENSE](LICENSE) 与 [licenses/](licenses/)。拟合目标来源见[默认滤镜清单](looks/README.md)。
