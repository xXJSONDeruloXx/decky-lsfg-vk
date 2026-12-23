from __future__ import annotations

import functools
import os
import platform
import re
import shutil
import subprocess
from typing import Any, Dict, Optional, Tuple

from .constants import (
    AARCH64_LAYER_VERSION,
    GAMESCOPE_WSI_READY_VERSION,
    LAYER_VERSION,
)

Version = Tuple[int, ...]


def host_is_aarch64() -> bool:
    return platform.machine().lower() in ("aarch64", "arm64")


def parse_version(value: str) -> Optional[Version]:
    match = re.search(r"(\d+)\.(\d+)(?:\.(\d+))?(?:\.(\d+))?", value or "")
    if not match:
        return None
    return tuple(int(part) for part in match.groups() if part is not None)


def host_layer_version() -> str:
    return AARCH64_LAYER_VERSION if host_is_aarch64() else LAYER_VERSION


def host_layer_supports_v21() -> bool:
    parsed = parse_version(host_layer_version())
    return parsed is not None and parsed[:2] >= (2, 1)


@functools.lru_cache(maxsize=4)
def _version_from_binary(path: str) -> Optional[str]:
    # Decky's bundled libraries can keep the system gamescope from starting.
    env = os.environ.copy()
    env.pop("LD_LIBRARY_PATH", None)
    try:
        result = subprocess.run([path, "--version"], capture_output=True, text=True, timeout=5, check=False, env=env)
    except (OSError, subprocess.SubprocessError):
        return None
    match = re.search(r"gamescope version\s+v?(\S+)", f"{result.stdout}\n{result.stderr}")
    return match.group(1) if match else None


def _running_gamescope_binary() -> Optional[str]:
    try:
        entries = os.listdir("/proc")
    except OSError:
        return None
    for entry in entries:
        if not entry.isdigit():
            continue
        try:
            with open(f"/proc/{entry}/comm", encoding="utf-8") as comm:
                if comm.read().strip() not in ("gamescope", "gamescope-wl"):
                    continue
            return os.readlink(f"/proc/{entry}/exe")
        except OSError:
            continue
    return None


def gamescope_version() -> Optional[str]:
    binary = _running_gamescope_binary() or shutil.which("gamescope")
    return _version_from_binary(binary) if binary else None


def gamescope_wsi_ready(version: Optional[str] = None) -> bool:
    parsed = parse_version(version if version is not None else gamescope_version() or "")
    return parsed is not None and parsed >= GAMESCOPE_WSI_READY_VERSION


def describe() -> Dict[str, Any]:
    gamescope = gamescope_version()
    return {
        "layer_version": host_layer_version(),
        "layer_v21": host_layer_supports_v21(),
        "gamescope_version": gamescope,
        "gamescope_wsi_ready": gamescope_wsi_ready(gamescope),
    }
