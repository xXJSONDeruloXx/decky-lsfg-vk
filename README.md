# Decky LSFG-VK

> This is an **unofficial community plugin**. It is independently developed and **not officially supported** by the creators of Lossless Scaling or lsfg-vk. For support, please use the [decky-lsfg-vk Discord Channel](https://discord.gg/TwvHdVucC3).


<p align="center">
   <img src="assets/decky-lossless-logo.png" alt="decky-lsfg-vk Logo" width="200"/>
</p>
<p align="center">
   <a href="https://ko-fi.com/B0B71HZTAX" target="_blank" rel="noopener noreferrer">
      <img src="https://ko-fi.com/img/githubbutton_sm.svg" alt="Support on Ko-fi"/>
   </a>
</p>


Decky LSFG-VK is a Decky plugin that streamlines the installation of **lsfg-vk** ([Lossless Scaling Frame Generation Vulkan layer](https://lsfg-vk.dev/)) on Steam Deck, allowing you to use the Lossless Scaling frame generation features on Linux with a controller friendly UI in SteamOS, Bazzite, or any other Linux platform compatible with Decky Loader.

## Installation

1. **Download the plugin** from the [releases tab](https://github.com/xXJSONDeruloXx/decky-lsfg-vk/releases)
   - Download the "Decky LSFG-VK.zip" file to your Steam Deck
2. **Install manually through Decky**:
   - In Game Mode, go to the settings cog in the top right of the Decky Loader tab
   - Enable "Developer Mode"
   - Go to "Developer" tab and select "Install Plugin from Zip"
   - Select the downloaded "Decky LSFG-VK.zip" file

## How to Use

1. **Purchase and install** [Lossless Scaling](https://store.steampowered.com/app/993090/Lossless_Scaling/) from Steam
2. **Switch Branch** In the Lossless Scaling Steam app, go to Properties > Game Versions & Betas > select "lsfg-vk" branch, and let Steam download the new version
2. **Open the plugin** from the Decky menu
3. **Click "Install lsfg-vk"** to automatically set up the lsfg-vk vulkan layer
4. **Configure settings** using the plugin's UI - select Default or a running/configured game and adjust the upstream lsfg-vk settings
5. **Configure Flatpak apps** in the Flatpak tab individually or with **Enable all** and **Remove all profiles**
6. **Launch your game** - frame generation activates when the game's Steam AppID matches an assigned upstream profile

### Core Settings

- **FPS Multiplier**: Choose 2x, 3x, or 4x frame generation
- **Flow Scale**: Adjust motion estimation quality (lower = better performance, higher = better quality)
- **Performance Mode**: Uses a lighter processing model (recommended for most games)
- **FP16 Acceleration**: Use half-precision acceleration when supported

### Optional Hexagon frame generation (ARM64)

On compatible Snapdragon handhelds, disable other frame generation features, enable **NPU-assisted frame generation** under a game's **Workarounds** and restart the game. Under **Output mode**, choose **Adaptive 60 FPS**, **Adaptive 90 FPS** or **Adaptive 120 FPS** to vary the number of intermediate frames as the game speed changes. Targets apply per game and can be changed live. Output is limited to 4× the source FPS and depends on hardware load. Games already above the target keep their original frame rate.

**Multiplier** remains the default. Choose 2×, 3× or 4×. Auto-adjust multiplier lowers it if fewer than 70% of requested intermediate frames are submitted over three seconds. Turn it off to keep a fixed multiplier and skip late frames.

The GitHub release ZIP includes the [Hexagon runtime](native/hexagon/README.md). This experimental backend requires system FastRPC access and your own Lossless Scaling DLLs for the selected mode. It supports SDR up to 1920×1080 in native Steam profiles. Flatpak profiles continue to use lsfg-vk. LSFG 3.1 automatically selects Tier 2 or Tier 1 according to workload when both DLLs are available. You can pin either backend per game. LSFG 4 uses Tier 1.

## Feedback and Support

For per-game feedback and community support, please join the [decky-lsfg-vk Discord Channel](https://discord.gg/TwvHdVucC3)

## Credits

- **[daniel-h-0 and the lsfg-hexagon contributors](https://github.com/daniel-h-0/lsfg-hexagon)** for the Hexagon DSP engine and host libraries used by both tiers
- **[DroidDeck contributors](https://gitlab.com/droiddeck/DroidDeck)** for the DSP cost model and the tier selection and adaptive pacing references. See [Hexagon credits and licenses](native/hexagon/CREDITS.md).

- **[PancakeTAS](https://lsfg-vk.dev/)** for creating the lsfg-vk Vulkan compatibility layer
- **[Lossless Scaling](https://store.steampowered.com/app/993090/Lossless_Scaling/)** developers for the original frame generation technology
- **[Deck Wizard](https://www.youtube.com/@DeckWizard)**  - Extensive community support including comprehensive guides, promotional content, thorough testing and feedback, custom artworks, and tutorial videos. His passionate advocacy and continuous support have been instrumental in this plugin's success.
- The **Decky Loader** team for the plugin framework
- Community contributors and testers for feedback and bug reports
