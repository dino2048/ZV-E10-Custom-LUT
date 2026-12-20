<h1 align="center">📸 ZV-E10 Custom LUT</h1>

> **Fork 开发版** 已合入上游 v0.4.8 的 W/T 独立快捷键。FW 2.03 十件套可在第 7 标签第 3 页切换虚拟模式拨盘，关闭后恢复两端快捷键。合并版尚待实机验证，仓库 `prebuilt/` 沿用上游 v0.4.8 九件套。详见[配置迁移与验收说明](docs/zoom-lever-handoff.md)。

<p align="center">中文 · <a href="README.en.md">English</a></p>

<p align="center">
  <strong>第一代 Sony ZV-E10（固件 2.02 / 2.03）原生菜单机内自定义 LUT 方案</strong><br>
  原厂第 7 标签原生集成 · 硬件 ISP 四管道直出 · SD 卡热切换 · 免刷固件可无损还原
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
  <a href="#-快速开始">快速开始</a> ·
  <a href="docs/install.md">安装指南</a> ·
  <a href="looks/README.md">11 套预置滤镜包</a> ·
  <a href="docs/recovery.md">停用与恢复</a> ·
  <a href="training/README.md">训练自己的 LUT</a>
</p>

> [!IMPORTANT]
> 本项目**免费开源**，与索尼无隶属关系，作者不提供有偿代刷服务，也未授权任何个人或商家以作者或索尼名义收费、宣传或担保。仅适用于一代 ZV-E10（固件 2.02 / 2.03），安装前请先阅读[安装指南](docs/install.md)与[停用与恢复](docs/recovery.md)。

## ✨ 核心特性

专为一代 ZV-E10（固件 2.02 / 2.03）打造的原生菜单机内滤镜插件，也是 `zvc_fl4` 硬件四管道与 `ZVLOOK01` / `.zvelook` 格式的原生实现。

- **🎛️ 原厂第 7 标签 · 多语言自动适配**  
  直接集成至索尼原厂主菜单，复用原生 UI 与拨轮交互，轻量流畅；支持**简体中文 / 繁體中文**，其余所有相机语言自动显示**英文**（实时生效，无需重启）。
- **🎨 硬件 ISP 四管道 · 24 项动态色度 · 动态短码图标**  
  驱动原生 3×3 矩阵、24 项动态色度、96 点 Gamma 与 5×9×9 色彩网格，取景与 JPEG 直出所见即所得；支持 18 款滤镜与 7 项独立微调，兼容自动 HDR 拍照合成；自定义 LUT 列表自动生成 **1:1 原厂尺寸平滑短码图标**（关闭显示 `OFF`，内置 55 款预置短码如 `FL2`/`CC`/`P400`/`800T`，第三方包自动提取或兜底 `LUT`，切包自动更新）。
- **📦 11 套单品牌预置包开箱内置 · 支持 SD 卡扩展**  
  安装即自动内置全部 11 套预置包（默认 18、索尼 11、富士数码 12、富士实体胶片 12、柯达 16、徕卡 12、理光 GR III 7、尼康 10、佳能 6、松下 6、哈苏 2，共 112 款），开机即可在「管理机内滤镜包」免卡一键切换；如需新增自制或第三方滤镜包，可拷至 SD 卡 `ZVC/` 热导入，机内最多存 18 包（FAT32 / exFAT，[预置清单](looks/README.md) · [SD 导入](docs/sd-update.md)）。
- **🖥️ 6 档独立屏幕校色（仅作用于机背 LCD）**  
  独立实现 LCD 硬件 3×3 矩阵与 3×33 曲线管线（Q27 定点算法），**完全不影响照片 JPG/RAW 与视频原片**；内置 **4 套 ZV-E10 实用预设**（原厂 / 清透中性 / 暖调通透 / 户外高对比），支持 `-2 / -1 / 0 / +1 / +2 / 晴朗天气` 6 档亮度独立保存、复用原厂 View 32 透明取景界面与原厂风格图标、切档实时预览背光及开机自动跟随系统亮度；采用通用 8 项参数（色温/色调/饱和度/对比度/伽马/R/G/B）与 `-30..+30` 量程约定，方便直接复用社区分享的校色参数。
