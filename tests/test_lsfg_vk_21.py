import sys
import tempfile
import tomllib
import types
import unittest
from pathlib import Path
from unittest.mock import Mock, patch


sys.modules.setdefault(
    "decky",
    types.SimpleNamespace(DECKY_USER_HOME="/home/deck", logger=Mock()),
)
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "py_modules"))

from lsfg_vk import capabilities
from lsfg_vk.config_schema import ConfigurationManager
from lsfg_vk.configuration import ConfigurationService
from lsfg_vk.constants import ARCHIVE_FILENAME
from lsfg_vk.installation import InstallationService
from lsfg_vk.wrapper_service import WrapperService


def _profile(**overrides):
    return {
        "profiles": {"Game": {"active_in": ["123"], **overrides}},
        "global_config": {"dll": "", "no_fp16": False},
    }


def _parsed_profile(content):
    return tomllib.loads(content)["profile"][0]


class ConfigSchemaTests(unittest.TestCase):
    def test_defaults_write_no_v21_keys(self):
        content = ConfigurationManager.generate_toml_content_multi_profile(_profile())
        profile = _parsed_profile(content)
        for key in ("model", "color_space", "transfer_function"):
            self.assertNotIn(key, profile)

    def test_non_default_v21_keys_are_written(self):
        content = ConfigurationManager.generate_toml_content_multi_profile(
            _profile(model="lsfg-3.1", color_space="hdr10", transfer_function="pq")
        )
        profile = _parsed_profile(content)
        self.assertEqual(profile["model"], "lsfg-3.1")
        self.assertEqual(profile["color_space"], "hdr10")
        self.assertEqual(profile["transfer_function"], "pq")

    def test_v20_layer_never_gets_v21_keys(self):
        content = ConfigurationManager.generate_toml_content_multi_profile(
            _profile(model="lsfg-4.0", color_space="scrgb", transfer_function="linear"),
            layer_v21=False,
        )
        profile = _parsed_profile(content)
        for key in ("model", "color_space", "transfer_function"):
            self.assertNotIn(key, profile)

    def test_model_and_performance_mode_save_and_load(self):
        for model, performance, written in (
            ("default", False, None),
            ("default", True, "LSFG-3.1"),
            ("lsfg-3.1", False, "lsfg-3.1"),
            ("lsfg-3.1", True, "lsfg-3.1"),
            ("lsfg-4.0", False, "lsfg-4.0"),
            ("lsfg-4.0", True, "lsfg-4.0"),
        ):
            with self.subTest(model=model, performance=performance):
                content = ConfigurationManager.generate_toml_content_multi_profile(
                    _profile(model=model, performance_mode=performance)
                )
                self.assertEqual(_parsed_profile(content).get("model"), written)
                data = ConfigurationManager.parse_toml_content_multi_profile(content)
                config = data["profiles"]["Game"]
                self.assertEqual((config["model"], config["performance_mode"]), (model, performance))
                self.assertEqual(ConfigurationManager.generate_toml_content_multi_profile(data), content)

    def test_v20_performance_profile_keeps_lsfg_31(self):
        old = ConfigurationManager.generate_toml_content_multi_profile(
            _profile(performance_mode=True), layer_v21=False
        )
        self.assertNotIn("model", _parsed_profile(old))
        data = ConfigurationManager.parse_toml_content_multi_profile(old)
        new = _parsed_profile(ConfigurationManager.generate_toml_content_multi_profile(data))
        self.assertEqual((new["model"], new["performance_mode"]), ("LSFG-3.1", True))

    def test_hdr_mode_sets_both_color_keys(self):
        for mode, expected in (
            ("hdr10", ("hdr10", "pq")),
            ("scrgb", ("scrgb", "linear")),
            ("off", ("srgb", "srgb")),
        ):
            config = ConfigurationManager.validate_config(
                {"color_space": "dcip3", "transfer_function": "dcip3", "hdr_mode": mode}
            )
            self.assertEqual((config["color_space"], config["transfer_function"]), expected)
            self.assertNotIn("hdr_mode", config)

    def test_custom_hdr_mode_keeps_raw_values(self):
        config = ConfigurationManager.validate_config(
            {"color_space": "hdr10", "transfer_function": "hlg", "hdr_mode": "custom"}
        )
        self.assertEqual((config["color_space"], config["transfer_function"]), ("hdr10", "hlg"))

    def test_invalid_values_are_rejected(self):
        for config in ({"model": "lsfg4"}, {"color_space": "pq"}, {"transfer_function": "hdr10"}, {"hdr_mode": "dolby"}):
            with self.assertRaises(ValueError, msg=config):
                ConfigurationManager.validate_config(config)

    def test_enum_values_from_lsfg_vk_ui_are_normalized(self):
        content = """version = 2
[global]
allow_fp16 = true
[[profile]]
name = "Game"
active_in = ["123"]
model = "LSFG-3.1"
color_space = "scRGB"
transfer_function = "Linear"
"""
        profile = ConfigurationManager.parse_toml_content_multi_profile(content)["profiles"]["Game"]
        self.assertEqual(profile["model"], "lsfg-3.1")
        self.assertEqual(profile["color_space"], "scrgb")
        self.assertEqual(profile["transfer_function"], "linear")


