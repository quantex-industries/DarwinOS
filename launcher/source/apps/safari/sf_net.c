/*
 * sf_net.c — see sf_net.h.
 */
#include "sf_net.h"
#include "hb_sdk.h"
#include "hb_nanonet.h"
#include <string.h>

#define DNS_MS      15000u
#define CONNECT_MS  15000u
#define TLS_MS      30000u
#define FIRST_MS    30000u
#define IDLE_MS     30000u

const char sf_user_agent[] = "Mozilla/5.0 (iPod nano; NanoSafari/1.0) Lynx/2.9 compatible";

/* ---- a tiny cookie jar (memory only, per app run) ---- */
#define JAR_N    24
#define JAR_LEN  200
typedef struct { char host[SF_HOST_MAX]; char kv[JAR_LEN]; uint8_t used, domain; } cookie_t;
static cookie_t s_jar[JAR_N];
static uint8_t s_rx[2048];
static uint32_t s_rx_len, s_rx_pos;

static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static int host_match(const cookie_t *c, const char *host)
{
    size_t hl = strlen(host), cl = strlen(c->host);
    if (!strcmp(c->host, host)) return 1;
    if (!c->domain || cl >= hl) return 0;
    return !strcmp(host + hl - cl, c->host) && host[hl - cl - 1] == '.';
}

static void jar_set(const char *host, const char *v)
{
    char kv[JAR_LEN], dom[SF_HOST_MAX];
    size_t k = 0, nl;
    int i, slot = -1, is_domain = 0, del = 0;
    const char *p;
    while (*v == ' ') v++;
    while (*v && *v != ';' && k + 1 < sizeof kv) kv[k++] = *v++;
    kv[k] = 0;
    for (nl = 0; kv[nl] && kv[nl] != '='; nl++) {}
    if (!kv[nl] || !nl) return;
    strcpy(dom, host);
    /* attributes: Domain, Max-Age=0 / Expires in the past (treated as delete when Max-Age<=0) */
    for (p = v; *p; p++) {
        if (*p != ';') continue;
        p++;
        while (*p == ' ') p++;
        if (lc(p[0]) == 'd' && lc(p[1]) == 'o' && lc(p[2]) == 'm' && lc(p[3]) == 'a' && lc(p[4]) == 'i' &&
            lc(p[5]) == 'n' && p[6] == '=') {
            const char *d = p + 7;
            size_t dl = 0;
            if (*d == '.') d++;
            while (d[dl] && d[dl] != ';' && dl + 1 < sizeof dom) { dom[dl] = (char)lc(d[dl]); dl++; }
            dom[dl] = 0;
            is_domain = 1;
        } else if (lc(p[0]) == 'm' && lc(p[1]) == 'a' && lc(p[2]) == 'x' && p[3] == '-' &&
                   lc(p[4]) == 'a' && lc(p[5]) == 'g' && lc(p[6]) == 'e' && p[7] == '=') {
            if (p[8] == '0' || p[8] == '-') del = 1;
        }
        p--;
    }
    if (is_domain) {
        /* the cookie's domain must cover the host that set it */
        cookie_t t;
        memset(&t, 0, sizeof t);
        strcpy(t.host, dom);
        t.domain = 1;
        if (!host_match(&t, host)) return;
    }
    for (i = 0; i < JAR_N; i++) {
        if (s_jar[i].used && !strcmp(s_jar[i].host, dom) && !strncmp(s_jar[i].kv, kv, nl + 1)) { slot = i; break; }
    }
    if (del) { if (slot >= 0) s_jar[slot].used = 0; return; }
    if (slot < 0) for (i = 0; i < JAR_N; i++) if (!s_jar[i].used) { slot = i; break; }
    if (slot < 0) slot = (int)(hb_time_uptime_ms() % JAR_N);
    strcpy(s_jar[slot].host, dom);
    strcpy(s_jar[slot].kv, kv);
    s_jar[slot].domain = (uint8_t)is_domain;
    s_jar[slot].used = 1;
}