- **👆 原厂菜单、Fn 快捷菜单与回看全触控**  
  补全一代 ZV-E10 原生触控操作：支持 1–7 全部标签点击、页码圆点、全标签原生左右滑动翻页、行点选与实体按键联动、二级弹窗（含自定义开关弹窗）点选/滚动/点外取消、开机直达 Fn 12 宫格触控，以及**照片回看单指左右滑动切图**（放大模式下自动跳过）；第 7 标签第 2 页「屏幕校色与触控」内提供独立开关随时启停。
- **🎚️ 变焦拨杆防误触与自定义快捷键**  
  第 7 标签新增第 3 页「变焦拨杆」，可分别为拨杆 W / T 两端独立设为原厂变焦、仅在拍摄时禁用（照片回看时自动恢复缩放），或指定为 58 项原厂常用快捷功能（如拍摄模式 P/A/S/M、创意风格/自定义 LUT、白平衡、ISO、静音拍摄、网格线、对焦放大等）；不改动相机原厂自定义键设置，且自动跟随机身系统语言显示。
- **🛠️ 自带 PC 端训练流水线**  
  内置四管道标定与拟合工具，可将自己的 `.cube`、`.dcp` 或 16 位 TIFF 转为 `.zvelook` 滤镜包（[训练指南](training/README.md)）。
