# 预置滤镜包

中文 | [English](README.en.md)

仓库提供两份可直接导入的预置滤镜包，复制到 SD 卡根目录 `ZVC/` 后即可按 [SD 卡导入指南](../docs/sd-update.md) 机内热切换：

- **[default-18.bin](bundles/default-18.bin)**（18 合 1 默认包）：8 款索尼 + 8 款富士（RFCEX 重训）+ 2 款理光 GR；首次安装自动随附此包（升级安装默认保留机内现有滤镜）。
- **[fuji-rfcex-12.bin](bundles/fuji-rfcex-12.bin)**（12 款纯富士包）：在默认包 8 款富士基础上，新增 `RealaAce`、`Eterna`、`BleachBypass` 和纯黑白 `Acros`。

## 1. 默认 18 合 1 包（`default-18.bin`）

彩色富士配方使用 [#4 报告的非线性色度响应](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4)重新拟合网格。表中 ΔE00 是该模型对 17,343 个同源合成色块计算的离线均值 / P95，以 RFCEX 输出为参考。机内试拍反馈显示 Classic Neg. 的偏青有所减轻，其余配方的直出效果待验证。 [重训方法](../training/README.md#复现富士预置包的色度网格重训)

| 槽位 | 滤镜 | 类型 / 目标来源 | 离线测试（均值 / P95 ΔE00） |
| --- | --- | --- | ---: |
| 01 | `ST` | 索尼风格参数 | — |
| 02 | `PT` | 索尼风格参数 | — |
| 03 | `NT` | 索尼风格参数 | — |
| 04 | `FL` | 索尼风格参数 | — |
| 05 | `FL2` | 索尼风格参数 | — |
| 06 | `FL3` | 索尼风格参数 | — |
| 07 | `IN` | 索尼风格参数 | — |
| 08 | `SH` | 索尼风格参数 | — |
| 09 | `ClassicChrome` | 富士（RFCEX 目标） | 1.22 / 3.50 |
| 10 | `ClassicNeg` | 富士（RFCEX 目标） | 1.94 / 6.20 |
| 11 | `NostalgicNeg` | 富士（RFCEX 目标） | 1.56 / 3.76 |
| 12 | `Astia` | 富士（RFCEX 目标） | 1.88 / 7.03 |
| 13 | `Velvia` | 富士（RFCEX 目标） | 2.35 / 7.01 |
| 14 | `ProNegHi` | 富士（RFCEX 目标） | 1.75 / 6.18 |
| 15 | `ProNegStd` | 富士（RFCEX 目标） | 1.61 / 5.38 |
| 16 | `Provia` | 富士（RFCEX 目标） | 1.90 / 6.69 |
| 17 | `GR_Positive` | 理光 GR（Adobe DCP 目标） | — |
| 18 | `GR_Negative` | 理光 GR（Adobe DCP 目标） | — |

## 2. 12 款纯富士包（`fuji-rfcex-12.bin`）

前 8 槽与默认包中的 8 款富士完全一致，后 4 槽新增：

| 槽位 | 滤镜 | 说明 | 离线测试（均值 / P95 ΔE00） |
| --- | --- | --- | ---: |
| 01–08 | `ClassicChrome` … `Provia` | 同默认包 09–16 槽 | 见上表 |
| 09 | `RealaAce` | 富士（RFCEX 目标） | 1.73 / 4.48 |
| 10 | `Eterna` | 富士（RFCEX 目标） | 1.28 / 3.71 |
| 11 | `BleachBypass` | 富士（RFCEX 目标） | 1.42 / 3.94 |
| 12 | `Acros` | 沿用已有黑白配方（三行相等、零色度） | — |

索尼、富士和理光等名称仅用于说明风格参考，配方由本项目提供。项目代码采用 [GPL-3.0](../LICENSE)，第三方滤镜数据适用各自的条款。
