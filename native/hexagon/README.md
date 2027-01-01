# Hexagon frame generation for ARM64 Linux

The optional Vulkan layer uses the Tier 2 pipeline in [lsfg-hexagon v0.2.2](https://github.com/daniel-h-0/lsfg-hexagon/tree/v0.2.2). The game sends DMA-BUFs to a helper running as the Steam user outside the Steam runtime. The helper needs FastRPC access, Hexagon v73-compatible HVX, 8 MiB of total VTCM and 4 MiB free. The DSP releases its 4 MiB allocation after each call. No firmware or system service changes are required by the plugin.

## Installation

Install the GitHub release ZIP for the bundled runtime. The release workflow appends the ARM64 helper, Vulkan layer, DSP library and corresponding sources to the Decky CLI output. A plain Decky CLI build skips this step. FastRPC and the game assets remain external.

## Local test build

Use Python 3.12, Git and Zig 0.13.0. Set `ZIG` to the compiler path if needed. From the repository root run

```sh
pnpm install --frozen-lockfile
pnpm run build
python3.12 native/hexagon/package.py /path/to/dedicated-cache
```

Install `out/Decky.LSFG-VK.Hexagon.zip` through Decky Developer mode. The native code is GPL-3.0-or-later. The archive includes the pinned engine sources, licenses and build scripts. Supply your own `Lossless.dll` in the Lossless Scaling Steam directory or set `DECKY_FG_DLL` to its absolute path. The plugin does not ship model weights.

## Runtime behavior

Enable the per-game switch and restart the game. Try 720p SDR at 2x first. The layer presents the first image immediately and then buffers one original frame to keep intermediate frames in order. This adds about one source frame of latency. Late results are discarded. The multiplier can be changed while playing. Turn the switch off and restart to return to the GPU backend.

The compact NPU indicator shows source and submitted FPS for the selected game. It turns green only when a recent sample includes interpolated frames. A down arrow means the active multiplier is below the requested value. Submitted FPS can differ from the display refresh rate. The layer updates a per-game snapshot in `~/.cache/decky-hexagon/` about once per second. The panel ignores samples older than three seconds.

A failed preflight check keeps the GPU path. If the DSP fails during play, the layer passes through original frames while retrying. See `~/.cache/decky-hexagon/probe.log` and `runtime.log`. The submitted frame rate measures Vulkan submissions, not physical display refresh.

## 攻氪 Fit 8 Elite / ArmadaOS 实验包

适用于原生 AArch64 Vulkan 和可访问 FastRPC 的 Steam 游戏进程。此实现参考 [DroidDeck 的 NpuHost](https://gitlab.com/droiddeck/DroidDeck/-/blob/76540591b31fb38a0e4e72c427e03aef95abef17/app/src/main/cpp/framegen/lsfg/lsfg_npu_host.cpp)，使用 [lsfg-hexagon v0.2.2](https://github.com/daniel-h-0/lsfg-hexagon/releases/tag/v0.2.2) 的 Tier 2。Linux Vulkan 层、探测工具和集成源码在本目录，原生部分采用 GPL-3.0-or-later。安装包的 source/lsfg-hexagon 包含引擎和 DSP 对应源码、构建脚本、许可及第三方声明。package.py 对 host 源码的修改在编译时应用。未包含 Lossless Scaling 的 DLL 或权重。

## 使用

1. 用 Decky 开发者模式从 ZIP 安装。按原插件流程安装 lsfg-vk，保留原 GPU 配置。NPU 还需要用户自己的兼容 LSFG 3.1 的 Lossless.dll。仅有 lsfg-vk.dll 无法通过探测。可将合法持有的 DLL 绝对路径放进游戏启动环境变量 DECKY_FG_DLL，默认从 Steam 库读取。
2. 可以保留原有超分，请勿同时开启其他插帧功能。在插件 Configuration 选择已启用的游戏，展开 Workarounds，打开「使用 NPU 补帧（实验性）」并重启游戏。关闭开关重启即可恢复。每款游戏单独保存，默认关闭，Flatpak 不提供该选项。
3. 建议先试 1280×720、SDR、垂直同步，基础帧率限为刷新率的一半。启用 NPU 后可在游戏中切换倍率，关闭时只显示原帧，LSFG 3.1 支持 2×、3×、4×。设置值是倍率上限，生成耗时持续超过预算（共享时约 33 毫秒，独占时 50 毫秒）或缺少交换链图像时逐级降低。稳定至少 60 帧且距上次调整至少 10 秒后，耗时有余量时尝试升一级。DSP 失败后透传原帧，按 1～16 秒退避重连，从 2× 恢复。每 200 毫秒检查一次游戏配置。首帧直接显示。之后缓存一张原帧的像素，按原帧 A、中间帧 A/B、原帧 B 的顺序提交。启用时会重复一次首帧，增加约一帧输入延迟。对将要完成的推理最多额外等待 3 毫秒，FIFO 每批至多为第一张插帧申请 2 毫秒的图像等待时间。迟到或跨帧的结果直接跳过。创建交换链时读取 override_present_mode 和 preserve_swapchain_image_count。默认优先 FIFO 并尝试多请求最多四张图像。支持单交换链、普通 8 位 RGBA/BGRA、偶数尺寸 640×360 至 1920×1080、至少三张交换链图像及首个图形队列。未实现 HDR、LSFG 4、独立帧调度或零拷贝。读回仍会占用提交线程，DSP 在后台运行，采用自动调频并允许休眠。paired window 每 120 次统计输入与提交帧率、DSP 忙碌次数和交换链图像不足次数。日志中的 last batch 表示最近一次提交的总帧数，不能直接代表屏幕刷新率。通过 lsfg-vk 2.1.0 的 MIT 公共接口 lsfg_api.h 为兼容的 MangoHud 提供提交计数。
4. Settings → Advanced → Show config file tab 可查看 Hexagon NPU probe 和 Hexagon NPU frames。也可查看 ~/.cache/decky-hexagon/{probe,runtime}.log。只有运行日志出现并持续增加的 presented … interpolated frames 才说明插帧在提交。请同时查看 Vela 自己的超分状态，并对比开关前后的帧时间。
5. 启动探测失败保留 GPU 配置。若游戏容器看不到运行库、交换链不兼容或启动后 DSP 失败，本次可能仅有原始帧，关闭开关并重启恢复 GPU。若检测到 Vela 补帧开启，则让 Vela 负责补帧。请勿为此关闭安全策略、修改设备权限或停止 Vela 服务。

## 共享限制

Steam Runtime 4 中，启动器以当前用户身份启动宿主机辅助进程，由它连接 FastRPC 并运行 DSP 会话。游戏在 /dev/dma_heap/system 分配共享画面缓冲区，通过私有 Unix 套接字把文件描述符传给辅助进程。游戏退出且连接关闭后辅助进程自动结束。启动探测通过只代表运行库可用，要确认实际插帧请查看运行日志。

Vela 仅负责超分，LSFG 仅负责插帧。启动前要求至少 8 MiB 总 VTCM 和 4 MiB 空闲。build_dsp.py 用 Zig 0.13.0 重新编译固定版本的 DSP 源码，让 LSFG 用 4 个 HVX 工作线程，按帧申请 4 MiB VTCM，每次调用结束后释放，历史数据保存在系统内存。不要替换成原版 DSP 文件，原版会持续占用 VTCM，实测可能造成 Vela 超时。

已在攻氪 Fit 8 Elite 的隔离 XWayland 环境用 vkcube 测试 CuNNy 360p → 720p 和 540p → 1080p。已在 ArmadaOS 上通过 Steam Runtime 4 测试《星刃》。Vela FSR（VELA_NPU=1）和通用超分（VELA_NPUSR=1）都允许搭配 LSFG。Vela 补帧开启或其他进程已占用 NPU 时不会主动开启 LSFG NPU。运行中发现额外 Vela 客户端时可能仅透传游戏帧。要恢复原有 GPU 路径，关闭开关并重启游戏。

## 构建

在仓库根目录使用 pnpm install --frozen-lockfile 和 pnpm run build。将 Zig 0.13.0 放入 PATH 或设置 ZIG，然后执行 python native/hexagon/package.py <独立缓存目录>。脚本使用 Git 和 Python 3.12，核对依赖版本和下载摘要，生成 out/Decky.LSFG-VK.Hexagon.zip。普通上游构建不会包含原生组件。
