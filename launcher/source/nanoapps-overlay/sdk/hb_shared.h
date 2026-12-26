/*
 * hb_shared.h — state the resident shares with the running app.
 *
 * There is no safe fixed DRAM on the untethered Nano 7: 0x0910xxxx-0x094xxxxx
 * is all live OS heap. So the resident owns one hb_shared_t inside its own
 * heap-loaded image and hands its address to every app entry (the 5th
 * payload_entry argument). The SDK reaches it through the global `hb_shared`,
 * which each image sets at entry; it is NULL until then (every user checks).
 *
 * Bump HB_SHARED_VERSION when the layout changes. Surface runtimes require an
 * exact version match, so a field that old apps can safely ignore is appended
 * with its own magic instead (touch_snap below) and the version stays put.
 */
#ifndef HB_SHARED_H
#define HB_SHARED_H

#include <stdint.h>
#include "hb_net.h"
#include "hb_statusicon.h"
#include "hb_bt.h"

#define HB_SHARED_MAGIC    0x48534248u   /* 'HBSH' */
#define HB_SHARED_VERSION  2u

/* Every OS finger queue's newest sample, copied by the resident at each touch
 * event before the OS drains the queues (polling from an app frame races that
 * drain). finger[q] = { id, status, x, y }; status HB_TOUCH_SNAP_EMPTY when the
 * queue held nothing readable. seq is bumped after each copy. Check magic first:
 * residents before this field existed leave whatever follows hb_shared there. */
#define HB_TOUCH_SNAP_MAGIC  0x504e5354u   /* 'TSNP' */
#define HB_TOUCH_SNAP_EMPTY  0xff
typedef struct {
    uint32_t magic;                       /* HB_TOUCH_SNAP_MAGIC                 */
    volatile uint32_t seq;
    volatile int32_t finger[8][4];        /* id, status, x, y                    */
} hb_touch_snap_t;

/* Pre-desktop cohesive Auto-Boot handoff (used by silver_resident -> iOS app
 * when /iOS/.autoboot is armed and no bypass key is held). Appended with its
 * own magic so HB_SHARED_VERSION stays 2 and existing apps remain ABI-compatible. */
#define HB_PREBOOT_MAGIC     0x4f545541u   /* 'AUTO' */
typedef struct {
    volatile uint32_t magic;               /* HB_PREBOOT_MAGIC when active       */
    volatile int32_t  devcolor;            /* device color index (0..11)         */
    volatile uint32_t keep_logo;           /* 1 = preserve RetailOS boot logo    */
    volatile uint32_t reserved;
} hb_preboot_t;

/* App-to-resident launcher bridge. App requests are deferred to the Home UI queue. */
#define HB_LAUNCHER_API_MAGIC 0x3342484Cu /* LHB3: Home-queue launch bridge */
/* launcher.reserved[0]: one-shot launch action the resident leaves for Darwin
 * (Darwin reads and clears it at entry). reserved[1] stays zero. */
#define HB_LAUNCHER_ACTION_NONE           0u
#define HB_LAUNCHER_ACTION_CONTROL_CENTER 1u /* top-edge swipe in another app */
#define HB_LAUNCHER_ACTION_HOME           2u /* Home pressed while Darwin is in front */
typedef struct {
    uint32_t magic;
    int (*count)(void);
    const char *(*sbid_at)(int index);
    int (*request)(const char *sbid);
    uint8_t was_boot;
    uint8_t was_return;
    uint8_t reserved[2];
} hb_launcher_api_t;

/* Background audio + Now Playing. A music app that is left while it has a play
 * queue (Home, a gesture, opening another app) answers prepare_unload() with
 * HB_PREPARE_KEEP_PLAYING after filling the callbacks: the resident then keeps
 * its image loaded, calls tick() once per frame of whatever app is in front
 * (no LVGL may be touched there), and, when the app is opened again, re-enters
 * it through resume() instead of its entry (its state and screen survive).
 * stop() ends playback so the image may be unloaded (1 = done). The app keeps
 * the now-playing fields current; any app (Darwin's Control Center, Lock Screen
 * and widgets) reads them and controls playback with cmd(). Callbacks run on
 * the UI/draw task. owner_slot is the resident's launch slot, -1 when idle. */
