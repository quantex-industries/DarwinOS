#!/usr/bin/env python3
"""Apply the Darwin launcher overlay to an existing NanoApps checkout."""
from __future__ import annotations
import argparse
import plistlib
import re
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def replace_c_function(text: str, signature: str, replacement: str) -> str:
    start = text.find(signature)
    if start < 0:
        raise RuntimeError(f"Could not locate C function: {signature}")
    brace = text.find('{', start)
    if brace < 0:
        raise RuntimeError(f"Could not find function body: {signature}")
    depth = 0
    i = brace
    state = 'code'
    while i < len(text):
        c = text[i]
        n = text[i + 1] if i + 1 < len(text) else ''
        if state == 'code':
            if c == '"': state = 'string'
            elif c == "'": state = 'char'
            elif c == '/' and n == '*': state = 'block_comment'; i += 1
            elif c == '/' and n == '/': state = 'line_comment'; i += 1
            elif c == '{': depth += 1
            elif c == '}':
                depth -= 1
                if depth == 0:
                    return text[:start] + replacement + text[i + 1:]
        elif state == 'string':
            if c == '\\': i += 1
            elif c == '"': state = 'code'
        elif state == 'char':
            if c == '\\': i += 1
            elif c == "'": state = 'code'
        elif state == 'block_comment':
            if c == '*' and n == '/': state = 'code'; i += 1
        elif state == 'line_comment':
            if c == '\n': state = 'code'
        i += 1
    raise RuntimeError(f"Unclosed function body: {signature}")


def replace_named_c_function(text: str, name: str, replacement: str) -> str:
    """Replace one complete C function by identifier, regardless of old return type."""
    pattern = re.compile(r'(?m)^[ \t]*(?:static\s+)?[A-Za-z_][\w\s\*]*?\b' + re.escape(name) + r'\s*\([^;{}]*\)\s*\{')
    match = pattern.search(text)
    if not match:
        raise RuntimeError(f"Could not locate function {name}()")
    start = match.start()
    brace = text.find('{', match.start(), match.end())
    depth = 0
    state = 'code'
    i = brace
    while i < len(text):
        c = text[i]
        n = text[i + 1] if i + 1 < len(text) else ''
        if state == 'code':
            if c == '"': state = 'string'
            elif c == "'": state = 'char'
            elif c == '/' and n == '*': state = 'block_comment'; i += 1
            elif c == '/' and n == '/': state = 'line_comment'; i += 1
            elif c == '{': depth += 1
            elif c == '}':
                depth -= 1
                if depth == 0:
                    return text[:start] + replacement + text[i + 1:]
        elif state == 'string':
            if c == '\\': i += 1
            elif c == '"': state = 'code'
        elif state == 'char':
            if c == '\\': i += 1
            elif c == "'": state = 'code'
        elif state == 'block_comment':
            if c == '*' and n == '/': state = 'code'; i += 1
        elif state == 'line_comment':
            if c == '\n': state = 'code'
        i += 1
    raise RuntimeError(f"Unclosed function {name}()")


LAUNCHER_ACTIONS = (
    '/* launcher.reserved[0]: one-shot launch action the resident leaves for Darwin\n'
    ' * (Darwin reads and clears it at entry). reserved[1] stays zero. */\n'
    '#define HB_LAUNCHER_ACTION_NONE           0u\n'
    '#define HB_LAUNCHER_ACTION_CONTROL_CENTER 1u /* top-edge swipe in another app */\n')


def add_launcher_actions(text: str) -> str:
    """Name the one-shot launch action carried in launcher.reserved[0] (idempotent)."""
    if 'HB_LAUNCHER_ACTION_CONTROL_CENTER' in text:
        return text
    m = re.search(r'(?m)^#define\s+HB_LAUNCHER_API_MAGIC[^\n]*\n', text)
    if not m:
        return text
    return text[:m.end()] + LAUNCHER_ACTIONS + text[m.end():]


def patch_shared_header(path: Path) -> bool:
    text = path.read_text(encoding='utf-8')
    if 'HB_LAUNCHER_API_MAGIC' in text and 'hb_launcher_api_t launcher;' in text:
        updated = re.sub(r'(#define\s+HB_LAUNCHER_API_MAGIC\s+)0x[0-9A-Fa-f]+u?[^\n]*', r'\g<1>0x3342484Cu /* LHB3: Home-queue launch bridge */', text)
        updated = add_launcher_actions(updated)
        if updated != text:
            path.write_text(updated, encoding='utf-8', newline='\n')
            return True
        return False
    end = text.find('} hb_shared_t;')
    if end < 0:
        return False
    struct_start = text.rfind('typedef struct', 0, end)
    if struct_start < 0:
        raise RuntimeError(f"Could not find hb_shared_t declaration in {path}")
    api = '''/* App-to-resident launcher bridge. App requests are deferred to the Home UI queue. */
#define HB_LAUNCHER_API_MAGIC 0x3342484Cu /* \"LHB3\" */
typedef struct {
    uint32_t magic;
    int (*count)(void);
    const char *(*sbid_at)(int index);
    int (*request)(const char *sbid);
    uint8_t was_boot;
    uint8_t was_return;
    uint8_t reserved[2];
} hb_launcher_api_t;

'''
    if 'HB_LAUNCHER_API_MAGIC' not in text:
        text = text[:struct_start] + api + text[struct_start:]
        end += len(api)
    if 'hb_launcher_api_t launcher;' not in text:
        text = text[:end] + '\n    hb_launcher_api_t launcher; /* v3 optional extension; validate magic */\n' + text[end:]
    text = add_launcher_actions(text)
    path.write_text(text, encoding='utf-8', newline='\n')
    return True


AUTO_LAUNCH_FUNCTION = r'''static int hb_try_autolaunch(void *self)
{
    char sbid[32] = {0};
    uint32_t n = 0;
    int persistent = hb_fs_exists("/Apps/.homeboot");
    int returning = s_homeboot_returning;
    int was_cold_boot = persistent && !returning;
    s_homeboot_returning = 0;
    s_homeboot_cached = persistent ? 1u : 0u;
    s_launcher_home_self = self;
    if (s_cur_app_id != 0) return 0;
    if (persistent) {
        if (s_homeboot_attempted || s_homeboot_suppressed) return 0;
        s_homeboot_attempted = 1;
        /* Darwin is the default. Volume Up is the deliberate alternate-boot chord. */
        if (hb_button_pressed(HB_BTN_VOL_UP)) {
            hb_trace_log("HOMESKP ", 1u, (uint32_t)was_cold_boot);
            /* Held through boot: native Home for the rest of this boot (safety hatch). */
            if (was_cold_boot) s_homeboot_suppressed = 1;
            return 0;
        }
        n = hb_fs_read("/Apps/.homeboot", sbid, sizeof(sbid) - 1u);
    } else {
        if (!hb_fs_exists("/Apps/.autolaunch")) return 0;
        n = hb_fs_read("/Apps/.autolaunch", sbid, sizeof(sbid) - 1u);
        (void)hb_fs_remove("/Apps/.autolaunch");
    }
    if (n >= sizeof(sbid)) n = sizeof(sbid) - 1u;
    while (n > 0u && (sbid[n - 1u] == '\n' || sbid[n - 1u] == '\r' || sbid[n - 1u] == ' ')) n--;
    sbid[n] = '\0';
    if (n == 0u) return 0;
    for (int k = 0; k < g_launch_count; k++) {
        const char *a = g_launch[k].sbid, *q = sbid;
        while (*a && *a == *q) { a++; q++; }
        if (*a == 0 && *q == 0) {
            hb_trace_log(persistent ? "HOMEBOOT" : "AUTOLN  ", (uint32_t)k, g_launch[k].app_id);
            s_shared.launcher.was_boot = was_cold_boot ? 1u : 0u;
            s_shared.launcher.was_return = (persistent && returning) ? 1u : 0u;
            hb_launch_home_now(self, k);
            return 1;
        }
    }
    hb_trace_log("HOMENFND", 0, 0);
    return 0;
}'''


def patch_homeboot_schedule(text: str) -> tuple[str, bool]:
    """Ensure the resident schedules its Home callback for persistent .homeboot.

    NanoApps creates its launch registry from action_hook() on the first dispatch.
    The auto-start request must be queued after registration, even if a later
    refresh reports no registry changes.
    """
    signature = 'static int action_hook(void *self, const char *name, void *msg)\n{'
    start = text.find(signature)
    if start < 0:
        raise RuntimeError('Could not locate the resident action_hook() auto-start scheduling point.')
    brace = text.find('{', start)
    depth = 0
    end = -1
    state = 'code'
    i = brace
    while i < len(text):
        c = text[i]
        n = text[i + 1] if i + 1 < len(text) else ''
        if state == 'code':
            if c == '"': state = 'string'
            elif c == "'": state = 'char'
            elif c == '/' and n == '*': state = 'block_comment'; i += 1
            elif c == '/' and n == '/': state = 'line_comment'; i += 1
            elif c == '{': depth += 1
            elif c == '}':
                depth -= 1
                if depth == 0:
                    end = i + 1
                    break
        elif state == 'string':
            if c == '\\': i += 1
            elif c == '"': state = 'code'
        elif state == 'char':
            if c == '\\': i += 1
            elif c == "'": state = 'code'
        elif state == 'block_comment':
            if c == '*' and n == '/': state = 'code'; i += 1
        elif state == 'line_comment':
            if c == '\n': state = 'code'
        i += 1
    if end < 0:
        raise RuntimeError('Could not find the end of resident action_hook().')
    block = text[start:end]
    previous = 'if (hb_fs_exists("/Apps/.autolaunch") || hb_fs_exists("/Apps/.homeboot"))\n            hb_schedule_app_refresh(self);'
    desired = ('if (hb_fs_exists("/Apps/.autolaunch") || hb_fs_exists("/Apps/.homeboot")) {\n'
               '            if (hb_fs_exists("/Apps/.homeboot") && !hb_button_pressed(HB_BTN_VOL_UP))\n'
               '                hb_darwin_blank();\n'
               '            hb_schedule_app_refresh(self);\n'
               '        }')
    if desired in block:
        return text, False
    if previous in block:
        return text[:start] + block.replace(previous, desired, 1) + text[end:], True
    pattern = re.compile(r'if\s*\(\s*hb_fs_exists\("/Apps/\.autolaunch"\)\s*\)\s*hb_schedule_app_refresh\(self\)\s*;')
    updated, count = pattern.subn(desired, block, count=1)
    if count != 1:
        raise RuntimeError('action_hook() does not contain the expected .autolaunch scheduling line; refusing to guess.')
    return text[:start] + updated + text[end:], True


