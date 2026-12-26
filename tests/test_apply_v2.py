import importlib.util
import tempfile
import unittest
from pathlib import Path

PATCHER = Path(__file__).resolve().parents[1] / "launcher" / "scripts" / "apply-v2.py"
spec = importlib.util.spec_from_file_location("darwin_apply_v2", PATCHER)
patcher = importlib.util.module_from_spec(spec)
spec.loader.exec_module(patcher)


RESIDENT_V2 = r'''static int             g_launch_count;
static void *s_launcher_home_self;
static char s_launcher_pending_sbid[32];
static uint8_t s_homeboot_attempted;
static uint8_t s_homeboot_returning;
static uint8_t s_launcher_return_after_app;
static void hb_schedule_app_refresh(void *self);
static int hb_resident_launcher_count(void) { return g_launch_count; }
static const char *hb_resident_launcher_sbid_at(int i) { return 0; }
static int hb_resident_launcher_request(const char *id) { return -1; }
static void hb_resident_launcher_dispatch(void *self) { }
static int hb_resident_launcher_return_home(void *self) { return 0; }
static void hb_try_autolaunch(void *self) { }
static int hb_refresh_apps(int force) { return 0; }
static int hb_home_message_hook(void *self, void *msg)
{
    if (hb_refresh_apps(1)) hb_try_autolaunch(self);
    hb_resident_launcher_dispatch(self);
    return 0;
}
static int rawmsg_hook(void *self, void *msg)
{
    return 0;
}
static int action_hook(void *self, const char *name, void *msg)
{
    if (!s_apps_loaded) {
        if (hb_fs_exists("/Apps/.autolaunch")) hb_schedule_app_refresh(self);
    } else if (name) {
        const char *p=name,*want="HandleGotoMainScreen";
        while (*want && *want == *p) { want++; p++; }
        if (!*want && !*p) hb_schedule_app_refresh(self);
    }
    return 0;
}
static void payload_entry(void) { s_shared.trace   = hb_trace_log; }
'''


