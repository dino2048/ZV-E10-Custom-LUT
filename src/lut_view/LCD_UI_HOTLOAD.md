# View 32 热加载测试包

## 首次安装

本地测试包在 [manual-install](../zvc_boot/build/lcd-ui-hot/manual-install/)。安装时使用该目录里的七个 payload 文件和同一份 manifest。以下命令在 Custom-LUT 项目根目录执行，使用机主已打开的可写持久会话。

```powershell
python -B tools/install.py --session-dir "<会话目录>" --toolkit-client "<工具包客户端脚本>" --payload-dir src/zvc_boot/build/lcd-ui-hot/manual-install
```

安装器会校验文件长度、SHA-256 和 UI 模块头，然后用现有的暂存、读回校验与回滚流程安装。首次换底座需按安装器提示关闭服务会话并重启一次。手动安装时，七个 payload 文件放入 `/setting/zvc/`，并核对 manifest 中的文件长度和摘要。

## 只更新编辑器 UI

改动 `lcd_ui_render.c` 后，从项目根目录编译模块。ARM 工具链配置与构建底座相同。

```powershell
python -B src/lut_view/build_lcd_ui.py
```

输出为 `src/lut_view/build/zvc_lcd_ui.bin`。退出「自定义校色」，在持久会话里把模块传到 `/setting/zvc/zvc_lcd_ui.bin.new`，核对落盘字节数和摘要，再在同目录原子改名为 `zvc_lcd_ui.bin`。重新进入编辑器即可检查新布局，无需重启。模块整个编辑期间固定，正在显示的页面不会换代码。回退时用同样流程换回上一份模块。

`/setting/zvc/lcd_view.log` 中的 `UI module activated` 后依次是代码长度、CRC32、mtime 秒与纳秒。文件缺失或校验失败时，当前进程保留上一次有效模块。首次打开即失败则使用内置渲染器。CRC32 校验传输完整性，热传应使用自己构建的模块。

布局日志记录 `WID_BOX2`、`WID_ADJ_LBL` 和 `strength_label` 的资源 ID、外层 XY、标签 XY、宽高、样式、对齐、自动换行、换行模式、字体族、字号资源与原始行距。位置与尺寸是 IEEE 754 位型。首版使用 78×50 标签、局部 Y=8、0.80 标签缩放、原生行距参数 3。RGB 统一使用原生居中、样式及 Combo 的字体族和字号资源。面板是否完整显示两行、焦点移动时是否还有可见位移，需以机背显示为准。

## 模块接口

模块头为小端 `{ZVUI, ABI=1, code_bytes, crc32}`。A32 入口位于代码偏移 0。构建拒绝外部符号、ARM 重定位和静态可写段。宿主在编辑器打开前校验文件，匿名映射先 RW，校验通过后改为 RX，再执行 ARM 指令缓存刷新。View 32 关闭时先由当前渲染器恢复控件，之后才能替换映射。宿主保存校色草稿和模块会话状态，入口不得保留宿主表或视图参数的栈指针。交给原生控件的长期数据应放在宿主状态中，并在 `LCD_UI_RESTORE` 归还控件后释放。

本版可独立迭代 View 32 布局和控件绘制。左侧亮度图标的自绘原型仍独立存放，当前包未接入原厂 belt 图像资源解析器。沿用现有控件绘制时可以继续迭代这个模块。如果选择替换原厂资源解析路径，资源借用与退出后回收需另行验证。
