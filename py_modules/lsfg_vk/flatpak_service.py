from __future__ import annotations

import json
import os
import pwd
import re
import shutil
import subprocess
import threading
import tomllib
from pathlib import Path
from typing import Dict, Optional, Set

from .base_service import BaseService
from .installation import host_is_aarch64


class FlatpakService(BaseService):
    EXTENSION_ID = "org.freedesktop.Platform.VulkanLayer.lsfgvk"
    GAMESCOPE_EXTENSION_ID = "org.freedesktop.Platform.VulkanLayer.gamescope"
    GAMESCOPE_SOCKET = "xdg-run/gamescope-0"
    V21_LAYER_MARKER = b"transfer_function"
    FLATHUB_REMOTE = "flathub"
    FLATHUB_REPO_URL = "https://dl.flathub.org/repo/flathub.flatpakrepo"
    SUPPORTED_RUNTIMES = ("24.08", "25.08", "26.08")
    DERIVED_RUNTIME_IDS = {"org.gnome.Platform", "org.kde.Platform"}
    RUNTIME_METADATA_SECTION = "Extension org.freedesktop.Platform.GL"
    OWNERSHIP_FILENAME = "flatpak_state.json"
    OWNERSHIP_VERSION = 2
    APP_ID_PATTERN = re.compile(
        r"^[A-Za-z0-9_][A-Za-z0-9_-]*(?:\.[A-Za-z0-9_][A-Za-z0-9_-]*)+$"
    )

    def __init__(self, logger=None):
        super().__init__(logger)
        self.flatpak_command: Optional[str] = None
        self.arch = "aarch64" if host_is_aarch64() else "x86_64"
        self._verified_branches: Set[str] = set()
        self._gamescope_branches: Set[str] = set()
        self._v21_layers: Dict[str, bool] = {}
        self._lock = threading.RLock()

    @property
    def ownership_path(self) -> Path:
        return self.config_dir / self.OWNERSHIP_FILENAME

    def _clean_env(self) -> Dict[str, str]:
        env = os.environ.copy()
        env.pop("LD_LIBRARY_PATH", None)
        env["HOME"] = str(self.user_home)
        try:
            user_id = self.user_home.stat().st_uid
        except OSError:
            user_id = None
        if user_id is not None:
            env["XDG_RUNTIME_DIR"] = f"/run/user/{user_id}"
            env["DBUS_SESSION_BUS_ADDRESS"] = f"unix:path=/run/user/{user_id}/bus"
        path = [entry for entry in env.get("PATH", "").split(":") if entry]
        for entry in ("/usr/bin", "/usr/local/bin", "/bin"):
            if entry not in path:
                path.insert(0, entry)
        env["PATH"] = ":".join(path)
        return env

    def check_flatpak_available(self) -> bool:
        env = self._clean_env()
        self.flatpak_command = shutil.which("flatpak", path=env["PATH"])
        return self.flatpak_command is not None

    def _run_flatpak_command(self, args, **kwargs):
        if self.flatpak_command is None and not self.check_flatpak_available():
            raise FileNotFoundError("Flatpak command not available")
        env = self._clean_env()
        command = [self.flatpak_command, *args]
        try:
            user = pwd.getpwuid(self.user_home.stat().st_uid)
        except (KeyError, OSError) as error:
            raise RuntimeError(f"Unable to resolve Flatpak user for {self.user_home}") from error
        if os.geteuid() != user.pw_uid:
            runuser = shutil.which("runuser", path=env["PATH"])
            if runuser is None:
                raise FileNotFoundError("runuser command not available")
            command = [runuser, "--user", user.pw_name, "--", *command]
        kwargs.setdefault("timeout", 300 if args and args[0] in ("install", "uninstall") else 30)
        return subprocess.run(command, env=env, **kwargs)

    @classmethod
    def _validate_app_id(cls, app_id: str) -> str:
        if not isinstance(app_id, str) or not cls.APP_ID_PATTERN.fullmatch(app_id):
            raise ValueError("Invalid Flatpak application ID")
        return app_id

    @classmethod
    def _validate_runtime(cls, branch: str) -> str:
        if branch not in cls.SUPPORTED_RUNTIMES:
            raise ValueError(
                f"Unsupported Flatpak runtime branch {branch}; supported branches are "
                + ", ".join(cls.SUPPORTED_RUNTIMES)
            )
        return branch

    @classmethod
    def runtime_branch_from_metadata(cls, metadata: str) -> str:
        section = None
        versions = []
        for raw_line in metadata.splitlines() if isinstance(metadata, str) else []:
            line = raw_line.strip()
            if line.startswith("[") and line.endswith("]"):
                section = line[1:-1].strip()
                continue
            if section != cls.RUNTIME_METADATA_SECTION:
                continue
            key, separator, value = line.partition("=")
            if separator and key.strip() == "versions":
                versions.extend(part.strip() for part in value.split(";"))
        for value in versions:
            for branch in cls.SUPPORTED_RUNTIMES:
                if value == branch or value.startswith(f"{branch}-"):
                    return branch
        raise ValueError("Could not determine a supported Freedesktop base runtime from Flatpak metadata")

    def _extension_ref(self, branch: str, extension_id: Optional[str] = None) -> str:
        return f"{extension_id or self.EXTENSION_ID}/{self.arch}/{self._validate_runtime(branch)}"

    def _installed_extension_branches(self, scope: Optional[str] = None, extension_id: Optional[str] = None) -> Set[str]:
        extension_id = extension_id or self.EXTENSION_ID
        scopes = ("user", "system") if scope is None else (scope,)
        installed = set()
        for item in scopes:
            result = self._run_flatpak_command(
                ["list", f"--{item}", "--runtime", "--columns=application,arch,branch"],
                capture_output=True,
                text=True,
                check=True,
            )
            for line in result.stdout.splitlines():
                fields = line.split("\t") if "\t" in line else line.split()
                if len(fields) >= 3 and fields[0] == extension_id and fields[1] == self.arch:
                    installed.add(fields[2])
        return installed

    def _extension_location(self, branch: str) -> Optional[Path]:
        for scope in ("user", "system"):
            result = self._run_flatpak_command(
                ["info", f"--{scope}", "--show-location", self._extension_ref(branch)],
                capture_output=True,
                text=True,
            )
            if result.returncode == 0 and result.stdout.strip():
                return Path(result.stdout.strip())
        return None

    def extension_supports_v21(self, branch: str) -> bool:
        location = self._extension_location(branch)
        if location is None:
            return False
        key = str(location)
        if key not in self._v21_layers:
            try:
                layer = (location / "files/lib/liblsfg-vk-layer.so").read_bytes()
                self._v21_layers[key] = self.V21_LAYER_MARKER in layer
            except OSError:
                return False
        return self._v21_layers[key]

    def _debug_log_enabled(self) -> bool:
        try:
            config = tomllib.loads(self.config_file_path.read_text(encoding="utf-8"))
        except Exception:
            return False
        return config.get("global", {}).get("log_level") == "debug"

    def app_log_path(self, app_id: str) -> Path:
        return self.user_home / ".var/app" / self._validate_app_id(app_id) / "lsfg-vk.log"

    def _log_environment(self, app_id: str) -> Dict[str, str]:
        enabled = self._debug_log_enabled()
        return {
            "LSFGVK_LOG_FILE": str(self.app_log_path(app_id)) if enabled else "",
            "LSFGVK_LOG_LEVEL": "debug" if enabled else "",
        }

    def config_path_for_branch(self, branch: str) -> Path:
        return self.config_file_path if self.extension_supports_v21(branch) else self.flatpak_config_file_path

    def gamescope_extension_branches(self) -> Set[str]:
        return self._installed_extension_branches(extension_id=self.GAMESCOPE_EXTENSION_ID)

    def ensure_gamescope_extension(self, branch: str) -> bool:
        branch = self._validate_runtime(branch)
        with self._lock:
            if branch in self._gamescope_branches:
                return True
            if branch not in self.gamescope_extension_branches():
                try:
                    self._ensure_user_flathub()
                    result = self._run_flatpak_command(
                        [
                            "install",
                            "--user",
                            "--noninteractive",
                            "--or-update",
                            self.FLATHUB_REMOTE,
                            self._extension_ref(branch, self.GAMESCOPE_EXTENSION_ID),
                        ],
                        capture_output=True,
                        text=True,
                    )
                    if result.returncode != 0 or branch not in self.gamescope_extension_branches():
                        raise OSError(result.stderr.strip() or "the extension was not visible after installing")
                except Exception as error:
                    self.log.warning(f"Could not install the gamescope Flatpak extension for {branch}: {error}")
                    return False
                state = self._read_state()
                state["gamescope_owned_branches"] = sorted({*state.get("gamescope_owned_branches", []), branch})
                self._write_state(state)
            self._gamescope_branches.add(branch)
            return True

    def _remove_gamescope_extension(self, branch: str) -> None:
        state = self._read_state()
        owned = set(state.get("gamescope_owned_branches", []))
        if branch not in owned:
            return
        if branch in self._installed_extension_branches("user", self.GAMESCOPE_EXTENSION_ID):
            result = self._run_flatpak_command(
                ["uninstall", "--user", "--noninteractive", self._extension_ref(branch, self.GAMESCOPE_EXTENSION_ID)],
                capture_output=True,
                text=True,
            )
            if result.returncode != 0:
                raise OSError(result.stderr.strip() or "Could not uninstall the gamescope Flatpak extension")
        owned.discard(branch)
        state["gamescope_owned_branches"] = sorted(owned)
        self._write_state(state)
        self._gamescope_branches.discard(branch)

    def _user_extension_origin(self, branch: str) -> str:
        result = self._run_flatpak_command(
            ["info", "--user", "--show-origin", self._extension_ref(branch)],
            capture_output=True,
            text=True,
        )
        return result.stdout.strip() if result.returncode == 0 else ""

    def _empty_state(self) -> Dict[str, object]:
        return {
            "version": self.OWNERSHIP_VERSION,
            "plugin_owned_branches": [],
            "prepared_apps": {},
        }

    def _read_state(self) -> Dict[str, object]:
        if not self.ownership_path.exists():
            return self._empty_state()
        if self.ownership_path.is_symlink() or not self.ownership_path.is_file():
            raise RuntimeError("Flatpak ownership metadata is not a regular file")
        try:
            data = json.loads(self.ownership_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as error:
            raise RuntimeError(f"Could not read Flatpak ownership metadata: {error}") from error
        if data.get("version") != self.OWNERSHIP_VERSION:
            raise RuntimeError("Unsupported Flatpak ownership metadata version")
        branches = data.get("plugin_owned_branches")
        apps = data.get("prepared_apps")
        if not isinstance(branches, list) or not isinstance(apps, dict):
            raise RuntimeError("Invalid Flatpak ownership metadata")
        gamescope_branches = data.get("gamescope_owned_branches", [])
        if not isinstance(gamescope_branches, list):
            raise RuntimeError("Invalid Flatpak ownership metadata")
        for branch in [*branches, *gamescope_branches]:
            self._validate_runtime(branch)
        for app_id, entry in apps.items():
            self._validate_app_id(app_id)
            if not isinstance(entry, dict):
                raise RuntimeError("Invalid Flatpak app ownership metadata")
        return data

    def _write_state(self, state: Dict[str, object]) -> None:
        branches = state.get("plugin_owned_branches", [])
        apps = state.get("prepared_apps", {})
        if not branches and not apps and not state.get("gamescope_owned_branches"):
            self.ownership_path.unlink(missing_ok=True)
            return
        self._write_file(
            self.ownership_path,
            json.dumps(state, indent=2, sort_keys=True) + "\n",
        )

    def _owned_branches(self, state: Optional[Dict[str, object]] = None) -> Set[str]:
        current = state if state is not None else self._read_state()
        return {self._validate_runtime(branch) for branch in current["plugin_owned_branches"]}

    def _override_path(self, app_id: str) -> Path:
        return self.user_home / ".local/share/flatpak/overrides" / self._validate_app_id(app_id)

    def _reset_app_override(self, app_id: str) -> None:
        result = self._run_flatpak_command(
            ["override", "--user", "--reset", self._validate_app_id(app_id)],
            capture_output=True,
            text=True,
        )
        if result.returncode != 0:
            raise OSError(result.stderr.strip() or f"Could not reset Flatpak override for {app_id}")

    @staticmethod
    def _parse_process_start_time(stat_content: str) -> Optional[int]:
        closing_command = stat_content.rfind(")")
        if closing_command < 0:
            return None
        fields = stat_content[closing_command + 2:].split()
        if len(fields) <= 19:
            return None
        try:
            return int(fields[19])
        except (TypeError, ValueError):
            return None

    @classmethod
    def _process_start_time(cls, pid: str) -> Optional[int]:
        if not isinstance(pid, str) or re.fullmatch(r"[0-9]+", pid) is None:
            return None
        try:
            stat_content = (Path("/proc") / pid / "stat").read_text(encoding="utf-8")
        except OSError:
            return None
        return cls._parse_process_start_time(stat_content)

    def _resolve_runtime(self, app_id: str) -> tuple[str, str]:
        self._validate_app_id(app_id)
        if not self.check_flatpak_available():
            raise FileNotFoundError("Flatpak is not available on this system")
        result = self._run_flatpak_command(
            ["info", "--show-runtime", app_id],
            capture_output=True,
            text=True,
        )
        if result.returncode != 0:
            raise OSError(result.stderr.strip() or f"Could not inspect Flatpak app {app_id}")
        runtime = result.stdout.strip().splitlines()[0] if result.stdout.strip() else ""
        parts = runtime.split("/")
        if len(parts) != 3:
            raise ValueError(f"Unsupported Flatpak runtime reference: {runtime}")
        if parts[0] == "org.freedesktop.Platform":
            return runtime, self._validate_runtime(parts[2])
        if parts[0] not in self.DERIVED_RUNTIME_IDS:
            raise ValueError(f"Unsupported Flatpak runtime reference: {runtime}")
        metadata_result = self._run_flatpak_command(
            ["info", "--show-metadata", runtime],
            capture_output=True,
            text=True,
        )
        if metadata_result.returncode != 0:
            raise OSError(metadata_result.stderr.strip() or f"Could not inspect Flatpak runtime {runtime}")
        return runtime, self.runtime_branch_from_metadata(metadata_result.stdout)

    def _dll_directory(self) -> Path:
        if self.config_file_path.exists():
            try:
                content = self.config_file_path.read_text(encoding="utf-8")
                match = re.search(
                    r'(?m)^[ \t]*dll[ \t]*=[ \t]*"((?:\\.|[^"\\])*)"',
                    content,
                )
                if match:
                    configured_dll = json.loads('"' + match.group(1) + '"')
                    if configured_dll:
                        return Path(configured_dll).parent
            except Exception:
                pass
        return self.user_home / ".local/share/Steam/steamapps/common/Lossless Scaling"

    def _filesystem_present(self, entries: str, host_path: Path) -> bool:
        accepted = {str(host_path)}
        try:
            accepted.add(f"~/{host_path.relative_to(self.user_home).as_posix()}")
        except ValueError:
            pass
        enabled = False
        for raw in entries.split(";"):
            value = raw.strip()
            if not value:
                continue
            denied = value.startswith("!")
            path = value[1:] if denied else value
            path = path.split(":", 1)[0]
            if path in accepted:
                if denied:
                    return False
                enabled = True
        return enabled

    def _app_override_status(self, app_id: str) -> Dict[str, object]:
        result = self._run_flatpak_command(
            ["override", "--user", "--show", app_id],
            capture_output=True,
            text=True,
        )
        output = result.stdout if result.returncode == 0 else ""
        section = None
        filesystems = ""
        unset_environment = set()
        environment = {}
        for raw_line in output.splitlines():
            line = raw_line.strip()
            if line.startswith("[") and line.endswith("]"):
                section = line[1:-1]
                continue
            key, separator, value = line.partition("=")
            if not separator:
                continue
            if section == "Context" and key == "filesystems":
                filesystems = value
            elif section == "Context" and key == "unset-environment":
                unset_environment.update(item for item in value.split(";") if item)
            elif section == "Environment":
                environment[key] = value
        config_ready = self._filesystem_present(filesystems, self.config_dir)
        dll_ready = self._filesystem_present(filesystems, self._dll_directory())
        config_path = environment.get("LSFGVK_CONFIG")
        env_ready = (
            config_path in (str(self.config_file_path), str(self.flatpak_config_file_path))
            and environment.get("LSFGVK_FLATPAK") == "1"
            and "DISABLE_LSFGVK" in unset_environment
            and "DISABLE_LSFG" in unset_environment
        )
        return {
            "filesystem_ready": config_ready and dll_ready,
            "environment_ready": env_ready,
            "prepared": config_ready and dll_ready and env_ready,
            "config_path": config_path,
            "log_environment": {
                key: environment.get(key, "") for key in ("LSFGVK_LOG_FILE", "LSFGVK_LOG_LEVEL")
            },
            "gamescope_socket": self.GAMESCOPE_SOCKET in (
                entry.split(":", 1)[0] for entry in filesystems.split(";")
            ),
        }

    def get_extension_status(self):
        try:
            available = self.check_flatpak_available()
            installed = self._installed_extension_branches() if available else set()
            return self._success_response(
                dict,
                "Flatpak runtime extension status retrieved" if available else "Flatpak is not available",
                available=available,
                extension_id=self.EXTENSION_ID,
                supported_branches=list(self.SUPPORTED_RUNTIMES),
                installed_branches=sorted(installed),
            )
        except Exception as error:
            return self._error_response(
                dict,
                str(error),
                available=False,
                extension_id=self.EXTENSION_ID,
                supported_branches=list(self.SUPPORTED_RUNTIMES),
                installed_branches=[],
            )

    get_flatpak_support_status = get_extension_status

    def _ensure_user_flathub(self) -> None:
        # Even --if-not-exists can reset the filter on an existing remote.
        result = self._run_flatpak_command(
            ["remotes", "--user", "--columns=name"], capture_output=True, text=True,
        )
        if result.returncode != 0:
            raise OSError(result.stderr.strip() or "Could not list user Flatpak remotes")
        if self.FLATHUB_REMOTE in result.stdout.splitlines():
            return
        result = self._run_flatpak_command(
            ["remote-add", "--user", self.FLATHUB_REMOTE, self.FLATHUB_REPO_URL],
            capture_output=True, text=True,
        )
        if result.returncode != 0:
            raise OSError(result.stderr.strip() or "Could not add the Flathub remote")

    def install_extension(self, branch: str):
        try:
            branch = self._validate_runtime(branch)
            if not self.check_flatpak_available():
                raise FileNotFoundError("Flatpak is not available on this system")
            with self._lock:
                if branch in self._verified_branches:
                    return self._extension_result(branch, True, False, "is ready")
                user_installed = self._installed_extension_branches("user")
                system_installed = self._installed_extension_branches("system")
                if branch in system_installed and branch not in user_installed:
                    return self._extension_result(branch, True, False, "is ready")
                self._ensure_user_flathub()
                if branch in user_installed and self._user_extension_origin(branch) != self.FLATHUB_REMOTE:
                    result = self._run_flatpak_command(
                        ["uninstall", "--user", "--noninteractive", self._extension_ref(branch)],
                        capture_output=True,
                        text=True,
                    )
                    if result.returncode != 0:
                        raise OSError(result.stderr.strip() or "Could not replace the existing Flatpak extension")
                result = self._run_flatpak_command(
                    [
                        "install",
                        "--user",
                        "--noninteractive",
                        "--or-update",
                        self.FLATHUB_REMOTE,
                        self._extension_ref(branch),
                    ],
                    capture_output=True,
                    text=True,
                )
                if result.returncode != 0:
                    raise OSError(result.stderr.strip() or "Flatpak installation failed")
                if branch not in self._installed_extension_branches("user"):
                    raise RuntimeError(f"Flatpak install completed but {self._extension_ref(branch)} was not visible afterwards")
                state = self._read_state()
                owned = self._owned_branches(state)
                owned.add(branch)
                state["plugin_owned_branches"] = sorted(owned)
                self._write_state(state)
                self._verified_branches.add(branch)
                return self._extension_result(branch, True, False, "installed")
        except Exception as error:
            return self._error_response(dict, str(error), runtime_branch=branch, installed=False, enabled=False)

    def _remove_extension(self, branch: str) -> bool:
        if branch not in self._installed_extension_branches("user"):
            return False
        result = self._run_flatpak_command(
            ["uninstall", "--user", "--noninteractive", self._extension_ref(branch)],
            capture_output=True,
            text=True,
        )
        if result.returncode != 0:
            raise OSError(result.stderr.strip() or "Flatpak uninstall failed")
        return True

    def _extension_result(self, branch: str, installed: bool, removed: bool, verb: str):
        return self._success_response(
            dict,
            f"lsfg-vk {branch} runtime extension {verb}",
            runtime_branch=branch,
            installed=installed,
            enabled=installed,
            removed=removed,
        )

    def uninstall_extension(self, branch: str):
        try:
            branch = self._validate_runtime(branch)
            if not self.check_flatpak_available():
                raise FileNotFoundError("Flatpak is not available on this system")
            with self._lock:
                state = self._read_state()
                owned = self._owned_branches(state)
                if branch not in owned:
                    installed = branch in self._installed_extension_branches()
                    return self._extension_result(branch, installed, False, "preserved (not plugin-owned)")
                removed = self._remove_extension(branch)
                owned.remove(branch)
                state["plugin_owned_branches"] = sorted(owned)
                self._write_state(state)
                self._verified_branches.discard(branch)
                self._remove_gamescope_extension(branch)
                installed = branch in self._installed_extension_branches()
                return self._extension_result(branch, installed, removed, "uninstalled")
        except Exception as error:
            return self._error_response(dict, str(error), runtime_branch=branch, removed=False, installed=False, enabled=False)

    def ensure_extension(self, branch: str):
        return self.install_extension(branch)

    def set_extension_enabled(self, branch: str, enabled: bool):
        if type(enabled) is not bool:
            return self._error_response(dict, "enabled must be a boolean", runtime_branch=branch, installed=False, enabled=False)
        return self.install_extension(branch) if enabled else self.uninstall_extension(branch)

    def get_flatpak_apps(self):
        try:
            if not self.check_flatpak_available():
                raise FileNotFoundError("Flatpak is not available on this system")
            try:
                self.repoint_prepared_apps()
            except Exception as error:
                self.log.warning(f"Could not update Flatpak overrides: {error}")
            installed_extensions = self._installed_extension_branches()
            gamescope_extensions = self.gamescope_extension_branches()
            state = self._read_state()
            owned_apps = state["prepared_apps"]
            result = self._run_flatpak_command(
                ["list", "--app", "--columns=name,application"],
                capture_output=True,
                text=True,
                check=True,
            )
            apps = []
            for line in result.stdout.splitlines():
                fields = line.split("\t")
                if len(fields) < 2:
                    continue
                name, app_id = fields[0].strip(), fields[1].strip()
                if not app_id:
                    continue
                item = {
                    "app_id": app_id,
                    "app_name": name or app_id,
                    "runtime": None,
                    "runtime_branch": None,
                    "runtime_ready": False,
                    "layer_v21": False,
                    "hdr_ready": False,
                    "prepared": False,
                    "owned": app_id in owned_apps,
                    "error": None,
                }
                try:
                    runtime, branch = self._resolve_runtime(app_id)
                    status = self._app_override_status(app_id)
                    layer_v21 = branch in installed_extensions and self.extension_supports_v21(branch)
                    item.update({
                        "runtime": runtime,
                        "runtime_branch": branch,
                        "runtime_ready": branch in installed_extensions,
                        "layer_v21": layer_v21,
                        "hdr_ready": layer_v21 and branch in gamescope_extensions and status["gamescope_socket"],
                        "prepared": status["prepared"],
                    })
                except Exception as error:
                    item["error"] = str(error)
                apps.append(item)
            apps.sort(key=lambda item: str(item["app_name"]).lower())
            return self._success_response(dict, f"Found {len(apps)} Flatpak applications", apps=apps)
        except Exception as error:
            return self._error_response(dict, str(error), apps=[])

    def prepare_app(self, app_id: str):
        try:
            app_id = self._validate_app_id(app_id)
            with self._lock:
                runtime, branch = self._resolve_runtime(app_id)
                extension = self.ensure_extension(branch)
                if not extension.get("success") or not extension.get("installed"):
                    raise RuntimeError(extension.get("error") or f"Could not install Flatpak runtime {branch}")
                self.ensure_gamescope_extension(branch)
                state = self._read_state()
                apps = state["prepared_apps"]
                if app_id not in apps:
                    self._reset_app_override(app_id)
                    apps[app_id] = {}
                result = self._run_flatpak_command(
                    [
                        "override",
                        "--user",
                        f"--filesystem={self.config_dir}:ro",
                        f"--filesystem={self._dll_directory()}:ro",
                        f"--filesystem={self.GAMESCOPE_SOCKET}",
                        f"--env=LSFGVK_CONFIG={self.config_path_for_branch(branch)}",
                        *(f"--env={key}={value}" for key, value in self._log_environment(app_id).items() if value),
                        "--env=LSFGVK_FLATPAK=1",
                        "--unset-env=DISABLE_LSFGVK",
                        "--unset-env=DISABLE_LSFG",
                        app_id,
                    ],
                    capture_output=True,
                    text=True,
                )
                if result.returncode != 0:
                    raise OSError(result.stderr.strip() or f"Could not prepare Flatpak app {app_id}")
                if not self._app_override_status(app_id)["prepared"]:
                    raise RuntimeError(f"Flatpak preparation did not become visible for {app_id}")
                self._write_state(state)
                return self._success_response(
                    dict,
                    "Flatpak application prepared for lsfg-vk",
                    app_id=app_id,
                    runtime=runtime,
                    runtime_branch=branch,
                    prepared=True,
                    owned=True,
                )
        except Exception as error:
            return self._error_response(dict, str(error), app_id=app_id, prepared=False, owned=False)

    def repoint_prepared_apps(self) -> list[str]:
        if self.flatpak_command is None and not self.check_flatpak_available():
            return []
        moved = []
        with self._lock:
            for app_id in list(self._read_state()["prepared_apps"]):
                try:
                    _, branch = self._resolve_runtime(app_id)
                except Exception as error:
                    self.log.warning(f"Skipping Flatpak override update for {app_id}: {error}")
                    continue
                status = self._app_override_status(app_id)
                args = []
                config_path = str(self.config_path_for_branch(branch))
                if status["config_path"] != config_path:
                    args.append(f"--env=LSFGVK_CONFIG={config_path}")
                if not status["gamescope_socket"]:
                    args.append(f"--filesystem={self.GAMESCOPE_SOCKET}")
                log_environment = self._log_environment(app_id)
                if status["log_environment"] != log_environment:
                    args.extend(f"--env={key}={value}" for key, value in log_environment.items())
                if not args:
                    continue
                update = self._run_flatpak_command(
                    ["override", "--user", *args, app_id],
                    capture_output=True,
                    text=True,
                )
                if update.returncode != 0:
                    raise OSError(update.stderr.strip() or f"Could not update Flatpak override for {app_id}")
                moved.append(app_id)
        return moved

    def refresh_prepared_extensions(self) -> list[str]:
        if self.flatpak_command is None and not self.check_flatpak_available():
            return []
        state = self._read_state()
        owned = self._owned_branches(state)
        branches = set()
        for app_id in list(state["prepared_apps"]):
            try:
                branches.add(self._resolve_runtime(app_id)[1])
            except Exception:
                continue
        ready = []
        for branch in sorted(branches):
            if branch in owned:
                result = self.install_extension(branch)
                if not result.get("success"):
                    self.log.warning(f"Could not update the lsfg-vk Flatpak extension for {branch}: {result.get('error')}")
            if self.ensure_gamescope_extension(branch):
                ready.append(branch)
        self.repoint_prepared_apps()
        return ready

    def remove_app_override(self, app_id: str):
        try:
            app_id = self._validate_app_id(app_id)
            with self._lock:
                state = self._read_state()
                apps = state["prepared_apps"]
                if app_id not in apps:
                    return self._success_response(
                        dict,
                        "Flatpak application is not plugin-owned; existing overrides were preserved",
                        app_id=app_id,
                        prepared=self._app_override_status(app_id)["prepared"],
                        owned=False,
                    )
                self._reset_app_override(app_id)
                apps.pop(app_id, None)
                self._write_state(state)
                return self._success_response(
                    dict,
                    "Plugin-owned Flatpak override reset",
                    app_id=app_id,
                    prepared=False,
                    owned=False,
                )
        except Exception as error:
            return self._error_response(dict, str(error), app_id=app_id, prepared=False, owned=True)

    def remove_plugin_owned_environment(self):
        try:
            with self._lock:
                state = self._read_state()
                failures = []
                removed_apps = []
                for app_id in list(state["prepared_apps"]):
                    result = self.remove_app_override(app_id)
                    if result.get("success"):
                        removed_apps.append(app_id)
                    else:
                        failures.append(f"{app_id}: {result.get('error')}")
                if failures:
                    return self._error_response(
                        dict,
                        "; ".join(failures),
                        removed_apps=removed_apps,
                        removed_branches=[],
                    )
                state = self._read_state()
                removed_branches = []
                for branch in sorted(self._owned_branches(state)):
                    result = self.uninstall_extension(branch)
                    if result.get("success"):
                        removed_branches.append(branch)
                    else:
                        failures.append(f"{branch}: {result.get('error')}")
                for branch in sorted(self._read_state().get("gamescope_owned_branches", [])):
                    try:
                        self._remove_gamescope_extension(branch)
                    except Exception as error:
                        failures.append(f"gamescope {branch}: {error}")
                if failures:
                    return self._error_response(
                        dict,
                        "; ".join(failures),
                        removed_apps=removed_apps,
                        removed_branches=removed_branches,
                    )
                return self._success_response(
                    dict,
                    "Plugin-owned Flatpak state removed",
                    removed_apps=removed_apps,
                    removed_branches=removed_branches,
                )
        except Exception as error:
            return self._error_response(dict, str(error), removed_apps=[], removed_branches=[])
