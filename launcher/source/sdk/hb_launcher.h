#ifndef HB_LAUNCHER_H
#define HB_LAUNCHER_H
#include "hb_shared.h"

/* The type and HB_LAUNCHER_API_MAGIC are appended to hb_shared_t by the
 * matching resident. LHB3 ensures requests are queued through the native Home UI timer. */
static inline int hb_launcher_count(void)
{
    return (hb_shared && hb_shared->launcher.magic == HB_LAUNCHER_API_MAGIC &&
            hb_shared->launcher.count) ? hb_shared->launcher.count() : 0;
}
static inline const char *hb_launcher_sbid_at(int index)
{
    if (!hb_shared || hb_shared->launcher.magic != HB_LAUNCHER_API_MAGIC ||
        !hb_shared->launcher.sbid_at) return 0;
    return hb_shared->launcher.sbid_at(index);
}
static inline int hb_launcher_request(const char *sbid)
{
    if (!hb_shared || hb_shared->launcher.magic != HB_LAUNCHER_API_MAGIC ||
        !hb_shared->launcher.request) return -1;
    return hb_shared->launcher.request(sbid);
}

/* One-shot launch action the resident leaves for Darwin (launcher.reserved[0]):
 * HB_LAUNCHER_ACTION_CONTROL_CENTER after a top-edge swipe-down in another app.
 * Read once at entry (after the resident proof check); reading clears it. */
#ifndef HB_LAUNCHER_ACTION_NONE
#define HB_LAUNCHER_ACTION_NONE           0u
#endif
#ifndef HB_LAUNCHER_ACTION_CONTROL_CENTER
#define HB_LAUNCHER_ACTION_CONTROL_CENTER 1u
#endif
static inline unsigned hb_launcher_take_action(void)
{
    unsigned action;
    if (!hb_shared || hb_shared->launcher.magic != HB_LAUNCHER_API_MAGIC) return 0u;
    action = hb_shared->launcher.reserved[0];
    hb_shared->launcher.reserved[0] = 0u;
    return action;
}
#endif