class ConfigFileTests(unittest.TestCase):
    def setUp(self):
        self.tempdir = tempfile.TemporaryDirectory()
        self.home = Path(self.tempdir.name) / "home" / "deck"
        self.home.mkdir(parents=True)
        self.runtime = Mock()
        self.service = ConfigurationService(runtime_service=self.runtime)
        self.service.user_home = self.home
        self.service.config_dir = self.home / ".config/lsfg-vk"
        self.service.config_file_path = self.service.config_dir / "conf.toml"

    def tearDown(self):
        self.tempdir.cleanup()

    def test_flatpak_copy_omits_keys_its_older_layer_rejects(self):
        result = self.service.update_game_config("123", "Game", {"model": "lsfg-3.1", "hdr_mode": "hdr10"})
        self.assertTrue(result["success"], result)
        host = _parsed_profile(self.service.config_file_path.read_text(encoding="utf-8"))
        flatpak = _parsed_profile(self.service.flatpak_config_file_path.read_text(encoding="utf-8"))
        self.assertEqual((host["model"], host["color_space"], host["transfer_function"]), ("lsfg-3.1", "hdr10", "pq"))
        for key in ("model", "color_space", "transfer_function"):
            self.assertNotIn(key, flatpak)
        self.assertEqual(self.runtime.validate_config_content.call_count, 2)

    def test_debug_log_toggle_round_trips_and_starts_a_fresh_log(self):
        self.service.debug_log_path.parent.mkdir(parents=True)
        self.service.debug_log_path.write_text("old run", encoding="utf-8")
        self.assertTrue(self.service.update_game_config("123", "Game", {})["success"])
        result = self.service.update_global_config({"debug_log": True})
        self.assertTrue(result["success"], result)
        self.assertTrue(result["global_config"]["debug_log"])
        self.assertEqual(self.service.debug_log_path.read_text(encoding="utf-8"), "")
        host = tomllib.loads(self.service.config_file_path.read_text(encoding="utf-8"))["global"]
        flatpak = tomllib.loads(self.service.flatpak_config_file_path.read_text(encoding="utf-8"))["global"]
        self.assertEqual((host["log_level"], host["log_file"]), ("debug", "~/.local/state/lsfg-vk/lsfg-vk.log"))
        self.assertNotIn("log_level", flatpak)
        self.assertTrue(self.service.get_game_configs()["global_config"]["debug_log"])

        result = self.service.update_global_config({"debug_log": False})
        host = tomllib.loads(self.service.config_file_path.read_text(encoding="utf-8"))["global"]
        self.assertFalse(result["global_config"]["debug_log"])
        self.assertNotIn("log_level", host)
        self.assertNotIn("log_file", host)


