# 预置滤镜包

中文 | [English](README.en.md)

以下 14 个预置包（11 套默认品牌包 + 3 套可选扩展包：2 套光谱暗房相纸 + 1 套富士官方 GFX Eterna 55 补充包，共 137 款独立风格）均采用 v0.3.0 起的 24 项色度格式（8 项基础色度 + 2 组动态修正，复用原厂动态色度计算链路，提升不同白平衡／光照及参数调节下的表现，因此**自 v0.3.0 起与 v0.2.x 及更早版本的 8 项格式滤镜包互不通用**）。运行 `tools/install.py` 安装时默认预装前 11 套品牌包，并会询问是否同时加装 12–14 号扩展包（也可加 `--include-extras` 一键全装，或随时把任意 `.bin` 放到 SD 卡根目录 `ZVC/` 热导入）。 [SD 卡导入指南](../docs/sd-update.md) · [自训滤镜指南](../training/README.md)

| 下载 | 内容 |
| --- | --- |
| [01-default-18.bin](bundles/01-default-18.bin) | 按品牌排列的默认 18 款，含索尼/富士/理光/徕卡/哈苏 `HNCS X1D II` 与四款胶片风格 |
| [02-sony-creative-11.bin](bundles/02-sony-creative-11.bin) | 索尼创意外观 11 款（`ST / PT / NT / VV / VV2 / FL / FL2 / FL3 / IN / SH / BW`） |
| [03-fuji-digital-12.bin](bundles/03-fuji-digital-12.bin) | 富士数码胶片模拟 12 款（RFCEX 目标，二阶曲率非线性网格重训） |
| [04-fuji-film-12.bin](bundles/04-fuji-film-12.bin) | 富士实体胶片 12 款（`F3513DI D55/D60/D65`、`Pro 400H / 160C / 800Z`、`Superia 200/800/1600`、`Reala 100`、`Velvia 50`、`Provia 100F`） |
| [05-kodak-film-16.bin](bundles/05-kodak-film-16.bin) | 柯达胶片 16 款（Portra / Gold / Ektar / Ultramax / ColorPlus / E100 / 5 款黑白 + `Kodak 2383 D55/D60/D65`） |
| [06-leica-looks-12.bin](bundles/06-leica-looks-12.bin) | 徕卡精选 12 款，含 M9 / M10-R / M8 与 D-Lux 7 |
| [07-ricoh-gr3-7.bin](bundles/07-ricoh-gr3-7.bin) | 理光 GR III 7 款（含 Positive / Negative / HardMono） |
| [08-nikon-pc-10.bin](bundles/08-nikon-pc-10.bin) | 尼康 Picture Control 10 款（含 Flat 与三色黑白滤镜） |
| [09-canon-ps-6.bin](bundles/09-canon-ps-6.bin) | 佳能 Picture Style 6 款（Standard / Portrait / Landscape / Neutral / Faithful / Monochrome） |
| [10-panasonic-lumix-6.bin](bundles/10-panasonic-lumix-6.bin) | 松下 Lumix 6 款（Standard / Natural / Portrait / Scenery / Vivid / Monochrome） |
| [11-hasselblad-hncs-2.bin](bundles/11-hasselblad-hncs-2.bin) | 哈苏 HNCS 2 款（X1D II / Portrait） |
| [12-spectral-kodak-print-16.bin](bundles/12-spectral-kodak-print-16.bin) | 光谱暗房·柯达相纸 16 款（Portra 160/400/800/+1/+2、Gold 200、UltraMax 400、Ektar 100、Verita 200D、Vision3 50D/250D/500T/200T × Endura / Edge / 2383 / 2393） |
| [13-spectral-fuji-slide-16.bin](bundles/13-spectral-fuji-slide-16.bin) | 光谱暗房·富士与反转片 16 款（Pro 400H / C200 / Superia 400 × Crystal Archive、Provia 100F / Velvia 100 / Kodachrome 64 / Ektachrome E100 反转片直扫与跨相纸冲印） |
| [14-fuji-gfx-eterna55-10.bin](bundles/14-fuji-gfx-eterna55-10.bin) | 富士官方 GFX Eterna 55 电影机 LUT 补充包 10 款（`GFX Provia / Classic Neg / Classic Chr / Reala Ace / Astia / Velvia / Pro Neg Std / Eterna / Eterna BB / Acros`，`flog2-zve10` 管线重拟合，色调更清淡克制、少偏红） |

