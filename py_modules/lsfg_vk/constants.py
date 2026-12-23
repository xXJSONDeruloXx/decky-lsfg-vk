LOCAL_BIN = ".local/bin"
LOCAL_SHARE = ".local/share"
LOCAL_LIB = ".local/lib"
VULKAN_LAYER_DIR = ".local/share/vulkan/implicit_layer.d"
CONFIG_DIR = ".config/lsfg-vk"

SCRIPT_NAME = "lsfg"
WRAPPER_FILENAME = ".lsfg"
CONFIG_FILENAME = "conf.toml"
FLATPAK_CONFIG_FILENAME = "conf.flatpak.toml"
INSTALLED_MARKER_FILENAME = ".decky-installed-archive"
LAYER_VERSION = "2.1.0"
ARCHIVE_FILENAME = f"lsfg-vk-{LAYER_VERSION}.tar.xz"
AARCH64_LAYER_VERSION = "2.1.0"
ARCHIVE_AARCH64_FILENAME = f"lsfg-vk-{AARCH64_LAYER_VERSION}-aarch64.tar.xz"
GAMESCOPE_WSI_READY_VERSION = (3, 17, 0)


def dxvk_frame_cap(frame_rate: int) -> str:
    return "; ".join(f"{key}.maxFrameRate = {frame_rate}" for key in ("dxgi", "d3d9", "dxvk"))
LIB_FILENAME = "liblsfg-vk-layer.so"
LIB_X86_FILENAME = "liblsfg-vk-layer.x86.so"
JSON_FILENAME = "VkLayer_LSFGVK_frame_generation.json"
JSON_X86_FILENAME = "VkLayer_LSFGVK_frame_generation.x86.json"
CLI_FILENAME = "lsfg-vk-cli"
UI_FILENAME = "lsfg-vk-ui"
UI_DESKTOP_FILENAME = "gay.pancake.lsfg-vk-ui.desktop"
UI_ICON_FILENAME = "gay.pancake.lsfg-vk-ui.png"
STEAM_LOSSLESS_SCALING_APP_ID = "993090"
STEAM_LOSSLESS_SCALING_BRANCH = "lsfg-vk"

LEGACY_LIB_FILENAME = "liblsfg-vk.so"
LEGACY_JSON_FILENAME = "VkLayer_LS_frame_generation.json"

BIN_DIR = "bin"