def patch_home_return_autolaunch(text: str) -> tuple[str, bool]:
    """Re-arm persistent Home autolaunch when the Home button returns to nanoOS."""
    signature = 'static int action_hook(void *self, const char *name, void *msg)\n{'
    start = text.find(signature)
    if start < 0:
        raise RuntimeError('Could not locate action_hook() for Home-button return routing.')
    brace = text.find('{', start)
    depth = 0
    end = -1
    state = 'code'
    i = brace
    while i < len(text):
        c = text[i]
        n = text[i + 1] if i + 1 < len(text) else ''
        if state == 'code':
            if c == '"': state = 'string'
            elif c == "'": state = 'char'
            elif c == '/' and n == '*': state = 'block_comment'; i += 1
            elif c == '/' and n == '/': state = 'line_comment'; i += 1
            elif c == '{': depth += 1
            elif c == '}':
                depth -= 1
                if depth == 0:
                    end = i + 1
                    break
        elif state == 'string':
            if c == '\\': i += 1
            elif c == '"': state = 'code'
        elif state == 'char':
            if c == '\\': i += 1
            elif c == "'": state = 'code'
        elif state == 'block_comment':
            if c == '*' and n == '/': state = 'code'; i += 1
        elif state == 'line_comment':
            if c == '\n': state = 'code'
        i += 1
    if end < 0:
        raise RuntimeError('Could not find the end of action_hook().')
    block = text[start:end]
    previous = """if (!*want && !*p) {
            if (hb_fs_exists(\"/Apps/.homeboot\")) {
                s_homeboot_attempted = 0;
                s_homeboot_returning = 1;
            }
            hb_schedule_app_refresh(self);
        }"""
    # Darwin V3.2.x: blanked on HandleGotoMainScreen only.
    previous_v32 = """if (!*want && !*p) {
            if (hb_fs_exists(\"/Apps/.homeboot\")) {
                s_homeboot_attempted = 0;
                s_homeboot_returning = 1;
                hb_darwin_blank();
            } else if (s_launcher_return_after_app) {
                hb_darwin_blank();
            }
            hb_schedule_app_refresh(self);
        }"""
    # V4: HandleHomeButtonUp (the physical Home release) arms the Darwin return
    # too; blanking is decided by hb_darwin_home_action (navigation block).
    desired = HOME_ACTION_BRANCH
    if desired in block:
        return text, False
    for old in (previous_v32, previous):
        if old in block:
            return text[:start] + block.replace(old, desired, 1) + text[end:], True

    # Upgrade both the original one-line branch and the previously shipped
    # Darwin vNext branch that reset s_homeboot_attempted but did not distinguish
    # a physical Home press from a cold boot.
    cond = re.search(r'if\s*\(\s*!\*want\s*&&\s*!\*p\s*\)', block)
    if cond:
        brace = block.find('{', cond.end())
        semicolon = block.find(';', cond.end())
        if brace >= 0 and (semicolon < 0 or brace < semicolon):
            depth = 0
            close = -1
            for pos in range(brace, len(block)):
                if block[pos] == '{': depth += 1
                elif block[pos] == '}':
                    depth -= 1
                    if depth == 0:
                        close = pos
                        break
            if close < 0:
                raise RuntimeError('Unclosed HandleGotoMainScreen Home return branch.')
            updated = block[:cond.start()] + desired + block[close + 1:]
            return text[:start] + updated + text[end:], True

    pattern = re.compile(r'if\s*\(\s*!\*want\s*&&\s*!\*p\s*\)\s*hb_schedule_app_refresh\(self\)\s*;')
    updated, count = pattern.subn(desired, block, count=1)
    if count != 1:
        raise RuntimeError('Could not patch HandleGotoMainScreen Home return branch safely.')
    return text[:start] + updated + text[end:], True


def ensure_launcher_shared_init(text: str) -> tuple[str, bool]:
    """Publish launch callbacks through the shared block passed to apps."""
    required = [
        r's_shared\.launcher\.magic\s*=\s*HB_LAUNCHER_API_MAGIC\s*;',
        r's_shared\.launcher\.count\s*=\s*hb_resident_launcher_count\s*;',
        r's_shared\.launcher\.sbid_at\s*=\s*hb_resident_launcher_sbid_at\s*;',
        r's_shared\.launcher\.request\s*=\s*hb_resident_launcher_request\s*;',
    ]
    if all(re.search(pattern, text) for pattern in required):
        return text, False
    marker = re.search(r's_shared\.trace\s*=\s*hb_trace_log\s*;', text)
    if not marker:
        raise RuntimeError('Could not locate shared-block initialization to publish the Darwin app-launch bridge.')
    block = (marker.group(0) + '\n' +
             '    s_shared.launcher.magic   = HB_LAUNCHER_API_MAGIC;\n' +
             '    s_shared.launcher.count   = hb_resident_launcher_count;\n' +
             '    s_shared.launcher.sbid_at = hb_resident_launcher_sbid_at;\n' +
             '    s_shared.launcher.request = hb_resident_launcher_request;')
    return text[:marker.start()] + block + text[marker.end():], True


V3_REQUEST = r'''static int hb_resident_launcher_request(const char *sbid)
{
    uint32_t n = 0;
    if (!sbid || !sbid[0]) return -3;
    if (!s_launcher_home_self) return -5;
    if (s_launcher_pending_sbid[0]) return -2;
    while (sbid[n] && n < sizeof(s_launcher_pending_sbid) - 1u) n++;
    if (n == 0u || sbid[n] != 0) return -3;
    /* "sys.*": a native screen Darwin opens over itself (see the dispatch). */
    int found = sbid[0] == 's' && sbid[1] == 'y' && sbid[2] == 's' && sbid[3] == '.';
    for (int k = 0; !found && k < g_launch_count; k++) {
        const char *a = g_launch[k].sbid, *b = sbid;
        while (*a && *a == *b) { a++; b++; }
        if (!*a && !*b) { found = 1; break; }
    }
    if (!found) return -4;
    for (uint32_t i = 0; i < n; i++) s_launcher_pending_sbid[i] = sbid[i];
    s_launcher_pending_sbid[n] = 0;
    hb_schedule_app_refresh(s_launcher_home_self);
    hb_trace_log("APPQUEUE", n, 0u);
    return 0;
}'''
V3_DISPATCH = r'''static int hb_resident_launcher_dispatch(void *self)
{
    char wanted[32];
    uint32_t n = 0;
    if (!s_launcher_pending_sbid[0]) return 0;
    while (s_launcher_pending_sbid[n] && n < sizeof(wanted) - 1u) { wanted[n] = s_launcher_pending_sbid[n]; n++; }
    wanted[n] = 0;
    s_launcher_pending_sbid[0] = 0;
    /* Native Settings > Bluetooth (device list, discovery, pairing), pushed over
     * Darwin with its own slide transition. Darwin stays loaded underneath: its
     * view's exit-begin is recognised as a push-over (no teardown, OS swipe-back
     * on for the native screen); Back pops to Darwin and its heartbeat re-arms. */
    {
        const char *a = wanted, *b = "sys.bluetooth";
        while (*a && *a == *b) { a++; b++; }
        if (!*a && !*b) {
            void *c;
            s_push_over = 2;
            c = hb_silver_push_screen(self, "Bluetooth_Settings_Screen", "Bluetooth_Settings_Screen_Default");
            if (!c) s_push_over = 0;
            hb_trace_log("SYSBT   ", (uint32_t)(uintptr_t)c, 0u);
            return 1;
        }
    }
    for (int k = 0; k < g_launch_count; k++) {
        const char *a = g_launch[k].sbid, *q = wanted;
        while (*a && *a == *q) { a++; q++; }
        if (!*a && !*q) {
            s_launcher_return_after_app = 1;
            s_darwin_blank_ms = 0;
            s_shared.launcher.was_boot = 0;
            s_shared.launcher.was_return = 0;
            s_shared.launcher.reserved[0] = 0;
            hb_trace_log("APPDISP ", (uint32_t)k, g_launch[k].app_id);
            /* An LVGL app replaces Darwin on the live surface (no OS navigation, so
             * no exit-begin can tear the new app down); GL and native screens are
             * pushed over Darwin with the outgoing exit recognised. */
            if (hb_swap_begin(self, k, 0u, 0u)) return 1;
            hb_launch_over(self, k);
            return 1;
        }
    }
    hb_trace_log("APPNFND ", 0u, 0u);
    return 0;
}'''
V3_RETURN_HOME = r'''static int hb_resident_launcher_return_home(void *self)
{
    if (!s_launcher_return_after_app || s_cur_app_id != 0) return 0;
    s_launcher_return_after_app = 0;
    int k = hb_home_slot();
    if (k >= 0) {
        s_homeboot_attempted = 1;
        s_homeboot_returning = 0;
        s_shared.launcher.was_boot = 0;
        s_shared.launcher.was_return = 1;
        hb_trace_log("HOMERET ", (uint32_t)k, g_launch[k].app_id);
        hb_launch_home_now(self, k);
        return 1;
    }
    hb_trace_log("HOMENFND", 1u, 0u);
    return 0;
}'''
V3_RESIDENT_PROOF = r'''static void hb_mark_darwin_resident_active(void)
{
    if (s_darwin_resident_proof_written) return;
    static const char proof[] = "DARWIN_RESIDENT_V3";
    (void)hb_fs_mkdir("/Library");
    /* Retry on later Home messages if the first filesystem operation raced mount. */
    if (hb_fs_write("/Library/DarwinResident.active", proof, sizeof(proof) - 1u))
        s_darwin_resident_proof_written = 1u;
}'''

V3_BLANK = r'''static void hb_darwin_blank(void)
{
    /* Darwin replaces the native Home screen. Keep the panel dark while nanoOS
       paints its own Home, until Darwin has rendered its first frame and turns
       the backlight back on. The Home hook restores it if no launch follows. */
    hb_brightness_power(false);
    s_darwin_blank_ms = hb_time_uptime_ms() | 1u;
    s_darwin_blank_frames = 0;
}
static void hb_darwin_unblank(void)
{
    if (!s_darwin_blank_ms) return;
    s_darwin_blank_ms = 0;
    hb_brightness_power(true);
}'''
# The two halves, so an installed resident's helpers are upgraded in place.
V3_BLANK_ONLY, V3_UNBLANK = V3_BLANK.split('\nstatic void hb_darwin_unblank(void)', 1)
V3_UNBLANK = 'static void hb_darwin_unblank(void)' + V3_UNBLANK

