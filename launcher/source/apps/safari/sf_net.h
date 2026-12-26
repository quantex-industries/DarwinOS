/*
 * sf_net — Safari's HTTP/1.1 client on top of netd (hb_net.h): non-blocking DNS,
 * TCP connect, TLS (netd's tls_* calls), request, response framing. Everything is
 * polled from the UI task's frame callback with a byte budget, so the UI never
 * waits on the network. One request at a time; redirects are left to the caller.
 */
#ifndef SF_NET_H
#define SF_NET_H

#include <stddef.h>
#include <stdint.h>
#include "hb_net.h"
#include "sf_http.h"
#include "sf_url.h"

enum {
    SF_NET_IDLE = 0,
    SF_NET_RUNNING,
    SF_NET_HEADERS,      /* returned once, when the response headers are in */
    SF_NET_DONE,         /* body complete */
    SF_NET_ERROR,
};

enum {
    SF_E_NONE = 0,
    SF_E_NONETD,         /* netd not installed / resident too old */
    SF_E_NOLINK,         /* tethering not up */
    SF_E_DNS,            /* host not found */
    SF_E_CONNECT,        /* refused / unreachable */
    SF_E_TIMEOUT,
    SF_E_TLS,
    SF_E_TLS_CERT,
    SF_E_TLS_TIME,
    SF_E_NOTLS,          /* netd without TLS, https requested */
    SF_E_RESET,          /* connection dropped mid-response */
    SF_E_PROTOCOL,       /* not HTTP */
    SF_E_URL,            /* unsupported URL */
};

/* Which step a request is at (for the progress bar / status text). */
enum { SF_STAGE_DNS = 0, SF_STAGE_CONNECT, SF_STAGE_TLS, SF_STAGE_SEND, SF_STAGE_WAIT, SF_STAGE_BODY };

typedef void (*sf_net_body_cb)(void *ctx, const uint8_t *p, size_t n);

typedef struct {
    const hb_net_api_t *api;
    int      state, stage, err;
    int      sock, tls;
    sf_url_t u;
    char     url[SF_URL_MAX];
    uint32_t ip;
    uint32_t t_start, t_stage, t_last;
    char     req[3072];
    int      req_len, req_sent;
    sf_http_t http;
    uint64_t rx_total;
    int      headers_reported;
    int      tls_ver, tls_resumed;
    int      last_raw;           /* last raw error code from netd */
    sf_net_body_cb body_cb;
    void    *body_ctx;
    /* NanoNET backend (hb_nanonet.h): the whole response comes from req_http */
    void    *nn;
    int      nn_req;             /* request id, 0 = none */
    int      nn_wait;            /* waiting for the PAN link to come up */
    const uint8_t *nn_body;
    uint32_t nn_len, nn_pos;
    int      nn_status;
} sf_net_t;

/* The internet link. With NanoNET installed (it pairs with phones itself) it
 * is used instead of netd. */
int  sf_link_nanonet(void);          /* 1: NanoNET is the backend */
int  sf_link_online(void);           /* NanoNET: ONLINE; netd: HB_NET_UP */
int  sf_link_start(void);            /* reconnect to the last phone; 0 = started */
const char *sf_link_message(void);   /* NanoNET's status line, or NULL */

/* Start fetching url (GET, or POST with an x-www-form-urlencoded body). */
int  sf_net_start(sf_net_t *n, const hb_net_api_t *api, const char *url,
                  const char *post_body, size_t post_len, const char *referer);
/* Advance: read at most max_bytes from the socket and feed the parser; body
 * bytes go to the callback. Returns SF_NET_*. */
int  sf_net_step(sf_net_t *n, size_t max_bytes);
void sf_net_cancel(sf_net_t *n);
/* Human-readable stage ("Connecting…") */
const char *sf_net_stage_text(const sf_net_t *n);

/* The User-Agent Safari sends. */
extern const char sf_user_agent[];

#endif
