/*
 * netd_policy.h — the pure decisions of netd's connection manager (why a link
 * failed, how long to wait before the next attempt, the IP MTU), kept free of
 * firmware and lwIP so tests/test_policy.c checks exactly what runs on the iPod.
 */
#ifndef NETD_POLICY_H
#define NETD_POLICY_H

#include <stdint.h>

#define NETD_BACKOFF_MIN_MS       2000u
#define NETD_BACKOFF_MAX_MS       30000u
/* A NAP that accepts the channel and the BNEP setup and then closes it within
 * this long is refusing us on purpose: Android does exactly that (PanService
 * "BT tethering is off ... drop the connection") when Bluetooth tethering is
 * switched off on the phone. */
#define NETD_EARLY_DROP_MS        15000u

/* Why the link went away, given the manager state it was in (hb_net_state_t),
 * whether the L2CAP channel had opened, and how long ago it opened.
 * Returns an HB_NET_FAIL_* code. */
uint32_t netd_classify_drop(uint32_t state, int l2cap_opened, uint32_t ms_since_open);

/* Next backoff after a failure: doubles from NETD_BACKOFF_MIN_MS up to
 * NETD_BACKOFF_MAX_MS. `cur` is the backoff the failure waits for. */
uint32_t netd_backoff_wait(uint32_t cur);
uint32_t netd_backoff_next(uint32_t cur);

/* IP MTU for a BNEP link whose peer accepts L2CAP SDUs of `l2cap_out_mtu` bytes
 * (the 15 bytes are the largest BNEP header netd sends: type + 12 addresses + 2). */
uint32_t netd_ip_mtu(uint32_t l2cap_out_mtu);

#endif