V3_HOME_HOOK = r'''static int hb_home_message_hook(void *self, void *msg)
{
    s_launcher_home_self = self;
    hb_mark_darwin_resident_active();
    /* Failsafe: never leave the panel dark if Darwin did not take over. */
    hb_darwin_failsafe();
    if (msg && *(uint32_t *)((char *)msg + MSG_FTYPE_OFF) == CLTIMERMSG &&
        *(void **)((char *)msg + 8u) == (void *)s_refresh_timer) {
        if (s_refresh_pending) {
            s_refresh_pending = 0;
            s_home_takeover_busy = 1;
            (void)hb_darwin_home_timer(self);
            s_home_takeover_busy = 0;
        }
        return 1;
    }
    return ((msg_fn_t)HB_SILVER_HOME_MESSAGE_ORIG)(self, msg);
}'''

HOME_ACTION_BRANCH = r"""if ((!*want && !*p) || hb_darwin_is_home_button_up(name)) {
            int homeboot = hb_fs_exists("/Apps/.homeboot");
            if (homeboot) {
                s_homeboot_attempted = 0;
                s_homeboot_returning = 1;
            }
            hb_darwin_home_action(self, homeboot, !*want && !*p);
            hb_schedule_app_refresh(self);
        }"""

# ---- V4 system navigation: Home -> Darwin from anywhere, in-place app switch,
# push-over recognition and edge gestures (see the C comment in DARWIN_NAV). ----
DARWIN_NAV_BEGIN = '/* ---- Darwin system navigation (v4) '
DARWIN_NAV_END = '/* ---- end Darwin system navigation ---- */'
DARWIN_NAV = r'''/* ---- Darwin system navigation (v4) -------------------------------------------
 * Every way out of an app ends in Darwin, and the native Home stays dark:
 *   - Physical Home in any surface app: the OS pops our screen and calls exit-begin
 *     on our view (hb_exit_hook). That is the one signal that always fires, so the
 *     resident arms the Darwin return there, blanks the panel and lets the Home
 *     timer relaunch Darwin (was_return = 1). HandleHomeButtonUp / HandleGotoMainScreen
 *     (Home action slot) arm the same return when no surface app is foreground
 *     (native Home, native apps launched from Darwin).
 *   - Darwin -> LVGL app: switched on the live surface (no OS push): stop the old
 *     frame fn, let one frame drain, unload, load, run the new entry on the next draw.
 *     Pushing our screen over our own screen made the outgoing view's exit-begin tear
 *     the new app down (GL apps lost their frame fn: black screen; LVGL apps ran with
 *     s_cur_app_id 0 and the OS swipe-back re-enabled).
 *   - Darwin -> GL app / native screen: pushed over Darwin; the outgoing view's
 *     exit-begin is recognised (s_push_over) and does not tear the new app down.
 *   - Edge gestures (posttouch hook, observe-only) in LVGL apps other than Darwin:
 *     left edge -> right = back to Darwin; top edge -> down = Darwin + Control Center
 *     (launcher.reserved[0] = HB_LAUNCHER_ACTION_CONTROL_CENTER). /Apps/.nogestures
 *     disables them. GL apps keep the Home button only (their view cannot host Darwin).
 * Volume Up held at boot keeps native Home for that boot; Settings > Default Launcher
 * off (no /Apps/.homeboot) disables the takeover. */
#define DARWIN_DISKMODE_PTR   0x08812c40u   /* live disk-mode controller, 0 when not in USB disk mode */
#define DARWIN_EDGE_PX        24   /* the status-bar band: easy to start on */
#define DARWIN_SWIPE_MIN      60
#define DARWIN_SWIPE_MS       1500u
#define DARWIN_GESTURE_BACK   1u
#define DARWIN_GESTURE_CC     2u
#ifndef HB_LAUNCHER_ACTION_CONTROL_CENTER
#define HB_LAUNCHER_ACTION_CONTROL_CENTER 1u
#endif

static uint32_t s_home_app_id;          /* hb.home's app id (0 = not registered) */
static uint32_t s_home_up_ms;           /* last HandleHomeButtonUp */
static uint8_t  s_home_hold_polls;
static uint8_t  s_gestures_off;         /* /Apps/.nogestures */
static uint8_t  s_gest_track;           /* 0 none, 1 left edge, 2 top edge, 3 not a gesture */
static uint8_t  s_gest_down;
static volatile uint8_t s_gest_req;     /* committed gesture for the Home timer */
static int32_t  s_gest_x0, s_gest_y0, s_gest_x, s_gest_y;
static uint32_t s_gest_t0;
static int8_t   s_swap_slot = -1;       /* in-place switch target, -1 none */
static uint8_t  s_swap_was_return, s_swap_action;
static surface_frame_t s_swap_frame;    /* the stopped app's frame fn (resume on abort) */

static void hb_schedule_app_refresh_ms(void *self, uint32_t ms)
{
    if (!self || s_refresh_pending) return;
    s_refresh_pending = 1;
    if (!s_refresh_timer_initialized) {
        ((timer_ctor_t)(A_TIMER_CTOR | 1u))(s_refresh_timer, self, 0, 0);
        s_refresh_timer_initialized = 1;
    }
    ((timer_set_t)(A_TIMER_SET | 1u))(s_refresh_timer, (long long)ms);
    ((timer1_t)(A_TIMER_START | 1u))(s_refresh_timer);
}

static int hb_home_slot(void)
{
    for (int k = 0; k < g_launch_count; k++) {
        const char *a = g_launch[k].sbid, *q = "hb.home";
        while (*a && *a == *q) { a++; q++; }
        if (!*a && !*q) { s_home_app_id = g_launch[k].app_id; return k; }
    }
    s_home_app_id = 0;
    return -1;
}

static int hb_darwin_is_home_button_up(const char *name)
{
    const char *want = "HandleHomeButtonUp";
    if (!name) return 0;
    while (*want && *want == *name) { want++; name++; }
    return !*want && !*name;
}

/* Never leave the panel dark: lit by the app's frames (hb_darwin_frame_drawn), by
 * a failed launch, or here when nothing took over in time. */
static void hb_darwin_failsafe(void)
{
    if (!s_darwin_blank_ms || s_home_takeover_busy) return;
    if ((uint32_t)(hb_time_uptime_ms() - s_darwin_blank_ms) > (s_cur_app_id ? 5000u : 2500u))
        hb_darwin_unblank();
}

/* Draw task, after the surface app's frame: Darwin lights the panel after its
 * first frame; the resident does it too a few frames later (any app, any build)
 * and so retires the failsafe before the app can dim the panel on purpose. */
static void hb_darwin_frame_drawn(void)
{
    const uint32_t now = hb_time_uptime_ms();
    if (s_home_press_blank) {
        /* Dark since Home went down: keep it dark while held and for a short
         * window after release (exit-begin follows a single click). A double
         * click (Now Playing covers us, dst 8) or no exit at all: light again. */
        if (hb_button_pressed(HB_BTN_HOME)) { s_home_press_ms = now | 1u; return; }
        if (s_home_press_blank == 1u) { s_home_press_blank = 2u; s_home_press_ms = now | 1u; }
        if ((uint32_t)(now - s_home_press_ms) < 700u) return;
        s_home_press_blank = 0;
        hb_darwin_unblank();
        return;
    }
    if (!s_darwin_blank_ms) {
        if (!s_home_hook_seen && (s_homeboot_cached && !s_homeboot_suppressed) && s_cur_app_id &&
            s_cur_app_kind == HB_APP_KIND_CUSTOM_SCREEN && s_swap_slot < 0 &&
            hb_button_pressed(HB_BTN_HOME) &&
            !*(volatile uint32_t *)DARWIN_DISKMODE_PTR) {
            hb_darwin_blank();
            s_home_press_blank = 1u;
            s_home_press_ms = now | 1u;
        }
        return;
    }
    if (!s_frame_full) { s_darwin_blank_frames = 0; return; }   /* still zooming in */
    if (++s_darwin_blank_frames >= 3u) hb_darwin_unblank();
}

/* The current app left for Home: return to Darwin with the panel dark. */
static void hb_darwin_return_arm(void)
{
    int home = s_homeboot_cached && !s_homeboot_suppressed;
    if (!home && !s_launcher_return_after_app) return;
    if (*(volatile uint32_t *)DARWIN_DISKMODE_PTR) return;   /* USB disk mode owns the screen */
    if (home) {
        s_homeboot_attempted = 0;
        s_homeboot_returning = 1;
    }
    s_home_return_fast = 1;
    hb_darwin_blank();
    hb_schedule_app_refresh_ms(s_launcher_home_self, 500u);
    hb_trace_log("HOMEARM ", (uint32_t)home, s_launcher_return_after_app);
}

/* exit-begin on one of our views (UI task). */
static void hb_darwin_surface_exit(void *view, int dst)
{
    if (s_push_over && hb_view_kind(view) == HB_VIEW_CUSTOM) {
        /* The outgoing (Darwin) view of a screen the resident just pushed over it:
         * the incoming app is already set up, so no teardown. A native screen needs
         * the OS swipe-back; a GL app keeps it off. */
        uint8_t kind = s_push_over;
        s_push_over = 0;
        s_covered_view = view;
        hb_nav_backswipe_set(kind == 2u ? 1 : 0);
        hb_trace_log("XPUSHOV ", (uint32_t)(uintptr_t)view, (uint32_t)dst);
        return;
    }
    if (view && view == s_covered_view) {
        hb_trace_log("XCOVERED", (uint32_t)(uintptr_t)view, (uint32_t)dst);
        return;
    }
    if (view != s_live_view) {
        /* A cached view of an earlier launch (or a repeat exit of one already
         * handled): it owns nothing now. */
        hb_trace_log("XSTALE  ", (uint32_t)(uintptr_t)view, (uint32_t)(uintptr_t)s_live_view);
        return;
    }
    /* dst 8 = the OS covering us with another screen (Now Playing via double-click
     * Home), NOT leaving for Home (observed 0x13). Tearing down there left a live view
     * with no app behind it after swiping back. Keep the app; the visibility hook
     * re-arms the heartbeat when the view is shown again. */
    if (dst == 8) {
        hb_nav_backswipe_set(1);     /* the covering screen needs the OS swipe-back */
        if (s_home_press_blank) { s_home_press_blank = 0; hb_darwin_unblank(); }
        return;
    }
    s_live_view = 0;
    s_home_press_blank = 0;          /* the return keeps the panel dark from here */
    hb_surface_teardown();
    hb_darwin_return_arm();
}

/* Home action slot: HandleHomeButtonUp (Home released) or HandleGotoMainScreen. */
static void hb_darwin_home_action(void *self, int homeboot, int main_screen)
{
    uint32_t now = hb_time_uptime_ms();
    s_homeboot_cached = homeboot ? 1u : 0u;
    s_launcher_home_self = self;
    hb_trace_log("HOMEACT ", (uint32_t)main_screen, s_cur_app_id);
    if (!main_screen) {
        /* A second release inside the multi-click window is a double/triple click
         * (Now Playing, screenshot): the OS owns it. */
        if (s_home_up_ms && (uint32_t)(now - s_home_up_ms) < 700u) {
            s_home_up_ms = 0;
            s_home_return_cancel = 1;
            hb_darwin_unblank();
            return;
        }
        s_home_up_ms = now | 1u;
        s_home_return_fast = 1;
    }
    /* With a surface app foreground the exit hook blanks when it actually leaves. */
    if (((homeboot && !s_homeboot_suppressed) || s_launcher_return_after_app) &&
        s_cur_app_id == 0 && !*(volatile uint32_t *)DARWIN_DISKMODE_PTR)
        hb_darwin_blank();
}

/* Launch from the native Home state (Home return / boot). */
static void hb_launch_home_now(void *self, int slot)
{
    const hb_app_launch_t *L = &g_launch[slot];
    s_launcher_pending_sbid[0] = 0;   /* a request from an app that has since left */
    s_shared.launcher.reserved[0] = 0;
    s_push_over = 0;
    (void)hb_home_slot();
    if (!s_darwin_blank_ms && L->app_id == s_home_app_id)
        hb_darwin_blank();            /* hide native Home and the zoom; Darwin lights it */
    hb_app_launch(self, L);
    if (L->app_kind != HB_APP_KIND_OS_PLACEHOLDER && s_cur_app_id != L->app_id) {
        hb_trace_log("HOMEFAIL", L->app_id, hb_os_heap_largest());
        hb_darwin_unblank();          /* nothing will light the panel */
    }
}

/* Phase 1 of an in-place switch on the live LVGL surface: stop the current app's
 * frames now, switch on the next Home timer tick (after any in-flight frame). */
static int hb_swap_begin(void *self, int slot, uint8_t was_return, uint8_t action)
{
    if (slot < 0 || slot >= g_launch_count ||
        g_launch[slot].app_kind != HB_APP_KIND_CUSTOM_SCREEN) return 0;
    if (!s_cur_app_id || s_cur_app_kind != HB_APP_KIND_CUSTOM_SCREEN || !s_surface_frame ||
        !s_surface_view || s_timer_magic != TIMER_MAGIC || !s_gfx_ready || s_refreshing ||
        s_swap_slot >= 0) return 0;
    s_swap_frame = s_surface_frame;
    s_surface_frame = 0;              /* the view keeps blitting the last frame */
    s_swap_slot = (int8_t)slot;
    s_swap_was_return = was_return;
    s_swap_action = action;
    hb_trace_log("SWAPBEG ", (uint32_t)slot, g_launch[slot].app_id);
    hb_schedule_app_refresh_ms(self, 80u);
    return 1;
}

/* Phase 2: the same steps as hb_app_launch's CUSTOM_SCREEN path, minus the push. */
static int hb_swap_finish(void *self)
{
    int slot = s_swap_slot, load_state;
    surface_frame_t prev = s_swap_frame;
    const hb_app_launch_t *L;
    (void)self;
    s_swap_slot = -1;
    s_swap_frame = 0;
    if (!s_cur_app_id || !s_surface_view || s_timer_magic != TIMER_MAGIC || s_refreshing ||
        slot < 0 || slot >= g_launch_count) {
        /* Left meanwhile (Home) or covered: Home's normal path takes over. */
        if (s_cur_app_id && prev && s_surface_arena) s_surface_frame = prev;
        hb_trace_log("SWAPCAN ", (uint32_t)slot, s_cur_app_id);
        return 0;
    }
    L = &g_launch[slot];
    hb_trace_log("LAUNCH  ", L->app_id, L->app_kind);
    if (!hb_app_release((void *)prev)) {
        s_surface_frame = prev;       /* audio still owns memory: keep the current app */
        hb_trace_log("APPBUSY ", L->app_id, 1u);
        return 1;
    }
    s_shared.prepare_unload = 0;
    hb_surface_drain_pending();
    hb_free_app_aux();
    hb_sled_init();
    hb_unload_other_apps(slot);
    load_state = hb_ensure_app_executable(slot, L);
    if (!load_state && hb_bg_stop()) {
        hb_unload_other_apps(slot);
        load_state = hb_ensure_app_executable(slot, L);
    }
    if (load_state == 1 && s_any_unloaded)
        hb_icache_sweep();
    if (!load_state) {
        if (slot < 32) s_app_fail_mask |= 1u << slot;
        hb_boot_report(BOOT_REPORT_FAILMASK_OFFSET, s_app_fail_mask);
        hb_report_launch_memory(L->app_id, HB_LAUNCH_LOAD_FAILED);
        hb_trace_log("SWAPFAIL", L->app_id, hb_os_heap_largest());
        if (s_surface_arena && prev) {
            s_surface_frame = prev;   /* nothing was unloaded (no sled): resume */
        } else {
            s_cur_app_id = 0;         /* Home recovers through the exit path */
            s_surface_code = 0;
        }
        return 1;
    }
    if (slot < 32) s_app_fail_mask &= ~(1u << slot);
    hb_boot_report(BOOT_REPORT_FAILMASK_OFFSET, s_app_fail_mask);
    s_cur_exec_load_state = (uint8_t)load_state;
    s_cur_app_kind = HB_APP_KIND_CUSTOM_SCREEN;
    s_surface_arena = s_app_arena[slot];
    s_surface_reloc_entry = s_app_entry[slot];
    s_surface_code_len = s_app_code_len[slot];
    s_surface_code = s_surface_reloc_entry ? 1u : 0u;
    s_cur_app_id = L->app_id;
    s_shared.launcher.was_boot = 0;
    s_shared.launcher.was_return = s_swap_was_return;
    s_shared.launcher.reserved[0] = s_swap_action;
    s_gfx_ready = 0;                  /* draw_hook runs the new entry (like a launch) */
    s_surface_frame = 0;
    hb_trace_log("SWAPRUN ", L->app_id, (uint32_t)load_state);
    ((gfx0_t)(A_VIEW_INVAL | 1u))(s_surface_view);
    return 1;
}

/* Darwin -> GL app or native screen: push over the live Darwin surface. */
static void hb_launch_over(void *self, int slot)
{
    const hb_app_launch_t *L = &g_launch[slot];
    uint16_t prev_kind = s_cur_app_kind;
    int (*prev_unload)(void) = s_shared.prepare_unload;
    int over = s_cur_app_id != 0 && prev_kind == HB_APP_KIND_CUSTOM_SCREEN && s_surface_view;
    s_push_over = 0;
    hb_app_launch(self, L);
    if (!over) return;
    if (L->app_kind == HB_APP_KIND_OS_PLACEHOLDER) {
        /* The native screen covers the still-loaded Darwin; it resumes if that
         * screen goes back, and Home returns through the exit path. */
        s_cur_app_kind = prev_kind;
        s_shared.prepare_unload = prev_unload;
        s_push_over = 2;
    } else if (s_cur_app_id == L->app_id) {
        s_push_over = 1;
    } else {
        /* Load failed after Darwin was unloaded: bring Darwin back on its surface. */
        int k = hb_home_slot();
        hb_trace_log("OVERFAIL", L->app_id, hb_os_heap_largest());
        if (k >= 0 && k != slot && s_timer_magic == TIMER_MAGIC) {
            s_swap_frame = 0;
            s_swap_slot = (int8_t)k;
            s_swap_was_return = 1;
            s_swap_action = 0;
            hb_schedule_app_refresh_ms(self, 80u);
        }
        return;
    }
    hb_surface_stop_timer();          /* the incoming screen's view owns the heartbeat */
    hb_trace_log("PUSHOVER", L->app_id, s_push_over);
}

static int hb_darwin_gestures_live(void)
{
    return !s_gestures_off && s_home_app_id && s_launcher_home_self &&
           ((s_homeboot_cached && !s_homeboot_suppressed) || s_launcher_return_after_app) &&
           s_cur_app_id && s_cur_app_id != s_home_app_id &&
           s_cur_app_kind == HB_APP_KIND_CUSTOM_SCREEN && s_surface_frame && s_surface_view &&
           s_swap_slot < 0 && !s_gest_req;
}

/* UI task, every touch event (posttouch hook). Observes the first finger only;
 * the app keeps receiving every sample unchanged. */
static void hb_darwin_gesture_feed(int r, int32_t x, int32_t y, int32_t down)
{
    if (s_darwin_blank_ms) hb_darwin_failsafe();
    if (r <= 0 || !down) {
        if (s_gest_down && (s_gest_track == 1u || s_gest_track == 2u) &&
            (uint32_t)(hb_time_uptime_ms() - s_gest_t0) <= DARWIN_SWIPE_MS &&
            hb_darwin_gestures_live()) {
            int32_t dx = s_gest_x - s_gest_x0, dy = s_gest_y - s_gest_y0;
            int32_t ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
            uint8_t g = 0;
            if (s_gest_track == 1u && dx >= DARWIN_SWIPE_MIN && ay * 2 <= dx) g = DARWIN_GESTURE_BACK;
            if (s_gest_track == 2u && dy >= DARWIN_SWIPE_MIN && ax * 2 <= dy) g = DARWIN_GESTURE_CC;
            if (g) {
                s_gest_req = g;
                hb_trace_log("GESTURE ", g, s_cur_app_id);
                hb_schedule_app_refresh_ms(s_launcher_home_self, 30u);
            }
        }
        s_gest_down = 0;
        s_gest_track = 0;
        return;
    }
    if (!s_gest_down) {
        s_gest_down = 1;
        s_gest_track = 3;
        if (hb_darwin_gestures_live()) {
            if (x < DARWIN_EDGE_PX) s_gest_track = 1;
            else if (y < DARWIN_EDGE_PX) s_gest_track = 2;
        }
        s_gest_x0 = x;
        s_gest_y0 = y;
        s_gest_t0 = hb_time_uptime_ms();
    }
    s_gest_x = x;
    s_gest_y = y;
}

/* The Home timer: in-place switches, gestures, then the Darwin return / queued launch. */
static int hb_darwin_home_timer(void *self)
{
    int fast = s_home_return_fast;
    uint8_t g = s_gest_req;
    s_home_return_fast = 0;
    s_gest_req = 0;
    (void)hb_home_slot();
    if (s_swap_slot >= 0 && hb_swap_finish(self)) return 1;
    if (g && s_home_app_id && s_cur_app_id && s_cur_app_id != s_home_app_id) {
        s_launcher_return_after_app = 0;
        s_launcher_pending_sbid[0] = 0;
        if (hb_swap_begin(self, hb_home_slot(), 1u,
                          g == DARWIN_GESTURE_CC ? (uint8_t)HB_LAUNCHER_ACTION_CONTROL_CENTER : 0u))
            return 1;
    }
    if (s_home_return_cancel) {
        s_home_return_cancel = 0;
        s_homeboot_attempted = 1;     /* the multi-click belongs to the OS */
        s_homeboot_returning = 0;
        hb_darwin_unblank();
        return 1;
    }
    if (fast && hb_button_pressed(HB_BTN_HOME) && s_home_hold_polls < 8u) {
        s_home_hold_polls++;          /* a click may still be in progress */
        s_home_return_fast = 1;
        hb_schedule_app_refresh_ms(self, 250u);
        return 1;
    }
    s_home_hold_polls = 0;
    if (!fast)
        (void)hb_refresh_apps(1);
    if (*(volatile uint32_t *)DARWIN_DISKMODE_PTR) {
        hb_darwin_unblank();
        return 1;
    }
    s_gestures_off = hb_fs_exists("/Apps/.nogestures") ? 1u : 0u;
    /* Home pressed while Darwin was covered by a native screen: its view is hidden
     * (no heartbeat) and went with the popped screens. */
    if (fast && s_home_up_ms && s_cur_app_id && !s_surface_view &&
        s_timer_magic != TIMER_MAGIC && (uint32_t)(hb_time_uptime_ms() - s_home_up_ms) < 3000u) {
        hb_trace_log("HOMEHIDN", s_cur_app_id, 0u);
        hb_surface_teardown();
    }
    if (hb_resident_launcher_return_home(self)) return 1;
    if (hb_try_autolaunch(self)) return 1;
    if (hb_resident_launcher_dispatch(self)) return 1;
    hb_darwin_unblank();
    return 1;
}
/* Home released while a surface app's own screen is in front (UI task, inside
 * the controller's action dispatch). LVGL apps switch back to Darwin in place,
 * Darwin itself goes to its first page; GL apps and covered screens keep the
 * OS path (they need the pop). Returns 1 when consumed. */
#ifndef HB_LAUNCHER_ACTION_HOME
#define HB_LAUNCHER_ACTION_HOME 2u
#endif
static int hb_darwin_home_intercept(void)
{
    if (!(s_homeboot_cached && !s_homeboot_suppressed) || !s_launcher_home_self) return 0;
    if (!s_cur_app_id || s_cur_app_kind != HB_APP_KIND_CUSTOM_SCREEN || !s_surface_view ||
        !s_surface_frame || s_push_over || s_timer_magic != TIMER_MAGIC) return 0;
    if (*(volatile uint32_t *)DARWIN_DISKMODE_PTR) return 0;
    (void)hb_home_slot();
    if (!s_home_app_id) return 0;
    s_home_hook_seen = 1;
    if (s_home_press_blank) { s_home_press_blank = 0; hb_darwin_unblank(); }
    if (s_cur_app_id == s_home_app_id) {
        s_shared.launcher.reserved[0] = HB_LAUNCHER_ACTION_HOME;   /* Darwin polls it */
        hb_trace_log("HOMEDRWN", s_cur_app_id, 0);
        return 1;
    }
    if (s_swap_slot < 0 && !s_gest_req) {
        s_launcher_return_after_app = 0;
        s_gest_req = DARWIN_GESTURE_BACK;
        hb_schedule_app_refresh_ms(s_launcher_home_self, 10u);
    }
    hb_trace_log("HOMESWAP", s_cur_app_id, 0);
    return 1;
}

/* Hardware keys are dispatched by name to TSilverGlobalCntlr (whatever screen is
 * in front); its "HandleHomeButtonUp" pops to the native Home (0x082406d6). The
 * class has two vtable copies (plain and transition add-on); both get the hook,
 * verified against the stock dispatcher first. Returns 1 = handled. */
#define GLOBAL_DISPATCH_ORIG  0x0823e521u
#define GLOBAL_DISPATCH_SLOT0 0x087a90b4u   /* TSilverGlobalCntlr vtable + 0x190 */
#define GLOBAL_DISPATCH_SLOT1 0x087bea58u   /* TSilverCntlrTransitionAddon<..> + 0x190 */
static uint8_t s_global_key_logs;

static int hb_name_is(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return !*a && !*b;
}

__attribute__((section(".text.hook"), used, noinline))
static int global_action_hook(void *self, const char *name, void *msg)
{
    if (name && name[0] == 'H' && hb_name_is(name, "HandleHomeButtonUp")) {
        if (s_covered_view && s_cur_app_id && s_cur_app_kind == HB_APP_KIND_CUSTOM_SCREEN) {
            /* Darwin is under a native screen (Settings > Bluetooth): the OS pops
             * everything; Darwin comes back dark-to-lit as on any Home return. */
            s_covered_view = 0;
            s_live_view = 0;
            hb_surface_teardown();
            hb_darwin_return_arm();
            hb_trace_log("GHOMECOV", s_cur_app_id, 0);
            return ((dispatch_t)GLOBAL_DISPATCH_ORIG)(self, name, msg);
        }
        const int took = hb_darwin_home_intercept();
        if (s_global_key_logs < 32u) { s_global_key_logs++; hb_trace_log("GHOMEUP ", (uint32_t)took, s_cur_app_id); }
        if (took) return 1;
    }
    return ((dispatch_t)GLOBAL_DISPATCH_ORIG)(self, name, msg);
}

static void hb_hook_global_slot(uint32_t slot_addr)
{
    volatile uint32_t *slot = (volatile uint32_t *)(uintptr_t)slot_addr;
    const uint32_t mine = (uint32_t)(uintptr_t)&global_action_hook | 1u;
    const uint32_t cur = *slot;
    if (cur != GLOBAL_DISPATCH_ORIG && cur != mine) {
        hb_trace_log("GHOOKNO ", slot_addr, cur);   /* not the firmware we know: leave it */
        return;
    }
    *slot = mine;
    hb_icache_invalidate(slot_addr & ~31u, 64u);
    hb_trace_log("GHOOK   ", slot_addr, cur);
}

static void hb_install_app_home_hook(void)
{
    hb_hook_global_slot(GLOBAL_DISPATCH_SLOT0);
    hb_hook_global_slot(GLOBAL_DISPATCH_SLOT1);
}
/* ---- end Darwin system navigation ---- */'''

