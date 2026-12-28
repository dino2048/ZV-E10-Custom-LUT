# 四管道滤镜训练与前向标定流水线

中文 | [English](README.en.md)

> **不含第三方版权素材与实拍原片**
> 本目录提供 ZV-E10 **完整四管道**（3×3 色彩矩阵 + 8 项色度系数 + 96 点 Gamma + 5×9×9 色彩网格）的离线前向模型、相机标定工具与 `.zvelook` 训练流水线，**不包含任何实拍照片、标定 RAW、色卡图或第三方 `.cube` / `.dcp` 文件**。默认附带的 `data/reference_calibration.json` 仅包含纯数值前向标定参数，供开箱拟合起点使用；追求更高还原度时，可用自己的 ZV-E10 标定 RAW 重新标定。

## 一键训练流程（从 `.cube` / `.dcp` / 调色图 → SD 卡 `.bin`）

只需要 Python 3.10+、NumPy 和 SciPy（无需 PyTorch）；读取 TIFF/PNG 时需要 Pillow：

### 1. 直接训练 `.zvelook` 配方

支持三种输入方式，自动执行：**前三段联合拟合（矩阵 + 色度 + 96 点 Gamma）→ 5×9×9 网格 IRLS 粗拟合 → L-BFGS-B CIEDE2000 感知精修 → 可选交替联合精修**，直接产出通过 `zve10-look/2` 校验的 `.zvelook` 和误差报告 `.fit.json`。彩色配方的 `coef24` 保存拟合后换算的基础 8 项，以及 ZV-E10 原厂 Standard 的两组动态差值。黑白配方的两组差值填零。训练误差按基础色度对应的参考状态计算。

```powershell
# 方式 A：从 3D .cube LUT 训练（支持 --cube-space srgb / display-p3 / slog3，可配 --base-cube 提取相对风格差）
python -B training/fit_look.py --cube my_film.cube --id my-film --name "My Film" -o my_film.zvelook

# 方式 B：从 Adobe Camera Raw / Lightroom 增强配置文件 .xmp 训练（可配 --base-xmp）
python -B training/fit_look.py --xmp my_profile.xmp --id my-xmp --name "My XMP" -o my_xmp.zvelook

# 方式 C：从 Adobe / 自定义 .dcp 配置文件训练
python -B training/fit_look.py --dcp profile.dcp --id my-dcp --name "My DCP" -o my_dcp.zvelook

# 方式 D：从同一张图的标准原图 (ST) 与调色导出图训练（16-bit/8-bit sRGB TIFF 或 PNG）
python -B training/fit_look.py --base-tiff ST.tif --target-tiff Graded.tif --id my-grade --name "My Grade" -o my_grade.zvelook
```

> **输入色彩空间与训练前自检清单（用户 & AI 助手必读）**
> - **1. 核查 `.cube` 灰阶（防误把 Log LUT 当 sRGB 训）**：`--cube` 仅适用于输入为 **`sRGB` / `Rec.709`**（默认）或 **`Display P3`**（`--cube-space display-p3`）的**风格类 LUT**。训练前请先抽样检查灰阶 `(0.0, 0.18, 0.50, 0.80, 1.0)`：若 `0.18` 被压到 `< 0.05` 或 `0.50` 跳变极大，说明它是 **S-Log / F-Log / V-Log 转 Rec.709 技术还原 LUT**，**切勿直接 `--cube` 训练**（会导致严重死黑、过曝与偏色），请改用**方式 C（配对 16-bit sRGB TIFF）**。
> - **2. 核查 `.dcp` 绑定机身（消除跨机型色偏）**：训练 `.dcp` 前请先检查其 `UniqueCameraModel` 标签。若是其他机型（如 `Sony ILCE-7CM2`、富士、松下等），**务必传入同机型的标准配置作为 `--base-dcp`**（例如 A7C II 的 `.dcp` 配 `Sony ILCE-7CM2 Camera ST.dcp`），在同一线性场景光空间配对可显著降低跨机型基色与 `BaselineExposureOffset` 误差。
> - **3. 核查拟合报告 `.fit.json`**：干净的 `ST-sRGB` `.cube` 量化后 `Valid dE00` 通常在 **0.5 ~ 2.0** 之间；若 `Valid dE00 > 5.0`，请优先核查输入色彩空间是否错配或目标反差是否超出硬件 5×9×9 网格范围，确认后再导入相机。
> - **4. Log LUT、Lightroom `.xmp` 预设或复杂多节点调色**：请统一使用**方式 C（配对 16-bit sRGB TIFF）**，在调色软件里所见即所得导出标准原图和目标图即可，最稳、零色彩空间错配。