class UpgradeTests(unittest.TestCase):
    def setUp(self):
        self.tempdir = tempfile.TemporaryDirectory()
        home = Path(self.tempdir.name)
        self.service = InstallationService(logger=Mock(), runtime_service=Mock(), steam_service=Mock())
        self.service.is_aarch64 = False
        self.service.config_dir = home / "config"
        self.service.config_file_path = self.service.config_dir / "conf.toml"
        self.service.cli_file = home / "lsfg-vk-cli"
        self.service.lib_file = home / "lib.so"
        self.service.lib_x86_file = home / "lib.x86.so"
        self.service.json_file = home / "layer.json"
        self.service.json_x86_file = home / "layer.x86.json"
        self.service.install = Mock(return_value={"success": True})

    def tearDown(self):
        self.tempdir.cleanup()

    def _install_files(self):
        self.service.config_dir.mkdir(parents=True, exist_ok=True)
        for path in self.service._required_files():
            path.write_text("x", encoding="utf-8")

    def test_not_installed_is_left_alone(self):
        self.assertIsNone(self.service.upgrade_if_needed())
        self.service.install.assert_not_called()

    def test_install_without_marker_is_upgraded(self):
        self._install_files()
        self.assertEqual(self.service.upgrade_if_needed(), {"success": True})
        self.service.install.assert_called_once()

    def test_aarch64_20_install_is_upgraded(self):
        self.service.is_aarch64 = True
        self._install_files()
        self.service.installed_marker_path.write_text("lsfg-vk-2.0.0-aarch64.tar.xz\n", encoding="utf-8")
        self.assertEqual(self.service.upgrade_if_needed(), {"success": True})
        self.assertEqual(self.service._bundled_archive_name(), "lsfg-vk-2.1.0-aarch64.tar.xz")

    def test_current_install_is_not_reinstalled(self):
        self._install_files()
        self.service.installed_marker_path.write_text(ARCHIVE_FILENAME + "\n", encoding="utf-8")
        self.assertIsNone(self.service.upgrade_if_needed())
        self.service.install.assert_not_called()


class GamescopeTests(unittest.TestCase):
    def tearDown(self):
        capabilities._version_from_binary.cache_clear()

    def test_wsi_ready_threshold(self):
        for version, expected in (
            ("3.16.30.2", False),
            ("3.16.23-31-g69b10e7", False),
            ("3.17.0", True),
            ("3.17.2", True),
            ("3.18.1", True),
            ("", False),
        ):
            self.assertEqual(capabilities.gamescope_wsi_ready(version), expected, version)

    def test_workaround_defaults_follow_gamescope(self):
        with patch.object(capabilities, "gamescope_version", return_value="3.16.30.2"):
            with patch("lsfg_vk.wrapper_service.gamescope_wsi_ready", side_effect=lambda: capabilities.gamescope_wsi_ready()):
                state = WrapperService.default_state()
        self.assertTrue(state["disableGamescopeWsi"])
        self.assertTrue(state["disableHdr"])
        with patch("lsfg_vk.wrapper_service.gamescope_wsi_ready", return_value=True):
            state = WrapperService.default_state()
        self.assertFalse(state["disableGamescopeWsi"])
        self.assertFalse(state["disableHdr"])

    def _versions(self, running, outputs):
        run = lambda args, **_: Mock(stdout="", stderr=outputs[args[0]])
        return patch.object(capabilities, "_running_gamescope_binary", return_value=running), \
            patch.object(capabilities.shutil, "which", return_value="/usr/bin/gamescope"), \
            patch.object(capabilities.subprocess, "run", side_effect=run)

    def test_installed_binary_without_running_compositor(self):
        outputs = {"/usr/bin/gamescope": "gamescope version 3.16.30.2 (gcc 15.1.1)\n"}
        running, which, run = self._versions(None, outputs)
        with running, which, run:
            self.assertEqual(capabilities.gamescope_version(), "3.16.30.2")

    def test_running_compositor_wins_over_installed(self):
        outputs = {
            "/home/deck/override/gamescope": "[gamescope] [Info]  console: gamescope version 3.17.2 (gcc 16.2.1)\n",
            "/usr/bin/gamescope": "gamescope version 3.16.30.2 (gcc 15.1.1)\n",
        }
        running, which, run = self._versions("/home/deck/override/gamescope", outputs)
        with running, which, run:
            self.assertEqual(capabilities.gamescope_version(), "3.17.2")


if __name__ == "__main__":
    unittest.main()
