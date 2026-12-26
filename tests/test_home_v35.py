"""Source checks for the Darwin V3.5 design (iOS 18 Home, Game Center, App
Library, Control Center, NanoNET phone pairing, background audio, installer)."""
from pathlib import Path
import ast
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
HOME = ROOT / "launcher/source/apps/home/home.c"
ITUNES = ROOT / "launcher/source/apps/itunes/itunes.c"
OVERLAY = ROOT / "launcher/source/nanoapps-overlay"
INSTALLER = ROOT / "scripts/windows-installer"


class HomeLayoutTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.c = HOME.read_text(encoding="utf-8")

    def test_ios18_grid_with_widgets_on_page_one(self):
        self.assertRegex(self.c, r"#define GRID_COLS\s+4\b")
        self.assertRegex(self.c, r"#define GRID_ROWS\s+6\b")
        self.assertRegex(self.c, r"#define WIDGET_SLOTS\s+8\b")
        self.assertIn("static void home_widgets_draw", self.c)

    def test_home_layout_v4_converts_v3(self):
        self.assertIn('#define HOME_MAGIC     0x344D4F48u /* "HOM4"', self.c)
        self.assertIn("HOME_MAGIC_V3", self.c)

    def test_game_center_and_app_library(self):
        self.assertIn('"darwin.games"', self.c)
        self.assertIn("case SP_GAMES:     sp_build_games(p); break;", self.c)
        self.assertIn("static void library_build(lv_obj_t *tile)", self.c)
        self.assertIn("static void show_app_sheet", self.c)

    def test_default_launcher_switch_is_backed_by_homeboot(self):
        self.assertIn('sp_switch(p, "Default Launcher", hb_fs_exists(BOOT_PATH), act_default_launcher);', self.c)

    def test_home_button_and_control_center_pull(self):
        self.assertIn("HB_LAUNCHER_ACTION_HOME", self.c)
        self.assertIn("static void cc_pull_poll(void)", self.c)

    def test_initialised_statics_are_reset_on_reentry(self):
        # The resident keeps the arena but does not re-copy .data on re-entry.
        self.assertIn("static void reset_initialised_state(void)", self.c)

    def test_pair_a_phone_page_uses_nanonet(self):
        self.assertIn("SP_PHONE, SP_COUNT };", self.c)
        page = self.c.split("static void sp_build_phone(spage_t *p)", 1)[1].split("\n}\n", 1)[0]
        for call in ("bt_get_status", "bt_get_devices", "pin_request"):
            self.assertIn(call, page)
        self.assertIn("a->bt_start()", self.c.split("static void act_nn_scan", 1)[1].split("\n}\n", 1)[0])

    def test_music_session_comes_from_background_audio(self):
        for fn in ("media_has_session", "media_title", "media_toggle"):
            self.assertRegex(self.c, r"static \w[\w\s\*]*\b%s\(" % fn)

    def test_player_color_setting(self):
        self.assertIn('"Apple Music Red"', self.c)
        self.assertIn('"Spotify Green"', self.c)


class ITunesTests(unittest.TestCase):
    def test_background_audio_keeps_playing(self):
        c = ITUNES.read_text(encoding="utf-8")
        self.assertIn("HB_PREPARE_KEEP_PLAYING", c)
        self.assertIn("cf_frame()", c)


class ResidentTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.r = (OVERLAY / "system/silver_resident/silver_resident.c").read_text(encoding="utf-8")

    def test_global_home_key_hook(self):
        self.assertIn('"HandleHomeButtonUp"', self.r)
        self.assertIn("0x0823e521", self.r.lower())

    def test_stale_and_covered_views_are_ignored(self):
        self.assertIn("s_covered_view", self.r)
        self.assertIn('"XSTALE', self.r)

    def test_panel_lights_only_once_darwin_fills_the_screen(self):
        self.assertIn("s_frame_full", self.r)

    def test_background_audio_owner_is_kept_loaded(self):
        self.assertIn("hb_bg_tick", self.r)
        self.assertIn("HB_PREPARE_KEEP_PLAYING", self.r)


class InstallerTests(unittest.TestCase):
    def test_installer_sources_parse(self):
        for name in ("darwin_installer.py", "nanoapps_setup.py"):
            ast.parse((INSTALLER / name).read_text(encoding="utf-8"))

    def test_nanoapps_release_is_pinned_with_hashes(self):
        s = (INSTALLER / "nanoapps_setup.py").read_text(encoding="utf-8")
        self.assertRegex(s, r'RELEASE = "build-[0-9a-f]{40}"')
        self.assertEqual(len(re.findall(r'"[0-9a-f]{64}"', s)), 2)
        self.assertIn("FAMILY = {37: \"2012\", 39: \"2015\"}", s)

    def test_installer_keeps_homeboot_choice(self):
        s = (INSTALLER / "darwin_installer.py").read_text(encoding="utf-8")
        self.assertIn("if not hb.exists():", s)


if __name__ == "__main__":
    unittest.main()