DARWIN_NAV_DECLS = r"""
/* Darwin system navigation (defined with the Darwin launcher helpers below). */
static void hb_darwin_gesture_feed(int r, int32_t x, int32_t y, int32_t down);
static void hb_darwin_surface_exit(void *view, int dst);
static void hb_darwin_frame_drawn(void);
static int  hb_darwin_is_home_button_up(const char *name);
static void hb_darwin_home_action(void *self, int homeboot, int main_screen);
/* The OS keeps earlier surface views alive in its screen cache and sends them
 * exit-begin / visibility too (each Darwin return pushes a new screen). Only the
 * view injected for the current launch may tear the app down or re-arm the
 * heartbeat; a stale view's exit used to tear down the app that had just been
 * launched (HOMEFAIL lit the native Home) and re-arm a second Darwin launch. */
static void    *s_live_view;
/* The view a screen was just pushed over (native Bluetooth, a GL app): the OS
 * sends it exit-begin twice; the repeat must not tear the app down. Cleared
 * when that view is shown again (Back) or by the next launch. */
static void    *s_covered_view;
static uint8_t  s_frame_full = 1;   /* the last surface draw filled the panel */
/* Home pressed inside a surface app: dark at once, before the OS draws the zoom
 * to the native Home. 0 none, 1 Home held, 2 released (waiting for exit-begin). */
static uint8_t  s_home_press_blank;
static uint32_t s_home_press_ms;
/* The screen controller pushed for the current surface app. Home on it is
 * dispatched as "HandleHomeButtonUp" to its class's action slot; the resident
 * handles that itself (no OS pop, so the native Home is never drawn). */
static void    *s_app_cntlr;
static uint8_t  s_home_hook_seen;   /* Home was intercepted this boot */
static int  hb_swap_begin(void *self, int slot, uint8_t was_return, uint8_t action);
static void hb_launch_over(void *self, int slot);
static int  hb_home_slot(void);
static void hb_launch_home_now(void *self, int slot);
"""

