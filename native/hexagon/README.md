# Hexagon frame generation for ARM64 Linux

For LSFG 3.1 adaptive targets, Tier 2 checks a 4× request against the median of the last three input intervals. If 3× normally covers the target and the estimated 4× work exceeds that interval plus 3 ms, the worker generates two intermediate frames instead of three. Sustained low input rates can still use 4×. Fixed multipliers and Tier 1 are unchanged.

LSFG 3.1 defaults to automatic scheduling. Under **Advanced · 3.1 backend** you can pin either Tier 1 or Tier 2 per game. Changing this setting or the model requires a game restart. Existing explicit Tier 1 profiles stay pinned. Profiles without a backend marker use Auto. LSFG 4 stays on Tier 1.

Auto starts with Tier 2. Both tiers build from [lsfg-hexagon 0191905](https://github.com/daniel-h-0/lsfg-hexagon/tree/0191905bcd98a758ea073d731960850eda4ab1d1) with separate Linux integration patches. The game sends DMA-BUFs to a helper running as the Steam user outside the Steam runtime. The helper needs FastRPC access, Hexagon v73-compatible HVX, 8 MiB of total VTCM and 4 MiB free. The probe reads free VTCM and the HVX worker count (up to six). Both tiers can use an 8 MiB resident layout when available. Shared mode uses 4 MiB and releases it after each call. No firmware or system service changes are required by the plugin.

Tier 1 uses Hexagon for motion and Adreno Vulkan for synthesis. Its isolated helper uses shared memory and a separate Vulkan device. The hybrid patch supports the Vulkan shader resources in lsfg-vk.dll. LSFG 3.1 also requires Lossless.dll. Keep the DLLs together. Switching modes requires a game restart. On drivers with cached, coherent DMA-BUF export, the helper reads the game layer's original frame slot and writes its output slots directly. A sealed memfd is the fallback. On the CPU preprocessing path the helper submits the new original to Adreno while waiting for motion. It keeps the previous original in Vulkan image memory and reuses the pair at 3× and 4×. At 3× and 4× the worker copies the previous output during the next GPU dispatch. LSFG 3.1 also starts the next motion timestamp while that GPU dispatch is running. LSFG 4 reuses one motion estimate for all timestamps. GPU readback, device transfers and synthesis still take time. Compare the paired windows in runtime.log under the same game load.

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

Install `out/Decky.LSFG-VK.Hexagon.zip` through Decky Developer mode. The native code is GPL-3.0-or-later. The archive includes the pinned engine sources, licenses and build scripts. Supply your own `Lossless.dll` in the Lossless Scaling Steam directory or set `DECKY_FG_DLL` to its absolute path. The plugin does not ship Lossless Scaling model weights. See [credits and licenses](CREDITS.md) for the upstream sources and third-party notices.

## Adaptive 60, 90 and 120 FPS

After enabling Hexagon and restarting the game, select **Output mode → Adaptive 60 FPS**, **Adaptive 90 FPS** or **Adaptive 120 FPS**. Check that **Enable adaptive frame generation** is on. The choice applies to Tier 2 and both Tier 1 models. You can switch targets while playing. **Multiplier** restores the usual multiplier controls. The adaptive switch shares their OFF setting and enabling it from OFF sets the fallback multiplier to 2×.

The layer smooths source and loop intervals independently and carries fractional frames between requests. At 40 FPS with a 60 FPS target, it asks for one intermediate frame every other pair. At 30 FPS with a 120 FPS target, it asks for three per pair. The automatic load policy can lower the 4× ceiling. Only requested frames count towards delivery. Misses never build up a backlog. The target describes average submissions and cannot guarantee even display intervals or limit the original frame rate.

At or above the target (within 0.25%), the layer requests no extra frames. After a second there, it skips readback and worker submissions until interpolation is needed again. A pause over 200 ms clears the timing history. The live panel shows the selected target separately from measured source and submitted FPS.

## Automatic Tier selection

LSFG 3.1 Auto uses the [DroidDeck DSP cost model](https://gitlab.com/droiddeck/DroidDeck/-/blob/ce80e2cd3bc067e955816a38a0dd43b0438bd061/app/src/main/cpp/framegen/lsfg/lsfg_npu_host.cpp#L1249). The first call includes motion estimation at the actual flow resolution. Additional timestamps have their own cost and minimum duration. The Linux engine reports the HVX thread count. It does not rotate frames or run HUD hold on the DSP. Auto uses the shorter of the measured source interval and the time allowed by the effective output target for the mean requested batch.

Under sustained demand, an estimate above 80% of the budget or repeated worker timeouts moves work to Tier 1. Recovery requires at least 10 stable seconds below 75% and at least a 10% reduction in estimated utilization from the failed window. Normal cooldowns are 5, 10, 20 and 30 seconds. Two recoveries lasting less than 15 seconds each, or a DSP batch failure, suspend further attempts until a target or mode change, OFF or a new swapchain. Manual backend selection is unchanged.

Mapping errors bypass the load comparison. After a DMA-BUF map refusal, Auto waits 30, 60 or 90 seconds. A fourth refusal suspends recovery until OFF or a new swapchain. Consecutive mapping timeouts add a minimum wait of 30, 60, 90 and then 120 seconds starting at the second timeout. A generated Tier 2 result clears the timeout streak. Tier 2 still brackets CPU access with DMA_BUF_IOCTL_SYNC and discards batches on sync failure.

The Tier 1 helper waits on a reusable fence for each synthesis and readback. The presentation thread gives a non-adjacent job up to 0.5 ms to finish before skipping that exchange. Adjacent jobs still get 3 ms and can borrow up to 2 ms from FIFO acquisition. The paired window log reports the average and maximum wall time spent in the exchange call. This excludes the input fence and does not measure input-to-display latency.

Idle helper processes use pidfd where available to wake on client activity or process exit. Swapchain release time is logged on normal teardown.

## Tier 1 image pyramid

At full flow resolution LSFG 3.1 uses CPU NEON. For scaled flow the helper reads SPIR-V resource 304 from the user's Lossless.dll. LSFG 4 uses a linear Vulkan blit for the first level, then runs resource 101 from lsfg-vk.dll in groups of three levels. This supports the Vulkan DLL layout without requiring a DXBC translator. The helper never executes DLL code or writes shader modules to disk.

The optional pipeline checks the resource version, image capabilities and DSP layout. Unsupported resources or initialization failures keep the CPU pyramid. The generator and model DLL requirements still apply. Set `DECKY_FG_CPU_PYRAMID=1` before launching to compare. Look for `GPU pyramid` or `CPU NEON` in runtime.log. A shared 4 MiB Tier 1 session retries a failed VTCM acquisition once for up to 2 ms after the initial 5 ms wait, before any work on the frame.

To test both history slots and fallback on an ARM64 Adreno device, compile the following with the same Tier 1 host revision and Vulkan headers as the package. Run the binary there with `DECKY_FG_DLL` pointing to Lossless.dll and `DECKY_FG_VK_DLL` to lsfg-vk.dll. The test uses a mock DSP endpoint. It compares 90 frames per LSFG 4 flow size against NEON, checks that no DXBC resource 401 is requested, and covers missing resources, unexpected shader fingerprints and forced CPU preprocessing for both versions.

```sh
zig cc -target aarch64-linux-gnu.2.31 -O2 -std=gnu11 -ffunction-sections -Wl,--gc-sections \
  -I "$VULKAN_HEADERS/include" -I "$HOST" tests/hexagon_pyramid.c \
  "$HOST/lsfg_npu_params_model.c" "$HOST/lsfg_npu_params_spv.c" -ldl -lm -o check-pyramid
```

## Flow scale and timing

Adaptive flow starts a fresh measurement window after a gap over 100 ms and waits at least five seconds before changing scale. The NPU counts submitted frames when judging throughput. Worker timeouts still count. If a quality increase fails within 20 seconds, the next attempt waits a minute.

Both Hexagon paths check one-second averages for native speed despite small timing fluctuations. A sustained drop or a large frame-time spike wakes the pipeline. A clean 27–30 FPS stream targeting 60 no longer loses flow resolution solely because the menu ran at 60. Worker misses still count. Backend changes schedule the first connection attempt after 50 ms. Worker startup can take longer.

## Diagnostics

The Tier 1 helper requests robust image access and disables compression on its own textures when supported. It leaves the game device and swapchain compression settings unchanged. Readback uses an independent command buffer. A queue change drains earlier uploads before submission. The input fence measurement includes outstanding render and transfer work.

面板的原帧耗时和 1% Low 来自最近最多 240 次游戏呈现完成间隔，包含后端切换和同步等待，不计插入帧。超过 1 秒的间隔重置统计。至少 100 个间隔后，按最慢 1% 的平均间隔换算帧率。它反映游戏提交节奏，无法测量屏幕实际显示间隔或输入延迟。日志中的 mean_us、worst_us 以微秒计，low_x10 除以 10 得到 FPS。

NPU upscaling and frame generation can compete for compute time. With Vela NPU upscaling active, we observed repeated Tier 2 timeouts in Stellar Blade. Auto settled on Tier 1. To investigate similar drops, compare the same scene with upscaling disabled and check the delivery and DSP busy counters in the runtime log.

## DSP resource sharing

The layer selects shared mode when Vela upscaling is requested or an active client is detected. To reserve space for another upscaler, set `DECKY_FG_SHARED=1` before launch. An upscaler detected during play triggers a session restart. Shared mode stays in effect until OFF or a new swapchain. A failed dedicated startup retries in shared mode. LSFG 4 can request the matrix unit only in dedicated mode and only if the upstream DSP checks pass. Other devices use HVX. Set `DECKY_FG_NO_HMX=1` to disable the request.

If LSFG 4 fails preflight or cannot initialize after the shared memory retries, Tier 1 can try LSFG 3.1 when both DLLs are available. The panel shows the running model. The saved profile stays unchanged.

## Runtime behavior

Enable the per-game switch and restart the game. Try 720p SDR at 2x first. The layer presents the first image immediately and then buffers one original frame to keep intermediate frames in order. This adds about one source frame of latency. Late results are discarded. The multiplier can be changed while playing. Turn the switch off and restart to return to the GPU backend.

Auto-adjust multiplier is on by default. Every second, the layer checks how many requested intermediate frames it submitted over the last three complete one-second windows. Below 70% it drops one step, down to 2×. To move back up it needs at least ten seconds at 95% delivery or better in every window, plus 5% estimated time to spare at the next multiplier relative to the smoothed source interval. Repeated drops from the same multiplier delay retries by at least 10, 60, 120 and then 240 seconds. Ten stable seconds at that multiplier clear its history. Changing the target resets multiplier delays. Backend cooldowns survive changes of target. Fixed mode keeps the selected multiplier even after reconnecting. Both modes skip late frames.

The compact NPU indicator shows source and submitted FPS for the selected game. It turns green only when a recent sample includes interpolated frames. A down arrow means the active multiplier is below the requested value. Submitted FPS can differ from the display refresh rate. The layer updates a per-game snapshot in `~/.cache/decky-hexagon/` about once per second. The panel ignores samples older than three seconds.

Flow Scale changes the motion estimation resolution while retaining full-size input and generated frames. At 75%, 1280×720 uses a 960×540 flow input. LSFG 3.1 requires at least 256 pixels on the shorter side. Both models use the upstream capacity planner for the requested shape, VTCM budget and worker count. For example, on a six-worker device at 1080p, LSFG 4 can fit 1280×720 with 8 MiB or 768×432 with 4 MiB. The panel shows the applied width ratio rounded to the nearest percent. Lower scales can introduce ghosting, and resampling costs time. Try 100% to compare with the original NPU behavior. Once the slider settles, a size change restarts only the NPU session. Original frames pass through while it prepares new parameters. Enabling NPU hides the GPU Model and Performance Mode controls and preserves both settings for GPU use.

The worker reads directly from a fenced, coherent Vulkan staging slot. Three original slots replace two slots and a private CPU copy. The presenter avoids both the previous original and the worker's input, even across repeated timeouts. A separate command buffer and fence allow submission of the original without a CPU wait for the last intermediate upload. Both fences retire before staging reuse. Tier 2 still converts the input and output pixels for the DSP. Adaptive rate reduction requires at least 24 requests across three windows. The runtime log reports mean readback time including synchronization and mean worker time including pixel transfers and DSP work. These stages can overlap.

A failed preflight check keeps the GPU path. If the DSP fails during play, the layer passes through original frames while retrying. See `~/.cache/decky-hexagon/probe.log` and `runtime.log`. The submitted frame rate measures Vulkan submissions, not physical display refresh.

## 攻氪 Fit 8 Elite / ArmadaOS 实验包

适用于原生 AArch64 Vulkan 和可访问 FastRPC 的 Steam 游戏进程。此实现参考 [DroidDeck 的 NpuHost](https://gitlab.com/droiddeck/DroidDeck/-/blob/76540591b31fb38a0e4e72c427e03aef95abef17/app/src/main/cpp/framegen/lsfg/lsfg_npu_host.cpp)，Tier 1 和 Tier 2 均基于 [lsfg-hexagon 0191905](https://github.com/daniel-h-0/lsfg-hexagon/tree/0191905bcd98a758ea073d731960850eda4ab1d1) 构建，分别应用 Linux 适配补丁。Linux Vulkan 层、探测工具和集成源码在本目录，原生部分采用 GPL-3.0-or-later。安装包的 source/lsfg-hexagon 包含引擎和 DSP 对应源码、构建脚本、许可及第三方声明。package.py 对 host 源码的修改在编译时应用。未包含 Lossless Scaling 的 DLL 或权重。上游代码、设计参考和第三方许可详见[来源与致谢](CREDITS.md)。

## 使用

1. 用 Decky 开发者模式从 ZIP 安装。按原插件流程安装 lsfg-vk，保留原 GPU 配置。Tier 2 默认使用 Lossless.dll。Tier 1 由 NPU 估算运动，Adreno GPU 合成画面。混合 3.1 需要同目录的 Lossless.dll 和 lsfg-vk.dll，混合 4 只需兼容的 lsfg-vk.dll。切换方式后重启游戏。可将合法持有的 DLL 绝对路径放进游戏启动环境变量 DECKY_FG_DLL，默认从 Steam 库读取。
2. NPU 超分与补帧可能争用计算资源，自动模式下可能降至 Tier 1。请勿同时开启其他插帧功能。在插件 Configuration 选择已启用的游戏，展开 Workarounds，打开「使用 NPU 补帧（实验性）」并重启游戏。关闭开关重启即可恢复。每款游戏单独保存，默认关闭，Flatpak 不提供该选项。
3. 建议先试 1280×720、SDR、垂直同步，基础帧率限为刷新率的一半。启用 NPU 后可在游戏中切换倍率，关闭时只显示原帧，LSFG 3.1 支持 2×、3×、4×。默认开启「自动降倍率」，关闭后固定使用所选倍率。DSP 失败后透传原帧，按 1～16 秒退避重连，自动模式从 2× 恢复，固定模式恢复到所选倍率。每 200 毫秒检查一次游戏配置。首帧直接显示。之后缓存一张原帧的像素，按原帧 A、中间帧 A/B、原帧 B 的顺序提交。启用时会重复一次首帧，增加约一帧输入延迟。通常等待推理最多 3 毫秒，FIFO 每批申请图像的等待预算为 2 毫秒。Tier 2 的 3×、4× 后续插帧可利用剩余时间重试。Tier 1 的 2× 模式在原帧间隔 20～50 毫秒、近期有空闲图像且平均处理耗时不超过 35 毫秒时，可将图像等待预算借给补帧线程，两项合计仍最多 5 毫秒。Tier 2 在 2×、原帧间隔 13～35 毫秒、近期没有图像不足且平均处理耗时未超过原帧间隔 3 毫秒以上时也可共用这 5 毫秒。迟到或跨帧的结果直接跳过。创建交换链时读取 override_present_mode 和 preserve_swapchain_image_count。默认优先 FIFO 并尝试额外请求四张图像，Tier 2 以 3× 或 4× 启动时尝试额外请求五张，总数受八张和驱动上限限制。支持单交换链、普通 8 位 RGBA/BGRA、偶数尺寸 640×360 至 1920×1080、至少三张交换链图像及首个图形队列。未实现 HDR 或全程零拷贝。读回仍会占用提交线程，DSP 在后台运行，采用自动调频并允许休眠。paired window 每 120 次统计输入与提交帧率、DSP 忙碌次数和交换链图像不足次数。日志中的 last batch 表示最近一次提交的总帧数，不能直接代表屏幕刷新率。通过 lsfg-vk 2.1.0 的 MIT 公共接口 lsfg_api.h 为兼容的 MangoHud 提供提交计数。
4. Settings → Advanced → Show config file tab 可查看 Hexagon NPU probe 和 Hexagon NPU frames。也可查看 ~/.cache/decky-hexagon/{probe,runtime}.log。只有运行日志出现并持续增加的 presented … interpolated frames 才说明插帧在提交。请同时查看 Vela 自己的超分状态，并对比开关前后的帧时间。
5. 启动探测失败保留 GPU 配置。若游戏容器看不到运行库、交换链不兼容或启动后 DSP 失败，本次可能仅有原始帧，关闭开关并重启恢复 GPU。若检测到 Vela 补帧开启，则让 Vela 负责补帧。请勿为此关闭安全策略、修改设备权限或停止 Vela 服务。

## 自适应 60 / 90 / 120 FPS

启用 NPU 并重启游戏后，在「输出模式」中选择「自适应 60 FPS」、「自适应 90 FPS」或「自适应 120 FPS」，确认「开启自适应补帧」已打开。Tier 2、Tier 1 LSFG 3.1 和 LSFG 4 都支持。每款游戏单独保存，游戏中可以直接切换目标。选回「按倍率补帧」即可恢复倍率控制。自适应开关与倍率滑块共用 OFF 状态，从 OFF 打开时将备用倍率设为 2×。

插件根据平滑后的循环间隔估算所需补帧数，小数部分留到下一次。例如原生 40 帧补到 60 帧时，每两组原帧补一张。原生 30 帧补到 120 帧时，每组补三张。最高 4×，负载过高会自动降低上限，主动不补的帧不计入失败。原帧率达到目标（容差 0.25%）后停止请求补帧，持续 1 秒后跳过读回和后台计算，需要补帧时自动恢复。原帧间隔超过 200 毫秒时清空计时历史。

自适应模式分别平滑原帧间隔和提交循环间隔，累计 12 次采样后按刷新率调整每组补帧上限。优先每秒查询 Vulkan 交换链刷新周期。驱动不支持时优先读取 Gamescope 环境下的 Steam 显示日志，再回退到启动脚本通过 xrandr 读取的首个活动模式，可用 DECKY_FG_REFRESH_HZ 指定备用值。检测不到刷新率时保留所选目标。选择 120 FPS、检测到 90 Hz 时，补帧目标为 90 FPS。状态栏显示的是提交帧率，不能据此确认屏幕实际显示的帧数。

在自适应模式下以游戏配置的光流比例为上限。连续约 3 秒原帧率过低、明显下降或工作线程持续超时，才会尝试调低运动估算分辨率。每次最多降低 10 个百分点，累计最多 20 个百分点，不主动降到 50% 以下。稳定约 12 秒后逐步恢复。切换尺寸需重新建立运动历史，可能短暂掉帧。固定倍率不参与，磁盘配置不变。

以自适应模式启动且覆盖为 FIFO 时，插件优先尝试 VK_EXT_present_timing 的相对目标时间。要求设备和显示表面支持，并取得有效的交换链时间域。先观察约一秒，提交速度达到目标的 80% 且有补帧时才试用。试用 0.6 秒后及后续每秒检查，低于基线的 85% 就回退，避免合成器重复等待。游戏或 MangoHud 接管计时后插件让出控制权。VKD3D_DISABLE_EXTENSION 禁用该扩展时跳过申请。也支持 VK_GOOGLE_display_timing。状态面板显示实际使用的计时接口和光流比例。提交帧率不代表实际显示帧率。其他情况保留原呈现方式，必要时每批最多请求 2 毫秒软件等待。没有单独线程并发提交 Vulkan 队列。

两种 3.1 后端共用「NPU 模型 → LSFG 3.1」。在「高级 · 3.1 计算方式」里选择自动调度或锁定 Tier 1、Tier 2。旧版默认配置使用自动调度，旧版显式指定的 Tier 1 保留。LSFG 4 仍使用 Tier 1。模型和计算方式在游戏启动时读取。自动调度适用于自适应目标和按倍率补帧，固定倍率不会被调度器更改。

3.1 自动模式优先使用 Tier 2。每约 0.6 秒根据画面和光流尺寸、HVX 线程数和请求的补帧数估算 DSP 开销。取原帧间隔和输出目标允许的时间中较短者作为预算。预计开销超过预算的 80% 或工作线程频繁超时时切到 Tier 1。恢复需连续稳定 10 秒低于 75%，且预计负载比降级时下降至少 10%。普通冷却为 5、10、20、30 秒。连续两次恢复后均在 15 秒内退回，或发生 DSP 任务故障时，暂停恢复直到切换目标、关闭补帧或重建交换链。映射被拒绝后依次等待 30、60、90 秒，第四次暂停到关闭补帧或重建交换链。连续映射超时从第二次起至少等待 30、60、90、120 秒。手动锁定后端不受自动调度影响。

状态栏分别显示目标和实测的「原帧率 → 提交帧率」。目标控制补帧数量和呈现节奏，不会限制游戏原帧率。实际提交帧率和显示间隔受负载、交换链和屏幕刷新率影响。建议在 120 Hz 屏幕上使用 120 FPS 目标，原帧率低于 30 FPS 时即使补满 4× 也达不到 120 FPS。

## 自动降倍率

开关按游戏保存，可在运行中切换。自动模式从设定倍率开始，每秒统计一次，收满三个约 1 秒的窗口后，按最近三个窗口实际提交的补帧数除以应补帧数计算成功率，不含原帧。例如 3× 每张原帧应补两帧，只补出一帧时记为一半。低于 70% 降一级，最低 2×。切换倍率、重建会话或原帧间隔超过 200 毫秒时重新统计。

连续至少 10 秒每个窗口成功率均达到 95%，且预计升档后仍能留出 5% 的时间余量，才尝试升一级。依据平滑后的原帧间隔和完整补帧批次耗时估算，每多一张补帧按当前平均单张耗时计算。同一倍率连续降档后，再次尝试该倍率至少要等 10、60、120、240 秒，最长 240 秒。在该倍率稳定运行 10 秒后清除该档记录。手动切换倍率或自动模式会清除所有记录。固定模式跳过迟到帧，不能保证实际帧率达到所选倍数。

## NPU 光流缩放

游戏中可调节「光流缩放」。以 1280×720 为例，75% 使用 960×540 估算运动，原帧和补帧均保持 1280×720。引擎要求光流短边至少 256 像素，低于下限时会等比例调高。100% 对应旧版 NPU 的行为。插件沿用游戏配置中的比例，默认 80%。

停止拖动后，光流尺寸变化会触发 NPU 会话重建，期间只显示原帧。首次使用新尺寸需要准备参数。可在 `~/.cache/decky-hexagon/runtime.log` 查看 `image` 和 `flow` 的实际尺寸。调低比例会减少运动估算的计算量，也可能增加重影。缩放本身有开销，建议在同一场景比较帧率和 `DSP busy` 次数。Tier 1 优先通过 DMA-BUF 共享原帧和输出缓冲区。日志中 shared DMA-BUF 表示共享成功，memfd copy 表示使用兼容复制路径。两种模型均按可用 VTCM、HVX 线程数和画面宽高比计算光流上限，状态栏显示实际生效的宽度比例（四舍五入）。原 GPU 模型和性能模式设置保留。

后台线程直接读取已完成同步的 Vulkan 缓冲区，省去每张原帧的一次 CPU 整帧复制。三个原帧槽位中，上一张原帧和后台线程仍在读取的画面均受保护。超时后跳过尚未开始的补帧复制，跨帧时只更新运动历史。与 DMA-BUF 之间仍需传输像素。日志中 `avg readback` 为含同步等待的平均读回耗时，`avg worker` 包含输入输出复制和 DSP 处理，两者可能重叠。

## Tier 1 图像预处理

LSFG 3.1 在光流尺寸和原图相同时使用 CPU NEON，缩放时优先从用户的 Lossless.dll 读取资源 304。LSFG 4 用 Vulkan 线性缩放生成首层，再用 lsfg-vk.dll 的资源 101 逐组下采样。无需正式版的 DXBC 资源 401 或额外的转换器。金字塔资源版本不匹配或 GPU 预处理初始化失败时自动使用 CPU，模型和最终合成所需的 DLL 仍须可用。可设置 `DECKY_FG_CPU_PYRAMID=1` 强制使用 CPU，并在 runtime.log 查看实际路径。Tier 1 共享模式申请 VTCM 失败后最多再等 2 毫秒重试一次。

## 共享限制

Steam Runtime 4 中，启动器以当前用户身份启动宿主机辅助进程，由它连接 FastRPC 并运行 DSP 会话。游戏在 /dev/dma_heap/system 分配共享画面缓冲区，通过私有 Unix 套接字把文件描述符传给辅助进程。游戏退出且连接关闭后辅助进程自动结束。启动探测通过只代表运行库可用，要确认实际插帧请查看运行日志。

Vela 仅负责超分，LSFG 仅负责插帧。启动前要求至少 8 MiB 总 VTCM 和 4 MiB 空闲。自动探测 HVX 工作线程数，最多 6 个。空闲时可使用 8 MiB 常驻模式。检测到 Vela 超分时切换到 4 MiB 共享模式，每次调用后释放 VTCM。LSFG 4 仅在独占模式且上游确认架构兼容时尝试 HMX。初始化失败时，如两个 DLL 都可用，可自动回退到 LSFG 3.1 Tier 1。不要替换成原版 DSP 文件，原版会持续占用 VTCM，实测可能造成 Vela 超时。

已在攻氪 Fit 8 Elite 的隔离 XWayland 环境用 vkcube 测试 CuNNy 360p → 720p 和 540p → 1080p。已在 ArmadaOS 上通过 Steam Runtime 4 测试《星刃》。Vela FSR（VELA_NPU=1）和通用超分（VELA_NPUSR=1）都允许搭配 LSFG。Vela 补帧开启或其他进程已占用 NPU 时不会主动开启 LSFG NPU。运行中发现额外 Vela 客户端时可能仅透传游戏帧。要恢复原有 GPU 路径，关闭开关并重启游戏。

## 构建

在仓库根目录使用 pnpm install --frozen-lockfile 和 pnpm run build。将 Zig 0.13.0 放入 PATH 或设置 ZIG，然后执行 python native/hexagon/package.py <独立缓存目录>。脚本使用 Git 和 Python 3.12，核对依赖版本和下载摘要，生成 out/Decky.LSFG-VK.Hexagon.zip。普通上游构建不会包含原生组件。
