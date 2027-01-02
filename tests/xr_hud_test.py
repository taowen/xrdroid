"""Device-free checks for the OpenXR HUD debugging workflow."""
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from tools.android import xr_hud as hud


class HudTests(unittest.TestCase):
    def test_playback_report_omits_unrelated_log_content(self):
        lines = ("Host switch resumed -> 2D(StubActivity2D)\n"
                 "other details\nonPaused()\nonPlaying(role=PRIMARY)\n")
        with patch.object(hud.subprocess, "check_output", return_value=lines):
            self.assertEqual(hud.playback_after_switch("serial", "30", "01-02 12:00:00.000"),
                             ["Host switch resumed -> 2D", "onPaused()", "onPlaying(role=PRIMARY)"])

    def test_controller_pairing(self):
        actions = {"aim": 4, "grip": 4, "select": 1, "select_strength": 2}
        self.assertEqual(hud.xr.pose_commands(actions, .25, -.5, 700, "left"),
                         ["aim left 700 0.25 -0.5 1", "grip left 700 0.25 -0.5 1"])
        self.assertEqual(hud.xr.press_commands(actions, 150, extra=["select_strength", "select"]),
                         ["select right 150 1 0 0", "select_strength right 150 1 0 0"])
        self.assertEqual(hud.xr.press_commands({"select": 1}, 150), ["select right 150 1 0 0"])

    def test_new_session_forgets_actions(self):
        self.assertEqual(hud.xr.parse_actions(["DEBUG input enabled for 1-1",
                                               "DEBUG input action old type=1"], "1-2"), {})
        self.assertEqual(hud.xr.parse_actions(["DEBUG input action old type=1",
                                               "DEBUG input enabled for 1-2",
                                               "DEBUG input action aim type=4"]), {"aim": 4})

    def test_incomplete_dump_is_not_returned(self):
        with patch.object(hud.xr, "write_command"), patch.object(hud.xr.time, "sleep"), \
                patch.object(hud.xr, "adb_shell", side_effect=[
                    "old", "old\nDEBUG layers count=1", "old\nDEBUG layers count=1\nDEBUG layer 0 QUAD"]):
            self.assertEqual(hud.xr.dump_layers("test", "path"),
                             ["DEBUG layers count=1", "DEBUG layer 0 QUAD"])

    def test_sibling_pid(self):
        ps = ("PID USER NAME\n10 u0_a1 com.xrdroid.venture\n"
              "20 u0_a1 com.xrdroid.venture:expansions\n30 u0_a1 guest")
        with patch.object(hud.xr, "adb_shell", side_effect=["", "", ps, "input debug session 30-90 ready"]):
            self.assertEqual(hud.xr.find_guest_pid("serial"), "30")

    def test_guarded_press(self):
        for score, host, expected, success in [
            (.15, "StubActivity", False, False),
            (.99, "StubActivity", True, False),
            (.99, "StubActivity2D", True, True),
        ]:
            with self.subTest(score=score, host=host), tempfile.TemporaryDirectory() as temp:
                args = ["xr_hud", "--serial", "serial", "--aim", ".1", "-.5",
                        "--out", str(Path(temp) / "run"), "--press-if", __file__,
                        "--roi", "450", "280", "26", "32", "--expect-panel"]
                actions = {"aim": 4, "grip": 4, "select": 1}
                with patch.object(sys, "argv", args), patch.object(hud.time, "sleep"), \
                        patch.object(hud, "capture"), patch.object(hud, "similarity", return_value=score), \
                        patch.object(hud, "current_host", side_effect=["StubActivity", "StubActivity", host]), \
                        patch.object(hud.xr, "find_guest_pid", return_value="30"), \
                        patch.object(hud.xr, "find_session", return_value="30-90"), \
                        patch.object(hud.xr, "ensure_session", return_value=("30-90", [], actions)), \
                        patch.object(hud.xr, "adb_shell", side_effect=lambda s, c, *a:
                                     "30" if c.startswith("pidof") else "30-90") as shell, \
                        patch.object(hud.xr, "dump_layers", return_value=[]), \
                        patch.object(hud.xr, "write_command") as write:
                    if success:
                        hud.main()
                    else:
                        with self.assertRaises(SystemExit):
                            hud.main()
                    self.assertEqual(any("select right" in str(c) for c in write.call_args_list), expected)
                    shell.assert_called_with("serial", "setprop", hud.xr.PROP, "off")


if __name__ == "__main__":
    unittest.main()