# (function, upstream NanoApps text, Darwin V4 text) edits inside stock hooks. Each
# is applied only when the function exists; a function matching neither is refused.
DARWIN_LIVE_VIEW_DECLS = r"""/* The OS keeps earlier surface views alive in its screen cache and sends them
 * exit-begin / visibility too (each Darwin return pushes a new screen). Only the
 * view injected for the current launch may tear the app down or re-arm the
 * heartbeat; a stale view's exit used to tear down the app that had just been
 * launched (HOMEFAIL lit the native Home) and re-arm a second Darwin launch. */
static void    *s_live_view;
/* The view a screen was just pushed over (native Bluetooth, a GL app): the OS
 * sends it exit-begin twice; the repeat must not tear the app down. Cleared
 * when that view is shown again (Back) or by the next launch. */
static void    *s_covered_view;
static uint8_t  s_frame_full = 1;   /* the last surface draw filled the panel */
/* Home pressed inside a surface app: dark at once, before the OS draws the zoom
 * to the native Home. 0 none, 1 Home held, 2 released (waiting for exit-begin). */
static uint8_t  s_home_press_blank;
static uint32_t s_home_press_ms;
/* The screen controller pushed for the current surface app. Home on it is
 * dispatched as "HandleHomeButtonUp" to its class's action slot; the resident
 * handles that itself (no OS pop, so the native Home is never drawn). */
static void    *s_app_cntlr;
static uint8_t  s_home_hook_seen;   /* Home was intercepted this boot */
"""

# Hooks that later resident features (background audio) extended further: their
# presence means the V4 edit is already in, in a newer form.
DARWIN_NAV_LATER_MARKS = {'draw_hook': ('hb_bg_tick();',),
                          'hb_visibility_hook': ('s_covered_view = 0;',)}

