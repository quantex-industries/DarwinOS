/*
 * bt_netlog.c — see bt_netlog.h.
 * SPDX-License-Identifier: MIT
 */
#include "hb_sdk.h"
#include "hb_net.h"
#include "hb_tether.h"
#include "bt_netlog.h"

#define LOG_CAP        8192u
#define LOG_ENTRIES    128u            /* netd keeps this many */
#define MIN_GAP_MS     500u

static char     s_buf[LOG_CAP];
static uint32_t s_len;
static uint8_t  s_started, s_dir_ok;
static uint32_t s_last_poll;
static hb_net_log_entry_t s_ents[LOG_ENTRIES];
static hb_net_log_entry_t s_last;      /* newest entry already written */
static uint8_t  s_have_last;
static uint32_t s_sig;                 /* last status written */
static uint8_t  s_dirty;               /* buffer changed since the last write */

/* ---- text ---------------------------------------------------------------------- */
static void drop_head(uint32_t need)
{
    /* Keep the newest lines: drop at least half (and enough for `need`), at a line start. */
    uint32_t cut = s_len / 2u;
    if (cut < need) cut = need;
    while (cut < s_len && s_buf[cut - 1u] != '\n') cut++;
    if (cut > s_len) cut = s_len;
    for (uint32_t i = cut; i < s_len; i++) s_buf[i - cut] = s_buf[i];
    s_len -= cut;
}

static void out(const char *s)
{
    uint32_t n = 0;
    while (s[n]) n++;
    if (n >= LOG_CAP) return;
    if (s_len + n > LOG_CAP) drop_head(n);
    for (uint32_t i = 0; i < n; i++) s_buf[s_len++] = s[i];
    s_dirty = 1;
}

static char *hex(char *p, uint32_t v)
{
    static const char d[] = "0123456789abcdef";
    *p++ = '0'; *p++ = 'x';
    int i = 28;
    while (i > 0 && !((v >> i) & 15u)) i -= 4;
    for (; i >= 0; i -= 4) *p++ = d[(v >> i) & 15u];
    *p = 0;
    return p;
}

static char *ms(char *p, uint32_t t)
{
    char frac[4];
    p = hb_tether_put_u32(p, t / 1000u);
    frac[0] = (char)('0' + (t / 100u) % 10u);
    frac[1] = (char)('0' + (t / 10u) % 10u);
    frac[2] = (char)('0' + t % 10u);
    frac[3] = 0;
    *p++ = '.';
    return hb_tether_put_str(p, frac);
}

/* ---- pieces -------------------------------------------------------------------- */
static void header(void)
{
    char line[128], *p;
    p = hb_tether_put_str(line, "=== netd log: iPod up ");
    p = ms(p, hb_time_uptime_ms());
    hb_tether_put_str(p, " s (times below: netd clock, s since netd loaded) ===\n");
    out(line);

    int n = hb_tether_load_devices();
    int db = hb_tether_db_state();
    p = hb_tether_put_str(line, "paired db /iPod_Control/Device/Bluetooth/btdevices.plist: ");
    p = hb_tether_put_str(p, db == HB_TETHER_DB_OK ? "ok, " : db == HB_TETHER_DB_MISSING
                             ? "MISSING (nothing paired)" : "UNREADABLE");
    if (db == HB_TETHER_DB_OK) {
        p = hb_tether_put_u32(p, (uint32_t)n);
        p = hb_tether_put_str(p, " device(s), ");
        p = hb_tether_put_u32(p, (uint32_t)hb_tether_phone_count());
        p = hb_tether_put_str(p, " can tether");
    }
    hb_tether_put_str(p, "\n");
    out(line);
    for (int i = 0; i < hb_tether_device_count(); i++) {
        const hb_tether_dev_t *d = hb_tether_device(i);
        p = hb_tether_put_str(line, "  dev ");
        p = hb_tether_put_u32(p, (uint32_t)i);
        p = hb_tether_put_str(p, ": ");
        p = hb_tether_put_addr(p, d->addr);
        p = hb_tether_put_str(p, " cod=");
        p = hex(p, d->cod);
        p = hb_tether_put_str(p, d->is_phone ? " tether-ok \"" : " audio/other \"");
        p = hb_tether_put_str(p, d->name);
        hb_tether_put_str(p, "\"\n");
        out(line);
    }
    p = hb_tether_put_str(line, "selected dev ");
    int sel = hb_tether_selected();
    if (sel < 0) p = hb_tether_put_str(p, "none");
    else p = hb_tether_put_u32(p, (uint32_t)sel);
    p = hb_tether_put_str(p, ", Tethering switch saved ");
    hb_tether_put_str(p, hb_tether_want_on() ? "on\n" : "off\n");
    out(line);
}

