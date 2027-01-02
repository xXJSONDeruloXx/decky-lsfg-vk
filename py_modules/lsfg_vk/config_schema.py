"""Small adapter for the upstream lsfg-vk v2 configuration format."""

import json
import re
import tomllib
from typing import Any, Dict, TypedDict

ConfigurationData = Dict[str, Any]


class ProfileData(TypedDict):
    profiles: Dict[str, Dict[str, Any]]
    global_config: Dict[str, Any]


class UnsupportedConfigurationVersion(ValueError):
    def __init__(self, version: Any):
        self.version = version
        super().__init__("unsupported lsfg-vk configuration version")


PROFILE_DEFAULTS: Dict[str, Any] = {
    "active_in": [],
    "pacing_mode": "vsync",
    "multiplier": 2,
    "hexagon_auto": True,
    "target_fps": 0,
    "hexagon_mode": "auto31",
    "flow_scale": 0.8,
    "performance_mode": False,
    "override_present_mode": True,
    "preserve_swapchain_image_count": False,
    "model": "default",
    "color_space": "srgb",
    "transfer_function": "srgb",
}
GLOBAL_DEFAULTS: Dict[str, Any] = {"dll": "", "no_fp16": False, "debug_log": False}
DEBUG_LOG_FILE = "~/.local/state/lsfg-vk/lsfg-vk.log"
# lsfg-vk rejects unknown TOML keys. Keep the Decky-only override in the
# matching profile as a comment so a GPU fallback can read the same file.
FIXED_RATE_MARKER = "# decky: hexagon_auto = false"

MODELS = ("default", "lsfg-4.0", "lsfg-3.1")
COLOR_SPACES = ("srgb", "hdr10", "scrgb", "dcip3")
TRANSFER_FUNCTIONS = ("srgb", "linear", "pq", "hlg", "scrgbnl", "dcip3")
V21_PROFILE_KEYS = ("model", "color_space", "transfer_function")
HDR_MODES = {
    "off": ("srgb", "srgb"),
    "hdr10": ("hdr10", "pq"),
    "scrgb": ("scrgb", "linear"),
}


def _toml_value(value: Any) -> str:
    if isinstance(value, bool):
        return str(value).lower()
    if isinstance(value, str):
        # TOML rejects JSON surrogate pairs and requires DEL to be escaped.
        return json.dumps(value, ensure_ascii=False).replace("\x7f", "\\u007f")
    if isinstance(value, list):
        return "[ " + ", ".join(_toml_value(item) for item in value) + " ]"
    return str(value)


def _normalize_active_in(value: Any) -> list[str]:
    if value in (None, ""):
        return []
    if isinstance(value, str):
        return [value]
    if not isinstance(value, list):
        raise ValueError("active_in must be a string or list of strings")
    return [str(item) for item in value if str(item)]