DARWIN_NAV_HOOK_EDITS = [
    ('hb_posttouch_hook',
     """    hb_earpods_ui_poll();
    return ((posttouch_t)TRAMP(s_posttouch_tramp))(self);""",
     """    hb_earpods_ui_poll();
    if (r >= 0)
        hb_darwin_gesture_feed(r, mb[1], mb[2], mb[3]);   /* observe only: never edits touches */
    return ((posttouch_t)TRAMP(s_posttouch_tramp))(self);"""),
    ('hb_visibility_hook',
     """    hb_trace_log("XSHOW   ", (uint32_t)(uintptr_t)self, (uint32_t)show);
    if (!show)
        hb_surface_stop_timer();""",
     """    hb_trace_log("XSHOW   ", (uint32_t)(uintptr_t)self, (uint32_t)show);
    /* Only the view the heartbeat is bound to stops it: hiding a covered screen's
     * view must not freeze the screen pushed over it. */
    if (!show && (!s_surface_view || self == s_surface_view))
        hb_surface_stop_timer();"""),
    ('hb_visibility_hook',
     ("""    if (show && (s_surface_frame || s_gl_frame_fn) && !s_timer_started) {""",
      """    if (show && (s_surface_frame || s_gl_frame_fn) && !s_timer_started &&
        hb_view_kind(self)"""),
     """    if (show && (s_surface_frame || s_gl_frame_fn) && !s_timer_started &&
        (!s_live_view || self == s_live_view) &&
        hb_view_kind(self) == (s_cur_app_kind == HB_APP_KIND_GL_SURFACE ? HB_VIEW_GL
                                                                       : HB_VIEW_CUSTOM)) {"""),
    ('hb_dtor_hook0',
     """    dtor_t f = s_orig_dtor0[hb_view_kind(self)];
    hb_surface_stop_timer();""",
     """    dtor_t f = s_orig_dtor0[hb_view_kind(self)];
    if (!s_surface_view || self == s_surface_view)
        hb_surface_stop_timer();"""),
    ('hb_dtor_hook1',
     """    dtor_t f = s_orig_dtor1[hb_view_kind(self)];
    hb_surface_stop_timer();""",
     """    dtor_t f = s_orig_dtor1[hb_view_kind(self)];
    if (!s_surface_view || self == s_surface_view)
        hb_surface_stop_timer();"""),
    ('hb_exit_hook',
     """    exit_fn_t f = s_orig_exit[hb_view_kind(self)];
    /* dst 8 = the OS covering us with another screen (Now Playing via double-click
     * Home), NOT leaving for Home (observed 0x13). Tearing down there left a live view
     * with no app behind it after swiping back. Keep the app; the visibility hook
     * re-arms the heartbeat when the view is shown again. */
    if (dst != 8)
        hb_surface_teardown();
    else
        hb_nav_backswipe_set(1);     /* the covering screen needs the OS swipe-back */
    if (f) f(self, dst);""",
     """    exit_fn_t f = s_orig_exit[hb_view_kind(self)];
    /* Teardown, cover (dst 8) and Darwin's Home return: hb_darwin_surface_exit. */
    hb_darwin_surface_exit(self, dst);
    if (f) f(self, dst);"""),
    ('templ_hook',
     """                hb_trace_log("TMPLREU ", (uint32_t)(uintptr_t)*slot, (uint32_t)gl);
""",
     """                hb_trace_log("TMPLREU ", (uint32_t)(uintptr_t)*slot, (uint32_t)gl);
                s_live_view = *slot;
"""),
    ('templ_hook',
     """                hb_trace_log("GLINJ   ", (uint32_t)(uintptr_t)v, 0);
""",
     """                hb_trace_log("GLINJ   ", (uint32_t)(uintptr_t)v, 0);
                s_live_view = *slot;
"""),
    ('templ_hook',
     """                hb_trace_log("TMPLINJ ", (uint32_t)(uintptr_t)v, 0);
""",
     """                hb_trace_log("TMPLINJ ", (uint32_t)(uintptr_t)v, 0);
                s_live_view = *slot;
"""),
    ('draw_hook',
     """    if (s_surface_frame)
        s_surface_frame();                  /* lv_timer_handler: advance + render */
""",
     """    if (s_surface_frame) {
        s_surface_frame();                  /* lv_timer_handler: advance + render */
        hb_darwin_frame_drawn();            /* light a panel blanked for the Home takeover */
    }
"""),
]


def c_function_span(text: str, name: str):
    """(start, end) of one C function definition by identifier, or None."""
    pattern = re.compile(r'(?m)^[ \t]*(?:static\s+)?[A-Za-z_][\w\s\*]*?\b' + re.escape(name) + r'\s*\([^;{}]*\)\s*\{')
    match = pattern.search(text)
    if not match:
        return None
    i = text.find('{', match.start(), match.end())
    depth = 0
    state = 'code'
    while i < len(text):
        c = text[i]
        n = text[i + 1] if i + 1 < len(text) else ''
        if state == 'code':
            if c == '"': state = 'string'
            elif c == "'": state = 'char'
            elif c == '/' and n == '*': state = 'block_comment'; i += 1
            elif c == '/' and n == '/': state = 'line_comment'; i += 1
            elif c == '{': depth += 1
            elif c == '}':
                depth -= 1
                if depth == 0:
                    return match.start(), i + 1
        elif state == 'string':
            if c == '\\': i += 1
            elif c == '"': state = 'code'
        elif state == 'char':
            if c == '\\': i += 1
            elif c == "'": state = 'code'
        elif state == 'block_comment':
            if c == '*' and n == '/': state = 'code'; i += 1
        elif state == 'line_comment':
            if c == '\n': state = 'code'
        i += 1
    raise RuntimeError(f'Unclosed function {name}()')


def patch_darwin_navigation(text: str) -> tuple[str, bool]:
    """Install or upgrade the V4 navigation block and its hook points (idempotent)."""
    before = text
    if DARWIN_NAV_BEGIN in text:
        start = text.index(DARWIN_NAV_BEGIN)
        end = text.index(DARWIN_NAV_END, start) + len(DARWIN_NAV_END)
        text = text[:start] + DARWIN_NAV + text[end:]
    else:
        anchor = 'static void hb_mark_darwin_resident_active(void)\n{'
        if anchor not in text:
            raise RuntimeError('Cannot find the resident proof helper to install Darwin navigation.')
        text = text.replace(anchor, DARWIN_NAV + '\n\n' + anchor, 1)
    if 'static void hb_darwin_gesture_feed(int r, int32_t x, int32_t y, int32_t down);' not in text:
        anchor = 'typedef int (*posttouch_t)(void *self);\n'
        if anchor in text:
            text = text.replace(anchor, anchor + DARWIN_NAV_DECLS, 1)
        else:
            marker = 'static int             g_launch_count;'
            text = text.replace(marker, marker + '\n' + DARWIN_NAV_DECLS.strip('\n'), 1)
    if 'static void    *s_live_view;' not in text:
        anchor = 'static void hb_darwin_home_action(void *self, int homeboot, int main_screen);\n'
        if anchor not in text:
            raise RuntimeError('Cannot find the Darwin navigation declarations to add live-view tracking.')
        text = text.replace(anchor, anchor + DARWIN_LIVE_VIEW_DECLS, 1)
    if 'static void    *s_app_cntlr;' not in text:
        anchor = 'static uint32_t s_home_press_ms;\n'
        if anchor not in text:
            raise RuntimeError('Cannot find the Darwin navigation declarations to add the app controller.')
        text = text.replace(anchor, anchor + DARWIN_LIVE_VIEW_DECLS.split(anchor, 1)[1], 1)
    push = '        hb_silver_push_screen_id(self, L->screen_id, L->layout_id);'
    push2 = '        s_app_cntlr = hb_silver_push_screen_id(self, L->screen_id, L->layout_id);'
    live = '        s_live_view = 0;              /* only the view injected for this launch owns it */\n'
    if push in text:
        text = text.replace(push, push2)
    cov = '        s_covered_view = 0;\n'
    if live + cov + push2 not in text:
        text = text.replace(live + push2, push2).replace(push2, live + cov + push2)
    if 'hb_install_app_home_hook();' not in text.split(DARWIN_NAV_END, 1)[-1]:
        anchor = '    hb_install_settings_row();\n'
        if anchor in text:  # absent only in reduced test residents
            text = text.replace(anchor, anchor + '    hb_install_app_home_hook();\n', 1)
    for name, olds, new in DARWIN_NAV_HOOK_EDITS:
        span = c_function_span(text, name)
        if span is None:
            continue
        body = text[span[0]:span[1]]
        if new in body or any(m in body for m in DARWIN_NAV_LATER_MARKS.get(name, ())):
            continue
        if isinstance(olds, str):
            olds = (olds,)
        old = next((o for o in olds if o in body), None)
        if old is None:
            raise RuntimeError(f'{name}() does not match the expected NanoApps hook text; refusing to guess.')
        text = text[:span[0]] + body.replace(old, new, 1) + text[span[1]:]
    return text, text != before


