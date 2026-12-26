# Host tests for apps/itunes (run from WSL/Linux):
#   make -C apps/itunes/host native   -> ./test_decode (x86-64, decoder speed + correctness)
#   make -C apps/itunes/host arm      -> ./test_player.elf (ARM, run with qemu-arm)
SRC := ../library.c ../mp3stream.c ../mp3dec.c platform_host.c
CFLAGS := -O2 -Wall -Wextra -DHOST_HAVE_DIRENT -I..

native: test_decode
test_decode: test_decode.c $(SRC) ../*.h
	gcc $(CFLAGS) -o $@ test_decode.c $(SRC)

# ARM build mirrors the device split: decoder in ARM state with VFP (softfp,
# vfpv3-d16), everything else Thumb soft-float.
ARM_CC  := arm-none-eabi-gcc
ARM_SPEC:= --specs=rdimon.specs -Wl,-Ttext-segment=0x400000
ARM_THUMB := -mthumb -mcpu=cortex-a8 -mfloat-abi=softfp -mfpu=vfpv3-d16 -Os -Wall -Wextra -I..
ARM_VFP   := -marm -mcpu=cortex-a8 -mfloat-abi=softfp -mfpu=vfpv3-d16 -O2 -I..
arm: test_player.elf test_decode_arm.elf
mp3dec_arm.o: ../mp3dec.c ../minimp3.h
	$(ARM_CC) $(ARM_VFP) -c -o $@ ../mp3dec.c
test_player.elf: test_player.c sfx_sim.c ../player.c ../audio_out.c ../library.c ../mp3stream.c platform_host.c mp3dec_arm.o ../*.h
	$(ARM_CC) $(ARM_THUMB) $(ARM_SPEC) -o $@ test_player.c sfx_sim.c ../player.c ../audio_out.c ../library.c ../mp3stream.c platform_host.c mp3dec_arm.o -lm
test_decode_arm.elf: test_decode.c ../library.c ../mp3stream.c platform_host.c mp3dec_arm.o
	$(ARM_CC) $(ARM_THUMB) $(ARM_SPEC) -o $@ test_decode.c ../library.c ../mp3stream.c platform_host.c mp3dec_arm.o
clean:
	rm -f test_decode *.elf *.o
