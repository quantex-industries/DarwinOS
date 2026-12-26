from pathlib import Path
import re
import struct
import unittest

ROOT = Path(__file__).resolve().parents[1]
HOME = ROOT / "launcher/source/apps/home/home.c"
ICONS = ROOT / "launcher/source/apps/home/home_icons_mask.h"
WALLPAPER_FAMILIES = (
    "01_alpine_dawn", "02_underwater_teal", "03_misty_forest", "04_iridescent_glass", "05_night_summit",
    "06_pastel_glass", "07_aurora_bloom", "08_peach_glow", "09_blue_hour", "10_desert_dusk",
)
DEPTH_FAMILIES = WALLPAPER_FAMILIES   # every wallpaper has a lock-screen depth mask (V3.5)


# V3.2 layout checks (3x4 grid, three-slot Dock, white icon masks, old Settings
# rows) were retired with the V3.5 redesign; tests/test_home_v35.py covers it.
class HomeGridTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.c = HOME.read_text(encoding="utf-8")
        cls.h = ICONS.read_text(encoding="utf-8")

    def test_v32_migrates_both_wallpapers_to_first_asset_once(self):
        self.assertIn("#define WALL_DEFAULTS_MARK 0xD3u", self.c)
        self.assertIn("if (s_cfg.reserved[0] != WALL_DEFAULTS_MARK)", self.c)
        self.assertIn("s_cfg.home_wall = 0;", self.c)
        self.assertIn("s_cfg.lock_wall = 0;", self.c)
        self.assertIn("s_cfg.reserved[0] = WALL_DEFAULTS_MARK;", self.c)
        self.assertIn("cfg_save();", self.c.split("static void cfg_load(void)", 1)[1].split("static void cfg_save(void)", 1)[0])

    def test_no_orphan_static_tint_helper_remains(self):
        # NanoApps builds with warnings promoted to errors; an unreferenced static
        # helper triggers -Werror=unused-function.
        self.assertNotIn("tint_color", self.c)

    def test_desktop_manager_requires_v3_proofs(self):
        desktop = (ROOT / "desktop/src/main.rs").read_text(encoding="utf-8")
        self.assertIn('"DARWIN_RESIDENT_V3"', desktop)
        self.assertIn('"DARWIN_BOOT_V3"', desktop)
        self.assertNotIn('"DARWIN_RESIDENT_V2"', desktop)
        self.assertNotIn('"DARWIN_BOOT_V2"', desktop)

    def test_optional_ios_payload_detection_is_safe_with_bash_set_e(self):
        build = (ROOT / "scripts/build-darwin-wsl.sh").read_text(encoding="utf-8")
        scan = build.split("if python3 - \"$DRIVE/Apps\" <<'PYIOS'", 1)[1].split("PYIOS", 1)[0]
        self.assertIn("manifest.read_bytes()", scan)
        self.assertNotIn("read_bytes()[:512]", scan)
        self.assertIn("then\n  mkdir -p \"$DRIVE/iOS\"", build)
        self.assertNotIn("IOS_SCAN=$?", build)

    def test_bridge_requires_v3_and_queues_app_launch(self):
        self.assertIn("hb_shared->launcher.magic == HB_LAUNCHER_API_MAGIC", self.c)
        self.assertIn("hb_launcher_request(s_apps[idx].sbid)", self.c)
        self.assertIn("launcher_bridge_state()", self.c)
        self.assertIn('"Resident V3 not active. Firmware update did not take."', self.c)
        self.assertIn('"Resident lacks the Darwin LHB3 launch API."', self.c)
        self.assertIn('n == (uint32_t)(sizeof(proof_text) - 1u)', self.c)
        patcher = (ROOT / "launcher/scripts/apply-v2.py").read_text(encoding="utf-8")
        self.assertIn("0x3342484C", patcher)
        self.assertIn('if (hb_resident_launcher_dispatch(self)) return 1;', patcher)
        self.assertIn('"DARWIN_RESIDENT_V3"', patcher)

    def test_wallpaper_strips_fit_the_nanoapps_decoder_limit(self):
        wallpaper_dir = ROOT / "launcher/assets/wallpapers"
        families = WALLPAPER_FAMILIES
        strips = []
        for family in families:
            for part in range(1, 7):
                path = wallpaper_dir / f"{family}_{part:02d}.bmp"
                self.assertTrue(path.is_file(), f"Missing required strip: {path.name}")
                data = path.read_bytes()
                self.assertLessEqual(len(data), 64 * 1024, path.name)
                self.assertEqual(data[:2], b"BM")
                self.assertEqual(struct.unpack_from("<I", data, 2)[0], len(data))
                self.assertEqual(struct.unpack_from("<i", data, 18)[0], 240)
                self.assertEqual(abs(struct.unpack_from("<i", data, 22)[0]), 72)
                self.assertEqual(struct.unpack_from("<H", data, 28)[0], 24)
                strips.append(path)
        self.assertEqual(len(strips), 6 * len(families))
        for family in families:
            thumb = wallpaper_dir / f"thumb_{family}.bmp"
            self.assertTrue(thumb.is_file(), f"Missing preview: {thumb.name}")
            self.assertLessEqual(thumb.stat().st_size, 64 * 1024, thumb.name)

    def test_wallpaper_table_matches_assets_and_depth_masks_are_valid(self):
        wallpaper_dir = ROOT / "launcher/assets/wallpapers"
        self.assertRegex(self.c, r"#define WALL_COUNT[ ]+%d(?![0-9])" % len(WALLPAPER_FAMILIES))
        for family in WALLPAPER_FAMILIES:
            self.assertIn(f'WALL_STRIPS("{family}")', self.c)
            self.assertIn(f'WALL_DIR "thumb_{family}.bmp"', self.c)
        self.assertNotIn("> 3) s_cfg.home_wall", self.c)
        for family in DEPTH_FAMILIES:
            self.assertIn(f'WALL_DIR "{family}_depth.bin"', self.c)
            data = (wallpaper_dir / f"{family}_depth.bin").read_bytes()
            magic, clock_y, x, y, w, h, _ = struct.unpack_from("<4sHHHHHH", data)
            self.assertEqual(magic, b"DDP1")
            self.assertEqual(len(data), 16 + w * h)
            self.assertLessEqual(x + w, 240)
            self.assertLessEqual(y + h, 432)
            # band covers the lower part of the 55 px clock digits only
            self.assertGreaterEqual(y, clock_y)
            self.assertLessEqual(y + h, clock_y + 56)

    def test_wallpaper_edges_have_no_white_gutter_lines(self):
        wallpaper_dir = ROOT / "launcher/assets/wallpapers"
        def rows(path):
            data = path.read_bytes()
            off = struct.unpack_from("<I", data, 10)[0]
            stride = 240 * 3
            return [data[off + r * stride: off + (r + 1) * stride] for r in range(72)]
        for family in WALLPAPER_FAMILIES:
            top = rows(wallpaper_dir / f"{family}_01.bmp")[::-1]   # bottom-up file
            first, second = top[0], top[1]
            mean = lambda b: sum(b) / len(b)
            self.assertLess(abs(mean(first) - mean(second)), 12.0, family)
            left = [r[0:3] for r in top]
            near = [r[6:9] for r in top]
            self.assertLess(abs(mean(b"".join(left)) - mean(b"".join(near))), 12.0, family)

    def test_search_keyboard_is_page_scoped_and_dismissed_on_selection(self):
        changed = self.c.split("static void home_page_changed(lv_event_t *e)", 1)[1].split("static void show_home(void)", 1)[0]
        self.assertIn("lv_tileview_get_tile_active(s_home_tileview) == s_search_tile", changed)
        result = self.c.split("static void search_result_click(lv_event_t *e)", 1)[1].split("static void dock_slot_click", 1)[0]
        self.assertIn("search_keyboard_set_visible(0);", result)
        self.assertIn("search_keyboard_set_visible(1);", self.c.split("static void search_box_activate", 1)[1].split("static void home_page_changed", 1)[0])

    def test_installer_does_not_force_default_launcher_on(self):
        installer = (ROOT / 'launcher/Install-Darwin.ps1').read_text(encoding='utf-8-sig')
        build = (ROOT / 'scripts/build-darwin-wsl.sh').read_text(encoding='utf-8')
        self.assertNotIn("Set-Content -LiteralPath $bootMarker", installer)
        self.assertNotIn("printf 'hb.home' > \"$DRIVE/Apps/.homeboot\"", build)
        self.assertIn('DARWIN_STAGE_DEFAULT_LAUNCHER=SET_IN_SETTINGS', build)
        self.assertIn('Default Launcher: configure in Darwin Settings > Default Launcher', installer)

    def test_power_key_blanks_backlight_before_loading_lock_screen(self):
        poll = self.c.split('static void home_frame_poll(void)\n{', 1)[1].split('static void flashlight_restore', 1)[0]
        self.assertLess(poll.index('hb_brightness_power(false);'), poll.index('show_lock();'))
        self.assertIn('hb_brightness_power(true);', poll)
        self.assertIn('s_power_sleep_pending = 1u;', poll)

    def test_alpine_wallpaper_strips_are_not_vertically_inverted(self):
        wallpaper_dir = ROOT / 'launcher/assets/wallpapers'
        def bmp_mean_luma(path):
            data = path.read_bytes()
            offset = struct.unpack_from('<I', data, 10)[0]
            width = struct.unpack_from('<i', data, 18)[0]
            height = abs(struct.unpack_from('<i', data, 22)[0])
            bits = struct.unpack_from('<H', data, 28)[0]
            self.assertEqual(bits, 24)
            stride = ((width * 3 + 3) // 4) * 4
            # BMP files here are bottom-up. Compute the visual top-to-bottom mean.
            samples = []
            for logical_y in range(height):
                file_y = height - 1 - logical_y
                row = data[offset + file_y * stride:offset + (file_y + 1) * stride]
                for x in range(0, width, 4):
                    b, g, r = row[x * 3:x * 3 + 3]
                    samples.append(0.2126 * r + 0.7152 * g + 0.0722 * b)
            return sum(samples) / len(samples)
        top = bmp_mean_luma(wallpaper_dir / '01_alpine_dawn_01.bmp')
        bottom = bmp_mean_luma(wallpaper_dir / '01_alpine_dawn_06.bmp')
        self.assertGreater(top, bottom + 20.0)
        self.assertGreater(bmp_mean_luma(wallpaper_dir / 'thumb_01_alpine_dawn.bmp'), 100.0)

if __name__ == "__main__":
    unittest.main()


class V324PerformanceAndStabilityTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.c = HOME.read_text(encoding="utf-8")
        cls.p = (ROOT / "launcher/scripts/apply-v2.py").read_text(encoding="utf-8")

    def test_pending_rearrangement_is_flushed_on_screen_change_and_unload(self):
        new_screen = self.c.split("static lv_obj_t *new_screen(int wallpaper_index, int show_status)", 1)[1].split("static void", 1)[0]
        unload = self.c.split("static int home_prepare_unload(void)", 1)[1].split("static void flashlight_exit", 1)[0]
        self.assertIn("s_order_dirty", new_screen)
        self.assertIn("save_order();", new_screen)
        self.assertIn("s_order_dirty", unload)
        self.assertIn("save_order();", unload)
        self.assertIn("lv_timer_del(s_edit_cleanup_timer)", new_screen)
        self.assertIn("lv_timer_del(s_edit_cleanup_timer)", unload)

    def test_wallpaper_buffers_use_rgb565_and_are_cached(self):
        self.assertIn("#define WALL_BYTES     (WALL_PIXELS * 2u)", self.c)
        self.assertIn("LV_COLOR_FORMAT_RGB565", self.c)
        self.assertIn("static int s_wall_loaded_index = -1;", self.c)
        self.assertIn("if (s_wall_loaded_index == index) return 1;", self.c)
        old_bytes = 240 * 432 * 3 + 4 * 52 * 94 * 3
        new_bytes = 240 * 432 * 2 + 4 * 52 * 94 * 2
        self.assertEqual(old_bytes - new_bytes, 123232)

    def test_resident_proof_is_written_from_home_hooks_without_homeboot(self):
        self.assertIn("hb_mark_darwin_resident_active();", self.p)
        self.assertIn("static void hb_mark_darwin_resident_active(void)", self.p)
        hook = self.p.split("V3_HOME_HOOK =", 1)[1].split("def patch_existing_resident", 1)[0]
        self.assertIn("hb_mark_darwin_resident_active();", hook)
        helper = self.p.split("V3_RESIDENT_PROOF =", 1)[1].split("V3_HOME_HOOK =", 1)[0]
        self.assertIn("hb_fs_write", helper)
        self.assertNotIn('if (hb_fs_exists("/Apps/.homeboot"))', helper)

    def test_payload_checks_resident_proof_before_reading_v3_shared_extension(self):
        entry = self.c.split("HB_APP_ENTRY(payload_entry)", 1)[1]
        self.assertLess(entry.index("s_resident_v3_proof_valid ="), entry.index("hb_shared->launcher.magic"))
        self.assertIn("hb_shared->magic == HB_SHARED_MAGIC", entry)
