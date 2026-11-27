# SD 卡导入与滤镜拼包

中文 | [English](sd-update.en.md)

## 在相机上导入

1. 在 SD 卡根目录创建 `ZVC/`，把[预置主题包](../looks/README.md)或自己打包的 `.bin` 复制进去。相机最多显示 12 个符合基本格式的候选包。
2. 插卡开机，进入主菜单第 7 个「自定义」标签，选择「从SD卡导入LUT」。
3. 高亮一个滤镜包，按 OK 确认。可以按 MENU 退出。如果只有一个包，列表还会提供「取消」。
4. 导入成功后会立即切换为「关闭 LUT」。每款滤镜的对比度、高光、阴影、褪色、饱和度、锐度都归零，强度恢复到 100%。返回滤镜选择页即可启用新滤镜，导入结果重启后仍会保留。

取消或校验失败不会应用新包。FAT32 通过只读文件访问路径读取，未挂载的 exFAT 卡可由插件的只读解析器读取。128 GB exFAT 和超 4 GiB 文件偏移已在 ARM 仿真覆盖。

## 用配方文件拼包

下载的 `.bin` 可以直接导入。想自行拼包时，可在仓库根目录运行以下命令，用 `.zvelook` 配方生成一个新的 `.bin`。

命令接收 `.zvelook` 文件路径，顺序就是相机中的显示顺序。一个包可放 1–18 款。

```powershell
python -B tools/pack_bundle.py --output my-daily-looks.bin `
  .\my-looks\look-a.zvelook `
  .\my-looks\look-b.zvelook
```

生成后把 `my-daily-looks.bin` 复制到 SD 卡的 `ZVC/`。包内的 `look_id` 必须唯一。打包器会写入 CRC32 校验，相机会在应用前校验文件。

`.zvelook` 配方格式（`zve10-look/1`）和字段范围定义见 [tools/zve10_look_schema.py](../tools/zve10_look_schema.py)。仓库随附的默认 18 款滤镜已直接打包为 [looks/bundles/default-18.bin](../looks/bundles/default-18.bin)。
