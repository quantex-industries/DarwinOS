/*
 * sfx_port.h - the four RetailOS sound-effect calls audio_out.c builds on.
 *
 * The device implementation (platform_device.c) calls the firmware directly;
 * the host test (host/sfx_sim.c) simulates the same descriptor/voice contract
 * so the chaining logic can be exercised and listened to on a PC.
 *
 * The contract, from RetailOS 1.1.2 (documented in apps/entrain's
 * audio_device.c, which established it):
 *   - a descriptor is a 0x80-byte block; ctor() initialises it;
 *   - play() starts a voice on it; the voice reads the PCM in place;
 *   - when a voice takes a descriptor up it writes +0x64 = 1, and the
 *     completion handler writes +0x64 = 0;
 *   - at the end of a buffer the voice follows +0x54 (NEXT) if non-NULL and
 *     continues sample-exactly with that descriptor (format and volume are
 *     re-applied from it), otherwise it tears down.
 */
#ifndef ITUNES_SFX_PORT_H
#define ITUNES_SFX_PORT_H

#include <stdint.h>
#include <stdbool.h>

#define SFX_OFF_BUF_A    0x04
#define SFX_OFF_BUF_B    0x08
#define SFX_OFF_BUF_LEN  0x0C
#define SFX_OFF_TYPE     0x10
#define SFX_OFF_RATE     0x14
#define SFX_OFF_CHANNELS 0x18
#define SFX_OFF_BITS     0x1C
#define SFX_OFF_VOLUME   0x24
#define SFX_OFF_DURATION 0x34
#define SFX_OFF_TRIM_LO  0x38
#define SFX_OFF_TRIM_HI  0x3C
#define SFX_OFF_VOICE    0x48
#define SFX_OFF_PLAYMODE 0x51
#define SFX_OFF_FLAGS    0x52
#define SFX_OFF_NEXT     0x54
#define SFX_OFF_PLAYING  0x64
#define SFX_DESC_BYTES   0x80

void sfx_ctor(void *desc);
bool sfx_play(void *desc);

/* After play(): the mixer's output rate read off the voice that took `desc`
   (0 if unknown), and a way to set that voice's remaining-sample counter. */
uint32_t sfx_voice_out_rate(const void *desc);
void     sfx_voice_set_count(const void *desc, uint32_t frames);

#endif
