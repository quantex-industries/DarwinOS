/*
 * Host unit test for netd's connection-manager decisions (system/netd/netd_policy.c).
 *   cc -std=c99 -Wall -Wextra -I.. -I../../../sdk -o /tmp/test_policy test_policy.c ../netd_policy.c
 */
#include <stdio.h>
#include "netd_policy.h"
#include "hb_net.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

int main(void)
{
    /* Dropped before the channel opened: pairing / encryption. */
    CHECK(netd_classify_drop(HB_NET_CONNECTING, 0, 0) == HB_NET_FAIL_AUTH);
    /* Android with Bluetooth tethering off: setup succeeds, PanService closes ~1 s later. */
    CHECK(netd_classify_drop(HB_NET_DHCP, 1, 900) == HB_NET_FAIL_REFUSED);
    CHECK(netd_classify_drop(HB_NET_SETUP, 1, 200) == HB_NET_FAIL_REFUSED);
    /* A drop long after setup, or while online, is an ordinary lost link. */
    CHECK(netd_classify_drop(HB_NET_DHCP, 1, NETD_EARLY_DROP_MS + 1) == HB_NET_FAIL_LINK_LOST);
    CHECK(netd_classify_drop(HB_NET_UP, 1, 100) == HB_NET_FAIL_LINK_LOST);

    /* Backoff: 2 s, 4, 8, 16, then capped at 30 s. */
    uint32_t b = 0, waits[7];
    for (int i = 0; i < 7; i++) {
        waits[i] = netd_backoff_wait(b);
        b = netd_backoff_next(b);
    }
    CHECK(waits[0] == 2000 && waits[1] == 4000 && waits[2] == 8000 && waits[3] == 16000);
    CHECK(waits[4] == NETD_BACKOFF_MAX_MS && waits[6] == NETD_BACKOFF_MAX_MS);

    /* IP MTU from the phone's L2CAP MTU (Android: 1691 -> 1500). */
    CHECK(netd_ip_mtu(1691) == 1500);
    CHECK(netd_ip_mtu(1000) == 985);
    CHECK(netd_ip_mtu(100) == 576);
    CHECK(netd_ip_mtu(0) == 1500);

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("policy: all tests passed\n");
    return 0;
}
