import importlib.machinery
import importlib.util
import json
import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

SCRIPT_PATH = Path(__file__).resolve().parent.parent / "scripts" / "sunshine-display-ctl"


def load_module():
    loader = importlib.machinery.SourceFileLoader("sunshine_display_ctl", str(SCRIPT_PATH))
    spec = importlib.util.spec_from_loader(loader.name, loader)
    module = importlib.util.module_from_spec(spec)
    loader.exec_module(module)
    return module


class TestDisplayCtl(unittest.TestCase):
    def setUp(self):
        self.tmpdir = tempfile.TemporaryDirectory()
        self.state_file = Path(self.tmpdir.name) / "state.json"
        self.kscreen_outputs = [
            {"name": "DP-1", "enabled": True, "primary": True, "currentMode": "1920x1080@60"},
            {"name": "HDMI-A-1", "enabled": True, "primary": False, "currentMode": "1920x1080@60"},
        ]

    def tearDown(self):
        self.tmpdir.cleanup()

    def test_expand_accumulates_clients(self):
        mod = load_module()
        with patch.object(mod, "get_outputs", return_value=self.kscreen_outputs), \
             patch.object(mod, "apply_kscreen") as mock_apply:
            mod.handle_mode("expand", client_id="phone-a", width=2400, height=1080, state_path=self.state_file)
            mod.handle_mode("expand", client_id="tablet-b", width=2560, height=1600, state_path=self.state_file)

        state = json.loads(self.state_file.read_text())
        self.assertEqual(set(state["sessions"].keys()), {"phone-a", "tablet-b"})
        self.assertEqual(state["active_exclusive"], None)
        self.assertTrue(mock_apply.called)

    def test_host_only_overrides_previous_expand_and_disables_physical(self):
        mod = load_module()
        with patch.object(mod, "get_outputs", return_value=self.kscreen_outputs), \
             patch.object(mod, "apply_kscreen") as mock_apply:
            mod.handle_mode("expand", client_id="phone-a", width=2400, height=1080, state_path=self.state_file)
            mod.handle_mode("host-only", client_id="phone-b", width=2340, height=1080, state_path=self.state_file)

        state = json.loads(self.state_file.read_text())
        self.assertEqual(state["active_exclusive"], "phone-b")
        self.assertEqual(state["sessions"]["phone-b"]["width"], 2340)
        self.assertEqual(state["sessions"]["phone-b"]["height"], 1080)
        # Deve ter passado comandos desabilitando DP-1 e HDMI-A-1
        last_args = mock_apply.call_args[0][0]
        self.assertIn("output.DP-1.disable", last_args)
        self.assertIn("output.HDMI-A-1.disable", last_args)

    def test_restore_re_enables_physical_outputs(self):
        mod = load_module()
        with patch.object(mod, "get_outputs", return_value=self.kscreen_outputs), \
             patch.object(mod, "apply_kscreen") as mock_apply:
            mod.handle_mode("host-only", client_id="phone-b", width=2340, height=1080, state_path=self.state_file)
            mod.handle_restore(client_id="phone-b", state_path=self.state_file)

        state = json.loads(self.state_file.read_text())
        self.assertIsNone(state["active_exclusive"])
        self.assertNotIn("phone-b", state["sessions"])
        last_args = mock_apply.call_args[0][0]
        self.assertIn("output.DP-1.enable", last_args)
        self.assertIn("output.HDMI-A-1.enable", last_args)

    def test_flatpak_uses_host_spawn_and_non_flatpak_does_not(self):
        mod = load_module()
        fake_res = type("Res", (), {"returncode": 0, "stdout": '{"outputs":[]}'})()

        with patch.dict(os.environ, {"FLATPAK_ID": "dev.lizardbyte.app.Sunshine"}), \
             patch.object(mod.subprocess, "run", return_value=fake_res) as mock_run:
            mod.get_outputs()
            mod.apply_kscreen(["output.DP-1.enable"])

        self.assertEqual(
            mock_run.call_args_list[0][0][0],
            ["flatpak-spawn", "--host", "kscreen-doctor", "-j"],
        )
        self.assertEqual(
            mock_run.call_args_list[1][0][0],
            ["flatpak-spawn", "--host", "kscreen-doctor", "output.DP-1.enable"],
        )

        with patch.dict(os.environ, {"FLATPAK_ID": ""}), \
             patch.object(mod.subprocess, "run", return_value=fake_res) as mock_run:
            mod.get_outputs()
            mod.apply_kscreen(["output.DP-1.enable"])

        self.assertEqual(mock_run.call_args_list[0][0][0], ["kscreen-doctor", "-j"])
        self.assertEqual(mock_run.call_args_list[1][0][0], ["kscreen-doctor", "output.DP-1.enable"])


if __name__ == "__main__":
    unittest.main()
