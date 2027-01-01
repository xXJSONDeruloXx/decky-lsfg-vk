import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import types
import unittest
from unittest.mock import Mock, patch

sys.modules.setdefault("decky", types.SimpleNamespace(DECKY_USER_HOME="/home/deck", logger=Mock()))
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "py_modules"))
from lsfg_vk.wrapper_service import WrapperService


class HexagonTests(unittest.TestCase):
    def setUp(self):
        self.enterContext(patch("lsfg_vk.wrapper_service.gamescope_wsi_ready", return_value=True))

    def test_imported_arm_profile_on_x86(self):
        service = WrapperService()
        state = service.default_state()
        with patch("lsfg_vk.wrapper_service.host_is_aarch64", return_value=False):
            self.assertEqual(service._state_lines(state), service._state_lines(dict(state, useHexagon=True)))

    @patch("lsfg_vk.wrapper_service.host_is_aarch64", return_value=True)
    def test_optional_flag_scoped_to_one_game(self, _arm64):
        service = WrapperService()
        defaults = service.default_state()
        original = service._state_lines(defaults)
        self.assertNotIn("hexagon", "\n".join(original))
        self.assertEqual(original, service._state_lines(dict(defaults, useHexagon=False)))
        with self.assertRaises(ValueError):
            service._validate_state(dict(defaults, useHexagon="1"))
        with patch("lsfg_vk.wrapper_service.SteamService._lossless_scaling_path", return_value=None):
            state = service._validate_state(dict(defaults, useHexagon=True, dxvkFrameRate=30))
            wrapper = service._render_wrapper({"apps": {"1": {"state": defaults}, "2": {"state": state}}})
        self.assertNotIn("hexagon", wrapper.split("  2)")[0])
        self.assertLess(wrapper.index("export DXVK_CONFIG"), wrapper.index("exec /bin/sh"))

    def test_steam_launch(self):
        shell = "C:/Program Files/Git/bin/sh.exe" if os.name == "nt" else "/bin/sh"
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            for name in ("Lossless.dll", "libdecky_hexagon.so", "libthorflow_skel.so", "layer.json"):
                (folder / name).touch()
            shutil.copyfile(ROOT / "native/hexagon/launch", folder / "launch")
            probe = 'if [ "$1" = --launch ]; then shift; exec "$@"; fi; exit "$PROBE_RESULT"'
            for name, cmd in (("uname", "echo aarch64"), ("grep", "exit 1"), ("probe", probe)):
                script = folder / name
                script.write_bytes(("#!/bin/sh\n" + cmd + "\n").encode())
                script.chmod(0o755)
            hybrid = folder / "hybrid"
            hybrid.mkdir()
            for name in ("probe", "libdecky_hexagon.so", "libthorflow_skel.so", "layer.json"):
                shutil.copy(folder / name, hybrid / name)
            (folder / "lsfg-vk.dll").touch()
            (folder / "profile").write_text(
                '[[profile]]\nactive_in = ["123"]\n# decky: hexagon_mode = "hybrid4"\n'
                '[[profile]]\nactive_in = ["12"]\n# decky: hexagon_mode = "hybrid31"\n'
            )
            for app, model, result in [("123", "4", "0"), ("12", "3.1", "0"), ("1", "", "0"), ("123", "", "1")]:
                command = """
                export PATH="$PWD:/usr/bin:/bin" HOME="$PWD" LSFGVK_CONFIG="$PWD/profile"
                unset DECKY_FG_DLL DECKY_FG_MODEL DISABLE_LSFGVK
                /bin/sh ./launch "$PWD/Lossless.dll" /bin/sh -c 'if [ "$DISABLE_LSFGVK" = 1 ]; then echo "$DECKY_FG_MODEL"; fi'
                """
                output = subprocess.run([shell, "-c", command], cwd=tmp, capture_output=True, text=True,
                                        env=dict(os.environ, SteamAppId=app, PROBE_RESULT=result), check=True)
                self.assertEqual(output.stdout.strip(), model, output.stderr)
            for result, fg, sr, fsr, expected in [
                ("0", "0", "0", "0", "1|Vela:VK_LAYER_DECKY_hexagon|0|keep this"),
                ("1", "0", "0", "0", "|Vela|0|keep this"),
                ("0", "0", "1", "0", "1|Vela:VK_LAYER_DECKY_hexagon|1|keep this"),
                ("0", "0", "1", "1", "1|Vela:VK_LAYER_DECKY_hexagon|1|keep this"),
                ("0", "0", "0", "1", "1|Vela:VK_LAYER_DECKY_hexagon|0|keep this"),
                ("0", "1", "1", "1", "1|Vela|1|keep this"),
            ]:
                with self.subTest(result=result, fg=fg, sr=sr, fsr=fsr):
                    command = """
                    export PATH="$PWD:/usr/bin:/bin" HOME="$PWD" VK_INSTANCE_LAYERS=Vela
                    unset DISABLE_LSFGVK DECKY_FG_DLL
                    /bin/sh ./launch "$PWD/Lossless.dll" /bin/sh -c 'echo "$DISABLE_LSFGVK|$VK_INSTANCE_LAYERS|$VELA_NPUSR|$1"' game 'keep this'
                    """
                    output = subprocess.run([shell, "-c", command], cwd=tmp,
                                            env=dict(os.environ, PROBE_RESULT=result, VELA_NPUFG=fg, VELA_FG="0",
                                                     VELA_NPUSR=sr, VELA_NPU=fsr, VELA_NPUSR_MODEL="off"),
                                            capture_output=True, text=True, check=True)
                    self.assertEqual(output.stdout.strip(), expected, output.stderr)


class StatusTests(unittest.TestCase):
    def setUp(self):
        from lsfg_vk.hexagon_status import read_hexagon_status
        import time
        self.home = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.path = self.home / ".cache/decky-hexagon/status-123.json"
        self.path.parent.mkdir(parents=True)
        self.read = lambda appid="123": read_hexagon_status(self.home, appid)
        self.sample = dict(state="active", model="3.1", time_ns=time.monotonic_ns(),
                           inputs=30, generated=25, elapsed_ms=1000, target=4, rate=2)

    def save(self, **changes):
        import json
        self.path.write_text(json.dumps(dict(self.sample, **changes)))

    def test_only_recent_submitted_frames_count(self):
        self.save()
        self.assertEqual(self.read(), dict(state="active", model="3.1", rate=2, target=4,
                                            source=30, generated=25, submitted=55))
        self.assertEqual(self.read("12"), {"state": "idle"})
        self.assertEqual(self.read("../123"), {"state": "idle"})
        self.save(model="4")
        self.assertEqual(self.read()["model"], "4")
        for change in (dict(model="5"), dict(generated=0), dict(time_ns=0), dict(time_ns=10**25),
                       dict(generated=91), dict(elapsed_ms=0), dict(state="idle")):
            self.save(**change)
            self.assertEqual(self.read(), {"state": "idle"})

    def test_inactive_states(self):
        self.assertEqual(self.read(), {"state": "idle"})
        self.path.write_text("{")
        self.assertEqual(self.read(), {"state": "idle"})
        for state in ("off", "waiting", "starting"):
            self.save(state=state, model="3.1")
            self.assertEqual(self.read(), {"state": state, "model": "3.1"})
        self.save(state="ready", generated=0)
        self.assertEqual(self.read()["submitted"], 30)
