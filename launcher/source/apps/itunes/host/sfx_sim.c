/*
 * sfx_sim.c - a model of the RetailOS sound-effect voice, for the ARM host
 * test (32-bit pointers, like the device). See ../sfx_port.h for the contract.
 *
 * sim_render() advances every live voice by N output frames at SIM_OUT_RATE
 * and mixes them; at the end of a buffer a voice follows NEXT (+0x54) at the
 * exact sample, setting/clearing the +0x64 playing bytes like the firmware.
 */
#include "../sfx_port.h"
#include <string.h>
#include <stdint.h>

#define MAX_VOICES 4
uint32_t sim_out_rate = 44100;
int      sim_voice_starts;
int      sim_max_voices;

typedef struct { uint8_t *desc; uint64_t pos_fp; int live; } voice_t;   /* pos in 32.32 src frames */
static voice_t v[MAX_VOICES];

#define U32(d, o) (*(volatile uint32_t *)((d) + (o)))

void sfx_ctor(void *desc) { memset(desc, 0, SFX_DESC_BYTES); }

bool sfx_play(void *desc)
{
    for (int i = 0; i < MAX_VOICES; i++) if (!v[i].live) {
        v[i].desc = desc; v[i].pos_fp = 0; v[i].live = 1;
        ((uint8_t *)desc)[SFX_OFF_PLAYING] = 1;
        sim_voice_starts++;
        int n = 0; for (int k = 0; k < MAX_VOICES; k++) n += v[k].live;
        if (n > sim_max_voices) sim_max_voices = n;
        return true;
    }
    return false;
}

uint32_t sfx_voice_out_rate(const void *desc) { (void)desc; return sim_out_rate; }
void sfx_voice_set_count(const void *desc, uint32_t frames) { (void)desc; (void)frames; }

/* Mix n output frames into out (stereo int32 accumulators). */
void sim_render(int32_t *out, uint32_t n)
{
    memset(out, 0, n * 8u);
    for (int i = 0; i < MAX_VOICES; i++) {
        voice_t *vo = &v[i];
        for (uint32_t k = 0; k < n && vo->live; ) {
            uint8_t *d = vo->desc;
            const int16_t *pcm = (const int16_t *)(uintptr_t)U32(d, SFX_OFF_BUF_A);
            uint32_t frames = U32(d, SFX_OFF_BUF_LEN) / 4u;
            uint32_t rate = U32(d, SFX_OFF_RATE);
            uint32_t vol = U32(d, SFX_OFF_VOLUME);
            uint64_t step = ((uint64_t)rate << 32) / sim_out_rate;
            uint32_t idx = (uint32_t)(vo->pos_fp >> 32);
            if (idx >= frames) {
                d[SFX_OFF_PLAYING] = 0;
                uint8_t *next = (uint8_t *)(uintptr_t)U32(d, SFX_OFF_NEXT);
                if (next) {
                    vo->desc = next;
                    vo->pos_fp -= (uint64_t)frames << 32;
                    next[SFX_OFF_PLAYING] = 1;
                } else {
                    vo->live = 0;
                }
                continue;
            }
            int64_t g = vol;              /* 0x7fff = unity in the model */
            out[2 * k]     += (int32_t)((pcm[2 * idx] * g) / 0x7fff);
            out[2 * k + 1] += (int32_t)((pcm[2 * idx + 1] * g) / 0x7fff);
            vo->pos_fp += step;
            k++;
        }
    }
}

int sim_live_voices(void)
{
    int n = 0;
    for (int i = 0; i < MAX_VOICES; i++) n += v[i].live;
    return n;
}
