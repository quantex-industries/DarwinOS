/*
 * player - play queue, shuffle/repeat and transport, joining mp3stream (the
 * decoder) to audio_out (the chained PCM output). Portable.
 */
#ifndef ITUNES_PLAYER_H
#define ITUNES_PLAYER_H

#include <stdint.h>
#include <stdbool.h>

typedef enum { PL_REPEAT_OFF = 0, PL_REPEAT_ALL, PL_REPEAT_ONE } pl_repeat_t;

bool pl_init(void);                         /* false: no audio memory */
void pl_tick(void);                         /* once per UI frame */

/* Replace the queue with `tracks[0..n)` (library indices) and start at
   tracks[start]. shuffle=true shuffles the rest of the queue. */
void pl_play_list(const int *tracks, int n, int start, bool shuffle);

void pl_set_paused(bool paused);
void pl_toggle(void);
void pl_next(void);
void pl_prev(void);
void pl_seek_ms(uint32_t ms);
void pl_set_shuffle(bool on);
bool pl_shuffle(void);
void pl_set_repeat(pl_repeat_t r);
pl_repeat_t pl_repeat(void);

bool     pl_has_queue(void);
bool     pl_is_playing(void);               /* not paused and not stopped */
int      pl_track(void);                    /* audible track, -1 none */
int      pl_queue_pos(void);
int      pl_queue_len(void);
uint32_t pl_position_ms(void);
uint32_t pl_duration_ms(void);              /* 0 = unknown */

/* A one-shot message for the UI ("Can't play X"), or NULL. */
const char *pl_take_message(void);

/* Bumped whenever the audible track or play state changes. */
uint32_t pl_change_serial(void);

/* Diagnostics: decode cost as a percentage of real time (x10). */
uint32_t pl_decode_load_x10(void);

int pl_prepare_unload(void);

#endif