static void status_line(const hb_net_api_t *api, uint32_t now_netd)
{
    hb_net_status_t st;
    char line[200], *p;
    api->get_status(&st);
    int bt = HB_NET_HAS_V4(api) ? api->bt_powered() : -1;
    uint32_t sig = st.state * 0x9e3779b1u ^ (st.last_error << 20) ^ st.last_status ^ st.ip ^
                   (st.attempts << 8) ^ ((uint32_t)(bt + 1) << 28);
    if (sig == s_sig) return;
    s_sig = sig;
    p = hb_tether_put_str(line, "t=");
    p = ms(p, now_netd);
    p = hb_tether_put_str(p, " STATUS ");
    p = hb_tether_put_str(p, hb_tether_state_text(st.state));
    p = hb_tether_put_str(p, " bt=");
    p = hb_tether_put_str(p, bt < 0 ? "?" : bt ? "on" : "off");
    p = hb_tether_put_str(p, " attempts=");
    p = hb_tether_put_u32(p, st.attempts);
    if (st.last_error) {
        p = hb_tether_put_str(p, " last_error=");
        p = hb_tether_put_u32(p, st.last_error);
        p = hb_tether_put_str(p, " (");
        p = hb_tether_put_str(p, hb_tether_fail_text(st.last_error));
        p = hb_tether_put_str(p, ") raw=");
        p = hex(p, st.last_status);
    }
    if (st.ip) {
        p = hb_tether_put_str(p, " ip=");
        p = hb_tether_put_ip(p, st.ip);
        p = hb_tether_put_str(p, " gw=");
        p = hb_tether_put_ip(p, st.gateway);
        p = hb_tether_put_str(p, " dns=");
        p = hb_tether_put_ip(p, st.dns[0]);
        p = hb_tether_put_str(p, " mtu=");
        p = hb_tether_put_u32(p, st.mtu);
    }
    p = hb_tether_put_str(p, " rx=");
    p = hb_tether_put_u32(p, st.rx_frames);
    p = hb_tether_put_str(p, " tx=");
    p = hb_tether_put_u32(p, st.tx_frames);
    if (st.fw_failures) {
        p = hb_tether_put_str(p, " fw_failures=");
        p = hex(p, st.fw_failures);
    }
    hb_tether_put_str(p, "\n");
    out(line);
}

static int same(const hb_net_log_entry_t *a, const hb_net_log_entry_t *b)
{
    if (a->ms != b->ms || a->a != b->a || a->b != b->b) return 0;
    for (unsigned i = 0; i < sizeof a->tag; i++) if (a->tag[i] != b->tag[i]) return 0;
    return 1;
}

static void entry_line(const hb_net_log_entry_t *e)
{
    char line[96], tag[sizeof e->tag + 1], *p;
    unsigned i = 0;
    for (; i < sizeof e->tag && e->tag[i]; i++) tag[i] = e->tag[i];
    for (; i < 8; i++) tag[i] = ' ';
    tag[i] = 0;
    p = hb_tether_put_str(line, "t=");
    p = ms(p, e->ms);
    p = hb_tether_put_str(p, " ");
    p = hb_tether_put_str(p, tag);
    p = hb_tether_put_str(p, " a=");
    p = hex(p, e->a);
    p = hb_tether_put_str(p, " b=");
    p = hex(p, e->b);
    hb_tether_put_str(p, "\n");
    out(line);
}

/* ---- poll ---------------------------------------------------------------------- */
void bt_netlog_poll(const hb_net_api_t *api)
{
    uint32_t now = hb_time_uptime_ms();
    if (!api || (s_started && (uint32_t)(now - s_last_poll) < MIN_GAP_MS)) return;
    s_last_poll = now;

    if (!s_started) {
        /* Keep the previous boot's log: this boot's first write replaces the file. */
        uint32_t n = hb_fs_read(BT_NETLOG_PATH, s_buf, LOG_CAP);
        if (n) {
            hb_fs_mkdir(BT_NETLOG_DIR);
            hb_fs_write(BT_NETLOG_PREV, s_buf, n);
        }
        s_len = 0;
        s_started = 1;
        header();
    }

    uint32_t n = api->read_log(s_ents, LOG_ENTRIES);
    uint32_t first = 0;
    if (s_have_last) {
        uint32_t k = n;
        while (k > 0 && !same(&s_ents[k - 1u], &s_last)) k--;
        if (k == 0 && n) out("... (log entries lost while nothing flushed)\n");
        first = k;
    }
    for (uint32_t i = first; i < n; i++) entry_line(&s_ents[i]);
    if (n) {
        s_last = s_ents[n - 1u];
        s_have_last = 1;
    }
    status_line(api, n ? s_ents[n - 1u].ms : 0);

    if (s_dirty) {
        s_dirty = 0;
        if (!s_dir_ok) s_dir_ok = (uint8_t)hb_fs_mkdir(BT_NETLOG_DIR) || hb_fs_is_dir(BT_NETLOG_DIR);
        hb_fs_write(BT_NETLOG_PATH, s_buf, s_len);
    }
}
