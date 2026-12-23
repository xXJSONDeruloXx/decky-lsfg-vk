import json
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest.mock import Mock


sys.modules.setdefault(
    "decky",
    types.SimpleNamespace(DECKY_USER_HOME="/home/deck", logger=Mock()),
)
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "py_modules"))

from lsfg_vk.flatpak_service import FlatpakService


class FlatpakServiceTests(unittest.TestCase):
    def setUp(self):
        self.tempdir = tempfile.TemporaryDirectory()
        self.home = Path(self.tempdir.name) / "home" / "deck"
        self.home.mkdir(parents=True)
        self.service = FlatpakService()
        self.service.arch = "x86_64"
        self.extension_arch = "x86_64"
        self.service.user_home = self.home
        self.service.config_dir = self.home / ".config/lsfg-vk"
        self.service.config_file_path = self.service.config_dir / "conf.toml"
        self.service.ownership_path.parent.mkdir(parents=True, exist_ok=True)
        self.service.check_flatpak_available = Mock(return_value=True)
        self.service._run_flatpak_command = Mock(side_effect=self._run_flatpak_command)
        self.runtime_ref = "org.freedesktop.Platform/x86_64/24.08"
        self.runtime_metadata = ""
        self.user_remotes = set()
        self.user_branches = set()
        self.system_branches = set()
        self.gamescope_branches = set()
        self.layer_bytes = b"lsfg-vk 2.0 layer"
        self.user_extension_origin = "flathub"
        self.apps = {"com.example.Game": "Example Game"}
        self.dll_dir = self.home / ".local/share/Steam/steamapps/common/Lossless Scaling"
        self.service._dll_directory = Mock(return_value=self.dll_dir)

    def tearDown(self):
        self.tempdir.cleanup()

    @staticmethod
    def _result(stdout="", returncode=0, stderr=""):
        return types.SimpleNamespace(stdout=stdout, returncode=returncode, stderr=stderr)

    def _extension_line(self, branch, extension="lsfgvk"):
        return f"org.freedesktop.Platform.VulkanLayer.{extension}\t{self.extension_arch}\t{branch}\n"

    def _extension_location(self, branch):
        location = Path(self.tempdir.name) / "extension" / branch / self.layer_bytes.hex()
        layer = location / "files/lib/liblsfg-vk-layer.so"
        layer.parent.mkdir(parents=True, exist_ok=True)
        layer.write_bytes(self.layer_bytes)
        return location

    @staticmethod
    def _parse_override(content):
        section = None
        filesystems = []
        unset_environment = []
        environment = {}
        other = []
        for raw in content.splitlines():
            line = raw.strip()
            if line.startswith("[") and line.endswith("]"):
                section = line[1:-1]
                continue
            key, separator, value = line.partition("=")
            if not separator:
                continue
            if section == "Context" and key == "filesystems":
                filesystems.extend(item for item in value.split(";") if item)
            elif section == "Context" and key == "unset-environment":
                unset_environment.extend(item for item in value.split(";") if item)
            elif section == "Environment":
                environment[key] = value
            else:
                other.append((section, key, value))
        return filesystems, unset_environment, environment, other

    @staticmethod
    def _serialize_override(filesystems, unset_environment, environment):
        lines = ["[Context]"]
        if filesystems:
            lines.append("filesystems=" + ";".join(filesystems) + ";")
        if unset_environment:
            lines.append("unset-environment=" + ";".join(unset_environment) + ";")
        if environment:
            lines.append("")
            lines.append("[Environment]")
            lines.extend(f"{key}={value}" for key, value in environment.items())
        return "\n".join(lines) + "\n"

    def _apply_override(self, args):
        app_id = args[-1]
        path = self.service._override_path(app_id)
        content = path.read_text(encoding="utf-8") if path.exists() else ""
        filesystems, unset_environment, environment, _ = self._parse_override(content)
        for arg in args[2:-1]:
            if arg.startswith("--filesystem="):
                value = arg.split("=", 1)[1]
                if value not in filesystems:
                    filesystems.append(value)
            elif arg.startswith("--env="):
                key, value = arg.split("=", 1)[1].split("=", 1)
                environment[key] = value
                if key in unset_environment:
                    unset_environment.remove(key)
            elif arg.startswith("--unset-env="):
                key = arg.split("=", 1)[1]
                environment.pop(key, None)
                if key not in unset_environment:
                    unset_environment.append(key)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(
            self._serialize_override(filesystems, unset_environment, environment),
            encoding="utf-8",
        )
        return self._result()

    def _run_flatpak_command(self, args, **_kwargs):
        if args[:2] == ["info", "--show-runtime"]:
            return self._result(self.runtime_ref + "\n")
        if args[:2] == ["info", "--show-metadata"]:
            return self._result(self.runtime_metadata)
        if args[:3] == ["info", "--user", "--show-origin"]:
            return self._result(self.user_extension_origin)
        if args[0] == "info" and args[2] == "--show-location":
            branch = args[3].rsplit("/", 1)[-1]
            branches = self.user_branches if args[1] == "--user" else self.system_branches
            if branch not in branches:
                return self._result(returncode=1, stderr="not installed")
            return self._result(f"{self._extension_location(branch)}\n")
        if args[:2] == ["list", "--app"]:
            return self._result("".join(f"{name}\t{app_id}\n" for app_id, name in self.apps.items()))
        if args[0] == "list":
            branches = self.user_branches if "--user" in args else self.system_branches
            gamescope = self.gamescope_branches if "--user" in args else set()
            return self._result(
                "".join(self._extension_line(branch) for branch in sorted(branches))
                + "".join(self._extension_line(branch, "gamescope") for branch in sorted(gamescope))
            )
        if args == ["remotes", "--user", "--columns=name"]:
            return self._result("\n".join(self.user_remotes))
        if args[0] == "remote-add":
            self.user_remotes.add(args[2])
            return self._result()
        if args[0] in ("install", "uninstall"):
            branches = self.gamescope_branches if ".gamescope/" in args[-1] else self.user_branches
            branch = args[-1].rsplit("/", 1)[-1]
            branches.add(branch) if args[0] == "install" else branches.discard(branch)
            return self._result()
        if args[:3] == ["override", "--user", "--show"]:
            path = self.service._override_path(args[-1])
            return self._result(path.read_text(encoding="utf-8") if path.exists() else "")
        if args[:3] == ["override", "--user", "--reset"]:
            self.service._override_path(args[-1]).unlink(missing_ok=True)
            return self._result()
        if args[:2] == ["override", "--user"]:
            return self._apply_override(args)
        raise AssertionError(f"Unexpected Flatpak command: {args}")

    def test_resolves_freedesktop_and_derived_runtimes(self):
        runtime, branch = self.service._resolve_runtime("com.example.Game")
        self.assertEqual(runtime, self.runtime_ref)
        self.assertEqual(branch, "24.08")

        self.runtime_ref = "org.freedesktop.Platform/x86_64/26.08"
        _, branch = self.service._resolve_runtime("com.example.Game")
        self.assertEqual(branch, "26.08")

        self.runtime_ref = "org.kde.Platform/x86_64/6.10"
        self.runtime_metadata = "[Extension org.freedesktop.Platform.GL]\nversions=25.08;25.08-extra;1.4\n"
        runtime, branch = self.service._resolve_runtime("com.example.Game")
        self.assertEqual(runtime, self.runtime_ref)
        self.assertEqual(branch, "25.08")

    def test_clean_env_targets_deck_user_session_bus(self):
        env = self.service._clean_env()
        user_id = self.home.stat().st_uid
        self.assertEqual(env["XDG_RUNTIME_DIR"], f"/run/user/{user_id}")
        self.assertEqual(env["DBUS_SESSION_BUS_ADDRESS"], f"unix:path=/run/user/{user_id}/bus")

    def test_prepare_accepts_underscores_in_app_ids(self):
        app_id = "com.moonlight_stream.Moonlight"
        self.apps[app_id] = "Moonlight"
        self.assertTrue(self.service.prepare_app(app_id)["success"])
        self.assertIn(app_id, self.service._read_state()["prepared_apps"])

    def test_prepare_app_installs_runtime_and_persists_narrow_override(self):
        response = self.service.prepare_app("com.example.Game")

        self.assertTrue(response["success"])
        self.assertTrue(response["prepared"])
        self.assertTrue(response["owned"])
        self.assertEqual(response["runtime_branch"], "24.08")
        self.assertEqual(self.user_branches, {"24.08"})
        install_calls = [
            call.args[0]
            for call in self.service._run_flatpak_command.call_args_list
            if call.args[0][0] == "install"
        ]
        self.assertEqual(
            install_calls,
            [
                ["install", "--user", "--noninteractive", "--or-update", "flathub",
                 "org.freedesktop.Platform.VulkanLayer.lsfgvk/x86_64/24.08"],
                ["install", "--user", "--noninteractive", "--or-update", "flathub",
                 "org.freedesktop.Platform.VulkanLayer.gamescope/x86_64/24.08"],
            ],
        )
        status = self.service._app_override_status("com.example.Game")
        self.assertTrue(status["prepared"])
        content = self.service._override_path("com.example.Game").read_text(encoding="utf-8")
        self.assertIn(str(self.service.config_dir) + ":ro", content)
        self.assertIn(str(self.dll_dir) + ":ro", content)
        self.assertIn("LSFGVK_CONFIG=" + str(self.service.flatpak_config_file_path), content)
        self.assertIn("LSFGVK_FLATPAK=1", content)
        self.assertIn("xdg-run/gamescope-0;", content)
        self.assertNotIn("ENABLE_GAMESCOPE_WSI", content)
        state = json.loads(self.service.ownership_path.read_text(encoding="utf-8"))
        self.assertEqual(state["plugin_owned_branches"], ["24.08"])
        self.assertEqual(state["gamescope_owned_branches"], ["24.08"])
        self.assertEqual(state["prepared_apps"]["com.example.Game"], {})

    def test_repoints_apps_prepared_with_the_host_config(self):
        self.assertTrue(self.service.prepare_app("com.example.Game")["success"])
        override = self.service._override_path("com.example.Game")
        old = override.read_text(encoding="utf-8").replace(
            str(self.service.flatpak_config_file_path), str(self.service.config_file_path)
        )
        override.write_text(old, encoding="utf-8")
        status = self.service._app_override_status("com.example.Game")
        self.assertEqual(status["config_path"], str(self.service.config_file_path))

        self.assertEqual(self.service.repoint_prepared_apps(), ["com.example.Game"])

        status = self.service._app_override_status("com.example.Game")
        self.assertTrue(status["prepared"])
        self.assertEqual(status["config_path"], str(self.service.flatpak_config_file_path))
        self.assertEqual(self.service.repoint_prepared_apps(), [])

    def test_v21_extension_gets_the_full_config(self):
        self.layer_bytes = b"lsfg-vk 2.1 layer transfer_function color_space"
        self.assertTrue(self.service.prepare_app("com.example.Game")["success"])
        content = self.service._override_path("com.example.Game").read_text(encoding="utf-8")
        self.assertIn("LSFGVK_CONFIG=" + str(self.service.config_file_path), content)
        app = self.service.get_flatpak_apps()["apps"][0]
        self.assertTrue(app["layer_v21"])
        self.assertTrue(app["hdr_ready"])
        self.assertTrue(app["prepared"])

    def test_extension_update_repoints_the_app(self):
        self.assertTrue(self.service.prepare_app("com.example.Game")["success"])
        app = self.service.get_flatpak_apps()["apps"][0]
        self.assertFalse(app["layer_v21"])
        self.assertFalse(app["hdr_ready"])

        self.layer_bytes = b"lsfg-vk 2.1 layer transfer_function"
        app = self.service.get_flatpak_apps()["apps"][0]

        self.assertTrue(app["layer_v21"])
        self.assertTrue(app["hdr_ready"])
        content = self.service._override_path("com.example.Game").read_text(encoding="utf-8")
        self.assertIn("LSFGVK_CONFIG=" + str(self.service.config_file_path), content)

        self.layer_bytes = b"lsfg-vk 2.0 layer"
        self.assertEqual(self.service.repoint_prepared_apps(), ["com.example.Game"])
        content = self.service._override_path("com.example.Game").read_text(encoding="utf-8")
        self.assertIn("LSFGVK_CONFIG=" + str(self.service.flatpak_config_file_path), content)

    def test_startup_updates_owned_extensions_to_v21(self):
        self.assertTrue(self.service.prepare_app("com.example.Game")["success"])
        self.assertIn("LSFGVK_CONFIG=" + str(self.service.flatpak_config_file_path),
                      self.service._override_path("com.example.Game").read_text(encoding="utf-8"))

        def run(args, **kwargs):
            if args[0] == "install" and ".lsfgvk/" in args[-1]:
                self.layer_bytes = b"lsfg-vk 2.1 layer transfer_function"
            return self._run_flatpak_command(args, **kwargs)

        self.service._verified_branches.clear()
        self.service._gamescope_branches.clear()
        self.service._run_flatpak_command = Mock(side_effect=run)

        self.assertEqual(self.service.refresh_prepared_extensions(), ["24.08"])

        installs = [call.args[0] for call in self.service._run_flatpak_command.call_args_list if call.args[0][0] == "install"]
        self.assertIn(["install", "--user", "--noninteractive", "--or-update", "flathub",
                       "org.freedesktop.Platform.VulkanLayer.lsfgvk/x86_64/24.08"], installs)
        self.assertIn("LSFGVK_CONFIG=" + str(self.service.config_file_path),
                      self.service._override_path("com.example.Game").read_text(encoding="utf-8"))

    def test_startup_leaves_system_extensions_alone(self):
        self.system_branches = {"24.08"}
        self.assertTrue(self.service.prepare_app("com.example.Game")["success"])
        self.service._run_flatpak_command.reset_mock()

        self.service.refresh_prepared_extensions()

        commands = [call.args[0] for call in self.service._run_flatpak_command.call_args_list]
        self.assertFalse([args for args in commands if args[0] == "install" and ".lsfgvk/" in args[-1]])
        self.assertEqual(self.user_branches, set())

    def test_debug_log_follows_the_global_setting(self):
        self.assertTrue(self.service.prepare_app("com.example.Game")["success"])
        override = self.service._override_path("com.example.Game")
        self.assertNotIn("LSFGVK_LOG_FILE", override.read_text(encoding="utf-8"))
        self.assertEqual(self.service.repoint_prepared_apps(), [])

        self.service.config_file_path.write_text('version = 2\n[global]\nlog_level = "debug"\n', encoding="utf-8")
        self.assertEqual(self.service.repoint_prepared_apps(), ["com.example.Game"])
        content = override.read_text(encoding="utf-8")
        self.assertIn(f"LSFGVK_LOG_FILE={self.home}/.var/app/com.example.Game/lsfg-vk.log", content)
        self.assertIn("LSFGVK_LOG_LEVEL=debug", content)
        self.assertEqual(self.service.repoint_prepared_apps(), [])

        self.service.config_file_path.write_text("version = 2\n[global]\n", encoding="utf-8")
        self.assertEqual(self.service.repoint_prepared_apps(), ["com.example.Game"])
        status = self.service._app_override_status("com.example.Game")
        self.assertEqual(status["log_environment"], {"LSFGVK_LOG_FILE": "", "LSFGVK_LOG_LEVEL": ""})
        self.assertTrue(status["prepared"])

    def test_gamescope_install_failure_still_prepares_the_app(self):
        def run(args, **kwargs):
            if args[0] == "install" and ".gamescope/" in args[-1]:
                return self._result(returncode=1, stderr="offline")
            return self._run_flatpak_command(args, **kwargs)

        self.service._run_flatpak_command = Mock(side_effect=run)
        self.layer_bytes = b"transfer_function"
        self.assertTrue(self.service.prepare_app("com.example.Game")["success"])
        app = self.service.get_flatpak_apps()["apps"][0]
        self.assertTrue(app["layer_v21"])
        self.assertFalse(app["hdr_ready"])
        self.assertNotIn("gamescope_owned_branches", json.loads(self.service.ownership_path.read_text(encoding="utf-8")))

    def test_preinstalled_gamescope_extension_is_not_owned_or_removed(self):
        self.gamescope_branches = {"24.08"}
        self.assertTrue(self.service.prepare_app("com.example.Game")["success"])
        self.assertTrue(self.service.remove_plugin_owned_environment()["success"])
        self.assertEqual(self.gamescope_branches, {"24.08"})
        self.assertEqual(self.user_branches, set())

    def test_uninstall_removes_the_plugin_installed_gamescope_extension(self):
        self.assertTrue(self.service.prepare_app("com.example.Game")["success"])
        self.assertEqual(self.gamescope_branches, {"24.08"})
        self.assertTrue(self.service.remove_plugin_owned_environment()["success"])
        self.assertEqual(self.gamescope_branches, set())
        self.assertFalse(self.service.ownership_path.exists())

    def test_adds_the_flathub_user_remote_before_installing(self):
        self.service.install_extension("24.08")

        commands = [call.args[0] for call in self.service._run_flatpak_command.call_args_list]
        remote_add = [
            "remote-add",
            "--user",
            "flathub",
            "https://dl.flathub.org/repo/flathub.flatpakrepo",
        ]
        self.assertIn(remote_add, commands)
        install = next(command for command in commands if command[0] == "install")
        self.assertLess(commands.index(remote_add), commands.index(install))

    def test_leaves_existing_user_flathub_untouched(self):
        self.user_remotes = {"other", "flathub"}
        self.assertTrue(self.service.install_extension("24.08")["success"])
        commands = [call.args[0][0] for call in self.service._run_flatpak_command.call_args_list]
        self.assertNotIn("remote-add", commands)

    def test_remote_failure_preserves_existing_extension(self):
        self.user_branches = {"24.08"}
        self.user_extension_origin = "other"
        for failure in ("remotes", "remote-add"):
            with self.subTest(failure=failure):
                def run(args, **kwargs):
                    if args[0] == failure:
                        return self._result(returncode=1, stderr="remote unavailable")
                    return self._run_flatpak_command(args, **kwargs)

                self.service._run_flatpak_command = Mock(side_effect=run)
                response = self.service.install_extension("24.08")
                self.assertFalse(response["success"])
                self.assertEqual(response["error"], "remote unavailable")
                commands = [call.args[0][0] for call in self.service._run_flatpak_command.call_args_list]
                self.assertNotIn("uninstall", commands)
                self.assertNotIn("install", commands)
                if failure == "remotes":
                    self.assertNotIn("remote-add", commands)

    def test_prepare_is_idempotent(self):
        first = self.service.prepare_app("com.example.Game")
        first_content = self.service._override_path("com.example.Game").read_bytes()
        second = self.service.prepare_app("com.example.Game")

        self.assertTrue(first["success"])
        self.assertTrue(second["success"])
        self.assertEqual(first_content, self.service._override_path("com.example.Game").read_bytes())
        install_calls = [call for call in self.service._run_flatpak_command.call_args_list if call.args[0][0] == "install"]
        self.assertEqual(len(install_calls), 2)

    def test_replaces_extension_from_another_remote(self):
        self.user_branches = {"24.08"}
        self.user_extension_origin = "lsfgvk-origin"

        response = self.service.install_extension("24.08")

        self.assertTrue(response["success"])
        commands = [call.args[0] for call in self.service._run_flatpak_command.call_args_list]
        self.assertIn(
            [
                "uninstall",
                "--user",
                "--noninteractive",
                "org.freedesktop.Platform.VulkanLayer.lsfgvk/x86_64/24.08",
            ],
            commands,
        )
        self.assertEqual(self.user_branches, {"24.08"})

    def test_aarch64_host_uses_the_aarch64_extension(self):
        self.service.arch = "aarch64"
        self.extension_arch = "aarch64"
        self.user_branches = {"24.08"}
        self.user_extension_origin = "lsfgvk-origin"

        response = self.service.install_extension("24.08")

        self.assertTrue(response["success"])
        commands = [call.args[0] for call in self.service._run_flatpak_command.call_args_list]
        ref = "org.freedesktop.Platform.VulkanLayer.lsfgvk/aarch64/24.08"
        self.assertIn(["uninstall", "--user", "--noninteractive", ref], commands)
        self.assertIn(["install", "--user", "--noninteractive", "--or-update", "flathub", ref], commands)

    def test_extension_for_another_arch_is_not_installed(self):
        self.service.arch = "aarch64"
        self.system_branches = {"24.08"}

        self.assertEqual(self.service._installed_extension_branches(), set())

    def test_preinstalled_runtime_is_not_owned(self):
        self.system_branches = {"24.08"}
        response = self.service.prepare_app("com.example.Game")

        self.assertTrue(response["success"])
        state = json.loads(self.service.ownership_path.read_text(encoding="utf-8"))
        self.assertEqual(state["plugin_owned_branches"], [])
        self.assertIn("com.example.Game", state["prepared_apps"])

    def test_prepare_resets_existing_override(self):
        self.system_branches = {"24.08"}
        path = self.service._override_path("com.example.Game")
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("[Context]\nfilesystems=~/Documents;\n\n[Environment]\nFOO=bar\n", encoding="utf-8")

        response = self.service.prepare_app("com.example.Game")
        content = path.read_text(encoding="utf-8")

        self.assertTrue(response["success"])
        self.assertTrue(response["owned"])
        self.assertNotIn("~/Documents", content)
        self.assertNotIn("FOO=bar", content)
        self.assertIn("LSFGVK_CONFIG=", content)

    def test_remove_deletes_override_created_by_plugin(self):
        self.system_branches = {"24.08"}
        self.gamescope_branches = {"24.08"}
        self.assertTrue(self.service.prepare_app("com.example.Game")["success"])
        path = self.service._override_path("com.example.Game")
        self.assertTrue(path.exists())

        response = self.service.remove_app_override("com.example.Game")

        self.assertTrue(response["success"])
        self.assertFalse(path.exists())
        self.assertFalse(self.service.ownership_path.exists())

    def test_remove_resets_external_changes(self):
        self.system_branches = {"24.08"}
        self.gamescope_branches = {"24.08"}
        self.assertTrue(self.service.prepare_app("com.example.Game")["success"])
        path = self.service._override_path("com.example.Game")
        with path.open("a", encoding="utf-8") as handle:
            handle.write("EXTERNAL=1\n")

        response = self.service.remove_app_override("com.example.Game")

        self.assertTrue(response["success"])
        self.assertFalse(path.exists())
        self.assertFalse(self.service.ownership_path.exists())

    def test_legacy_ownership_fields_are_accepted(self):
        self.service.ownership_path.write_text(
            json.dumps({
                "version": 2,
                "plugin_owned_branches": [],
                "prepared_apps": {"com.example.Game": {"override_existed": True, "managed_sha256": "old"}},
            }),
            encoding="utf-8",
        )

        self.assertIn("com.example.Game", self.service._read_state()["prepared_apps"])

    def test_full_cleanup_removes_only_owned_state(self):
        self.system_branches = {"23.08"}
        self.assertTrue(self.service.prepare_app("com.example.Game")["success"])
        self.assertEqual(self.user_branches, {"24.08"})

        response = self.service.remove_plugin_owned_environment()

        self.assertTrue(response["success"])
        self.assertEqual(response["removed_apps"], ["com.example.Game"])
        self.assertEqual(response["removed_branches"], ["24.08"])
        self.assertEqual(self.user_branches, set())
        self.assertEqual(self.system_branches, {"23.08"})
        self.assertFalse(self.service.ownership_path.exists())

    def test_corrupt_ownership_metadata_fails_closed(self):
        self.service.ownership_path.write_text("{not-json", encoding="utf-8")

        response = self.service.remove_plugin_owned_environment()

        self.assertFalse(response["success"])
        self.assertEqual(self.service._run_flatpak_command.call_count, 0)


if __name__ == "__main__":
    unittest.main()
