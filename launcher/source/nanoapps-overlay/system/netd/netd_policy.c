/*
 * netd_policy.c — see netd_policy.h.
 */
#include "netd_policy.h"
#include "hb_net.h"

uint32_t netd_classify_drop(uint32_t state, int l2cap_opened, uint32_t ms_since_open)
{
    if (!l2cap_opened || state == HB_NET_CONNECTING) {
        /* A disconnect indication before the channel opened. Assumed (not yet
         * confirmed on hardware) to mean the baseband link came up and then went
         * away: the phone refused authentication or encryption (stale or missing
         * pairing) or closed the link while we waited. A page timeout is expected
         * to arrive as a failed connect confirm instead (HB_NET_FAIL_CONNECT). */
        return HB_NET_FAIL_AUTH;
    }
    if ((state == HB_NET_SETUP || state == HB_NET_DHCP) && ms_since_open < NETD_EARLY_DROP_MS)
        return HB_NET_FAIL_REFUSED;
    return HB_NET_FAIL_LINK_LOST;
}

uint32_t netd_backoff_wait(uint32_t cur)
{
    if (cur < NETD_BACKOFF_MIN_MS)
        return NETD_BACKOFF_MIN_MS;
    return cur > NETD_BACKOFF_MAX_MS ? NETD_BACKOFF_MAX_MS : cur;
}

uint32_t netd_backoff_next(uint32_t cur)
{
    uint32_t w = netd_backoff_wait(cur);
    return w * 2u > NETD_BACKOFF_MAX_MS ? NETD_BACKOFF_MAX_MS : w * 2u;
}

uint32_t netd_ip_mtu(uint32_t out)
{
    uint32_t mtu = out > 15u ? out - 15u : 1500u;
    if (mtu > 1500u)
        mtu = 1500u;
    if (mtu < 576u)
        mtu = 576u;
    return mtu;
}
