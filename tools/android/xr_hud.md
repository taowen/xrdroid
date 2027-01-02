# OpenXR 模拟输入与 YouTube VR 回归

## 选择调试入口

* 2D 窗口用 `pico-cli interact query --device $env:ANDROID_SERIAL --package com.xrdroid.venture --compact --format json`。每次切换窗口都重新查询节点。启动 360° 视频，点击「在沉浸式模式下观看」。
* 沉浸界面由 Impress 处理射线。在 Android ARM64 包中，`VENTURE_DEBUG_INPUT` 随 OpenXR 层编译，默认关闭。调试机需要 ADB 权限，不需要第二个 APK。
* `xr_input` 适合直接操纵当前游戏。`xr_hud` 针对 YouTube VR 增加前台、进程、会话和截图检查。两者共用一个命令文件，同一时间只运行一个工具。

## 手动检查

```powershell
adb devices -l
$env:ANDROID_SERIAL = "192.168.1.108:5555" # 换成实际序列号
python -m tools.android.xr_input on
try {
    python -m tools.android.xr_input list
    python -m tools.android.xr_input head --pitch -24 --yaw 0
    python -m tools.android.xr_input hover --x .19 --y -.65 --ms 8000 --nowait
    pico-cli capture screenshot --device $env:ANDROID_SERIAL --out build/hover.png
    python -m tools.android.xr_input layers
} finally {
    python -m tools.android.xr_input off
}
```

在 `on` 与 `off` 之间可单独使用以下命令。

* `head --reset` 清除观察角偏移。偏移以度为单位，作用于投影视图。独立 QUAD 由合成器定位，观察角偏移无法替代系统重定位。
* `click --x .19 --y -.65 --hover-ms 250 --click-ms 150 --hold-ms 1200` 会先悬停，再按下和释放。保持姿态的时间至少覆盖悬停、按键和额外 200 ms。默认配对 aim/grip 和 select/select_strength，可用 `--no-grip`、`--aim-action`、`--click-action`、`--also` 调整。
* `send ACTION --hand right --x 1 --ms 250` 注入已列出的按钮、标量或摇杆。姿态动作加 `--controller` 可从头显构造虚拟手柄。模拟动作无法验证真实手部关节、眼动传感器或权限。

## 会话与诊断

工具从 `questlayer.log` 核对进程与会话，通过 `debug.xrdroid.input` 选择会话。命令以临时文件写入后原子改名，XR 层在 `xrSyncActions` 边界读取。按键保持期间重复查询返回同一帧状态，释放后在姿态仍有效时返回零值。关闭调试会清除模拟状态。重启应用后重新运行 `on`。

命令被消费只说明 XR 层已读文件。检查 `DEBUG input simulated` 确认应用读取动作，再检查截图和播放日志判断结果。若超时，检查当前前台、亮屏和动作列表。用 `layers` 检查提交给 PICO 的图层、空间、矩形、位置和扩展链。灰色房间中仍有 QUAD 时，还要核对启动朝向和画面方向。

在仓库根目录运行。需要 ADB、pico-cli 和 Python。截图比对另需 opencv-python。
先在头显中进入 YouTube VR 的 Impress 沉浸播放器，确认显示已亮。保持头显稳定。
以下角度只适用于一次现场标定。移动头显、重置视角或换视频后应重新标定。

## 首次标定

先悬停展开控制条，再悬停要检查的按钮。工具默认不点击。

```powershell
$env:ANDROID_SERIAL = "192.168.1.108:5555"
python -m tools.android.xr_hud --via -0.13 -0.63 --aim -0.05 -0.67 --out build/yt-reference
```

检查 hover.png，确认高亮和提示文字。默认头显俯仰为 -24 度，可用 --pitch 修改。
射线角度单位为弧度，增大 x 向左，增大 y 向上。--via 可以省略。
若控制条没出现，先检查播放状态、视角和当前会话。不要连续点击空白区域。

## 比对后点击

按 800 × 450 预览图选取包含高亮按钮的矩形，坐标从左上角算起，依次为 x、y、宽、高。
尽量避开视频背景、播放进度和时钟。每次使用新的输出目录。

```powershell
python -m tools.android.xr_hud --via -0.13 -0.63 --aim -0.05 -0.67 --press-if build/yt-reference/hover.png --roi 501 333 18 18 --out build/yt-close-01
```

归一化相关系数低于 0.92、会话变化或悬停超过 8 秒时，停止点击。固定区域的图像匹配不能识别按钮语义，截图和按下之间头显仍可能移动。结束时关闭本次会话的调试输入。

* 关闭视频时检查 after.png 是否出现可用首页。仅有 QUAD 提交记录或按键送达都不足以通过。
* 测试「在面板中观看」时单独标定右端按钮。用 `--expect-panel` 检查宿主切回 StubActivity2D。正在播放的视频可用 `--expect-playing` 同时要求本次切换后主播放器报告播放中。它依赖当前版本的 YouTube 日志，网络缓冲或日志格式改变时需结合画面确认。
* 从面板再次进入沉浸模式，关闭视频，复位视角后重新选择首页上的视频。检查手柄悬停高亮和实际点开的内容是否一致。测试暂停状态时，在切换前先手动暂停，确认没有自动恢复。
* result.json 记录会话、耗时、匹配结果和是否发出按键。before.txt 和可用时的 after.txt 记录相邻帧的合成层。截图可能含个人内容，保留在本地。

无需头显的脚本回归可运行 `python -m unittest discover -s tests -p xr_hud_test.py -v`。

## 实现边界

YouTube VR 的 Impress 首页使用 LOCAL 空间。PICO 保留的原点可能与应用启动时的朝向相差很大。兼容层只对该应用及引擎在每个 XR 会话首次创建 LOCAL 时采样一次头显位置和水平朝向。后续姿态相对这一起点计算。若定位尚不可用则保留运行时原点。

切换 2D 和 VR 窗口前，GuestQuirks 检查媒体音轨。若原来有音乐或视频音轨，切换 1.8 秒后宿主仍有效且音轨已停，才发送一次播放键。PICO 的系统背景音轨使用 UNKNOWN 类型，不计入判断。音轨列表和媒体键属于系统，测试时请避免同时运行其他播放器。