#define HB_BGAUDIO_MAGIC        0x4F494442u   /* 'BDIO' */
#define HB_PREPARE_KEEP_PLAYING 2
enum { HB_BGA_NONE = 0, HB_BGA_PLAYING = 1, HB_BGA_PAUSED = 2 };
enum { HB_BGA_TOGGLE = 1, HB_BGA_NEXT = 2, HB_BGA_PREV = 3, HB_BGA_SEEK_MS = 4 };
struct hb_bgaudio {
    uint32_t magic;                        /* set by the resident                 */
    volatile int32_t owner_slot;           /* resident: background app slot, -1   */
    void (*tick)(void);
    void (*resume)(void);
    int  (*stop)(void);
    int  (*cmd)(int cmd, int arg);
    volatile uint32_t serial;              /* app: bumped when anything below changes */
    volatile uint8_t  state;               /* HB_BGA_*                            */
    uint8_t  pad[3];
    volatile uint32_t pos_ms, dur_ms;
    volatile int32_t  art;                 /* /Music/Artwork/<art>.565, -1 none   */
    char title[48];
    char artist[48];
    char album[48];
};

typedef struct hb_shared {
    uint32_t magic;                       /* HB_SHARED_MAGIC                     */
    uint32_t version;                     /* HB_SHARED_VERSION                   */
    /* Resident-latched touch mailbox [magic, x, y, pressed] (see hb_touch_mb.h). */
    volatile int32_t touch[4];
    /* One app-owned hb_os_alloc block the resident frees on unload (hb_heap.h). */
    void *volatile aux_block;
    /* Screenshot app toggles: 0 off / 1 screenshot / 2 record on triple-click
     * Home; demo status bar (9:41, full battery). */
    volatile uint8_t screenshot_mode;
    volatile uint8_t statusbar_demo;
    uint8_t  pad[2];
    /* The resident's trace ring logger (hb_trace_log forwards here). */
    void (*trace)(const char *tag, uint32_t v1, uint32_t v2);
    /* Stop asynchronous work; return zero while the OS still owns app memory.
     * The resident must not unload or reinitialize the image until this returns 1. */
    int (*prepare_unload)(void);
    /* Appended (version unchanged): multi-finger snapshot, see hb_touch_snap_t. */
    hb_touch_snap_t touch_snap;
    /* Appended (version unchanged): pre-desktop cohesive Auto-Boot handoff. */
    hb_preboot_t preboot;
    /* Appended (version unchanged): status-bar icons, see hb_statusicon.h. Check
     * statusicon.magic == HB_STATUSICON_SLOT_MAGIC first: older residents end before it. */
    hb_statusicon_slot_t statusicon;
    /* Appended (version unchanged): Bluetooth serial link, see hb_bt.h. Check
     * bt.magic == HB_BT_SLOT_MAGIC first: older residents end before it. */
    hb_bt_slot_t bt;
    /* Appended (version unchanged): networking over Bluetooth tethering, see hb_net.h.
     * Check net.magic == HB_NET_SLOT_MAGIC first: older residents end before it. */
    hb_net_slot_t net;

    hb_launcher_api_t launcher; /* v2 optional extension; validate magic */

    /* Appended (version unchanged): background audio, see hb_bgaudio_t. Check
     * bgaudio.magic == HB_BGAUDIO_MAGIC first: older residents end before it. */
    struct hb_bgaudio bgaudio;
} hb_shared_t;

/* Set by the image's entry (resident: its own block; app: the entry argument). */
extern hb_shared_t *hb_shared;

/* Surface-app entry: the resident calls entry(0, fb, w, h, shared). */
typedef void *(*hb_surface_entry_t)(int op, void *fb, int w, int h, hb_shared_t *sh);

#endif /* HB_SHARED_H */
