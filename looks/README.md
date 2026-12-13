# 预置滤镜包

中文 | [English](README.en.md)

以下 11 个预置包均采用 v0.3.0 起的 24 项色度格式（8 项基础色度 + 2 组动态修正，复用原厂动态色度计算链路，提升不同白平衡／光照及参数调节下的表现，因此**自 v0.3.0 起与 v0.2.x 及更早版本的 8 项格式滤镜包互不通用**）。运行 `tools/install.py` 安装时会自动将全部 11 个包预装到机内 `/setting/zvc/packs/`，在相机「自定义」菜单即可直接切换；也可随时把自定义或新包放到 SD 卡根目录的 `ZVC/` 热导入。 [SD 卡导入指南](../docs/sd-update.md) · [自训滤镜指南](../training/README.md)

| 下载 | 内容 |
| --- | --- |
| [01-default-18.bin](bundles/01-default-18.bin) | 按品牌排列的默认 18 款，含 Leica M9 Standard 和四款胶片风格 |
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

**安装套件已包含默认 18 款。升级时会覆盖机内当前的自定义滤镜包，包括之前从 SD 卡导入的包。** 升级前请备份。 [安装与升级](../docs/install.md)

## 默认 18 款

| 槽位 | 品牌 | 机内名称 |
| --- | --- | --- |
| 01–05 | 索尼 | `FL`、`FL2`、`FL3`、`IN`、`PT` |
| 06–11 | 富士 | `Provia`、`Classic Chrome`、`Classic Neg.`、`Reala Ace`、`Nostalgic Neg.`、`Acros` |
| 12–13 | 理光 | `GR Positive Film`、`GR Negative Film` |
| 14 | 徕卡 | `Leica M9 Standard` |
| 15–17 | 柯达 | `Kodak Portra 400`、`Kodak Gold 200`、`Kodak 2383` |
| 18 | CineStill | `CineStill 800T` |

## 完整索尼与富士包

- **索尼**：ZV-1 II 的 `ZV-1 II ST`、`PT`、`NT`、`VV`、`VV2`、`FL`、`IN`、`SH`，另有 FX2 来源的 `FL2`、`FL3`。
- **富士**：`ClassicChrome`、`ClassicNeg`、`NostalgicNeg`、`Astia`、`Velvia`、`ProNegHi`、`ProNegStd`、`Provia`、`RealaAce`、`Eterna`、`BleachBypass`、`Acros`。彩色配方以富士 RAW FILE CONVERTER EX 输出为目标。 [网格重训方法](../training/README.md#复现富士预置包的色度网格重训)

<details>
<summary>富士网格重训的离线误差</summary>

彩色富士配方使用 [#4 报告的非线性色度响应](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4)重新拟合网格。误差以 RFCEX 输出为参考，由模型在 17,343 个同源合成色块上计算。此前机内试拍反馈显示 Classic Neg. 的偏青有所减轻。

| 完整富士包槽位 | 滤镜 | ΔE00 均值 / P95 |
| --- | --- | ---: |
| 01 | `ClassicChrome` | 1.22 / 3.50 |
| 02 | `ClassicNeg` | 1.94 / 6.20 |
| 03 | `NostalgicNeg` | 1.56 / 3.76 |
| 04 | `Astia` | 1.61 / 5.07 |
| 05 | `Velvia` | 1.94 / 5.98 |
| 06 | `ProNegHi` | 1.47 / 4.71 |
| 07 | `ProNegStd` | 1.41 / 4.47 |
| 08 | `Provia` | 1.61 / 5.10 |
| 09 | `RealaAce` | 1.73 / 4.48 |
| 10 | `Eterna` | 1.28 / 3.71 |
| 11 | `BleachBypass` | 1.42 / 3.94 |
| 12 | `Acros` | — |

</details>

## 胶片风格的训练来源

- **柯达 13 款和 CineStill 800T** 改编自 GlassMeter by Glass Works（glass-works.ai）的 sRGB LUT，将颜色和反差重新拟合到 ZV‑E10 的矩阵、色度、Gamma 和网格。 [源项目](https://github.com/TrondW/glassmeter-film-looks/tree/6a65ee016120d6fc3e17219c8a7d7a1d187abd90) · [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)
- **Kodak 2383** 以 Luttie Kodak 2383 Print 为拟合参考。 [源滤镜](https://luttie.app/luts/kodak-2383)
- **Leica M9 Standard、M9 Embedded、M10-R Standard** 的拟合参考来自 Erlla 的 Sony A7 IV 滤镜库。 [A7 IV 项目](https://github.com/Erlla/sony-a7m4-custom-firmware)
- **理光 GR III 6 款、徕卡 M8 和 D-Lux 7** 以 Adobe Camera Matching 配置文件为拟合参考。

新拟合的彩色配方使用各自拟合的基础色度和 ZV‑E10 原厂 Standard 的两组动态修正。自 `v0.3.2` 起，所有自训预置包均按实机验证的非线性色度网格模型与 DNG 1.4 配对 `.dcp` 流程重新拟合，兼容 `v0.3.0+` 全部 24 项格式（可直接从 SD 卡热导入更新）。

品牌与胶片名称用于标识风格参考。项目代码采用 [GPL-3.0](../LICENSE)，第三方滤镜数据适用各自的条款。
