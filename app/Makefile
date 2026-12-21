APP_NAME := readalong
SRCS     := readalong.c ra_manifest.c ra_chapter.c ra_ui.c ra_edge.c ra_library.c ra_theme.c ra_figure.c ra_fonts.c ra_font_body16.c ra_font_ui14.c ra_font_head20.c ra_font_vibes14.c ra_font_vibes20b.c ra_font_family.c ra_icons.c ra_widgets.c ra_setpanel.c readalong_core.c ra_audio.c ra_audio_out.c ra_refill.c minimp3_impl.c
LV_SURFACE := 1
SRCS += ra_tempo.c
EXTRA_CFLAGS += -DRA_REFILL_WORKER
# The device build runs from NanoApps/apps/readalong (see build_nanoapp.sh).
# In this repo only the host test target is usable: make -C app test-host
ifeq ($(filter test-host,$(MAKECMDGOALS)),)
# Keep the SDK, UI and fallback decoder in soft-float Thumb mode. The
# scheduler saves d0-d15. It can handle lazy FP faults in ARM state only.
RA_ARM_VFP ?= 1
ifeq ($(RA_ARM_VFP),1)
SRCS += build/mp3_vfp.o
EXTRA_CFLAGS += -DRA_ARM_VFP
CHECK_NO_THUMB_FP := 1
endif
include ../../sdk/hb_app.mk

build/mp3_vfp.o: minimp3_impl.c minimp3.h | build
	$(CC) $(CFLAGS) -O3 -DRA_MP3_BLOCKS -marm -mfloat-abi=softfp -mfpu=vfpv3-d16 -ffp-contract=off \
	    -Dmp3dec_init=mp3dec_init_vfp -Dmp3dec_decode_frame=mp3dec_decode_frame_vfp \
	    -c $< -o $@
endif

.PHONY: test-host
test-host:
	$(MAKE) -C tests test