**安装套件已包含默认 18 款。升级时会覆盖机内当前的自定义滤镜包，包括之前从 SD 卡导入的包。** 升级前请备份。 [安装与升级](../docs/install.md)

## 默认 18 款

| 槽位 | 品牌 | 机内名称 |
| --- | --- | --- |
| 01–05 | 索尼 | `FL`、`FL2`、`FL3`、`IN`、`PT` |
| 06–10 | 富士 | `Provia`、`Classic Chrome`、`Classic Neg.`、`Reala Ace`、`Nostalgic Neg.` |
| 11–12 | 理光 | `GR Positive Film`、`GR Negative Film` |
| 13 | 徕卡 | `Leica M9 Standard` |
| 14 | 哈苏 | `HNCS X1D II` |
| 15–17 | 柯达 | `Kodak Portra 400`、`Kodak Gold 200`、`Kodak 2383` |
| 18 | CineStill | `CineStill 800T` |

## 完整索尼与富士包

- **索尼**：`ST`、`PT`、`NT`、`VV`、`VV2`、`FL`、`IN`、`SH`、`BW` 基于 Adobe 官方 `ILCE-7CM2` 配置文件配对同机身 `ST` 重训，另有 FX2 供体来源的 `FL2`、`FL3`。
- **富士**：`ClassicChrome`、`ClassicNeg`、`NostalgicNeg`、`Astia`、`Velvia`、`ProNegHi`、`ProNegStd`、`Provia`、`RealaAce`、`Eterna`、`BleachBypass`、`Acros`。彩色配方以富士 RAW FILE CONVERTER EX 输出为目标。 [网格重训方法](../training/README.md#复现富士预置包的色度网格重训)

<details>
<summary>富士数码包离线误差（still_sub1 硬件口径，17,343 留出测试点）</summary>

彩色与黑白富士配方均按 `v0.7.0` 的 `still_sub1` 实拍硬件 Gamma 轴与 [#4 报告的非线性色度响应](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4)重新拟合。以下误差以 RFCEX 输出为参考，在独立留出的 17,343 个测试色块上由解包后的最终二进制复算得出（尚待真机逐款实拍复核）。

| 完整富士包槽位 | 滤镜 | ΔE00 均值 / P95 |
| --- | --- | ---: |
| 01 | `Classic Chrome` | 1.67 / 5.11 |
| 02 | `Classic Neg.` | 2.82 / 8.50 |
| 03 | `Nostalgic Neg.` | 1.95 / 5.51 |
| 04 | `Astia` | 2.60 / 10.19 |
| 05 | `Velvia` | 2.86 / 10.35 |
| 06 | `PRO Neg. Hi` | 2.08 / 8.02 |
| 07 | `PRO Neg. Std` | 2.16 / 7.64 |
| 08 | `Provia` | 2.32 / 8.73 |
| 09 | `Reala Ace` | 2.48 / 7.46 |
| 10 | `Eterna` | 1.60 / 5.13 |
| 11 | `Eterna Bleach Bypass` | 1.86 / 5.97 |
| 12 | `Acros` | 1.12 / 4.04 |

</details>

## 光谱暗房相纸扩展包（12 / 13）

12、13 两套扩展包模拟「负片光谱曝光 → 放大机色彩平衡 → 彩色相纸印相（RA-4 / 电影印片）」两步暗房物理链路（以及反转片直扫），不包含空间颗粒与光晕等后处理特效，机内显示名均以 `SP`（Spectral Print）开头以便与 04 / 05 单步胶片包区分：

- **12 光谱暗房·柯达相纸（16 款）**：`SP Portra 400 Endura`、`SP Portra 400 Soft`、`SP Portra 400 Supra`、`SP Portra 160 Endura`、`SP Portra 800 Endura`、`SP Portra 800 +1`、`SP Portra 800 +2`、`SP Gold 200 Endura`、`SP Gold 200 Edge`、`SP UltraMax 400 Endura`、`SP Ektar 100 Endura`、`SP Verita 200D Endura`、`SP Vision3 50D 2383`、`SP Vision3 250D 2383`、`SP Vision3 500T 2383`、`SP Vision3 200T 2393`。
- **13 光谱暗房·富士与反转片（16 款）**：`SP Pro 400H Crystal`、`SP Pro 400H Endura`、`SP Fuji C200 Crystal`、`SP Fuji C200 Endura`、`SP Superia 400 Crystal`、`SP Superia 400 Edge`、`SP Provia 100F Slide`、`SP Velvia 100 Slide`、`SP Kodachrome 64`、`SP Ektachrome E100`、`SP Portra 400 Crystal`、`SP Portra 160 Crystal`、`SP Gold 200 Crystal`、`SP Ektar 100 Ultra`、`SP Vision3 250D Crystal`、`SP Vision3 500T 2393`。
- **署名与许可（CC BY-SA 4.0）**：这两套扩展包的场景线性域（49³ F-Log2 + 纸白归一化）光谱参考目标派生自 Andrea Volpato 开发的开源项目 **[spektrafilm](https://github.com/andreavolpato/spektrafilm)**，由本项目重拟合至 Sony ZV-E10 四管道硬件格式，延续 **[CC BY-SA 4.0](bundles/SPEKTRAFILM_LICENSE.txt)** 许可发布（详见证书与变更记录 [SPEKTRAFILM_LICENSE.txt](bundles/SPEKTRAFILM_LICENSE.txt) · [CHANGELOG.txt](bundles/CHANGELOG.txt)）。

## 胶片风格的训练来源

- **光谱暗房 32 款（12 / 13 包）** 派生自 Andrea Volpato 开发的开源光谱胶片项目 [spektrafilm](https://github.com/andreavolpato/spektrafilm)（[CC BY-SA 4.0](bundles/SPEKTRAFILM_LICENSE.txt)，变更说明见 [CHANGELOG.txt](bundles/CHANGELOG.txt)）。
- **柯达 13 款和 CineStill 800T** 改编自 GlassMeter by Glass Works（glass-works.ai）的 sRGB LUT，将颜色和反差重新拟合到 ZV‑E10 的矩阵、色度、Gamma 和网格。 [源项目](https://github.com/TrondW/glassmeter-film-looks/tree/6a65ee016120d6fc3e17219c8a7d7a1d187abd90) · [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)
- **Kodak 2383** 以 Luttie Kodak 2383 Print 为拟合参考。 [源滤镜](https://luttie.app/luts/kodak-2383)
- **Leica M9 Standard、M9 Embedded、M10-R Standard** 的拟合参考来自 Erlla 的 Sony A7 IV 滤镜库。 [A7 IV 项目](https://github.com/Erlla/sony-a7m4-custom-firmware)
- **理光 GR III 6 款、徕卡 M8 和 D-Lux 7** 以 Adobe Camera Matching 配置文件为拟合参考。

新拟合的彩色配方使用各自拟合的基础色度和 ZV‑E10 原厂 Standard 的两组动态修正。自 `v0.3.2` 起，所有自训预置包均按实机验证的非线性色度网格模型与 DNG 1.4 配对 `.dcp` 流程重新拟合，兼容 `v0.3.0+` 全部 24 项格式（可直接从 SD 卡热导入更新）。

品牌与胶片名称用于标识风格参考。项目代码采用 [GPL-3.0](../LICENSE)，第三方滤镜数据适用各自的条款。