def patch_existing_resident(text: str) -> tuple[str, bool]:
    """Upgrade any previously patched Darwin resident to the matched LHB3 bridge."""
    before = text
    marker = 'static int             g_launch_count;'
    if marker not in text:
        raise RuntimeError('Existing resident has no g_launch_count marker.')
    globals_to_add = [
        ('static void *s_launcher_home_self;', 'static void *s_launcher_home_self;'),
        ('static char s_launcher_pending_sbid[32];', 'static char s_launcher_pending_sbid[32];'),
        ('static uint8_t s_homeboot_attempted;', 'static uint8_t s_homeboot_attempted;'),
        ('static uint8_t s_homeboot_returning;', 'static uint8_t s_homeboot_returning;'),
        ('static uint8_t s_launcher_return_after_app;', 'static uint8_t s_launcher_return_after_app;'),
        ('static uint8_t s_darwin_resident_proof_written;', 'static uint8_t s_darwin_resident_proof_written;'),
        ('static uint32_t s_darwin_blank_ms;', 'static uint32_t s_darwin_blank_ms; /* nonzero while native Home is hidden */'),
        ('static uint8_t s_homeboot_cached;', 'static uint8_t s_homeboot_cached; /* /Apps/.homeboot seen at the last check */'),
        ('static uint8_t s_homeboot_suppressed;', 'static uint8_t s_homeboot_suppressed; /* Volume Up skipped Darwin at cold boot: native Home this boot */'),
        ('static uint8_t s_home_return_fast;', 'static uint8_t s_home_return_fast; /* Home/gesture return: relaunch Darwin without a catalog rescan */'),
        ('static uint8_t s_home_return_cancel;', 'static uint8_t s_home_return_cancel; /* Home multi-click: leave it to the OS */'),
        ('static uint8_t s_home_takeover_busy;', 'static uint8_t s_home_takeover_busy; /* inside the Home timer launch work */'),
        ('static uint8_t s_darwin_blank_frames;', 'static uint8_t s_darwin_blank_frames; /* app frames drawn since the panel was blanked */'),
        ('static uint8_t s_push_over;', 'static uint8_t s_push_over; /* 1 GL / 2 native screen pushed over a live surface app */'),
    ]
    missing = [decl for token, decl in globals_to_add if token not in text]
    if missing:
        text = text.replace(marker, marker + '\n' + '\n'.join(missing), 1)
    if 'static void hb_schedule_app_refresh(void *self);' not in text:
        text = text.replace(marker, marker + '\nstatic void hb_schedule_app_refresh(void *self);', 1)
    pack_insertion = 'static uint32_t hb_pack_size(const void *pack)'
    if 'hb_resident_launcher_count' not in text:
        if pack_insertion not in text: raise RuntimeError('Cannot find resident bridge insertion point.')
        accessors = ('static int hb_resident_launcher_count(void) { return g_launch_count; }\n'
                     'static const char *hb_resident_launcher_sbid_at(int i) { return (i < 0 || i >= g_launch_count) ? 0 : g_launch[i].sbid; }\n\n')
        text = text.replace(pack_insertion, accessors + pack_insertion, 1)
    if 'static void hb_mark_darwin_resident_active(void)' not in text:
        home_hook_marker = 'static int hb_home_message_hook(void *self, void *msg)'
        if home_hook_marker not in text: raise RuntimeError('Cannot find Home hook to install resident proof helper.')
        text = text.replace(home_hook_marker, V3_RESIDENT_PROOF + '\n\n' + home_hook_marker, 1)
    if 'static void hb_darwin_blank(void)' not in text:
        proof_marker = 'static void hb_mark_darwin_resident_active(void)\n{'
        if proof_marker not in text: raise RuntimeError('Cannot find resident proof helper to install the boot blanking helper.')
        text = text.replace(proof_marker, V3_BLANK + '\n\n' + proof_marker, 1)
    replacements = {
        'hb_resident_launcher_request': V3_REQUEST,
        'hb_resident_launcher_dispatch': V3_DISPATCH,
        'hb_resident_launcher_return_home': V3_RETURN_HOME,
        'hb_try_autolaunch': AUTO_LAUNCH_FUNCTION,
        'hb_home_message_hook': V3_HOME_HOOK,
        'hb_darwin_blank': V3_BLANK_ONLY,
        'hb_darwin_unblank': V3_UNBLANK,
    }
    # The count and sbid accessors from previous releases are ABI-compatible.
    for name, body in replacements.items():
        text = replace_named_c_function(text, name, body)
    for name in ('rawmsg_hook', 'action_hook'):
        pat = re.compile(r'(?m)^([ \t]*(?:static )?int ' + name + r'\([^\n]*\)\s*\{)')
        m = pat.search(text)
        if m:
            body_end = text.find('\n}', m.end())
            body = text[m.end():body_end if body_end >= 0 else len(text)]
            additions = []
            if 's_launcher_home_self = self;' not in body:
                additions.append('    s_launcher_home_self = self;')
            if 'hb_mark_darwin_resident_active();' not in body:
                additions.append('    hb_mark_darwin_resident_active();')
            if additions:
                text = text[:m.end()] + '\n' + '\n'.join(additions) + text[m.end():]
    text, _ = patch_homeboot_schedule(text)
    text, _ = patch_home_return_autolaunch(text)
    # V3 bridge table initialization uses same member layout but a new magic.
    text, _ = ensure_launcher_shared_init(text)
    text, _ = patch_darwin_navigation(text)
    return text, text != before


def patch_compact_bootstrap(repo: Path) -> bool:
    """Apply the proven minimal SDK source set and compact ARM ELF alignment."""
    bootstrap = repo / 'system/disk_bootstrap/Makefile'
    sdk_makefile = repo / 'sdk/hb_app.mk'
    if not bootstrap.is_file() or not sdk_makefile.is_file():
        raise RuntimeError('NanoApps bootstrap build files are missing; cannot configure Darwin resident firmware.')

    lines = [
        "APP_NAME := disk_bootstrap",
        "SRCS := disk_bootstrap.c",
        "RELOC := 1",
        "EXTRA_CFLAGS += -DHB_RELOC_BOOT_ONLY",
        "",
        "SDK_SRCS_ONLY := " + chr(92),
        "    ../../sdk/hb_fs.c " + chr(92),
        "    ../../sdk/hb_heap.c " + chr(92),
        "    ../../sdk/hb_trace.c " + chr(92),
        "    ../../sdk/hb_shared.c " + chr(92),
        "    ../../sdk/hb_silver_uitask.c " + chr(92),
        "    ../../sdk/hb_reloc.c " + chr(92),
        "    ../../sdk/hb_reloc_file.c",
        "",
        "include ../../sdk/hb_app.mk",
    ]
    desired = "\n".join(lines) + "\n"
    old = bootstrap.read_text(encoding='utf-8')
    changed = False
    if old != desired:
        backup = bootstrap.with_suffix(bootstrap.suffix + '.pre-darwin-compact.bak')
        if not backup.exists(): shutil.copy2(bootstrap, backup)
        bootstrap.write_text(desired, encoding='utf-8', newline='\n')
        changed = True

    sdk = sdk_makefile.read_text(encoding='utf-8')
    additions = []
    if 'ifneq ($(strip $(SDK_SRCS_ONLY)),)' not in sdk:
        additions.append('# Darwin boot-critical image: allow a restricted SDK source list.\n'
                         'ifneq ($(strip $(SDK_SRCS_ONLY)),)\n'
                         '  SDK_SRCS := $(SDK_SRCS_ONLY)\n'
                         'endif\n')
    alignment = '-Wl,-z,max-page-size=0x1000 -Wl,-z,common-page-size=0x1000'
    if alignment not in sdk:
        additions.append('# Keep ARM32 relocatable payload sections below the 16-bit offset limit.\n'
                         'RELOC_LDFLAGS += ' + alignment + '\n')
    if additions:
        backup = sdk_makefile.with_suffix(sdk_makefile.suffix + '.pre-darwin-compact.bak')
        if not backup.exists(): shutil.copy2(sdk_makefile, backup)
        sdk_makefile.write_text(sdk.rstrip() + '\n\n' + '\n'.join(additions), encoding='utf-8', newline='\n')
        changed = True
    return changed


