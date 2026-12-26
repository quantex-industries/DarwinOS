/*
 * hb_nanonet.c — see hb_nanonet.h. Adapted from NanoNET's
 * client/nanonet_client.c (Apache-2.0, third_party/nanonet/).
 */
#include "hb_sdk.h"
#include "hb_reloc.h"
#include "hb_nanonet.h"
#include <stddef.h>

static uint32_t hex32(const char **p)
{
    uint32_t v = 0;
    while (**p == ' ') (*p)++;
    for (;; (*p)++) {
        const char c = **p;
        if (c >= '0' && c <= '9') v = (v << 4) | (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v = (v << 4) | (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v = (v << 4) | (uint32_t)(c - 'A' + 10);
        else break;
    }
    return v;
}

static nanonet_api_t *probe(uint32_t addr, uint32_t nonce)
{
    if (addr < 0x08000000u || addr >= 0x0c000000u - sizeof(nanonet_api_t) || (addr & 3u))
        return NULL;
    nanonet_api_t *a = (nanonet_api_t *)(uintptr_t)addr;
    if (a->magic != NANONET_MAGIC || a->self != a || a->nonce != nonce)
        return NULL;
    /* RAM survives a reboot: only a heartbeat from this boot counts. After a
       wake from sleep the heartbeat thread may need a moment (spin, max ~0.5 s). */
    const uint32_t t0 = hb_time_uptime_ms();
    for (;;) {
        const uint32_t now = hb_time_uptime_ms(), alive = a->alive_ms;
        if (alive <= now && now - alive < 1500u) return a;
        if (alive > now + 50u) return NULL;           /* from a previous boot */
        if (now - t0 > 500u) return NULL;
    }
}

static nanonet_api_t *find_running(void)
{
    char buf[48];
    uint32_t n = hb_fs_exists(NANONET_LOC_PATH) ? hb_fs_read(NANONET_LOC_PATH, buf, sizeof buf - 1) : 0;
    if (!n) return NULL;
    buf[n] = 0;
    const char *p = buf;
    const uint32_t addr = hex32(&p);
    const uint32_t nonce = hex32(&p);
    return probe(addr, nonce);
}

static int compatible(const nanonet_api_t *a)
{
    return a->version >= NANONET_VERSION && a->size >= sizeof(nanonet_api_t);
}

int hb_nanonet_present(void) { return hb_fs_exists(NANONET_PATH) ? 1 : 0; }

nanonet_api_t *hb_nanonet_find(void)
{
    nanonet_api_t *a = find_running();
    return a && compatible(a) ? a : NULL;
}

nanonet_api_t *hb_nanonet_connect(const char **err)
{
    nanonet_api_t *a = find_running();
    if (a) {
        if (compatible(a)) return a;
        if (err) *err = "NanoNET is older than this app; update it and restart the iPod";
        return NULL;
    }
    if (!hb_nanonet_present()) {
        if (err) *err = "NanoNET is not installed";
        return NULL;
    }
    void *arena = NULL;
    uint32_t len = 0;
    void *entry = hb_reloc_load_file(NANONET_PATH, &arena, &len, NULL, NULL);
    if (!entry) {
        if (err) *err = "NanoNET could not be loaded (out of memory?)";
        return NULL;
    }
    a = ((nanonet_entry_t)entry)(0, NULL);
    if (!a) { if (err) *err = "NanoNET did not start"; return NULL; }
    if (!compatible(a)) { if (err) *err = "NanoNET is older than this app"; return NULL; }
    return a;
}