class ConfigurationManager:
    @staticmethod
    def is_discardable_legacy_version(version: Any) -> bool:
        return version is None or version == "1" or (
            isinstance(version, (int, float))
            and not isinstance(version, bool)
            and version < 2
        )

    @staticmethod
    def get_defaults() -> Dict[str, Any]:
        return {**GLOBAL_DEFAULTS, **PROFILE_DEFAULTS}

    @staticmethod
    def validate_config(config: Dict[str, Any]) -> Dict[str, Any]:
        result = {**PROFILE_DEFAULTS, **GLOBAL_DEFAULTS}
        result.update({key: value for key, value in config.items() if key in result})
        hdr_mode = config.get("hdr_mode")
        if hdr_mode not in (None, "", "custom"):
            if hdr_mode not in HDR_MODES:
                raise ValueError("hdr_mode must be one of: " + ", ".join(HDR_MODES))
            result["color_space"], result["transfer_function"] = HDR_MODES[hdr_mode]
        result["active_in"] = _normalize_active_in(result["active_in"])
        result["pacing_mode"] = str(result["pacing_mode"]).lower()
        if result["pacing_mode"] != "vsync":
            raise ValueError("pacing_mode must be vsync")
        result["multiplier"] = int(result["multiplier"])
        if result["multiplier"] < 1:
            raise ValueError("multiplier must be 1 or greater")
        target = result["target_fps"]
        if type(target) is not int or target not in (0, 60, 90, 120):
            raise ValueError("target_fps must be 0, 60, 90 or 120")
        result["flow_scale"] = float(result["flow_scale"])
        if not 0.25 <= result["flow_scale"] <= 1.0:
            raise ValueError("flow_scale must be between 0.25 and 1.0")
        for name, allowed in (
            ("model", MODELS),
            ("hexagon_mode", ("auto31", "tier2", "hybrid31", "hybrid4")),
            ("color_space", COLOR_SPACES),
            ("transfer_function", TRANSFER_FUNCTIONS),
        ):
            result[name] = str(result[name] or PROFILE_DEFAULTS[name]).lower()
            if result[name] not in allowed:
                raise ValueError(f"{name} must be one of: " + ", ".join(allowed))
        for name in (
            "no_fp16",
            "debug_log",
            "performance_mode",
            "hexagon_auto",
            "override_present_mode",
            "preserve_swapchain_image_count",
        ):
            result[name] = bool(result[name])
        result["dll"] = str(result["dll"] or "")
        return result

    @staticmethod
    def generate_toml_content_multi_profile(profile_data: ProfileData, layer_v21: bool = True) -> str:
        global_config = {**GLOBAL_DEFAULTS, **profile_data.get("global_config", {})}
        lines = ["version = 2", "", "[global]"]
        if global_config["dll"]:
            lines.append(f"dll = {_toml_value(global_config['dll'])}")
        lines.append(f"allow_fp16 = {_toml_value(not bool(global_config['no_fp16']))}")
        if layer_v21 and global_config.get("debug_log"):
            lines.append('log_level = "debug"')
            lines.append(f"log_file = {_toml_value(DEBUG_LOG_FILE)}")
        profiles = sorted(profile_data["profiles"].items()) or [("", {})]
        for name, raw in profiles:
            config = ConfigurationManager.validate_config({**raw, **global_config})
            lines.extend(["", "[[profile]]", f"name = {_toml_value(name)}"])
            if config["active_in"]:
                lines.append(f"active_in = {_toml_value(config['active_in'])}")
            lines.extend([
                f"pacing_mode = {_toml_value(config['pacing_mode'])}",
                f"multiplier = {config['multiplier']}",
                f"flow_scale = {config['flow_scale']}",
                f"performance_mode = {_toml_value(config['performance_mode'])}",
                f"override_present_mode = {_toml_value(config['override_present_mode'])}",
                f"preserve_swapchain_image_count = {_toml_value(config['preserve_swapchain_image_count'])}",
            ])
            if layer_v21:
                if config["hexagon_mode"] != "auto31":
                    lines.append(f"# decky: hexagon_mode = {_toml_value(config['hexagon_mode'])}")
                if not config["hexagon_auto"]:
                    lines.append(FIXED_RATE_MARKER)
                if config["target_fps"]:
                    lines.append(f"# decky: target_fps = {config['target_fps']}")
                lines.extend(
                    f"{key} = {_toml_value(config[key])}"
                    for key in V21_PROFILE_KEYS
                    if config[key] != PROFILE_DEFAULTS[key]
                )
        return "\n".join(lines) + "\n"

    @staticmethod
    def parse_toml_content_multi_profile(content: str) -> ProfileData:
        content = re.sub(r"(?m)^" + re.escape(FIXED_RATE_MARKER) + r"\r?$", "hexagon_auto = false", content)
        content = re.sub(r'(?m)^# decky: (hexagon_mode = "(?:tier2|hybrid31|hybrid4)")\r?$', r"\1", content)
        content = re.sub(r"(?m)^# decky: (target_fps = (?:60|90|120))\r?$", r"\1", content)
        data = tomllib.loads(content)
        version = data.get("version")
        if version != 2:
            raise UnsupportedConfigurationVersion(version)
        raw_global = data.get("global", {})
        global_config = {
            "dll": str(raw_global.get("dll", "") or ""),
            "no_fp16": not bool(raw_global.get("allow_fp16", True)),
            "debug_log": raw_global.get("log_level") == "debug" and bool(raw_global.get("log_file")),
        }
        profiles: Dict[str, Dict[str, Any]] = {}
        for profile in data.get("profile", []):
            name = str(profile.get("name", ""))
            config = ConfigurationManager.validate_config({
                **profile,
                **global_config,
            })
            if name or config["active_in"]:
                profiles[name] = config
        return {"profiles": profiles, "global_config": global_config}