常用进阶参数：
- `--smoothness balanced|high|legacy`：控制 5×9×9 网格二阶曲率平滑强度（默认 `balanced`，兼顾色差与渐变顺滑；`high` 进一步压低曲率）。
- `--base-cube base_standard.cube`：与 `--cube` 配对，提取目标 LUT 相对于同家族 Standard LUT 的相对色彩变化，防止叠加双倍 S 曲线。
- `--st-grid stock_st.zvelook`：可选传入原厂 Standard 5×9×9 网格作为逆向基准（扣除原厂高饱和默认网格增量）。
- `--joint-polish 1`（或 `2`）：对反差/色相变化大的风格开启交替联合精修（固定网格回头再优化前三段，再重算网格）。
- `--warm-start existing.zvelook`：接受 v1 或 v2 配方，以矩阵、Gamma 和参考状态的有效 8 项为拟合起点。v2 的两组动态差值不参与本次拟合。
- `--calibration my_calibration.json`：使用自己用 `calibrate_model.py` 标定的前向模型。
- `--grid-model nonlinear|linear`：选择第 4 段 5×9×9 网格前向模型。默认 `nonlinear`（与 [Issue #4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4) 及 `refit_fuji_bundles.py` 一致的非线性色度压扩模型）；传入 `linear` 可回退到旧线性 YCbCr 模型作对照。
- `--base-dcp base_standard.dcp`：使用其他机型的 Adobe Camera Matching `.dcp` 时，传入基准标准配置（如 `Sony ZV-E10 Camera Standard.dcp`）做同一线性 ProPhoto 场景光配对，可消除跨机型蓝色偏紫与 `BaselineExposureOffset` 亮度偏移。
- `--fast`：快速预览模式（减少采样点数和迭代上限，适合快速试错）。

### 2. 打包为相机可读的 `.bin` 并通过 SD 卡热导入

```powershell
python -B tools/pack_bundle.py my_film.zvelook -o my_looks.bin
```

将生成的 `my_looks.bin` 复制到 SD 卡根目录的 `ZVC/`，在相机主菜单第 7 标签「自定义」→「从SD卡导入LUT」即可热导入（详见 [SD 卡导入指南](../docs/sd-update.md)）。

### 3. （可选）用自己的 ZV-E10 RAW 重新标定前向底座

如果你希望基于自己机身的实拍标定图重新拟合 3×3 前段底座矩阵，可拍一张含丰富色块/色卡的 ZV-E10 `.ARW`，用索尼 Imaging Edge Desktop 以标准风格（ST）导出 16-bit sRGB TIFF，然后运行：

```powershell
python -B training/calibrate_model.py --raw frame.ARW --st-tiff ST.tif -o my_calibration.json
```

内建纯 Python 14-bit ARW2 解码器（默认 `--raw-backend arw2`，无需安装 `rawpy`；也支持 `--raw-backend rawpy`）。

## 复现富士预置包的色度网格重训

下载 [RFCEX 训练附件](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/download/A7M4-ToolKit-v0.1.2/M4-LUT-training-assets.zip)，并把 [v0.2.0](https://github.com/dino2048/ZV-E10-Custom-LUT/releases/tag/v0.2.0) 的 `default-18.bin` 和 `fuji-rfcex-12.bin` 放在同一目录。脚本固定现有矩阵、色度系数和 Gamma，按 [Issue #4](https://github.com/dino2048/ZV-E10-Custom-LUT/issues/4) 报告的非线性色度响应重新拟合彩色富士配方。输出两份 SD 卡导入包以及按现有线性模型和非线性模型计算的离线色差。

```powershell
python -B training/refit_fuji_bundles.py --training-zip M4-LUT-training-assets.zip --baseline-dir baseline-v0.2.0 --output-dir refitted
```

## 目录内容

| 文件 | 作用 |
| --- | --- |
| `fit_look.py` | **主训练入口**：支持 `.cube` / `.dcp` / 配对 TIFF，四管道联合优化与精修，直接输出 `.zvelook` 与 `.fit.json` |
| `refit_fuji_bundles.py` | 用 RFCEX 目标和非线性色度响应重训两份富士预置包 |
| `calibrate_model.py` | **自标定入口**：从用户自己的 ZV-E10 `.ARW` + ST 16-bit TIFF 对齐采样并拟合前段 3×3 底座矩阵 |
| `pipeline_model.py` | ZV-E10 四管道前向色彩模型（矩阵 → 96 点 Gamma → 8 项色度 → 5×9×9 网格）与 `grid_1620` 编解码 |
| `dcp_reader.py` | 自包含标准 `.dcp` 解析与渲染器（HueSatMap / LookTable / ProfileToneCurve） |
| `xmp_reader.py` | 自包含 Adobe `.xmp` Enhanced Look（Base85+zlib `crs:RGBTable`）解析与渲染器 |
| `cube_parser.py` | 3D `.cube` 文件解析、采样与写回 |
| `evaluate_fit.py` | RGB MAE / P95、CIEDE2000（ΔE00）、暗部与中性灰误差统计 |
| `data/reference_calibration.json` | 参考桌面标定前向参数（纯数值，不含照片或固件表） |
| `data/grid_tables.json` | 405 节点物理置换与坐标轴表 |
| `zve10_grid_forward.py` | 1,280 B 源表与 1,620 B 打包表的底层编解码与单网格前向模型 |
| `zve10_response_model.py` / `train_response.py` / `fit_native_grid.py` / `export_native_recipe.py` | 单 5×9×9 网格线性最小二乘与响应标定参考组件 |
| `test_four_stage_pipeline.py` | **四管道端到端测试**：合成 `.cube` → `fit_look.py` → `.zvelook` → `pack_bundle.py` → `ZVLOOK01` `.bin` |
| `test_grid_forward.py` / `test_model_consistency.py` / `test_fit_pipeline.py` | 网格编解码、数学一致性与单网格拟合单元测试 |

## 运行离线测试

```powershell
python -B training/test_four_stage_pipeline.py
python -B training/test_grid_forward.py
python -B training/test_model_consistency.py
python -B training/test_fit_pipeline.py
```