def patch_resident(path: Path) -> bool:
    text = path.read_text(encoding='utf-8')
    if 'hb_resident_launcher_request' in text and 's_homeboot_attempted' in text:
        text, changed = patch_existing_resident(text)
        if changed:
            path.write_text(text, encoding='utf-8', newline='\n')
        return changed

    globals_marker = 'static int             g_launch_count;'
    if globals_marker not in text:
        raise RuntimeError('Resident source does not match expected app-registry layout (g_launch_count).')
    text = text.replace(globals_marker, globals_marker + '''
static void *s_launcher_home_self;
static char s_launcher_pending_sbid[32];
static uint8_t s_homeboot_attempted; /* one custom-home launch per cold boot */
static uint8_t s_homeboot_returning; /* physical Home button: return to grid, not lock screen */
static uint8_t s_launcher_return_after_app;
static uint8_t s_darwin_resident_proof_written;
static void hb_schedule_app_refresh(void *self);
''', 1)

    insert_marker = 'static uint32_t hb_pack_size(const void *pack)'
    if insert_marker not in text:
        raise RuntimeError('Could not locate insertion point after hb_app_launch().')
    api_impl = r'''/* ---- App-side launcher bridge ------------------------------------------------
 * A homebrew UI cannot call hb_app_launch while its own callback is executing:
 * that would unload the current image underneath its stack. Apps therefore
 * queue an SBID; the Home message hook dispatches it after the callback returns. */
static int hb_resident_launcher_count(void)
{
    return g_launch_count;
}
static const char *hb_resident_launcher_sbid_at(int index)
{
    if (index < 0 || index >= g_launch_count) return 0;
    return g_launch[index].sbid;
}
static int hb_resident_launcher_request(const char *sbid)
{
    uint32_t n = 0;
    if (!sbid || !s_launcher_home_self || s_refreshing) return -1;
    if (s_launcher_pending_sbid[0]) return -2;
    while (sbid[n] && n < sizeof(s_launcher_pending_sbid) - 1u) n++;
    if (n == 0 || sbid[n] != 0) return -3;
    for (uint32_t i = 0; i < n; i++) s_launcher_pending_sbid[i] = sbid[i];
    s_launcher_pending_sbid[n] = 0;
    hb_schedule_app_refresh(s_launcher_home_self);
    return 0;
}
static void hb_resident_launcher_dispatch(void *self)
{
    char wanted[32];
    uint32_t n = 0;
    if (!s_launcher_pending_sbid[0]) return;
    while (s_launcher_pending_sbid[n] && n < sizeof(wanted) - 1u) {
        wanted[n] = s_launcher_pending_sbid[n]; n++;
    }
    wanted[n] = 0;
    s_launcher_pending_sbid[0] = 0; /* clear before launch/unload */
    for (int k = 0; k < g_launch_count; k++) {
        const char *a = g_launch[k].sbid, *p = wanted;
        while (*a && *a == *p) { a++; p++; }
        if (*a == 0 && *p == 0) {
            hb_trace_log("APPREQ  ", (uint32_t)k, g_launch[k].app_id);
            s_launcher_return_after_app = 1;
            hb_app_launch(self, &g_launch[k]);
            return;
        }
    }
    hb_trace_log("APPNFND ", 0, 0);
}
static int hb_resident_launcher_return_home(void *self)
{
    if (!s_launcher_return_after_app || s_cur_app_id != 0) return 0;
    s_launcher_return_after_app = 0;
    for (int k = 0; k < g_launch_count; k++) {
        const char *a = g_launch[k].sbid, *p = "hb.home";
        while (*a && *a == *p) { a++; p++; }
        if (*a == 0 && *p == 0) {
            hb_trace_log("HOMERET ", (uint32_t)k, g_launch[k].app_id);
            s_shared.launcher.was_boot = 0;
            s_shared.launcher.was_return = 1;
            hb_app_launch(self, &g_launch[k]);
            return 1;
        }
    }
    hb_trace_log("HOMERET?", 0, 0);
    return 0;
}
'''
    text = text.replace(insert_marker, api_impl + '\n' + insert_marker, 1)

    # The launcher bridge must be initialized in the same shared block the app sees.
    init_marker = 's_shared.trace   = hb_trace_log;'
    if init_marker not in text:
        raise RuntimeError('Could not locate shared-block initialization in payload_entry().')
    init = init_marker + '''
    s_shared.launcher.magic   = HB_LAUNCHER_API_MAGIC;
    s_shared.launcher.count   = hb_resident_launcher_count;
    s_shared.launcher.sbid_at = hb_resident_launcher_sbid_at;
    s_shared.launcher.request = hb_resident_launcher_request;'''
    text = text.replace(init_marker, init, 1)

    # Track the native Home controller whenever its message hook is entered.
    home_sig = 'static int hb_home_message_hook(void *self, void *msg)\n{'
    if home_sig not in text:
        raise RuntimeError('Could not locate hb_home_message_hook().')
    text = text.replace(home_sig, home_sig + '\n    s_launcher_home_self = self;', 1)
    timer_match = re.search(r'(?P<indent>[ \t]*)if \(hb_refresh_apps\(1\)\)\s*\n[ \t]*hb_try_autolaunch\(self\);', text)
    if not timer_match:
        raise RuntimeError('Could not locate app-refresh dispatch in hb_home_message_hook().')
    indent = timer_match.group('indent')
    timer_block = (indent + '(void)hb_refresh_apps(1);\n' +
                   indent + 'if (hb_resident_launcher_return_home(self)) return 1;\n' +
                   indent + 'hb_try_autolaunch(self);\n' +
                   indent + 'hb_resident_launcher_dispatch(self);')
    text = text[:timer_match.start()] + timer_block + text[timer_match.end():]

    raw_sig = 'static int rawmsg_hook(void *self, void *msg)\n{'
    if raw_sig not in text:
        raise RuntimeError('Could not locate rawmsg_hook().')
    text = text.replace(raw_sig, raw_sig + '\n    s_launcher_home_self = self;', 1)
    raw_launch = '''hb_trace_log("HBTAP   ", (uint32_t)k, g_launch[k].app_id);
                hb_app_launch(self, &g_launch[k]);'''
    raw_launch_new = '''hb_trace_log("HBTAP   ", (uint32_t)k, g_launch[k].app_id);
                s_shared.launcher.was_boot = 0;
                s_shared.launcher.was_return = 0;
                hb_app_launch(self, &g_launch[k]);'''
    if raw_launch in text:
        text = text.replace(raw_launch, raw_launch_new, 1)

    # Schedule the Home-queue callback on cold boot for persistent .homeboot,
    # and re-arm the one-shot gate when the user presses Home to return to nanoOS.
    text, _ = patch_homeboot_schedule(text)
    text, _ = patch_home_return_autolaunch(text)

    # Undo the old pre-desktop .homeboot hook. Homeboot is now launched after the
    # native Home catalogue has loaded, which provides a valid controller pointer
    # and prevents the shell from blocking native app registration.
    preboot = r'''/* Optional early-boot iOS alternate:
 * Darwin remains the normal boot destination. When the one-time Volume-Up
 * chord is held and an hb.ios payload is installed, start that payload before
 * native Home. If it returns or fails to load, release its arena and continue
 * into the normal system startup path. */
static void hb_try_preboot_ios(const void *pack, const hb_app_files_t *files, int dc_idx)
{
    if (!pack || !files || !s_fb || !hb_fs_exists("/iOS/.autoboot"))
        return;
    /* Default path is Darwin. Hold Volume Up through boot to select the iOS payload.
     * Do not remove .autoboot: this is a one-boot choice, not a persistent toggle. */
    if (!hb_button_pressed(HB_BTN_VOL_UP)) {
        hb_trace_log("PREBDEF ", 0u, 0u);
        return;
    }
    const hb_app_pack_t *h = (const hb_app_pack_t *)pack;
    const uint32_t *off = (const uint32_t *)((const uint8_t *)pack + 12u);
    for (uint32_t i = 0; i < h->count; i++) {
        const hb_app_bundle_t *b = (const hb_app_bundle_t *)((const uint8_t *)pack + off[i]);
        const char *a = (const char *)b + b->sbid_off;
        const char *want = "hb.ios";
        while (*a && *a == *want) { a++; want++; }
        if (*a == 0 && *want == 0 && files[i].standalone && files[i].folder[0]) {
            char path[96];
            int p = 0, j;
            const char *pre = "/Apps/", *suf = "/app.hbapp";
            for (j = 0; pre[j]; j++) path[p++] = pre[j];
            for (j = 0; files[i].folder[j] && p < 80; j++) path[p++] = files[i].folder[j];
            for (j = 0; suf[j]; j++) path[p++] = suf[j];
            path[p] = 0;
            void *arena = 0;
            uint32_t code_len = 0;
            void *entry = hb_reloc_load_file_verified(
                path, &arena, &code_len, files[i].executable_hash);
            if (!entry || !arena) {
                hb_trace_log("PREBERR ", 1u, i);
                return;
            }
            int devcolor = (dc_idx >= 0 && dc_idx < hb_devcolor_count())
                         ? dc_idx : hb_devcolor_get();
            s_shared.preboot.devcolor  = devcolor;
            s_shared.preboot.keep_logo = 1u;
            s_shared.preboot.reserved  = 0u;
            s_shared.preboot.magic     = HB_PREBOOT_MAGIC;
            hb_trace_log("PREBOOT ", (uint32_t)(uintptr_t)entry, (uint32_t)devcolor);
            ((hb_surface_entry_t)entry)(0, s_fb, FB_W, FB_H, &s_shared);
            /* Returned (missing image or fallback) -> clean up and boot RetailOS */
            s_shared.preboot.magic = 0u;
            hb_os_free(arena);
            hb_icache_sweep();
            return;
        }
    }
}'''
    if '/Apps/.homeboot' in text:
        text = replace_c_function(text, 'static void hb_try_preboot_ios(', preboot)

    # Persistent custom-home auto-start, but only once per cold boot. Unlike the
    # one-shot .autolaunch file, .homeboot survives restart. Some clean upstream
    # revisions do not yet declare hb_try_autolaunch(); add its prototype and
    # implementation rather than assuming a prior Darwin patch created it.
    text = re.sub(r'(?m)^static void hb_try_autolaunch\(void \*self\);$',
                  'static int hb_try_autolaunch(void *self);', text, count=1)
    if not re.search(r'(?m)^static int hb_try_autolaunch\(void \*self\)\s*\{', text):
        pack_marker = 'static uint32_t hb_pack_size(const void *pack)'
        if pack_marker not in text:
            raise RuntimeError('Cannot insert persistent Darwin boot function in resident source.')
        if 'static int hb_try_autolaunch(void *self);' not in text:
            text = text.replace(globals_marker, globals_marker + '\nstatic int hb_try_autolaunch(void *self);', 1)
        text = text.replace(pack_marker, AUTO_LAUNCH_FUNCTION + '\n\n' + pack_marker, 1)
    else:
        text = replace_named_c_function(text, 'hb_try_autolaunch', AUTO_LAUNCH_FUNCTION)
    text, _ = patch_existing_resident(text)

    path.write_text(text, encoding='utf-8', newline='\n')
    return True


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument('--repo', required=True)
    args = ap.parse_args()
    repo = Path(args.repo).resolve()
    if not (repo / 'start').is_file():
        raise SystemExit(f'Not a NanoApps checkout (missing start): {repo}')

    headers = [p for p in repo.rglob('hb_shared.h') if any(x in p.parts for x in ('sdk', 'system'))]
    candidates = list(repo.rglob('silver_resident.c'))
    if not candidates:
        raise SystemExit('Could not find system/silver_resident/silver_resident.c')
    resident = next((p for p in candidates if 'silver_resident' in p.parts), candidates[0])
    targets = [resident, *headers, repo/'apps/home/home.c', repo/'apps/home/home_icons_mask.h', repo/'sdk/hb_launcher.h']

    # Back up original sources before any edits/copies. Never overwrite backups.
    for p in targets:
        if p.is_file():
            backup = p.with_suffix(p.suffix + '.pre-darwin-launcher.bak')
            if not backup.exists(): shutil.copy2(p, backup)

    changed_headers = 0
    for h in headers:
        if patch_shared_header(h):
            changed_headers += 1
    if changed_headers == 0 and not any(
        'HB_LAUNCHER_API_MAGIC' in h.read_text(encoding='utf-8') for h in headers
    ):
        raise SystemExit('Could not find a patchable hb_shared_t declaration in sdk/ or system/.')

    bootstrap_changed = patch_compact_bootstrap(repo)
    resident_changed = patch_resident(resident)

    mapping = {
        ROOT/'source/apps/home/home.c': repo/'apps/home/home.c',
        ROOT/'source/apps/home/home_icons_mask.h': repo/'apps/home/home_icons_mask.h',
        ROOT/'source/sdk/hb_launcher.h': repo/'sdk/hb_launcher.h',
    }
    for src, dst in mapping.items():
        if not src.is_file(): raise SystemExit(f'Missing overlay source: {src}')
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)

    # Ensure the app has a build recipe even when replacing a prior custom home.
    makefile = repo / 'apps/home/Makefile'
    if not makefile.exists():
        makefile.write_text(
            'APP_NAME     := home\n'
            'SRCS         := home.c\n'
            'LV_SURFACE   := 1\n'
            'EXTRA_CFLAGS += -mno-unaligned-access\n'
            'include ../../sdk/hb_app.mk\n',
            encoding='utf-8', newline='\n'
        )

    # Stable app identity keeps updates replacing the same registered Home app.
    info = repo / 'apps/home/Info.plist'
    metadata = plistlib.loads(info.read_bytes()) if info.is_file() else {
        'CFBundleIdentifier': 'org.nanoapps.home',
        'CFBundleName': 'Darwin',
        'CFBundleExecutable': 'home',
        'HBAppKind': 1,
    }
    metadata['CFBundleName'] = 'Darwin'
    metadata['HBIconGlyph'] = 'cat'
    metadata['HBIconColor'] = '#F28C28'
    info.write_bytes(plistlib.dumps(metadata, fmt=plistlib.FMT_XML, sort_keys=False))

    print(f'Patched resident: {resident_changed}')
    print(f'Updated shared headers: {changed_headers}')
    print(f'Updated compact firmware bootstrap: {bootstrap_changed}')
    print('Installed Darwin home app, orange cat identity, status bar, and transparent tintable icon masks.')
    print('Backups use the suffix .pre-darwin-launcher.bak')
    print('A matching firmware rebuild/install is required for the resident bridge and persistent boot hook.')

if __name__ == '__main__':
    main()
