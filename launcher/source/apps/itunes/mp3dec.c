/*
 * mp3dec.c - the minimp3 decoder (CC0, https://github.com/lieff/minimp3).
 *
 * minimp3 is a floating-point decoder. On the device this one file is built in
 * ARM state with -mfloat-abi=softfp -mfpu=vfpv3-d16 (see the Makefile): the
 * firmware's lazy-VFP handler traps VFP in Thumb state, and Apple's context
 * switch saves d0-d15 only, so the -d16 FPU variant is the safe one. The rest
 * of the app stays Thumb/soft-float; the API takes and returns only integers
 * and pointers, so the two ABIs interoperate.
 *
 * The decoder's ~16 KB scratch is made static (MINIMP3_STATIC_SCRATCH) so it
 * never lands on the UI task stack.
 */
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#ifndef MINIMP3_NO_SIMD
#define MINIMP3_NO_SIMD
#endif
#define MINIMP3_STATIC_SCRATCH
#include "minimp3.h"
