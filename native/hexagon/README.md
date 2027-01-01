# Hexagon frame generation for ARM64 Linux

By default the optional Vulkan layer uses the Tier 2 pipeline in [lsfg-hexagon v0.2.2](https://github.com/daniel-h-0/lsfg-hexagon/tree/v0.2.2). The game sends DMA-BUFs to a helper running as the Steam user outside the Steam runtime. The helper needs FastRPC access, Hexagon v73-compatible HVX, 8 MiB of total VTCM and 4 MiB free. The DSP releases its 4 MiB allocation after each call. No firmware or system service changes are required by the plugin.

Tier 1 uses Hexagon for motion and Adreno Vulkan for synthesis. Its isolated helper uses shared memory and a separate Vulkan device. The build pins lsfg-hexagon at 0191905bcd98a758ea073d731960850eda4ab1d1. The hybrid patch supports the Vulkan shader resources in lsfg-vk.dll. LSFG 3.1 also requires Lossless.dll. Keep the DLLs together. Switching modes requires a game restart. On drivers with cached, coherent DMA-BUF export, the helper reads the game layer's original frame slot and writes its output slots directly. A sealed memfd is the fallback. The helper submits the new original to Adreno while waiting for motion. It keeps the previous original in Vulkan image memory and reuses the pair at 3× and 4×. At 3× and 4× the worker copies the previous output during the next GPU dispatch. LSFG 3.1 also starts the next motion timestamp while that GPU dispatch is running. LSFG 4 reuses one motion estimate for all timestamps. GPU readback, device transfers and synthesis still take time. Compare the paired windows in runtime.log under the same game load.

Tier 2 at 2× can spend up to 5 ms waiting for the worker and the first FIFO image combined. A source interval of 13–35 ms, no recent image shortage and a mean worker time within 3 ms of the frame budget allow it to borrow from the 2 ms image wait. The runtime log counts submitted frames that used this extended wait. This does not measure the number that would have been lost under a different schedule.

For Tier 2 FIFO at 3× and 4×, later intermediate frames can retry an unavailable image using the unused part of the same 2 ms acquisition budget. The spare retry log reports successful submissions over attempts. When starting at these rates, the layer requests one additional image within the existing eight-image cap and the surface maximum. Preserve Swapchain Image Count disables the extra allocation.

At 2×, Tier 2 can retain one adjacent input after a missed deadline. It drops the stale result and processes that input immediately. A second consecutive miss cancels catch-up to bound latency. At 3× and 4×, the host copies each completed output while the DSP generates the next timestamp. These changes leave the model, output resolution and automatic power policy unchanged.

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

Auto-adjust multiplier is on by default. Every second, the layer checks how many requested intermediate frames it submitted over the last three complete one-second windows. Below 70% it drops one step, down to 2×. To move back up it needs at least ten seconds at 95% delivery or better in every window, plus 5% estimated time to spare at the next multiplier relative to the smoothed source interval. Repeated drops from the same multiplier delay retries by at least 10, 60, 120 and then 240 seconds. Ten stable seconds at that multiplier clear its history. Changing the target or switching modes clears all delays. Fixed mode keeps the selected multiplier even after reconnecting. Both modes skip late frames.

The compact NPU indicator shows source and submitted FPS for the selected game. It turns green only when a recent sample includes interpolated frames. A down arrow means the active multiplier is below the requested value. Submitted FPS can differ from the display refresh rate. The layer updates a per-game snapshot in `~/.cache/decky-hexagon/` about once per second. The panel ignores samples older than three seconds.

Flow Scale changes the motion estimation resolution while retaining full-size input and generated frames. At 75%, 1280×720 uses a 960×540 flow input. LSFG 3.1 requires at least 256 pixels on the shorter side. LSFG 4 fits flow within 768×432 (40% at 1080p) for the shared VTCM budget. Lower scales can introduce ghosting, and resampling costs time. Try 100% to compare with the original NPU behavior. Once the slider settles, a size change restarts only the NPU session. Original frames pass through while it prepares new parameters. Enabling NPU hides the GPU Model and Performance Mode controls and preserves both settings for GPU use.

The worker reads directly from a fenced, coherent Vulkan staging slot. Three original slots replace two slots and a private CPU copy. The presenter avoids both the previous original and the worker's input, even across repeated timeouts. DMA-BUF input and output copies remain. The runtime log reports mean readback time including synchronization and mean worker time including pixel transfers and DSP work. These stages can overlap.

A failed preflight check keeps the GPU path. If the DSP fails during play, the layer passes through original frames while retrying. See `~/.cache/decky-hexagon/probe.log` and `runtime.log`. The submitted frame rate measures Vulkan submissions, not physical display refresh.

## 攻氪 Fit 8 Elite / ArmadaOS 实验包

适用于原生 AArch64 Vulkan 和可访问 FastRPC 的 Steam 游戏进程。此实现参考 [DroidDeck 的 NpuHost](https://gitlab.com/droiddeck/DroidDeck/-/blob/76540591b31fb38a0e4e72c427e03aef95abef17/app/src/main/cpp/framegen/lsfg/lsfg_npu_host.cpp)，使用 [lsfg-hexagon v0.2.2](https://github.com/daniel-h-0/lsfg-hexagon/releases/tag/v0.2.2) 的 Tier 2。Linux Vulkan 层、探测工具和集成源码在本目录，原生部分采用 GPL-3.0-or-later。安装包的 source/lsfg-hexagon 包含引擎和 DSP 对应源码、构建脚本、许可及第三方声明。package.py 对 host 源码的修改在编译时应用。未包含 Lossless Scaling 的 DLL 或权重。

## 使用

1. 用 Decky 开发者模式从 ZIP 安装。按原插件流程安装 lsfg-vk，保留原 GPU 配置。Tier 2 默认使用 Lossless.dll。Tier 1 由 NPU 估算运动，Adreno GPU 合成画面。混合 3.1 需要同目录的 Lossless.dll 和 lsfg-vk.dll，混合 4 只需兼容的 lsfg-vk.dll。切换方式后重启游戏。可将合法持有的 DLL 绝对路径放进游戏启动环境变量 DECKY_FG_DLL，默认从 Steam 库读取。
2. 可以保留原有超分，请勿同时开启其他插帧功能。在插件 Configuration 选择已启用的游戏，展开 Workarounds，打开「使用 NPU 补帧（实验性）」并重启游戏。关闭开关重启即可恢复。每款游戏单独保存，默认关闭，Flatpak 不提供该选项。
3. 建议先试 1280×720、SDR、垂直同步，基础帧率限为刷新率的一半。启用 NPU 后可在游戏中切换倍率，关闭时只显示原帧，LSFG 3.1 支持 2×、3×、4×。默认开启「自动降倍率」，关闭后固定使用所选倍率。DSP 失败后透传原帧，按 1～16 秒退避重连，自动模式从 2× 恢复，固定模式恢复到所选倍率。每 200 毫秒检查一次游戏配置。首帧直接显示。之后缓存一张原帧的像素，按原帧 A、中间帧 A/B、原帧 B 的顺序提交。启用时会重复一次首帧，增加约一帧输入延迟。通常等待推理最多 3 毫秒，FIFO 每批申请图像的等待预算为 2 毫秒。Tier 2 的 3×、4× 后续插帧可利用剩余时间重试。Tier 1 的 2× 模式在原帧间隔 20～50 毫秒、近期有空闲图像且平均处理耗时不超过 35 毫秒时，可将图像等待预算借给补帧线程，两项合计仍最多 5 毫秒。Tier 2 在 2×、原帧间隔 13～35 毫秒、近期没有图像不足且平均处理耗时未超过原帧间隔 3 毫秒以上时也可共用这 5 毫秒。迟到或跨帧的结果直接跳过。创建交换链时读取 override_present_mode 和 preserve_swapchain_image_count。默认优先 FIFO 并尝试额外请求四张图像，Tier 2 以 3× 或 4× 启动时尝试额外请求五张，总数受八张和驱动上限限制。支持单交换链、普通 8 位 RGBA/BGRA、偶数尺寸 640×360 至 1920×1080、至少三张交换链图像及首个图形队列。未实现 HDR、独立帧调度或零拷贝。读回仍会占用提交线程，DSP 在后台运行，采用自动调频并允许休眠。paired window 每 120 次统计输入与提交帧率、DSP 忙碌次数和交换链图像不足次数。日志中的 last batch 表示最近一次提交的总帧数，不能直接代表屏幕刷新率。通过 lsfg-vk 2.1.0 的 MIT 公共接口 lsfg_api.h 为兼容的 MangoHud 提供提交计数。
4. Settings → Advanced → Show config file tab 可查看 Hexagon NPU probe 和 Hexagon NPU frames。也可查看 ~/.cache/decky-hexagon/{probe,runtime}.log。只有运行日志出现并持续增加的 presented … interpolated frames 才说明插帧在提交。请同时查看 Vela 自己的超分状态，并对比开关前后的帧时间。
5. 启动探测失败保留 GPU 配置。若游戏容器看不到运行库、交换链不兼容或启动后 DSP 失败，本次可能仅有原始帧，关闭开关并重启恢复 GPU。若检测到 Vela 补帧开启，则让 Vela 负责补帧。请勿为此关闭安全策略、修改设备权限或停止 Vela 服务。

## 自动降倍率

开关按游戏保存，可在运行中切换。自动模式从设定倍率开始，每秒统计一次，收满三个约 1 秒的窗口后，按最近三个窗口实际提交的补帧数除以应补帧数计算成功率，不含原帧。例如 3× 每张原帧应补两帧，只补出一帧时记为一半。低于 70% 降一级，最低 2×。切换倍率、重建会话或原帧间隔超过 200 毫秒时重新统计。

连续至少 10 秒每个窗口成功率均达到 95%，且预计升档后仍能留出 5% 的时间余量，才尝试升一级。依据平滑后的原帧间隔和完整补帧批次耗时估算，每多一张补帧按当前平均单张耗时计算。同一倍率连续降档后，再次尝试该倍率至少要等 10、60、120、240 秒，最长 240 秒。在该倍率稳定运行 10 秒后清除该档记录。手动切换倍率或自动模式会清除所有记录。固定模式跳过迟到帧，不能保证实际帧率达到所选倍数。

## NPU 光流缩放

游戏中可调节「光流缩放」。以 1280×720 为例，75% 使用 960×540 估算运动，原帧和补帧均保持 1280×720。引擎要求光流短边至少 256 像素，低于下限时会等比例调高。100% 对应旧版 NPU 的行为。插件沿用游戏配置中的比例，默认 80%。

停止拖动后，光流尺寸变化会触发 NPU 会话重建，期间只显示原帧。首次使用新尺寸需要准备参数。可在 `~/.cache/decky-hexagon/runtime.log` 查看 `image` 和 `flow` 的实际尺寸。调低比例会减少运动估算的计算量，也可能增加重影。缩放本身有开销，建议在同一场景比较帧率和 `DSP busy` 次数。Tier 1 优先通过 DMA-BUF 共享原帧和输出缓冲区。日志中 shared DMA-BUF 表示共享成功，memfd copy 表示使用兼容复制路径。LSFG 4 光流上限为 768×432，1080p 下高于 40% 时按 40% 计算。原 GPU 模型和性能模式设置保留。

后台线程直接读取已完成同步的 Vulkan 缓冲区，省去每张原帧的一次 CPU 整帧复制。三个原帧槽位中，上一张原帧和后台线程仍在读取的画面均受保护。超时后跳过尚未开始的补帧复制，跨帧时只更新运动历史。与 DMA-BUF 之间仍需传输像素。日志中 `avg readback` 为含同步等待的平均读回耗时，`avg worker` 包含输入输出复制和 DSP 处理，两者可能重叠。

## 共享限制

Steam Runtime 4 中，启动器以当前用户身份启动宿主机辅助进程，由它连接 FastRPC 并运行 DSP 会话。游戏在 /dev/dma_heap/system 分配共享画面缓冲区，通过私有 Unix 套接字把文件描述符传给辅助进程。游戏退出且连接关闭后辅助进程自动结束。启动探测通过只代表运行库可用，要确认实际插帧请查看运行日志。

Vela 仅负责超分，LSFG 仅负责插帧。启动前要求至少 8 MiB 总 VTCM 和 4 MiB 空闲。build_dsp.py 用 Zig 0.13.0 重新编译固定版本的 DSP 源码，让 LSFG 用 4 个 HVX 工作线程，按帧申请 4 MiB VTCM，每次调用结束后释放，历史数据保存在系统内存。不要替换成原版 DSP 文件，原版会持续占用 VTCM，实测可能造成 Vela 超时。

已在攻氪 Fit 8 Elite 的隔离 XWayland 环境用 vkcube 测试 CuNNy 360p → 720p 和 540p → 1080p。已在 ArmadaOS 上通过 Steam Runtime 4 测试《星刃》。Vela FSR（VELA_NPU=1）和通用超分（VELA_NPUSR=1）都允许搭配 LSFG。Vela 补帧开启或其他进程已占用 NPU 时不会主动开启 LSFG NPU。运行中发现额外 Vela 客户端时可能仅透传游戏帧。要恢复原有 GPU 路径，关闭开关并重启游戏。

## 构建

在仓库根目录使用 pnpm install --frozen-lockfile 和 pnpm run build。将 Zig 0.13.0 放入 PATH 或设置 ZIG，然后执行 python native/hexagon/package.py <独立缓存目录>。脚本使用 Git 和 Python 3.12，核对依赖版本和下载摘要，生成 out/Decky.LSFG-VK.Hexagon.zip。普通上游构建不会包含原生组件。
