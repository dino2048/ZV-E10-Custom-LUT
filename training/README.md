# 前向模型与网格拟合参考代码

中文 | [English](README.en.md)

> **仅供参考（不含照片素材）**
> 本目录提供 ZV-E10 5×9×9 色彩网格的**候选前向模型**、响应标定接口与最小二乘拟合参考代码，**不包含任何实拍照片、标定 RAW、色卡图或第三方 `.cube` / `.dcp` 文件**。模型输出仅作离线研究与自行训练起点，不保证与实际机内直出完全一致；有更高精度需求的用户可自行拍摄标定样本重新标定和训练。

## 目录内容

| 文件 | 作用 |
| --- | --- |
| `zve10_grid_forward.py` | 1,280 B 源表与 1,620 B 打包表的编解码、5×9×9 网格坐标、三线性定位及前向应用 |
| `zve10_response_model.py` | 响应模型、设计矩阵与 3×3 响应矩阵接口 |
| `train_response.py` | 基于已知网格扰动与自备实拍样本标定相机响应的接口 |
| `fit_native_grid.py` | 交替最小二乘拟合 + 平滑正则 + 7-bit 量化 + 整数精修（基于 NumPy/SciPy，无需 PyTorch） |
| `cube_parser.py` | 3D `.cube` 文件解析、采样与写回 |
| `evaluate_fit.py` | RGB MAE / P95、CIEDE2000（ΔE00）、暗部与中性灰误差统计 |
| `export_native_recipe.py` | 导出 1,280 B / 1,620 B 网格及 JSON 配方（带往返校验） |
| `data/grid_tables.json` | 405 节点物理置换与坐标轴表 |
| `test_grid_forward.py` | 网格前向模型与编解码单元测试 |
| `test_fit_pipeline.py` | 合成目标端到端拟合测试 |
| `test_model_consistency.py` | 数学一致性测试（矩阵方向、anchor、DOMAIN 等） |

## 依赖与运行测试

需要 Python 3.10+、NumPy 和 SciPy：

```powershell
python -B training/test_grid_forward.py
python -B training/test_model_consistency.py
python -B training/test_fit_pipeline.py
```

## 自行训练与打包思路

1. 准备自己的 ZV-E10 标定 RAW，在常用调色软件中应用你的目标全局配方、`.dcp` 或 `.cube` 导出目标渲染图（如 16 位 sRGB TIFF）。
2. 参考 `train_response.py` 与 `fit_native_grid.py` 在离线环境中标定/拟合参数，并结合 3×3 矩阵、8 项色度系数和 96 点 Gamma 按 [tools/zve10_look_schema.py](../tools/zve10_look_schema.py) 的 `zve10-look/1` 规范导出 `.zvelook`。
3. 使用 `tools/pack_bundle.py` 将 1–18 款 `.zvelook` 打包成 `.bin`，放入 SD 卡 `ZVC/` 目录热导入（详见 [SD 卡导入指南](../docs/sd-update.md)）。
