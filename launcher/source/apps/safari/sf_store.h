/*
 * sf_store — small persisted lists (favorites, bookmarks, history) stored under
 * /Data/Safari/ as "title<TAB>url<LF>" lines. In memory each entry is
 * "title\0url\0" — the same length as on disk, so loading and saving convert in
 * place with no extra buffer.
 */
#ifndef SF_STORE_H
#define SF_STORE_H

#include <stdint.h>
#include <stddef.h>

#define SF_DATA_DIR     "/Data/Safari"
#define SF_LIST_MAXN    128

typedef struct {
    char       *buf;
    uint32_t    cap, len;
    uint16_t    off[SF_LIST_MAXN];
    uint16_t    n, max;
    const char *path;
    uint8_t     dirty;
} sf_list_t;

void        sf_list_init(sf_list_t *l, char *buf, uint32_t cap, uint16_t max, const char *path);
/* Returns 1 when the file existed. */
int         sf_list_load(sf_list_t *l);
int         sf_list_save(sf_list_t *l);
/* Add at the front (history) or the back (bookmarks); an entry with the same URL
 * is removed first. Oldest entries fall off when full. */
void        sf_list_add(sf_list_t *l, const char *title, const char *url, int front);
void        sf_list_remove(sf_list_t *l, int i);
int         sf_list_find(const sf_list_t *l, const char *url);
const char *sf_list_title(const sf_list_t *l, int i);
const char *sf_list_url(const sf_list_t *l, int i);
void        sf_list_clear(sf_list_t *l);

#endif