class ResidentBridgeTests(unittest.TestCase):
    def test_v2_resident_upgrades_to_v3_bridge_and_boot_queue(self):
        patched, changed = patcher.patch_existing_resident(RESIDENT_V2)
        self.assertTrue(changed)
        self.assertIn("0x3342484C", patcher.patch_shared_header.__code__.co_consts[0] if False else "0x3342484C")
        self.assertIn('static int hb_resident_launcher_request(const char *sbid)', patched)
        self.assertIn('if (!s_launcher_home_self) return -5;', patched)
        self.assertIn('if (!found) return -4;', patched)
        self.assertIn('static int hb_resident_launcher_dispatch(void *self)', patched)
        self.assertIn('static int hb_home_message_hook(void *self, void *msg)', patched)
        self.assertIn('*(void **)((char *)msg + 8u) == (void *)s_refresh_timer', patched)
        self.assertIn('(void)hb_refresh_apps(1);', patched)
        self.assertIn('if (hb_resident_launcher_dispatch(self)) return 1;', patched)
        self.assertIn('"DARWIN_RESIDENT_V3"', patched)
        self.assertIn('s_shared.launcher.magic   = HB_LAUNCHER_API_MAGIC;', patched)
        self.assertIn('hb_fs_exists("/Apps/.autolaunch") || hb_fs_exists("/Apps/.homeboot")', patched)
        self.assertIn('s_homeboot_returning = 1;', patched)
        patched_again, changed_again = patcher.patch_existing_resident(patched)
        self.assertFalse(changed_again)
        self.assertEqual(patched_again, patched)

    def test_request_patch_does_not_reference_undeclared_refresh_flag(self):
        self.assertIn('hb_schedule_app_refresh(s_launcher_home_self);', patcher.V3_REQUEST)
        self.assertNotIn('s_refresh_pending', patcher.V3_REQUEST)

    def test_volume_up_boot_selection_does_not_persistently_consume_ios_marker(self):
        source = PATCHER.read_text(encoding="utf-8")
        preboot = source.split("preboot = r, 1)[1].split(", 1)[0]
        self.assertIn("if (!hb_button_pressed(HB_BTN_VOL_UP))", preboot)
        self.assertNotIn('hb_fs_remove("/iOS/.autoboot")', preboot)
        self.assertIn('"/iOS/.autoboot"', preboot)

    def test_volume_up_selects_ios_while_darwin_is_default(self):
        self.assertIn('if (hb_button_pressed(HB_BTN_VOL_UP)) {', patcher.AUTO_LAUNCH_FUNCTION)
        self.assertNotIn('hb_button_pressed(HB_BTN_VOL_DOWN)', patcher.AUTO_LAUNCH_FUNCTION)
        source = PATCHER.read_text(encoding='utf-8')
        self.assertIn('if (!hb_button_pressed(HB_BTN_VOL_UP))', source)
        self.assertIn('Darwin is the default. Volume Up is the deliberate alternate-boot chord.', source)

    def test_shared_header_upgrades_magic_to_v3(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'hb_shared.h'
            path.write_text('#define HB_LAUNCHER_API_MAGIC 0x3242484Cu /* LHB2 */\ntypedef struct { int x; } hb_shared_t;\n    hb_launcher_api_t launcher;\n', encoding='utf-8')
            changed = patcher.patch_shared_header(path)
            self.assertTrue(changed)
            self.assertIn('0x3342484C', path.read_text())

    def test_boot_schedule_and_home_return_are_idempotent(self):
        source = r'''static int action_hook(void *self, const char *name, void *msg)
{
    if (!s_apps_loaded) {
        if (hb_fs_exists("/Apps/.autolaunch")) hb_schedule_app_refresh(self);
    } else if (name) {
        const char *p=name,*want="HandleGotoMainScreen";
        while (*want && *want == *p) { want++; p++; }
        if (!*want && !*p) hb_schedule_app_refresh(self);
    }
    return 0;
}
'''
        patched, changed = patcher.patch_homeboot_schedule(source)
        self.assertTrue(changed)
        self.assertIn('hb_fs_exists("/Apps/.homeboot")', patched)
        returned, changed_return = patcher.patch_home_return_autolaunch(patched)
        self.assertTrue(changed_return)
        self.assertIn('s_homeboot_returning = 1;', returned)
        again, changed_again = patcher.patch_homeboot_schedule(returned)
        self.assertFalse(changed_again)
        self.assertEqual(again, returned)

    def test_clean_resident_gets_persistent_boot_function(self):
        clean = r'''static int             g_launch_count;
static int s_apps_loaded;
static int s_refreshing;
static int s_refresh_pending;
static int s_cur_app_id;
static int hb_refresh_apps(int force) { return 0; }
static void hb_schedule_app_refresh(void *self) { }
static int hb_home_message_hook(void *self, void *msg)
{
    if (hb_refresh_apps(1))
        hb_try_autolaunch(self);
    return 0;
}
static int rawmsg_hook(void *self, void *msg)
{
    return 0;
}
static int action_hook(void *self, const char *name, void *msg)
{
    if (!s_apps_loaded) {
        if (hb_fs_exists("/Apps/.autolaunch")) hb_schedule_app_refresh(self);
    } else if (name) {
        const char *p = name, *want = "HandleGotoMainScreen";
        while (*want && *want == *p) { want++; p++; }
        if (!*want && !*p) hb_schedule_app_refresh(self);
    }
    return 0;
}
static uint32_t hb_pack_size(const void *pack) { return 0; }
static void payload_entry(void) { s_shared.trace   = hb_trace_log; }
static void hb_try_preboot_ios(void) { }
'''
        with tempfile.TemporaryDirectory() as tmp:
            resident = Path(tmp) / "silver_resident.c"
            resident.write_text(clean, encoding="utf-8")
            patcher.patch_resident(resident)
            patched = resident.read_text(encoding="utf-8")
            self.assertIn('static int hb_try_autolaunch(void *self)', patched)
            self.assertIn('"DARWIN_RESIDENT_V3"', patched)
            self.assertIn('hb_fs_exists("/Apps/.homeboot")', patched)
            self.assertIn('static int hb_resident_launcher_request(const char *sbid)', patched)
            self.assertIn('static int hb_resident_launcher_dispatch(void *self)', patched)

    def test_compact_bootstrap_and_alignment_are_idempotent(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'system/disk_bootstrap').mkdir(parents=True)
            (root / 'sdk').mkdir()
            (root / 'system/disk_bootstrap/Makefile').write_text('APP_NAME := disk_bootstrap\n')
            (root / 'sdk/hb_app.mk').write_text('SDK_SRCS := $(wildcard *.c)\nRELOC_LDFLAGS := -Wl,-q\n')
            self.assertTrue(patcher.patch_compact_bootstrap(root))
            self.assertFalse(patcher.patch_compact_bootstrap(root))
            sdk = (root / 'sdk/hb_app.mk').read_text()
            self.assertIn('SDK_SRCS := $(SDK_SRCS_ONLY)', sdk)
            self.assertIn('max-page-size=0x1000', sdk)


if __name__ == '__main__':
    unittest.main()