static void on_header(void *ctx, const char *line)
{
    sf_net_t *n = (sf_net_t *)ctx;
    static const char sc[] = "set-cookie:";
    size_t i;
    for (i = 0; i < sizeof sc - 1; i++) if (lc((unsigned char)line[i]) != sc[i]) return;
    jar_set(n->u.host, line + sizeof sc - 1);
}

/* ---- request ---- */
static void rq_put(sf_net_t *n, const char *s, size_t len)
{
    if (n->req_len + (int)len >= (int)sizeof n->req) { len = sizeof n->req - 1 - (size_t)n->req_len; }
    memcpy(n->req + n->req_len, s, len);
    n->req_len += (int)len;
}
static void rq_str(sf_net_t *n, const char *s) { rq_put(n, s, strlen(s)); }
static void rq_u32(sf_net_t *n, uint32_t v)
{
    char t[11]; int k = 0;
    do { t[k++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (k) { char c = t[--k]; rq_put(n, &c, 1); }
}

static void build_request(sf_net_t *n, const char *body, size_t blen, const char *referer)
{
    int i, first = 1;
    n->req_len = 0;
    rq_str(n, body ? "POST " : "GET ");
    if (n->u.path_len && n->u.path[0] == '/') rq_put(n, n->u.path, n->u.path_len);
    else { rq_str(n, "/"); if (n->u.path_len) rq_put(n, n->u.path, n->u.path_len); }
    rq_str(n, " HTTP/1.1\r\nHost: ");
    rq_str(n, n->u.host);
    if ((n->u.scheme == SF_SCHEME_HTTPS && n->u.port != 443) || (n->u.scheme == SF_SCHEME_HTTP && n->u.port != 80)) {
        rq_str(n, ":");
        rq_u32(n, n->u.port);
    }
    rq_str(n, "\r\nUser-Agent: ");
    rq_str(n, sf_user_agent);
    rq_str(n, "\r\nAccept: text/html,application/xhtml+xml,text/plain;q=0.9,*/*;q=0.5\r\n"
              "Accept-Language: en-US,en;q=0.8\r\n"
              "Accept-Encoding: gzip, deflate\r\n"
              "Connection: close\r\n");
    if (referer && *referer && strlen(referer) < 512) { rq_str(n, "Referer: "); rq_str(n, referer); rq_str(n, "\r\n"); }
    for (i = 0; i < JAR_N; i++) {
        if (!s_jar[i].used || !host_match(&s_jar[i], n->u.host)) continue;
        rq_str(n, first ? "Cookie: " : "; ");
        rq_str(n, s_jar[i].kv);
        first = 0;
    }
    if (!first) rq_str(n, "\r\n");
    if (body) {
        rq_str(n, "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: ");
        rq_u32(n, (uint32_t)blen);
        rq_str(n, "\r\n");
    }
    rq_str(n, "\r\n");
    if (body) rq_put(n, body, blen);
}

/* ---- helpers ---- */
static int fail(sf_net_t *n, int err)
{
    sf_net_cancel(n);
    n->state = SF_NET_ERROR;
    n->err = err;
    return SF_NET_ERROR;
}

static int parse_ip(const char *h, uint32_t *ip)
{
    uint32_t parts[4], v = 0;
    int k = 0, digits = 0;
    for (;; h++) {
        if (*h >= '0' && *h <= '9') { v = v * 10u + (uint32_t)(*h - '0'); if (v > 255u) return 0; digits++; }
        else if ((*h == '.' || !*h) && digits && k < 4) {
            parts[k++] = v; v = 0; digits = 0;
            if (!*h) break;
        } else return 0;
    }
    if (k != 4) return 0;
    *ip = parts[0] | (parts[1] << 8) | (parts[2] << 16) | (parts[3] << 24);
    return 1;
}

static uint32_t now(void) { return hb_time_uptime_ms(); }
static int expired(uint32_t t0, uint32_t ms) { return (uint32_t)(now() - t0) >= ms; }

static void set_stage(sf_net_t *n, int st) { n->stage = st; n->t_stage = now(); }
static nanonet_api_t *nn_api(int load);
static int nn_issue(sf_net_t *n);

int sf_net_start(sf_net_t *n, const hb_net_api_t *api, const char *url,
                 const char *post_body, size_t post_len, const char *referer)
{
    hb_net_status_t st;
    sf_net_body_cb cb = n->body_cb;
    void *ctx = n->body_ctx;
    sf_net_cancel(n);
    memset(n, 0, sizeof *n);
    n->body_cb = cb;
    n->body_ctx = ctx;
    n->sock = n->tls = -1;
    s_rx_len = s_rx_pos = 0;
    n->state = SF_NET_RUNNING;
    n->t_start = n->t_last = now();
    {
        size_t l = strlen(url);
        if (l >= sizeof n->url) return fail(n, SF_E_URL);
        memcpy(n->url, url, l + 1);
    }
    if (sf_url_split(n->url, &n->u) != 0 ||
        (n->u.scheme != SF_SCHEME_HTTP && n->u.scheme != SF_SCHEME_HTTPS))
        return fail(n, SF_E_URL);
    if (sf_link_nanonet()) {
        nanonet_api_t *a = nn_api(1);
        nn_bt_status_t st;
        if (!a) return fail(n, SF_E_NONETD);
        n->nn = a;
        n->api = 0;
        /* POST body travels in req[] (no request line for NanoNET) */
        if (post_body && post_len) {
            if (post_len >= sizeof n->req) post_len = sizeof n->req - 1;
            memcpy(n->req, post_body, post_len);
            n->req_len = (int)post_len;
        }
        sf_http_init(&n->http);
        n->http.on_header = on_header;
        n->http.hctx = n;
        set_stage(n, SF_STAGE_CONNECT);
        a->bt_get_status(&st);
        if (st.state != NN_BT_ONLINE) {
            (void)a->bt_auto_connect();
            n->nn_wait = 1;
            return 0;
        }
        return nn_issue(n) == SF_NET_ERROR ? SF_NET_ERROR : 0;
    }
    if (!api) return fail(n, SF_E_NONETD);
    n->api = api;
    api->get_status(&st);
    if (st.state != HB_NET_UP) return fail(n, SF_E_NOLINK);
    if (n->u.scheme == SF_SCHEME_HTTPS && !HB_NET_HAS_TLS(api)) return fail(n, SF_E_NOTLS);
    sf_http_init(&n->http);
    n->http.on_header = on_header;
    n->http.hctx = n;
    build_request(n, post_body, post_len, referer);
    set_stage(n, SF_STAGE_DNS);
    if (parse_ip(n->u.host, &n->ip)) set_stage(n, SF_STAGE_CONNECT);
    else if (!HB_NET_HAS_RESOLVE_NB(api)) return fail(n, SF_E_NONETD);
    return 0;
}

void sf_net_cancel(sf_net_t *n)
{
    if (n->nn && n->nn_req > 0) ((nanonet_api_t *)n->nn)->req_free(n->nn_req);
    n->nn_req = 0;
    n->nn_body = 0;
    if (n->api) {
        if (n->tls >= 0) n->api->tls_close(n->tls);
        if (n->sock >= 0) n->api->close(n->sock);
    }
    n->tls = n->sock = -1;
    if (n->state == SF_NET_RUNNING || n->state == SF_NET_HEADERS) n->state = SF_NET_IDLE;
}

const char *sf_net_stage_text(const sf_net_t *n)
{
    switch (n->stage) {
    case SF_STAGE_DNS:     return "Looking up";
    case SF_STAGE_CONNECT: return "Connecting";
    case SF_STAGE_TLS:     return "Securing connection";
    case SF_STAGE_SEND:
    case SF_STAGE_WAIT:    return "Waiting";
    default:               return "Loading";
    }
}

static int map_tls_err(int r)
{
    if (r == -HB_ETLS_CERT) return SF_E_TLS_CERT;
    if (r == -HB_ETLS_TIME) return SF_E_TLS_TIME;
    return SF_E_TLS;
}

static int do_connect(sf_net_t *n)
{
    hb_sockaddr_in_t a = hb_sockaddr(n->ip, n->u.port);
    int r;
    n->sock = n->api->socket(HB_AF_INET, HB_SOCK_STREAM, 0);
    if (n->sock < 0) { n->last_raw = n->sock; n->sock = -1; return fail(n, SF_E_CONNECT); }
    n->api->set_nonblocking(n->sock, 1);
    r = n->api->connect(n->sock, &a);
    if (r < 0 && r != -HB_EINPROGRESS && r != -HB_EALREADY && r != -HB_EAGAIN) {
        n->last_raw = r;
        return fail(n, SF_E_CONNECT);
    }
    set_stage(n, SF_STAGE_CONNECT);
    return SF_NET_RUNNING;
}

/* Process buffered raw bytes through the HTTP parser. */
static int pump(sf_net_t *n)
{
    while (s_rx_pos < s_rx_len) {
        size_t used = 0, blen = 0;
        const uint8_t *body = 0;
        int ev = sf_http_parse(&n->http, s_rx + s_rx_pos, s_rx_len - s_rx_pos, &used, &body, &blen);
        s_rx_pos += (uint32_t)used;
        if (ev == SF_HTTP_HEADERS) {
            n->headers_reported = 1;
            set_stage(n, SF_STAGE_BODY);
            n->state = SF_NET_HEADERS;
            return SF_NET_HEADERS;
        }
        if (ev == SF_HTTP_BODY && blen && n->body_cb) n->body_cb(n->body_ctx, body, blen);
        if (ev == SF_HTTP_DONE) {
            sf_net_cancel(n);
            n->state = SF_NET_DONE;
            return SF_NET_DONE;
        }
        if (ev == SF_HTTP_ERROR) return fail(n, SF_E_PROTOCOL);
        if (ev == SF_HTTP_NEED && !used) break;
    }
    if (s_rx_pos >= s_rx_len) s_rx_pos = s_rx_len = 0;
    /* A body that ends exactly at the buffer end */
    {
        size_t used, blen;
        const uint8_t *body;
        if (n->headers_reported && sf_http_parse(&n->http, s_rx, 0, &used, &body, &blen) == SF_HTTP_DONE) {
            sf_net_cancel(n);
            n->state = SF_NET_DONE;
            return SF_NET_DONE;
        }
    }
    return SF_NET_RUNNING;
}

/* ---- NanoNET backend ------------------------------------------------------- */
#define NN_LINK_MS 25000u
#define NN_MAX_BODY (768u * 1024u)
static char s_nn_msg[96];

int sf_link_nanonet(void) { return hb_nanonet_present(); }

static nanonet_api_t *nn_api(int load)
{
    const char *err = 0;
    return load ? hb_nanonet_connect(&err) : hb_nanonet_find();
}

int sf_link_online(void)
{
    if (sf_link_nanonet()) {
        nanonet_api_t *a = nn_api(0);
        nn_bt_status_t st;
        if (!a) return 0;
        a->bt_get_status(&st);
        return st.state == NN_BT_ONLINE;
    }
    {
        const hb_net_api_t *api = hb_net();
        hb_net_status_t st;
        if (!api) return 0;
        api->get_status(&st);
        return st.state == HB_NET_UP;
    }
}

int sf_link_start(void)
{
    if (sf_link_nanonet()) {
        nanonet_api_t *a = nn_api(1);
        if (!a) return -1;
        return a->bt_auto_connect() < 0 ? -1 : 0;
    }
    return -2;   /* netd: the caller uses hb_tether_connect() */
}

const char *sf_link_message(void)
{
    nanonet_api_t *a = sf_link_nanonet() ? nn_api(0) : 0;
    nn_bt_status_t st;
    if (!a) return 0;
    a->bt_get_status(&st);
    memcpy(s_nn_msg, st.message, sizeof s_nn_msg);
    s_nn_msg[sizeof s_nn_msg - 1] = 0;
    return s_nn_msg;
}

/* Request headers for req_http: the netd request minus its request line, Host
   and transfer headers (NanoNET writes those, and inflates nothing). */
static void nn_headers(sf_net_t *n, char *out, size_t cap, int post, const char *referer)
{
    size_t k = 0;
    int i, first = 1;
#define PUT(str) do { const char *q_ = (str); while (*q_ && k + 1 < cap) out[k++] = *q_++; } while (0)
    PUT("User-Agent: "); PUT(sf_user_agent); PUT("\r\n");
    PUT("Accept: text/html,application/xhtml+xml,text/plain;q=0.9,*/*;q=0.5\r\n");
    PUT("Accept-Language: en-US,en;q=0.8\r\n");
    if (referer && *referer && strlen(referer) < 512) { PUT("Referer: "); PUT(referer); PUT("\r\n"); }
    for (i = 0; i < JAR_N; i++) {
        if (!s_jar[i].used || !host_match(&s_jar[i], n->u.host)) continue;
        PUT(first ? "Cookie: " : "; ");
        PUT(s_jar[i].kv);
        first = 0;
    }
    if (!first) PUT("\r\n");
    if (post) PUT("Content-Type: application/x-www-form-urlencoded\r\n");
#undef PUT
    out[k] = 0;
}

static int nn_issue(sf_net_t *n)
{
    nanonet_api_t *a = (nanonet_api_t *)n->nn;
    nn_http_opts_t o;
    char hdr[1536];
    memset(&o, 0, sizeof o);
    o.timeout_ms = 30000u;
    o.max_body = NN_MAX_BODY;
    nn_headers(n, hdr, sizeof hdr, n->req_len > 0, 0);
    n->nn_req = a->req_http(n->req_len > 0 ? "POST" : "GET", n->url, hdr,
                            n->req_len > 0 ? n->req : 0, (uint32_t)(n->req_len > 0 ? n->req_len : 0), &o);
    if (n->nn_req <= 0) {
        n->last_raw = n->nn_req;
        n->nn_req = 0;
        return fail(n, n->last_raw == NN_ERR_NONET ? SF_E_NOLINK : SF_E_CONNECT);
    }
    set_stage(n, SF_STAGE_WAIT);
    return SF_NET_RUNNING;
}

static int nn_map_err(int e)
{
    switch (e) {
    case NN_ERR_NONET:   return SF_E_NOLINK;
    case NN_ERR_DNS:     return SF_E_DNS;
    case NN_ERR_TIMEOUT: return SF_E_TIMEOUT;
    case NN_ERR_URL:     return SF_E_URL;
    case NN_ERR_CLOSED:
    case NN_ERR_RESET:   return SF_E_RESET;
    default:             return SF_E_CONNECT;
    }
}

/* Synthesised response head + the body, fed through the same parser as the
   netd path, so the rest of Safari is unchanged. NanoNET has already
   followed redirects and decoded chunking; it returns no headers, so the
   page is taken as HTML (UTF-8 when it says so in a meta tag). */
static int nn_step(sf_net_t *n, size_t max_bytes)
{
    nanonet_api_t *a = (nanonet_api_t *)n->nn;
    if (n->nn_wait) {
        nn_bt_status_t st;
        a->bt_get_status(&st);
        if (st.state == NN_BT_ONLINE) { n->nn_wait = 0; return nn_issue(n); }
        if (st.state == NN_BT_ERROR || expired(n->t_stage, NN_LINK_MS)) return fail(n, SF_E_NOLINK);
        return SF_NET_RUNNING;
    }
    if (!n->nn_body) {
        const char *body = 0;
        uint32_t len = 0;
        int status = 0;
        nn_req_state_t rs = a->req_poll(n->nn_req, &body, &len, &status);
        if (rs == NN_REQ_PENDING) return SF_NET_RUNNING;
        if (rs != NN_REQ_DONE) {
            n->last_raw = status;
            return fail(n, nn_map_err(status));
        }
        n->nn_body = (const uint8_t *)body;
        n->nn_len = len;
        n->nn_pos = 0;
        n->nn_status = status;
        {
            /* the head goes through the parser first */
            char head[160];
            size_t k = 0;
            const char *t1 = "HTTP/1.1 ", *t3 = " OK\r\nContent-Type: text/html\r\nContent-Length: ";
            char num[12];
            int v, j;
            for (; *t1; t1++) head[k++] = *t1;
            v = status > 0 ? status : 200;
            j = 0; do { num[j++] = (char)('0' + v % 10); v /= 10; } while (v);
            while (j) head[k++] = num[--j];
            for (; *t3; t3++) head[k++] = *t3;
            v = (int)len;
            j = 0; do { num[j++] = (char)('0' + v % 10); v /= 10; } while (v);
            while (j) head[k++] = num[--j];
            head[k++] = '\r'; head[k++] = '\n'; head[k++] = '\r'; head[k++] = '\n';
            memcpy(s_rx, head, k);
            s_rx_len = (uint32_t)k;
            s_rx_pos = 0;
            n->rx_total = len;
            set_stage(n, SF_STAGE_BODY);
            {
                int ev = pump(n);
                if (ev != SF_NET_RUNNING) return ev;
            }
        }
    }
    if (s_rx_pos < s_rx_len) {
        int ev = pump(n);
        if (ev != SF_NET_RUNNING) return ev;
    }
    while (max_bytes > 0 && n->nn_pos < n->nn_len) {
        uint32_t take = n->nn_len - n->nn_pos;
        if (take > sizeof s_rx) take = sizeof s_rx;
        if (take > max_bytes) take = (uint32_t)max_bytes;
        memcpy(s_rx, n->nn_body + n->nn_pos, take);
        n->nn_pos += take;
        s_rx_len = take;
        s_rx_pos = 0;
        max_bytes -= take;
        {
            int ev = pump(n);
            if (ev != SF_NET_RUNNING) return ev;
        }
    }
    if (n->nn_pos >= n->nn_len) {
        sf_net_cancel(n);
        n->state = SF_NET_DONE;
        return SF_NET_DONE;
    }
    return SF_NET_RUNNING;
}

int sf_net_step(sf_net_t *n, size_t max_bytes)
{
    const hb_net_api_t *api = n->api;
    if (n->state == SF_NET_HEADERS) n->state = SF_NET_RUNNING;
    if (n->state != SF_NET_RUNNING) return n->state;
    if (n->nn) return nn_step(n, max_bytes);

    if (n->stage == SF_STAGE_DNS) {
        int r = api->resolve_nb(n->u.host, &n->ip);
        if (r == 0) return do_connect(n);
        if (r != -HB_EAGAIN) { n->last_raw = r; return fail(n, SF_E_DNS); }
        if (expired(n->t_stage, DNS_MS)) return fail(n, SF_E_DNS);
        return SF_NET_RUNNING;
    }
    if (n->stage == SF_STAGE_CONNECT) {
        hb_pollfd_t p;
        int r;
        if (n->sock < 0) return do_connect(n);
        p.fd = n->sock; p.events = HB_POLLOUT; p.revents = 0;
        r = api->poll(&p, 1, 0);
        if (r > 0 && (p.revents & (HB_POLLERR | HB_POLLHUP | HB_POLLNVAL))) return fail(n, SF_E_CONNECT);
        if (r > 0 && (p.revents & HB_POLLOUT)) {
            int err = 0;
            uint32_t len = sizeof err;
            api->getsockopt(n->sock, HB_SOL_SOCKET, HB_SO_ERROR, &err, &len);
            if (err) { n->last_raw = err; return fail(n, SF_E_CONNECT); }
            {
                int one = 1;
                api->setsockopt(n->sock, HB_IPPROTO_TCP, HB_TCP_NODELAY, &one, sizeof one);
            }
            if (n->u.scheme == SF_SCHEME_HTTPS) {
                n->tls = api->tls_open(n->sock, n->u.host);
                if (n->tls < 0) { n->last_raw = n->tls; n->tls = -1; return fail(n, SF_E_TLS); }
                set_stage(n, SF_STAGE_TLS);
            } else {
                set_stage(n, SF_STAGE_SEND);
            }
            return SF_NET_RUNNING;
        }
        if (expired(n->t_stage, CONNECT_MS)) return fail(n, SF_E_TIMEOUT);
        return SF_NET_RUNNING;
    }
    if (n->stage == SF_STAGE_TLS) {
        int r = api->tls_handshake(n->tls);
        if (r == 0) {
            hb_tls_info_t ti;
            if (api->tls_info(n->tls, &ti) == 0) { n->tls_ver = (int)ti.version; n->tls_resumed = (int)ti.resumed; }
            set_stage(n, SF_STAGE_SEND);
            return SF_NET_RUNNING;
        }
        if (r != -HB_EAGAIN) { n->last_raw = r; return fail(n, map_tls_err(r)); }
        if (expired(n->t_stage, TLS_MS)) return fail(n, SF_E_TIMEOUT);
        return SF_NET_RUNNING;
    }
    if (n->stage == SF_STAGE_SEND) {
        while (n->req_sent < n->req_len) {
            int r = n->tls >= 0 ? api->tls_send(n->tls, n->req + n->req_sent, (uint32_t)(n->req_len - n->req_sent))
                                : api->send(n->sock, n->req + n->req_sent, (uint32_t)(n->req_len - n->req_sent), 0);
            if (r == -HB_EAGAIN || r == 0) break;
            if (r < 0) { n->last_raw = r; return fail(n, SF_E_RESET); }
            n->req_sent += r;
        }
        if (n->req_sent >= n->req_len) { set_stage(n, SF_STAGE_WAIT); n->t_last = now(); }
        else if (expired(n->t_stage, CONNECT_MS)) return fail(n, SF_E_TIMEOUT);
        return SF_NET_RUNNING;
    }
    /* WAIT / BODY: first drain what an earlier step left buffered */
    if (s_rx_pos < s_rx_len) {
        int ev = pump(n);
        if (ev != SF_NET_RUNNING) return ev;
    }
    while (max_bytes > 0) {
        size_t want = sizeof s_rx;
        int r;
        if (want > max_bytes) want = max_bytes;
        r = n->tls >= 0 ? api->tls_recv(n->tls, s_rx, (uint32_t)want)
                        : api->recv(n->sock, s_rx, (uint32_t)want, 0);
        if (r == -HB_EAGAIN) break;
        if (r == 0 || r < 0) {
            /* closed (or reset): fine if that ends the body */
            if (r < 0) n->last_raw = r;
            if (n->headers_reported && sf_http_eof(&n->http) == SF_HTTP_DONE) {
                sf_net_cancel(n);
                n->state = SF_NET_DONE;
                return SF_NET_DONE;
            }
            return fail(n, n->rx_total ? SF_E_RESET : SF_E_CONNECT);
        }
        n->rx_total += (uint64_t)r;
        n->t_last = now();
        s_rx_len = (uint32_t)r;
        s_rx_pos = 0;
        max_bytes -= (size_t)r;
        {
            int ev = pump(n);
            if (ev != SF_NET_RUNNING) return ev;
        }
    }
    if (expired(n->t_last, n->rx_total ? IDLE_MS : FIRST_MS)) return fail(n, SF_E_TIMEOUT);
    return SF_NET_RUNNING;
}
