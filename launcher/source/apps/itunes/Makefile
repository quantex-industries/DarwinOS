APP_NAME   := itunes
SRCS       := itunes.c coverflow.c lyrics.c library.c mp3stream.c player.c audio_out.c platform_device.c \
              build/mp3dec_arm.o
LV_SURFACE := 1
include ../../sdk/hb_app.mk

# minimp3 is floating point. The firmware's lazy-VFP handler only works for
# ARM-state code (Thumb VFP traps) and saves d0-d15, so the decoder alone is
# built ARM + softfp + vfpv3-d16; everything else stays Thumb soft-float. The
# softfp ABI passes arguments in core registers, so the two link together.
# hb_fpu_attach_current_task() is called before every decode (platform_device.c).
MP3DEC_CFLAGS := $(filter-out -mthumb -marm -mfloat-abi=% -mfpu=% -Os,$(CFLAGS)) \
                 -marm -mfloat-abi=softfp -mfpu=vfpv3-d16 -O2
build/mp3dec_arm.o: mp3dec.c minimp3.h | $(BUILD)
	$(CC) $(MP3DEC_CFLAGS) -c -o $@ mp3dec.c
