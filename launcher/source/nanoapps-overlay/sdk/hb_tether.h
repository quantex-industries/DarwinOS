/*
 * hb_tether — the Tethering feature's phone list, selection and status text,
 * used by the Settings screen in the resident.
 *
 * Paired devices come from the iPod's own Bluetooth database; the chosen phone is
 * remembered in /Data/Tethering/phone.txt. Everything here is plain C on the SDK's
 * file API, so it runs on the UI task.
 */
#ifndef HB_TETHER_H
#define HB_TETHER_H

#include <stdint.h>
#include "hb_net.h"

#define HB_TETHER_MAX_DEVICES 8
#define HB_TETHER_NAME_MAX    24

typedef struct {
    uint8_t addr[6];                   /* most significant byte first */
    char    name[HB_TETHER_NAME_MAX];
    uint8_t is_phone;                  /* can tether: phone, tablet/computer, networking, or
                                          unknown class (not headphones/speakers/...) */
    uint32_t cod;                      /* Class of Device (0 if not recorded)   */
} hb_tether_dev_t;

/* hb_tether_db_state(): the iPod's pairing database after hb_tether_load_devices(). */
#define HB_TETHER_DB_OK          0     /* read                                   */
#define HB_TETHER_DB_MISSING     1     /* nothing paired yet (no btdevices.plist) */
#define HB_TETHER_DB_UNREADABLE  2     /* too large or not an XML plist          */

/* Re-read the paired devices (phones first). Returns the count, or -1 when the
 * database is unreadable. */
int hb_tether_load_devices(void);
int hb_tether_device_count(void);
/* Leading devices that can tether (the list is sorted so these come first). */
int hb_tether_phone_count(void);
int hb_tether_db_state(void);
const hb_tether_dev_t *hb_tether_device(int index);

/* The chosen phone's index (the remembered one, else the first phone), or -1. */
int  hb_tether_selected(void);
/* Choose `index` and remember it. */
void hb_tether_select(int index);
/* Step to the next paired phone (wrapping) and remember it; returns the index. */
int  hb_tether_select_next_phone(void);

/* Whether the user left Tethering switched on (default off). The resident reconnects
 * at boot when it is, so the link comes back without opening Settings. */
int  hb_tether_want_on(void);
void hb_tether_set_want_on(int on);

/* Connection control for any Settings UI (the resident's Tethering screen, Darwin):
 * connect() starts netd towards the selected phone, skips the backoff and remembers
 * the switch as on (so the link returns after a reboot); disconnect() stops it and
 * remembers off. connect() returns 0, -HB_ENOTSUP (no netd) or -HB_ENOENT (no phone). */
int  hb_tether_connect(void);
void hb_tether_disconnect(void);
/* netd's status (zeroed and -HB_ENOTSUP without netd). */
int  hb_tether_status(hb_net_status_t *st);
/* One short line telling the user what to do next ("" when nothing): "Turn on
 * Bluetooth", "Pair your phone in Bluetooth", "Turn on Bluetooth tethering", ... */
const char *hb_tether_hint(const hb_net_status_t *st);

/* Status wording. */
const char *hb_tether_state_text(uint32_t state);
const char *hb_tether_fail_text(uint32_t last_error);

/* String building (each returns the end of what it wrote, always NUL-terminated). */
char *hb_tether_put_str(char *p, const char *s);
char *hb_tether_put_u32(char *p, uint32_t v);
char *hb_tether_put_ip(char *p, uint32_t ip_net_order);
char *hb_tether_put_addr(char *p, const uint8_t addr[6]);

#endif
