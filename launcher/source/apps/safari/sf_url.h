/*
 * sf_url — URL parsing, RFC 3986 reference resolution, form encoding and the
 * address-bar "is this a URL or a search?" decision. Plain C, no allocation.
 */
#ifndef SF_URL_H
#define SF_URL_H

#include <stddef.h>
#include <stdint.h>

#define SF_URL_MAX   1024
#define SF_HOST_MAX  64

enum { SF_SCHEME_NONE = 0, SF_SCHEME_HTTP, SF_SCHEME_HTTPS, SF_SCHEME_ABOUT, SF_SCHEME_OTHER };

typedef struct {
    int      scheme;               /* SF_SCHEME_* */
    char     host[SF_HOST_MAX];    /* lower case, no port */
    uint16_t port;                 /* explicit or the scheme default */
    const char *path;              /* points into the source: "/a/b?q" (no fragment); "" = "/" */
    size_t   path_len;
    const char *frag;              /* after '#', or NULL */
} sf_url_t;

/* Split an absolute URL. Returns 0, or -1 when it is not an absolute URL we can use. */
int sf_url_split(const char *url, sf_url_t *out);

/* Resolve `ref` against the absolute `base` into `out` (always NUL-terminated).
 * Returns 0, or -1 if the result did not fit or ref is unusable (javascript:, data:). */
int sf_url_resolve(const char *base, const char *ref, char *out, size_t cap);

/* Turn what the user typed into a URL: a URL as-is (adding "https://" when there
 * is no scheme), anything else becomes a DuckDuckGo Lite search.
 * Returns 1 when a scheme was added (caller may fall back to http://), 2 for a
 * search, 0 when the text already was an absolute URL. */
int sf_url_from_input(const char *typed, char *out, size_t cap);

/* application/x-www-form-urlencoded: append `s` (len bytes) to out at *pos. */
void sf_url_form_encode(char *out, size_t cap, size_t *pos, const char *s, size_t len);

/* "https://www.example.com/x" -> "example.com" (for the address bar). */
void sf_url_display_host(const char *url, char *out, size_t cap);

/* Same document (ignoring the fragment)? */
int sf_url_same_doc(const char *a, const char *b);

#endif
