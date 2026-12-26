/* lyrics - lyrics view over blurred artwork in Now Playing (see lyrics.c). */
#ifndef ITUNES_LYRICS_H
#define ITUNES_LYRICS_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl/lvgl.h"

void ly_build(lv_obj_t *parent, int x, int y, int w, int h, lv_event_cb_t on_click);
void ly_set_accent(uint32_t rgb);
void ly_show(bool on, int track, const uint16_t *art);   /* art: 200x200 RGB565 or NULL */
bool ly_visible(void);
void ly_track_changed(int track, const uint16_t *art);
void ly_tick(uint32_t pos_ms);
void ly_unload(void);

#endif
