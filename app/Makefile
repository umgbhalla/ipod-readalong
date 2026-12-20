APP_NAME := readalong
SRCS     := readalong.c ra_ui.c ra_library.c ra_theme.c ra_fonts.c ra_font_body16.c ra_font_ui14.c ra_font_head20.c readalong_core.c ra_audio.c ra_audio_out.c minimp3_impl.c
LV_SURFACE := 1
# The device build runs from NanoApps/apps/readalong (see build_nanoapp.sh).
# In this repo only the host test target is usable: make -C app test-host
ifeq ($(filter test-host,$(MAKECMDGOALS)),)
include ../../sdk/hb_app.mk
endif

.PHONY: test-host
test-host:
	$(MAKE) -C tests test
