/*
 * bt_netlog.h — a small on-disk log of Bluetooth tethering, for hosts where
 * `./start trace` cannot reach the iPod (Windows): /Library/Logs/netd.log.
 *
 * On the UI task the resident calls bt_netlog_poll() from places that already run
 * (the status-bar clock tick, about once a minute, and the Tethering screen's
 * 1 s timer). It copies netd's new log entries and any status change into a RAM
 * buffer and rewrites the file only when something was added. The buffer keeps the
 * newest ~8 KB (older lines roll off); the previous boot's file is kept as
 * /Library/Logs/netd.prev.log. Nothing happens until netd is loaded.
 * SPDX-License-Identifier: MIT
 */
#ifndef BT_NETLOG_H
#define BT_NETLOG_H

#include "hb_net.h"

#define BT_NETLOG_DIR   "/Library/Logs"
#define BT_NETLOG_PATH  "/Library/Logs/netd.log"
#define BT_NETLOG_PREV  "/Library/Logs/netd.prev.log"

void bt_netlog_poll(const hb_net_api_t *api);

#endif
