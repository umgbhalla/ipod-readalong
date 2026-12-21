APP_NAME := readalong
SRCS     := readalong.c ra_manifest.c ra_chapter.c ra_ui.c ra_library.c ra_theme.c ra_figure.c ra_inline.c ra_inline_map.c ra_rich_map.c ra_rich.c ra_fonts.c ra_font_body16.c ra_font_ui14.c ra_font_head20.c ra_font_vibes14.c ra_font_vibes20b.c ra_font_ui14sb.c ra_font_row16sb.c ra_font_cap12.c ra_font_over11.c ra_font_family.c ra_icons.c ra_widgets.c ra_setpanel.c ra_transition.c readalong_core.c ra_audio.c ra_audio_out.c ra_refill.c minimp3_impl.c
LV_SURFACE := 1
SRCS += ra_lv_pool.c
SRCS += ra_shot.c ra_tempo.c ra_background.c ra_present.c ra_scroll.c ra_depth.c ra_depth_assets.c ra_comp.c ra_search.c ra_search_idx.c ra_orient.c ra_rotate.c
EXTRA_CFLAGS += -DRA_REFILL_WORKER
# Large scratch out of .bss (span under the 1 MiB launch class, ra_lv_conf.h).
EXTRA_CFLAGS += -DRA_MP3_HEAP_SCRATCH -DRA_UI_EXTERNAL_SCRATCH
# Recorded in each screen capture's sidecar (build_nanoapp.sh passes it).
ifneq ($(RA_APP_SHA),)
EXTRA_CFLAGS += -DRA_APP_SHA='"$(RA_APP_SHA)"'
endif
# F13 landscape is the app's own (ui/ra_rotate.c): it works on any SDK and
# takes its 414,720-byte canvas from the OS heap only while landscape. Never
# build with -DHB_LV_ROTATE: that SDK option reserves the same canvas in
# .bss, which puts the span over the device launch gate (HEAVYNO).
# One extra record per changed slide position, for short LCD audit runs.
ifeq ($(RA_TR_PROFILE),1)
EXTRA_CFLAGS += -DRA_TR_PROFILE
endif
# The device build runs from NanoApps/apps/readalong (see build_nanoapp.sh).
# In this repo only the host test target is usable: make -C app test-host
ifeq ($(filter test-host,$(MAKECMDGOALS)),)
# LVGL's optional validity check walks the whole widget tree for each
# getter and setter. Retain null and class checks. Build this configuration
# in the app's own clean directory, never the shared NanoApps archive.
# Set RA_LV_TREE_CHECKS=1 to use the SDK's full checks, as in the mock.
RA_LV_TREE_CHECKS ?= 0
ifeq ($(RA_LV_TREE_CHECKS),0)
override LVGL_BUILD := $(CURDIR)/build/lvgl$(if $(filter 1,$(LV_PERF)),_perf)
EXTRA_CFLAGS += -DLV_USE_CHECK_OBJ_VALIDITY=0
endif

# Keep the SDK, UI and fallback decoder in soft-float Thumb mode. The
# scheduler saves d0-d15. It can handle lazy FP faults in ARM state only.
RA_ARM_VFP ?= 1
ifeq ($(RA_ARM_VFP),1)
SRCS += build/mp3_vfp.o
EXTRA_CFLAGS += -DRA_ARM_VFP
CHECK_NO_THUMB_FP := 1
endif
include ../../sdk/hb_app.mk

# LVGL's heap comes from OS heap blocks, not the app's .bss (ra_lv_conf.h):
# the span must fit the resident's launch gate at a 1 MiB largest block.
CFLAGS := $(filter-out -DLV_CONF_PATH=%,$(CFLAGS)) \
    -DLV_CONF_PATH=\"$(CURDIR)/ra_lv_conf.h\" \
    -DRA_SDK_LV_CONF=\"$(SDK_DIR)/lv_conf.h\" \
    -DRA_LV_POOL_INC=\"$(CURDIR)/ra_lv_pool.h\"

build/mp3_vfp.o: minimp3_impl.c minimp3.h | build
	$(CC) $(CFLAGS) -O3 -DRA_MP3_BLOCKS -marm -mfloat-abi=softfp -mfpu=vfpv3-d16 -ffp-contract=off \
	    -Dmp3dec_init=mp3dec_init_vfp -Dmp3dec_decode_frame=mp3dec_decode_frame_vfp \
	    -c $< -o $@
endif

.PHONY: test-host
test-host:
	$(MAKE) -C tests test
