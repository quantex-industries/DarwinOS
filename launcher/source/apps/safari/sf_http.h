/*
 * sf_http — incremental HTTP/1.x response parser: status line, the headers a
 * browser needs, and the body framing (Content-Length, chunked, or until close).
 * Content-Encoding is only reported; the caller runs sf_inflate on the body.
 */
#ifndef SF_HTTP_H
#define SF_HTTP_H

#include <stddef.h>
#include <stdint.h>

enum { SF_ENC_IDENTITY = 0, SF_ENC_GZIP, SF_ENC_DEFLATE, SF_ENC_OTHER };

enum {
    SF_HTTP_NEED = 0,       /* consumed everything, nothing to report */
    SF_HTTP_HEADERS,        /* the headers are complete (inspect the struct) */
    SF_HTTP_BODY,           /* *body / *blen hold a body slice */
    SF_HTTP_DONE,           /* the body is complete */
    SF_HTTP_ERROR,
};

typedef struct {
    int      state;
    int      status;                  /* 200, 404, ... */
    int      chunked;
    int      encoding;                /* SF_ENC_* */
    int      keep_alive;
    int64_t  content_length;          /* -1 unknown */
    uint64_t body_seen;               /* body bytes delivered (after de-chunking) */
    uint32_t chunk_left;
    char     content_type[48];        /* lower case, no parameters: "text/html" */
    char     charset[24];             /* lower case, "" if none */
    char     location[1024];
    char     refresh[256];            /* "N; url=..." of a Refresh header */
    char     line[1100];              /* header line being assembled */
    uint32_t line_len;
    uint32_t header_bytes;
    void   (*on_header)(void *ctx, const char *line);   /* every header line (optional) */
    void    *hctx;
} sf_http_t;

void sf_http_init(sf_http_t *h);
/* Parse p[0..n). *used = bytes consumed. Call repeatedly until the input is
 * used up; a BODY result points *body into p. */
int  sf_http_parse(sf_http_t *h, const uint8_t *p, size_t n, size_t *used,
                   const uint8_t **body, size_t *blen);
/* The peer closed the connection: returns SF_HTTP_DONE if that ends the body
 * properly (no length, or everything received), else SF_HTTP_ERROR. */
int  sf_http_eof(sf_http_t *h);

/* "text/html; charset=ISO-8859-1" -> type "text/html", charset "iso-8859-1". */
void sf_http_parse_ctype(const char *v, char *type, size_t tcap, char *cs, size_t ccap);

#endif
