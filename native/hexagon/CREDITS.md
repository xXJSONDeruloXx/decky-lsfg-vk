# Hexagon credits and licenses

## Code distributed with the plugin

- **[lsfg-hexagon by daniel-h-0 and contributors](https://github.com/daniel-h-0/lsfg-hexagon/tree/0191905bcd98a758ea073d731960850eda4ab1d1)** (GPL-3.0-or-later). Both tiers build the host and DSP code from commit `0191905bcd98a758ea073d731960850eda4ab1d1`. The package keeps the upstream sources in `source/lsfg-hexagon/`, including `LICENSE`, `THIRD_PARTY_NOTICES.md` and `LICENSES/`.
- **[PancakeTAS / lsfg-vk](https://lsfg-vk.dev/)**. The public 2.1.0 C interface used for frame statistics is in [lsfg_api.h](lsfg_api.h), including the original copyright and MIT license.
- **ZeroFG BacterIA by hy300leosquizz-ctrl** (MIT). The upstream source snapshot includes the HUD-hold kernels and weights. See [the upstream notice](https://github.com/daniel-h-0/lsfg-hexagon/blob/0191905bcd98a758ea073d731960850eda4ab1d1/THIRD_PARTY_NOTICES.md) and `source/lsfg-hexagon/LICENSES/BacterIA-MIT.txt`. The plugin does not enable HUD hold.

The repository root license covers the Decky plugin. The Hexagon runtime is GPL-3.0-or-later, with individual files retaining their own license notices. The release ZIP includes the Linux integration under `source/hexagon/`. [package.py](package.py) and [build_dsp.py](build_dsp.py) apply the Linux host and DSP changes at build time. [hybrid/build.py](hybrid/build.py) applies [armada.patch](hybrid/armada.patch) for Tier 1.

## Design references

Thanks to the **[DroidDeck contributors](https://gitlab.com/droiddeck/DroidDeck)**. The links below point to revision `7591d3f` used for comparison.

- [NpuHost::t2Supported](https://gitlab.com/droiddeck/DroidDeck/-/blob/7591d3f447f054c61f764844dde20fcf2ec2ef55/app/src/main/cpp/framegen/lsfg/lsfg_npu_host.cpp#L1351) (GPL-3.0-or-later) supplied the Tier 2 DSP cost coefficients, minimum call times and 80% budget. [tier.h](tier.h) uses the observed batch mix and Linux worker timeouts, adds recovery thresholds and omits portrait rotation and HUD-hold costs.
- [LsfgPacer](https://gitlab.com/droiddeck/DroidDeck/-/blob/7591d3f447f054c61f764844dde20fcf2ec2ef55/app/src/main/cpp/framegen/lsfg/lsfg_pacer.cpp) (Eden Emulator Project, GPL-3.0-or-later) informed the fractional frame scheduling in [cadence.h](cadence.h). The Linux layer tracks source and loop times and skips work when native frames meet the target.
- [DroidDeck's LSFG 4 chain](https://gitlab.com/droiddeck/DroidDeck/-/blob/7591d3f447f054c61f764844dde20fcf2ec2ef55/app/src/main/cpp/framegen/lsfg/lsfg4_chain.cpp) credits jpolo1224 and ARMSX3 (GPL-2.0-or-later). We compared its first pass with the Linux implementation. [pyramid.h](hybrid/pyramid.h) uses a Vulkan blit and resource 101 from the user's `lsfg-vk.dll`. The experimental DXBC 401 translator and its output are excluded from the Hexagon package.

**[Lossless Scaling](https://store.steampowered.com/app/993090/Lossless_Scaling/)** supplies LSFG. Users provide their own DLLs. The plugin does not redistribute Lossless Scaling DLLs, extracted shaders or LSFG model weights.
