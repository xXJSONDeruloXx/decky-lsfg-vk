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

from lsfg_vk.config_schema import ConfigurationManager
from lsfg_vk.configuration import ConfigurationService


class ConfigurationProfileTests(unittest.TestCase):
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

    def test_hybrid_modes(self):
        modes = {"11": "hybrid4", "22": "hybrid31", "33": "tier2", "44": "auto31"}
        for app, mode in modes.items():
            config = {"hexagon_mode": mode, "model": "lsfg-3.1", "hexagon_auto": False}
            self.assertTrue(self.service.update_game_config(app, app, config)["success"])
        for profile in tomllib.loads(self.service.config_file_path.read_text(encoding="utf8"))["profile"]:
            self.assertNotIn("hexagon_mode", profile)
        for game in self.service.get_game_configs()["games"]:
            self.assertEqual(game["config"]["hexagon_mode"], modes[game["appid"]])
            self.assertEqual(game["config"]["model"], "lsfg-3.1")
            self.assertFalse(game["config"]["hexagon_auto"])
        with self.assertRaises(ValueError):
            ConfigurationManager.validate_config({"hexagon_mode": "other"})

    def test_adaptive_fps_round_trip_and_gpu_fallback(self):
        targets = {"11": 60, "22": 120, "33": 0, "44": 90}
        for app, fps in targets.items():
            config = {"multiplier": 2, "hexagon_auto": False}
            if fps:
                config["target_fps"] = fps
            self.assertTrue(self.service.update_game_config(app, app, config)["success"])
        content = self.service.config_file_path.read_text(encoding="utf8")
        self.assertEqual(content.count("# decky: target_fps"), 3)
        for profile in tomllib.loads(content)["profile"]:
            self.assertNotIn("target_fps", profile)
            self.assertEqual(profile["multiplier"], 2)
        games = {game["appid"]: game["config"] for game in self.service.get_game_configs()["games"]}
        self.assertEqual({app: cfg["target_fps"] for app, cfg in games.items()}, targets)
        self.assertFalse(games["11"]["hexagon_auto"])
        games["11"]["target_fps"] = 0
        self.assertTrue(self.service.update_game_config("11", "11", games["11"])["success"])
        self.assertNotIn("target_fps = 60", self.service.config_file_path.read_text(encoding="utf8"))
        for invalid in (False, 60.5, "120", 100, -1, None):
            with self.assertRaises(ValueError):
                ConfigurationManager.validate_config({"target_fps": invalid})

    def test_fixed_hexagon_multiplier_is_per_game_and_gpu_compatible(self):
        self.assertTrue(self.service.update_game_config("11", "Fixed", {"multiplier": 3, "hexagon_auto": False})["success"])
        self.assertTrue(self.service.update_game_config("22", "Auto", {"multiplier": 4})["success"])
        text = self.service.config_file_path.read_text(encoding="utf-8")
        for profile in tomllib.loads(text)["profile"]:
            self.assertNotIn("hexagon_auto", profile)
        games = {g["appid"]: g["config"] for g in self.service.get_game_configs()["games"]}
        self.assertFalse(games["11"]["hexagon_auto"])
        self.assertTrue(games["22"]["hexagon_auto"])
        self.assertEqual(games["11"]["multiplier"], 3)
        self.assertTrue(self.service.update_game_config("11", "Fixed", {**games["11"], "hexagon_auto": True})["success"])
        self.assertNotIn("hexagon_auto", self.service.config_file_path.read_text(encoding="utf-8"))

    def test_selector_only_profile_survives_round_trip(self):
        content = """version = 2

[global]
allow_fp16 = true

[[profile]]
name = "flatpak:org.example.Game"
pacing_mode = "vsync"
multiplier = 3
flow_scale = 0.8
performance_mode = false
override_present_mode = true
preserve_swapchain_image_count = false
"""
        parsed = ConfigurationManager.parse_toml_content_multi_profile(content)
        self.assertIn("flatpak:org.example.Game", parsed["profiles"])
        self.assertEqual(parsed["profiles"]["flatpak:org.example.Game"]["active_in"], [])
        rendered = ConfigurationManager.generate_toml_content_multi_profile(parsed)
        reparsed = ConfigurationManager.parse_toml_content_multi_profile(rendered)
        self.assertEqual(reparsed["profiles"]["flatpak:org.example.Game"]["multiplier"], 3)

    def test_legacy_config_resets_to_v2_without_deleting_flatpak_state(self):
        self.service.config_dir.mkdir(parents=True)
        self.service.config_file_path.write_text(
            'version = 1\n\n[global]\nallow_fp16 = false\n',
            encoding="utf-8",
        )
        state_path = self.service.config_dir / "flatpak_state.json"
        state_path.write_text('{"prepared_apps": {}}\n', encoding="utf-8")
        backup_path = self.service.config_dir / "flatpak-overrides" / "com.example.Game.ini"
        backup_path.parent.mkdir(parents=True)
        backup_path.write_text("[Environment]\nKEEP=yes\n", encoding="utf-8")

        result = self.service.get_game_configs()

        self.assertTrue(result["success"])
        self.assertEqual(result["games"], [])
        self.assertEqual(result["global_config"], {"dll": "", "no_fp16": False, "debug_log": False})
        self.assertTrue(self.service.config_file_path.read_text(encoding="utf-8").startswith("version = 2\n"))
        self.assertEqual(self.service._get_profile_data(), self.service._default_data())
        self.assertEqual(state_path.read_text(encoding="utf-8"), '{"prepared_apps": {}}\n')
        self.assertEqual(backup_path.read_text(encoding="utf-8"), "[Environment]\nKEEP=yes\n")
        self.runtime.validate_config_content.assert_not_called()

    def test_unversioned_config_resets_to_v2_defaults(self):
        self.service.config_dir.mkdir(parents=True)
        self.service.config_file_path.write_text(
            '[global]\nallow_fp16 = false\n',
            encoding="utf-8",
        )

        data = self.service._get_profile_data()

        self.assertEqual(data, self.service._default_data())
        self.assertTrue(self.service.config_file_path.read_text(encoding="utf-8").startswith("version = 2\n"))

    def test_future_config_version_is_preserved(self):
        self.service.config_dir.mkdir(parents=True)
        original = "version = 3\n\n[global]\nallow_fp16 = true\n"
        self.service.config_file_path.write_text(original, encoding="utf-8")

        result = self.service.get_game_configs()

        self.assertFalse(result["success"])
        self.assertEqual(result["error"], "unsupported lsfg-vk configuration version")
        self.assertEqual(self.service.config_file_path.read_text(encoding="utf-8"), original)

    def test_game_title_with_emoji_survives_round_trip(self):
        title = "Tavern Keeper 🍻"
        result = self.service.update_game_config("436780", title, {"multiplier": 2})

        self.assertTrue(result["success"])
        self.assertEqual(self.service._get_profile_data()["profiles"][title]["active_in"], ["436780"])

    def test_game_reset_all_preserves_flatpak_profiles(self):
        self.service.update_game_config("123", "Steam Game", {"multiplier": 2})
        self.service.update_flatpak_config("org.example.Game", {"multiplier": 3})

        result = self.service.reset_all_game_configs()
        data = self.service._get_profile_data()

        self.assertTrue(result["success"])
        self.assertNotIn("Steam Game", data["profiles"])
        self.assertIn("flatpak:org.example.Game", data["profiles"])
        self.assertEqual(data["profiles"]["flatpak:org.example.Game"]["multiplier"], 3)

    def test_scoped_game_reset_is_one_write_and_preserves_other_profiles(self):
        self.service.update_game_config("123", "Steam Game", {"multiplier": 2})
        self.service.update_game_config("456", "Non-Steam Game", {"multiplier": 3})
        self.service.update_flatpak_config("org.example.Game", {"multiplier": 4})

        with patch.object(self.service, "_save_profile_data", wraps=self.service._save_profile_data) as save:
            result = self.service.reset_game_configs(["123"])

        data = self.service._get_profile_data()
        self.assertTrue(result["success"])
        self.assertEqual(save.call_count, 1)
        self.assertNotIn("Steam Game", data["profiles"])
        self.assertIn("Non-Steam Game", data["profiles"])
        self.assertIn("flatpak:org.example.Game", data["profiles"])

    def test_flatpak_reset_all_preserves_steam_profiles(self):
        self.service.update_game_config("123", "Steam Game", {"multiplier": 2})
        self.service.update_flatpak_config("org.example.Game", {"multiplier": 3})

        result = self.service.reset_all_flatpak_configs()
        data = self.service._get_profile_data()

        self.assertTrue(result["success"])
        self.assertIn("Steam Game", data["profiles"])
        self.assertNotIn("flatpak:org.example.Game", data["profiles"])

    def test_global_config_update_does_not_change_profile_values(self):
        self.service.update_game_config("123", "Steam Game", {"multiplier": 2})

        result = self.service.update_global_config({"no_fp16": True})
        data = self.service._get_profile_data()

        self.assertTrue(result["success"])
        self.assertTrue(result["global_config"]["no_fp16"])
        self.assertTrue(data["global_config"]["no_fp16"])
        self.assertEqual(data["profiles"]["Steam Game"]["multiplier"], 2)

    def test_profile_update_cannot_overwrite_global_fp16_setting(self):
        self.service.update_global_config({"no_fp16": True})

        self.service.update_game_config("123", "Steam Game", {"multiplier": 3, "no_fp16": False})

        data = self.service._get_profile_data()
        self.assertTrue(data["global_config"]["no_fp16"])


if __name__ == "__main__":
    unittest.main()
