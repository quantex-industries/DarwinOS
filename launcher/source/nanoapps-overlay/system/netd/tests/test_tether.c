/*
 * Host unit test for the pairing-database reader and Settings helpers (sdk/hb_tether.c).
 *   cc -std=c99 -Wall -Wextra -Istub -I../../../sdk -o /tmp/test_tether test_tether.c ../../../sdk/hb_tether.c
 */
#include <stdio.h>
#include <string.h>
#include "hb_sdk.h"
#include "hb_tether.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

/* ---- a tiny in-memory filesystem and a fake netd ---- */
static struct { char path[64]; char data[4096]; uint32_t len; int used; } s_files[8];

static int slot(const char *p, int make)
{
    for (int i = 0; i < 8; i++)
        if (s_files[i].used && !strcmp(s_files[i].path, p)) return i;
    if (!make) return -1;
    for (int i = 0; i < 8; i++)
        if (!s_files[i].used) { s_files[i].used = 1; strcpy(s_files[i].path, p); return i; }
    return -1;
}
uint32_t hb_fs_read(const char *path, void *buf, uint32_t max)
{
    int i = slot(path, 0);
    if (i < 0) return 0;
    uint32_t n = s_files[i].len < max ? s_files[i].len : max;
    memcpy(buf, s_files[i].data, n);
    return n;
}
bool hb_fs_write(const char *path, const void *d, uint32_t n)
{
    int i = slot(path, 1);
    memcpy(s_files[i].data, d, n);
    s_files[i].len = n;
    return true;
}
bool hb_fs_mkdir(const char *path) { (void)path; return true; }
static void put_file(const char *p, const char *text) { hb_fs_write(p, text, (uint32_t)strlen(text)); }

static uint8_t s_started[6];
static int s_starts, s_stops, s_kicks, s_bt_on = 1;
static int f_start(const uint8_t a[6]) { memcpy(s_started, a, 6); s_starts++; return 0; }
static void f_stop(void) { s_stops++; }
static void f_status(hb_net_status_t *st) { memset(st, 0, sizeof *st); st->state = HB_NET_RETRY;
                                            st->last_error = HB_NET_FAIL_REFUSED; }
static void f_kick(void) { s_kicks++; }
static int f_bt(void) { return s_bt_on; }
static hb_net_api_t s_api;
const hb_net_api_t *hb_net(void) { return &s_api; }

#define DB "/iPod_Control/Device/Bluetooth/btdevices.plist"

int main(void)
{
    s_api.magic = HB_NET_API_MAGIC;
    s_api.version = HB_NET_API_VERSION;
    s_api.size = sizeof s_api;
    s_api.start = f_start;
    s_api.stop = f_stop;
    s_api.get_status = f_status;
    s_api.retry_now = f_kick;
    s_api.bt_powered = f_bt;

    /* Nothing paired yet. */
    CHECK(hb_tether_load_devices() == -1);
    CHECK(hb_tether_db_state() == HB_TETHER_DB_MISSING);
    hb_net_status_t st;
    hb_tether_status(&st);
    CHECK(!strcmp(hb_tether_hint(&st), "Pair your phone in Bluetooth"));
    CHECK(hb_tether_connect() == -HB_ENOENT);

    /* AirPods (Audio/Video, 0x240418 -> "GAQk"), a Pixel (Phone, 0x5a020c -> "DAJa"),
     * an Android tablet (Computer/tablet 0x1c011c -> "HAEc") and one with no class. */
    put_file(DB,
        "<?xml version=\"1.0\"?><plist><dict>"
        "<key>11:22:33:44:55:66</key><dict><key>Name</key><string>AirPods Pro</string>"
        "<key>DeviceClass</key><data>GAQk</data></dict>"
        "<key>AA:BB:CC:DD:EE:01</key><dict><key>Name</key><string>Pixel &amp; Co</string>"
        "<key>DeviceClass</key><data>DAJa</data></dict>"
        "<key>aa-bb-cc-dd-ee-02</key><dict><key>Name</key><string>Tab</string>"
        "<key>DeviceClass</key><integer>1835292</integer></dict>"
        "<key>AA:BB:CC:DD:EE:03</key><dict><key>Name</key><string>Mystery</string></dict>"
        "</dict></plist>");
    CHECK(hb_tether_load_devices() == 4);
    CHECK(hb_tether_db_state() == HB_TETHER_DB_OK);
    CHECK(hb_tether_phone_count() == 3);
    CHECK(!strcmp(hb_tether_device(0)->name, "Pixel & Co"));
    CHECK(hb_tether_device(0)->cod == 0x5a020c);
    CHECK(!strcmp(hb_tether_device(1)->name, "Tab") && hb_tether_device(1)->cod == 0x1c011c);
    CHECK(!strcmp(hb_tether_device(2)->name, "Mystery"));
    CHECK(!strcmp(hb_tether_device(3)->name, "AirPods Pro") && !hb_tether_device(3)->is_phone);

    /* Selection defaults to the first phone; connect starts netd there and kicks it. */
    CHECK(hb_tether_selected() == 0);
    CHECK(hb_tether_connect() == 0);
    CHECK(s_starts == 1 && s_kicks == 1 && s_started[0] == 0xaa && s_started[5] == 0x01);
    CHECK(hb_tether_want_on());
    hb_tether_select(1);
    CHECK(hb_tether_selected() == 1);
    CHECK(hb_tether_select_next_phone() == 2);
    hb_tether_disconnect();
    CHECK(s_stops == 1 && !hb_tether_want_on());

    /* Hints follow the situation. */
    hb_tether_status(&st);
    CHECK(!strcmp(hb_tether_hint(&st), "Turn on Bluetooth tethering"));
    s_bt_on = 0;
    CHECK(!strcmp(hb_tether_hint(&st), "Turn on Bluetooth"));
    CHECK(!strcmp(hb_tether_fail_text(HB_NET_FAIL_AUTH), "Phone refused: re-pair?"));

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("tether: all tests passed\n");
    return 0;
}