- **🛡️ 免刷固件 · 异常自动禁用 · 随时还原**  
  不改动原厂系统文件，仅在运行内存生效；写入自动校验与备份，连续两次启动异常自动禁用插件（`boot.guard`）避免卡死；可随时卸载恢复原厂，与 [ZV-E10-Mods](https://github.com/dino2048/ZV-E10-Mods) 及 [5GHz Wi-Fi 解锁](https://github.com/dino2048/ZV-E10-5GHz-WiFi-Unlock) 完全共存（[停用与恢复](docs/recovery.md)）。

<details>
<summary>展开查看写入位置与九个核心组件说明</summary>

| 写入位置 / 文件 | 作用 |
| --- | --- |
| `/etc/ld.so.preload` | 仅追加一行插件开机入口，保留你原有的其他配置 |
| `libzvc_preload.so` | 常驻底座：启动加载器、LUT 选择/微调、SD 卡换包、6 档屏幕校色引擎与模块加载 |
| `zvc_boot.elf` | 启动加载器：核对文件完整后，在内存中加载成像模块、自定义菜单与休眠门禁 |
| `zvc_fl4.ko` | 成像模块：把选中的滤镜参数应用到实时取景与直出 JPEG |
| `style_menu.bin` | 菜单模块：在主菜单里加上第 7 个「自定义」标签（LUT + 屏幕校色与触控） |
| `lut_view.bin` | 交互面板：提供滤镜选择、实时预览和七项微调界面 |
| `zvc_lcd_ui.bin` | 校色界面模块：View 32 双页 8 项校色渲染与切档实时背光预览 |
| `zvc_lcd_icons.bin` | 图标模块：View 32 左侧 6 档校色图标 + 自定义 LUT 1:1 原厂尺寸动态短码图标（含 `OFF`） |
| `zvc_menu_touch.bin` | 菜单触控与拨杆模块：原厂主菜单 1–7 标签、弹窗、Fn 12 宫格、照片回看左右滑触控，以及变焦拨杆 W/T 防误触与快捷键重映射 |
| `zve10_looks.bin` | 滤镜包：存放首次安装自带的 18 款默认滤镜 |

</details>

## 🆕 近期更新

- **`v0.4.8`**：修复第 7 标签第 3 页「变焦拨杆」在第 1 行按向下键跳回顶部标签栏的问题；清理拨杆快捷列表中的非 ZV-E10 残留项与需按住不放的保持型选项，全部替换为 ZV-E10 原厂真实支持的单拨快捷功能（新增回放、点测光 AEL 切换、美肤效果、S&Q 帧速率设置、AF 过渡速度、AF 主体切换灵敏度、音频电平显示、音频信号、标记显示、变焦）。从 `v0.3.0+` 升级只需重跑 `tools/install.py`（自动保留现有滤镜包、屏幕校色与微调）。
- **`v0.4.7`**：第 7 标签新增第 3 页「变焦拨杆」，可分别为拨杆 W / T 两端设置原厂变焦、拍摄时禁用（照片回看自动恢复缩放）或 58 项原厂快捷功能，自动跟随相机语言且不占用原厂自定义键；同时优化「管理机内滤镜包」与「变焦拨杆」列表排版，统一右侧圆点选中标记并避免长名称缩字。从 `v0.3.0+` 升级只需重跑 `tools/install.py`（自动保留现有滤镜包、屏幕校色与微调）。
- **`v0.4.6`**：修复触控点击菜单弹窗开关时偶发确认错位或反向切换的问题；优化自定义屏幕校色开关、退出调色编辑器恢复及编辑器内切换亮度档位时的刷新稳定性。从 `v0.3.0+` 升级只需重跑 `tools/install.py`（自动保留现有滤镜包、屏幕校色与微调）。
- **`v0.4.5`**：修复开启自定义屏幕校色后，相机自动息屏再半按快门唤醒时校色效果失效的问题，并提升校色开关切换稳定性。从 `v0.3.0+` 升级只需重跑 `tools/install.py`（自动保留现有滤镜包、屏幕校色与微调）。
- **`v0.4.4`**：修复使用自定义 LUT 或屏幕校色菜单后，相机自动息屏待机时偶发重启的问题。从 `v0.3.0+` 升级只需重跑 `tools/install.py`（自动保留现有滤镜包、屏幕校色与微调）。
- **`v0.4.3`**：修复自定义屏幕校色「晴朗天气」档位回读偏差，以及第 7 标签第 2 页上下键与横滑翻页偶发跳回顶部标签的问题。从 `v0.3.0+` 升级只需重跑 `tools/install.py`（自动保留现有滤镜包、屏幕校色与微调）。
- **`v0.4.2`**：修复视频模式下对比度/高光/阴影/褪色微调无效并优化开机速度（[#15](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/15)）；修复触控进入「智能手机连接」等原生子页面重启的问题（[#16](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/16)），菜单触控现默认开启。从 `v0.3.0+` 升级只需重跑 `tools/install.py`（自动保留现有滤镜包、屏幕校色与微调）。
- **`v0.4.1`**：新增**多语言 UTF-8 滤镜包文件名与包内滤镜名支持**（简体中文、繁体中文、日文、韩文等均可直接放进 SD 卡 `ZVC/` 导入，机内自动安全编码存盘并在菜单中以原名显示，完全兼容现有英文包）；同步更新安装器以适配多语言激活包。从 `v0.3.0+` 升级只需重跑 `tools/install.py`（自动保留现有滤镜包与微调）。
- **`v0.4.0`**：新增**6 档独立屏幕校色**（含 4 套实用预设、View 32 透明取景实时背光预览与开机自动恢复）、**自定义 LUT 1:1 原厂尺寸动态短码图标**（含 `OFF` 与切包自动刷新）、**原厂主菜单 1–7 标签 / 弹窗 / Fn 12 宫格 / 照片回看左右滑全触控**；训练器升级为三维二阶差分曲率平滑，预置库扩充并重训为 **11 套单品牌精品滤镜包**（安装器开箱自动全部预装至机内）；全面提升冷启动、自定义键快捷入口、菜单状态机与触控交互的稳定性。从 `v0.3.0+` 升级只需重跑 `tools/install.py`（自动保留现有滤镜包与微调）。

<details>
<summary>查看更早版本更新（v0.2.0 – v0.3.4）</summary>

- **`v0.3.4`**：新增**机内多滤镜包管理**与 **SD 卡一键全部导入 / 单包导入**（同名直接覆盖）；全新 6 行原生全屏子页，支持左右键翻页、右上角动态页码与 `MENU` 逐级返回；进入管理页自动定位到当前激活包，切包自动恢复该包上次选中的具体滤镜及对应微调；删除机内包时同步清空该包的选中记录与微调；修复从强风格 LUT 切回关闭／PP／PE 时实时取景偶发网格残留的问题。从 `v0.3.0+` 升级只需重跑 `tools/install.py`（自动迁移现有滤镜包与微调）。
- **`v0.3.3`**：新增**自定义键一键打开 LUT**（第 7 标签开启后，将 C1 等实体按键设为「创意风格」即可一键直达，主菜单和 Fn 仍保持原厂操作）；开启自定义 LUT 时**不再受原厂创意风格干扰**（如原本设了黑白／棕褐也能正常出彩，关闭 LUT 即原样恢复）；开启**图片配置文件（PP）或照片效果**时自动让路、关闭后自动恢复，避免偏色叠加；**SD 卡换包列表**改为自然排序并支持超 12 包总数提示；同时重构了底层 Gamma 与 UI 架构，进一步提升预览、拍照与录像的稳定性和一致性。从 `v0.3.0+` 升级只需重跑 `tools/install.py`（保留现有滤镜包与微调）。
- **`v0.3.2`**：实机探针验证 ZV-E10 5×9×9 网格非线性色度响应并将通用训练链路统一升级为非线性网格；修复 `dcp_reader.py` 的 DNG 1.4 sRGB `LookTable` 编解码与 `BaselineExposureOffset` 基准曝光读取，新增 `--base-dcp` 配对消除跨机型 `.dcp` 偏紫与亮度错位；升级 33 款预置滤镜（理光 6 款、徕卡 12 款、柯达 9 款彩色、CineStill 800T 及富士 5 款），并修复原厂锐度持久化。已装 `v0.3.0+` 仅更新滤镜时直接 SD 卡热导入新版 `.bin` 即可。
- **`v0.3.1`**：新增机内多语言自动适配（简中 / 繁中 / 其余语言自动英文，[#10](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/10)），优化微调栏图标排列；从 `v0.3.0` 升级只需重跑 `tools/install.py`（保留现有滤镜包与微调）。
- **`v0.3.0`**：升级为 24 项动态色度格式（**与 `v0.2.x` 及更早 8 项滤镜包互不通用**），扩充至 6 套品牌预置包（新增柯达、徕卡、理光等），并改进 SD 卡导入与换包体验。
- **`v0.2.2`**：修复自动 HDR 机内合成重启（[#6](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/6)），预览 Gamma 改为开/关双 `+0 B` 零净栈跳板，拍照 Gamma 迁至全零对齐空洞 `0x63E2E474` 并改为关闭 `0 B` 尾跳，矩阵/网格快照瘦身，冷启动轮询提速。
- **`v0.2.1`**：按 [#4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4) 实测的 `Cb/Cr` 非线性色度压扩模型重训富士配方，新增 12 款纯富士包。
- **`v0.2.0`**：修复静态拍照 Gamma 重采样、原厂菜单标签，支持单次快速上传。

</details>

## 🚀 快速开始

> [!WARNING]
> 请仅在自己的相机或经机主同意的相机上安装。安装会修改开机加载配置，异常时可能导致重启或无法正常启动。首次修改前，建议先用 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) 备份一次本机 eMMC（用户区和 B0/B1）并校验哈希，留作最终恢复兜底；同一台相机只需备份一次，后续升级或安装其他插件无需重复备份。

安装过程由脚本自动引导并完成校验与备份；**不熟悉命令行的用户**，也可以克隆仓库后直接让 Codex、Claude Code 等 AI 助手读取 [AGENTS.md](AGENTS.md)（内含安全约束与可直接复制的安装提示词）全程协助。

1. 确认机型为 **ILCE-ZVE10**，机身固件为 **2.02**（`30110_05.2025031501`）或 **2.03**（`30110_06.2026060501`）。
2. 准备 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit)（支持 **Windows** 与 **macOS**），按[安装指南](docs/install.md)完成备份、安装与冷启动验收（2.02 走 `terminal`，2.03 走 `jiritsu`）。
3. 开机后按 `MENU` 进入第 7 个「自定义」标签即可使用；换包请参考[SD 导入指南](docs/sd-update.md)。

> 升级会保留有效的 24 项滤镜包和已保存的微调。首次启动时，现有活动包会迁入机内包列表。旧 8 项格式会由随附的 24 项默认包替换，安装器会备份被替换的文件。

## 🎛️ 机内操作与使用须知

- **入口与切换**：按 `MENU` → 第 7 标签「自定义」→ 选择「自定义 LUT」或「从SD卡导入LUT」。列表第 1 项为「关闭 LUT」，其后为最多 18 款滤镜。关闭 LUT 可恢复原厂渲染，并保留当前包内各滤镜已保存的微调。
- **自定义键启动LUT**：在原厂菜单把任意实体自定义键（如 C1、删除键、方向键等）绑定为「创意风格」，再在第 7 标签选择「开 (绑定创意风格)」。按该键即可直接打开自定义 LUT 选择页。开关默认关闭。主菜单与 Fn 菜单（OK 和拨盘）均沿用原厂操作，图片配置文件或照片效果接管时实体键也沿用原厂入口。
- **创意风格**：LUT 启用时底层自动按「标准」基线渲染，不会修改原厂创意风格设置（黑白／棕褐等均正常出彩，关闭 LUT 即原样恢复）；仅在**自动白平衡 (AWB)** 下原厂「黄昏」自带白平衡暖偏可能留下轻微暖调，固定白平衡无此影响。
- **图片配置文件与照片效果**：两者同级互斥，均优先于自定义 LUT。任一项接管时，自定义 LUT 右侧显示「关闭」，已选 LUT 和微调会在关闭接管项后自动恢复。
- **七项独立微调**：每款滤镜可独立调节对比度、高光、阴影、褪色、饱和度、锐度和强度。方向键修改，按 `OK` 保存，**半按快门会保存当前预览并退出**，按 `MENU` 取消。关闭 LUT 时恢复原厂锐度。
- 「从SD卡导入LUT」可导入全部滤镜包，也可导入并激活单个包。机内最多保存 18 个包，可在「管理机内滤镜包」中切换和删除。微调与强度按滤镜内容保存。 [操作说明](docs/sd-update.md)
- **菜单触控范围（默认开启）**：菜单触控移植自上游开源项目 **Prism**（见 [PRISM-LICENSE.txt](src/menu_touch/PRISM-LICENSE.txt)）并针对 ZV-E10 做了适配与稳定性修复。安装后默认开启（可在第 7 标签第 2 页随时关闭），支持**主菜单 1–7 标签、翻页、菜单行、二级弹窗、第 7 标签子页、Fn 12 宫格与照片回看左右滑动**；从主菜单跳出的独立原厂全屏子页面（如「智能手机连接」、格式化确认、版本信息等）会自动安全让位，请使用实体按键操作，返回主菜单后触控立即恢复。
- **变焦拨杆快捷键与防误触**：在第 7 标签第 3 页「变焦拨杆」中可为 W / T 两端分别设置原厂变焦、仅拍摄禁用或 58 项原厂快捷功能。为防止调整设置时误触，拨杆自定义快捷键仅在拍摄取景界面生效，在主菜单和 Fn 菜单内自动屏蔽；照片回看时拨杆会自动恢复原厂缩放操作。

## 色彩还原度与技术预期

本项目在电脑端先标定 ZV-E10 的前向色彩模型，再将目标风格拟合为相机原生 ISP 可直接读取的硬件参数封装为 `.zvelook` / `.bin`。关于还原度请合理预期：

- **硬件上限**：三代机（BIONZ X）色彩矩阵仅有一组静态 3×3 矩阵，表达维度弱于四代机（BIONZ XR）的分区扩展矩阵。
- **拟合近似**：预置滤镜均为前向模型拟合近似，受机身传感器、测光与白平衡管线差异影响，直出观感与原厂富士／理光机身及目标 LUT 必然存在一定差异。
- **进阶定制与自制组合滤镜**：除预置包外，你可以用仓库自带的[四管道训练流水线](training/README.md)把自己的 `.cube`、`.dcp` 或 16 位 TIFF 训练成专属 `.zvelook` 滤镜包，也可以借助调色软件或 AI 助手将多款喜欢的滤镜自由挑选、混搭组合成新包，再放进 SD 卡 `ZVC/` 机内热切换（配合自定义键一键切换更顺手）。完整的四管道原理、三代／四代机参数对照与拟合误差指标见[色彩科学与插件架构](docs/technical.md)，底层移植笔记见[BIONZ X 开发笔记](docs/bionz-x-dev-notes.md)。

## 支持范围与已知限制

- **支持固件**：一代 ZV-E10 固件 **2.02**（`terminal` / `jiritsu` 全流程实测通过）与 **2.03**（`jiritsu` 安装、六文件回读与菜单激活实测通过，[实机反馈](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/2#issuecomment-7221030003)）。
- **与 [ZV-E10-5GHz-WiFi-Unlock](https://github.com/dino2048/ZV-E10-5GHz-WiFi-Unlock) 共存**：写入位置互不重叠，已解锁 5GHz 的相机可直接安装，卸载时互不影响。
- **已知限制**：微调页面复用原生占位图标，聚焦时会显示参数名称。
- **冷启动与 WBI**：首次启用、升级或停用后请**关机、拔电池再开机**；若未出现第 7 标签，按[WBI 指引](docs/wbi.md)检查并失效暖启动镜像后再次冷启动。

## 📚 文档导览

### 给相机用户（安装、使用与恢复）

| 文档 | 说明 |
| --- | --- |
| [安装指南](docs/install.md) | 2.02 / 2.03 环境准备、备份、安装与冷启动验收步骤 |
| [暖启动镜像（WBI）处理](docs/wbi.md) | 装完重启未出现「自定义」标签时的独立 WBI 检查与失效步骤（无需改 Wi-Fi） |
| [SD 卡热更新与自由拼包](docs/sd-update.md) | 用 SD 卡多包热切换滤镜，以及用 `.zvelook` 打包自己的滤镜包 |
| [停用、卸载与恢复](docs/recovery.md) | 保留数据停用插件、移除预加载配置与 `boot.guard` 启动保护说明 |
| [预置滤镜包](looks/README.md) | 查看 11 套预置滤镜包清单、单独下载及拟合来源 |

### 给色彩科学爱好者与开发者（原理、底层实现与构建）

| 文档 | 说明 |
| --- | --- |
| [色彩科学、硬件四管道与插件架构](docs/technical.md) | 对色彩科学、BIONZ X 四管道原理、三代／四代机差异与 LUT 拟合误差感兴趣的读者可以看 |
| [四管道滤镜训练与前向标定流水线](training/README.md) | 完整的 ZV-E10 四管道标定与 `.cube` / `.dcp` / 调色图 → `.zvelook` 训练工具（纯 NumPy/SciPy，不含照片素材） |
| [BIONZ X 成像与菜单开发笔记](docs/bionz-x-dev-notes.md) | 面向想了解固件底层实现细节，或计划移植到 A6400 / A7 III 等其他 BIONZ X 机型的开发者 |
| [构建与离线验证](CONTRIBUTING.md) | 构建稳定版九件套、运行离线单测与 ARM 仿真测试的方法 |

### 给 AI Agent（辅助安装规范）

| 文档 | 说明 |
| --- | --- |
| [Agent 协作指引](AGENTS.md) | 供 Codex / Claude Code 等 AI 助手在帮你安装或维护时遵守的安全规则与操作红线 |

## 第三方集成与移植项目（Third-party Integrations）

本仓库的自定义 LUT 成像方案已被以下第三方社区项目集成或移植：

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
| 原生菜单与 Fn 触控 | Prism（`MTF2`，许可见 [PRISM-LICENSE.txt](src/menu_touch/PRISM-LICENSE.txt)） | ZV-E10 原厂菜单与 Fn 宫格触控原型移植来源，本项目在其基础上适配第 7 标签、自定义弹窗与开机预加载 |
| 社区实测与反馈 | [@hlpers9183-bit](https://github.com/hlpers9183-bit) | 实测标定 5×9×9 网格 `Cb/Cr` 非线性压扩模型用于滤镜重训（[#4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4)），并反馈自动 HDR 合成重启问题（[#6](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/6)） |

项目代码许可和第三方声明见 [LICENSE](LICENSE) 与 [licenses/](licenses/)。拟合目标来源见[默认滤镜清单](looks/README.md)。
