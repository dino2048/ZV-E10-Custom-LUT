# `jiritsu` 会话 64 KiB 命令输出上限导致级联中断的问题分析与改进建议

> **记录背景**：在 FW 2.03 `jiritsu` 可写会话中，通过 `Camera.read()` 执行只读备份 `/setting/zvc/libzvc_preload.so`（60,556 B）时，触发 `RuntimeError: response larger than --max-bytes (65536)`，并导致 `zve10_terminal_server.py` 直接异常退出，连带 `backend.close()` 清理 `/tmp/jiritsu/*` 也失败。

---

## 一、复现现场与根因定位

### 1. 触发链路

1. 调用侧使用 [camera_install.py](../tools/camera_install.py) 中的 `Camera.read()` 读取 60,556 B 文件：
   ```sh
   busybox base64 /setting/zvc/libzvc_preload.so
   ```
2. Base64 编码后体积膨胀约 4/3（加上换行符约 **81,800 B**），写入相机 RAM 工作区的 `self.ram + '/output'`。
3. 宿主机 `zv-e10-toolkit` 的 `zve10_jiritsu.py` 第 172 行轮询读取输出时，硬编码了 64 KiB 上限：
   ```python
   data = read_file(self.camera, self.ram+'/output', 65536)
   ```
   `zve10_read_file_jiritsu.py` 第 62 行检测到响应长度 > 65,536 B，直接抛出：
   ```text
   RuntimeError: response larger than --max-bytes (65536)
   ```
4. **级联中断 1（服务端直接退出）**：`zve10_terminal_server.py` 第 364–368 行在 `except Exception` 中向客户端回写错误后直接 `raise`，终止了整个持久化服务主循环，而非仅拒绝该条请求。
5. **级联中断 2（`close()` 清理二次撞限）**：退出进入 `finally: backend.close()` 后，`zve10_jiritsu.py` 第 423 行试图在相机侧运行清理命令 `rm -f /tmp/jiritsu/run.sh /tmp/jiritsu/libJit.so /tmp/jiritsu/out.txt`。但由于 `command()` 第 162–172 行在写入 `go` 之前**只删除了 `go`、未先删除或清空旧的 `self.ram + '/output'`**，轮询循环抢在 root daemon 覆盖 `output` 之前先读到了残留的 81 KB 旧输出，再次抛出 `response larger than --max-bytes (65536)`，导致正常清理与退服失败，必须拔电池重启相机。

### 2. 风险评估

- **对普通只读/短命令**：无影响。
- **对 `tools/install.py` 现有路径**：当前 `install.py` 仅对 `/etc/ld.so.preload`、`last-sd-lut` 和 `zve10_looks.bin`（18 项上限 39,696 B → base64 ~53.6 KB < 64 KiB）调用 `Camera.read()`，目前在边界之内，但余量仅约 11 KB。
- **高风险触发点**：
  - 通过 shell `base64` 读取任何原始体积 **> ~47 KB** 的文件（例如 `libzvc_preload.so`、`zvc_zoom_lever.bin` 未来增大、或体积较大的 `zoom_diag.log` / `flight.log` / `packs/*.bin`）；
  - 未截断的长文本命令（如 `dmesg`、`cat /proc/self/maps`、`ls -laR`）。

---

## 二、分层改进方案（供讨论）

### 方案 A：短期立即规避（调用侧规范，零改动）

1. 读取可能 > 32 KB 的机内文件时，禁止单次 `busybox base64`，统一改用 24 KiB 分块读取：
   ```sh
   busybox dd if=<path> bs=24576 skip=<idx> count=1 2>/dev/null | busybox base64
   ```
   每块输出固定 ≤ 33.5 KiB，宿主机拼接后校验整文件 MD5。
2. 对日志/诊断命令（`dmesg`、长日志文件），统一加 `| busybox tail -c 32768` 或按行过滤，确保单次输出远小于 64 KiB。

### 方案 B：`ZV-E10-Custom-LUT` 仓库侧加固（推荐）

在 [tools/camera_install.py](../tools/camera_install.py) 中改进 `Camera.read(path, expected_md5)`：
1. 读取前先查文件字节数（`busybox wc -c <path>` 或 `stat -c %s`）。
2. 若文件 ≤ 32,768 B，保持原有单次 `busybox base64` 读取（最快路径）。
3. 若文件 > 32,768 B，自动按 `24,576 B` 步长循环调用 `dd ... | busybox base64` 拼接，最后统一核对 `md5(data) == expected_md5`。
4. 同步补充单元测试（模拟 > 64 KiB 文件读取 + 校验每次 shell 输出 < 65,536 B）。

### 方案 C：`zv-e10-toolkit` 上游根治（最彻底）

1. **避免脏输出毒害后续命令与 `close()`**：
   - 在 `zve10_jiritsu.py` 的 `command()` 发送新命令（写入 `go`）之前，先通过 `jcmd` 删除旧的 `self.ram + '/output'`（或按序号使用 `output.<seq>` 并在读取完成后删除）。
   - 同时在 `close()` 中删除旧 `output` 后再执行清理命令，确保即使前一条命令超限也能正常完成 `loader_files_removed=true` 和 `service_returned=true`。
2. **输出超限降级为请求级错误而非杀掉会话**：
   - 在相机侧 `root-daemon.sh` 对单条命令输出设上限（例如超过 60 KiB 时截断并写入明确超限标记与错误码），或在宿主机 `zve10_terminal_server.py` 捕获可恢复的输出超限错误、确认通道仍同步后返回给客户端而不退出服务循环。
3. **开放大文件直读动作**：
   - 将 `zve10_jiritsu.py` 已实现的 `read_regular_file`（走 `GET_FILE` 分块二进制传输，不经 64 KiB shell `output`）暴露为 `zve10_terminal_server.py` 的标准只读 action（类似现有的 `upload-file`），供备份和日志拉取工具直接使用。

---

## 三、待讨论决策点

- [ ] 本仓库是否将方案 B 合入 `tools/camera_install.py`（收益：完全兼容现有旧版 toolkit，无升级依赖）？
- [ ] 是否在 `zv-e10-toolkit` 提交 PR 落地方案 C（至少先修 `command()` / `close()` 前清理旧 `output`，根治级联退出）？
