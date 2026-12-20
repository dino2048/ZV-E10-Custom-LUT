# 构建与离线验证

中文 | [English](CONTRIBUTING.en.md)

从仓库根目录运行。需要 Python 3.10+ 和 ARM GNU Toolchain（`arm-none-eabi`）。参考发行构建使用 xPack 15.2.1-1.1。把工具链的 `bin` 加进 `PATH`，或将环境变量 `ZVC_ARM_TOOLCHAIN` 指向该目录。

```powershell
# 复用预构建的内核模块
python -B tools/build_release.py

# 可选的 FW 2.03 常规拨盘包，关闭诊断日志
python -B tools/build_release.py --experimental-zoom-lever
```

稳定版九件套及 SHA-256 清单位于 `src/zvc_boot/build/lcd-ui-icons-release/manual-install/`。可选的 FW 2.03 拨盘版输出到同级 `zoom-lever-203/manual-install/`。这两个常规构建都会检查诊断日志路径。仅在更新稳定发布包时使用 `--sync-prebuilt`。

需要转换历史固定包时，使用 `tools/pack_bundle.py --upgrade-v1-bundle <旧包> -o <新包>`。转换采用 ZV-E10 2.02 的参考修正，两组差值补零。

所有条目使用 `zve10-look/2`。 `coef24` 依次保存基础、第一组差值和第二组差值，各 8 项。相机在简化分支按当次机身修正计算保底色度。旧固定包和混装包在机内导入时会被拒绝。

验收本地生成的九件套时，将 `ZVC_TEST_INSTALL_SET` 指向 `src/zvc_boot/build/lcd-ui-icons-release/manual-install`，使测试读取同一次构建的文件。

构建 FW 2.03 拨盘版后，使用安装了 Unicorn 的 Python 运行 `python -B src/zoom_lever/test_shared_gate_arm.py`，可在无固件样本时验证两条输入路径。

## 离线测试

```powershell
python -B tools/test_install.py
python -B src/zvc_boot/test_guard_offline.py
python -B src/zvc_boot/test_sd_update_offline.py
python -B src/zoom_lever/test_analyze_frames.py
python -B src/zoom_lever/test_zoom_gates_offline.py
python -B tools/verify_repro_build.py --all
```

ARM 仿真另需 Unicorn。将 `ZVC_ARM_FIXTURES` 指向自备的 ZV-E10 2.02 参考资料目录，内含 `ui/viewUnified2.so`、`ui/libObj.so` 和 `av-cam.bin`。回归用滤镜由测试生成，公开默认包从 `ZVC_TEST_INSTALL_SET` 指定的安装套件读取，默认使用 `prebuilt/`。仿真默认使用 `src/` 的构建结果，也可通过 `ZVC_ARM_BUILD` 指向同版本的构建树。

```powershell
python -B src/lut_view/test_lang_arm.py
python -B src/zvc_boot/test_boot_arm.py
python -B src/zvc_boot/test_fl4_arm.py
python -B src/zvc_boot/test_sd_update_arm.py
```

## toolkit 兼容性

使用最新版 [zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit)。安装器通过结构化请求调用客户端。兼容范围包括命令参数、就绪状态中的 `write_mode`、`backend`、`firmware`，以及 shell 响应中的 `exit_code` 和 `output`。修改这些接口后应复跑安装器测试。发布前，用公开版 toolkit 在目标固件（2.02 / 2.03）的相机上按 [安装指南](docs/install.md) 和 [恢复指南](docs/recovery.md) 验证安装、冷启动、停用及恢复。
