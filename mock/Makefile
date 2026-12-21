# mock/Makefile — ReadAlong macOS mock frontend (LVGL 9 + SDL2, clang)
#
# Produces: mock/build/readalong-mock
#
# Reuses the pinned NanoApps LVGL tree and SDL2 from Homebrew (no packages are
# installed by this build). mock/lv_conf.h is a copy of the NanoApps SDK
# sdk/lv_conf.h with the macOS/SDL adjustments marked "MOCK:".
#
#   make                      # build (accelerated SDL renderer by default)
#   make SDLRENDER=software   # force SDL software renderer (needed for dummy)
#   make clean
#   make run PKG=/path/to/package
#   make selftest PKG=/path/to/package

MOCK_DIR  := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
REPO_DIR  := $(abspath $(MOCK_DIR)/..)
LVGL_DIR  ?= /Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps/lvgl
CC        := clang

BUILD     := $(MOCK_DIR)/build
OBJ       := $(BUILD)/obj
LVOBJ     := $(BUILD)/lvgl
DEPS      := $(BUILD)/deps
BIN       := $(BUILD)/readalong-mock
LVLIB     := $(BUILD)/liblvgl.a

.DEFAULT_GOAL := all

PKG       ?= $(REPO_DIR)/fixture/dist/the-lantern-keeper
FIGPKG    ?= $(REPO_DIR)/fixture/dist/the-lantern-keeper-figures
INLPKG    ?= $(REPO_DIR)/fixture/dist/the-lantern-keeper-inline
RICHPKG   ?= $(REPO_DIR)/fixture/dist/the-lantern-keeper-rich
HOME565   ?= $(REPO_DIR)/fixture/home/launch.rgb565
SANDBOX   ?= $(MOCK_DIR)/build/sandbox

# ---- SDL2 (Homebrew): flags from sdl2-config --------------------------------
SDL_CFLAGS := $(shell sdl2-config --cflags)
SDL_LIBS   := $(shell sdl2-config --libs)
# lv_conf.h includes <SDL2/SDL.h>, so add the prefix include dir (-I.../include)
# next to the -I.../include/SDL2 that sdl2-config reports.
SDL_INCDIR := $(patsubst %/include/SDL2,%,$(patsubst -I%,%,$(filter -I%,$(SDL_CFLAGS))))
SDL_CFLAGS_RA := $(SDL_CFLAGS) -I$(SDL_INCDIR)/include

# ---- Renderer selection: SDLRENDER=software|dummy => software renderer ------
SDLRENDER ?= auto
ifeq ($(filter $(SDLRENDER),software dummy),$(SDLRENDER))
  SDL_RENDER_DEFS := -DLV_SDL_ACCELERATED=0
else
  SDL_RENDER_DEFS := -DLV_SDL_ACCELERATED=1
endif

# A renderer change (SDLRENDER=...) must rebuild the LVGL SDL driver objects,
# so every LVGL object depends on a stamp named after the selected renderer.
RENDER_STAMP := $(BUILD)/.sdrender-$(SDLRENDER)
$(RENDER_STAMP):
	@mkdir -p $(BUILD)
	@rm -f $(BUILD)/.sdrender-*
	@touch $@

# ---- Flags -------------------------------------------------------------------
COMMON_DEFS := -DLV_CONF_INCLUDE_SIMPLE -I$(MOCK_DIR) -I$(LVGL_DIR) -I$(LVGL_DIR)/include \
               $(SDL_RENDER_DEFS) -I$(REPO_DIR)/core -I$(REPO_DIR)/ui -I$(REPO_DIR)/ui/fonts -I$(REPO_DIR)/ui/icons -I$(REPO_DIR)/ui/classic -I$(MOCK_DIR) $(SDL_CFLAGS_RA)

LV_CFLAGS   := -std=gnu99 -O2 -g $(COMMON_DEFS) -DLV_CONF_PATH='"$(MOCK_DIR)/lv_conf.h"'
APP_CFLAGS  := -std=gnu99 -O2 -g -Wall -Wextra -Wno-unused-parameter $(COMMON_DEFS) \
               -DLV_CONF_PATH='"$(MOCK_DIR)/lv_conf.h"'

# ---- Sources -----------------------------------------------------------------
# LVGL: compile the whole pinned src/ tree (config gates disable unused code).
# If that is ever too slow, trim to: src/core src/display src/draw src/font
# src/indev src/layouts src/misc src/osal src/stdlib src/themes src/tick
# src/widgets/{label,button,bar,image} src/drivers/sdl src/others src/debugging.
LV_SRCS  := $(shell find $(LVGL_DIR)/src -name '*.c' | sort)
LV_OBJS  := $(patsubst $(LVGL_DIR)/src/%.c,$(LVOBJ)/%.o,$(LV_SRCS))

CORE_SRCS := $(REPO_DIR)/core/readalong.c
UI_SRCS   := $(REPO_DIR)/ui/ra_setpanel.c $(REPO_DIR)/ui/ra_widgets.c $(REPO_DIR)/ui/ra_ui.c $(REPO_DIR)/ui/ra_library.c $(REPO_DIR)/ui/ra_theme.c $(REPO_DIR)/ui/ra_figure.c $(REPO_DIR)/ui/ra_inline.c $(REPO_DIR)/ui/ra_inline_map.c $(REPO_DIR)/ui/ra_rich_map.c $(REPO_DIR)/ui/ra_rich.c $(REPO_DIR)/ui/ra_transition.c $(REPO_DIR)/ui/ra_present.c $(REPO_DIR)/ui/ra_depth.c $(REPO_DIR)/ui/ra_depth_assets.c $(REPO_DIR)/ui/ra_comp.c $(REPO_DIR)/ui/ra_search.c $(REPO_DIR)/ui/ra_search_idx.c $(REPO_DIR)/ui/ra_skin.c $(REPO_DIR)/ui/classic/ra_classic_assets.c $(REPO_DIR)/ui/ra_orient.c $(REPO_DIR)/ui/ra_rotate.c
HOST_SRCS := $(MOCK_DIR)/mock_backend.c $(MOCK_DIR)/ra_package.c $(MOCK_DIR)/app.c \
             $(MOCK_DIR)/selftest.c $(MOCK_DIR)/st_perm.c $(MOCK_DIR)/main.c
HOST_OBJS := $(patsubst $(MOCK_DIR)/%.c,$(OBJ)/%.o,$(HOST_SRCS))
CORE_OBJS := $(OBJ)/core_readalong.o
FONT_SRCS := $(sort $(wildcard $(REPO_DIR)/ui/fonts/*.c))
FONT_OBJS := $(patsubst $(REPO_DIR)/ui/fonts/%.c,$(OBJ)/font_%.o,$(FONT_SRCS))
UI_OBJS   := $(OBJ)/ui_ra_ui.o $(OBJ)/ui_ra_library.o $(OBJ)/ui_ra_theme.o $(OBJ)/ui_ra_figure.o $(OBJ)/ui_ra_inline.o $(OBJ)/ui_ra_inline_map.o $(OBJ)/ui_ra_rich_map.o $(OBJ)/ui_ra_rich.o $(OBJ)/ui_ra_icons.o $(OBJ)/ui_ra_widgets.o $(OBJ)/ui_ra_setpanel.o $(OBJ)/ui_ra_transition.o $(OBJ)/ui_ra_present.o $(OBJ)/ui_ra_depth.o $(OBJ)/ui_ra_depth_assets.o $(OBJ)/ui_ra_comp.o $(OBJ)/ui_ra_search.o $(OBJ)/ui_ra_search_idx.o $(OBJ)/ui_ra_skin.o $(OBJ)/ui_ra_classic_assets.o $(OBJ)/ui_ra_orient.o $(OBJ)/ui_ra_rotate.o $(FONT_OBJS)

.PHONY: all clean run selftest lvgl-only print-config

all: $(BIN)

$(BIN): $(HOST_OBJS) $(CORE_OBJS) $(UI_OBJS) $(LVLIB)
	@mkdir -p $(dir $@)
	$(CC) $(HOST_OBJS) $(CORE_OBJS) $(UI_OBJS) $(LVLIB) $(SDL_LIBS) -lm -o $@
	@echo "Built $@"

$(LVLIB): $(LV_OBJS)
	@mkdir -p $(dir $@)
	@rm -f $@
	ar rcs $@ $(LV_OBJS)

$(LVOBJ)/%.o: $(LVGL_DIR)/src/%.c $(MOCK_DIR)/lv_conf.h $(RENDER_STAMP)
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(LV_CFLAGS) -MMD -MP -MF $(DEPS)/lv_$(subst /,_,$*).d -c $< -o $@

$(OBJ)/%.o: $(MOCK_DIR)/%.c
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/host_$*.d -c $< -o $@

$(OBJ)/core_readalong.o: $(CORE_SRCS) $(REPO_DIR)/core/readalong.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/core_readalong.d -c $< -o $@

$(OBJ)/ui_ra_ui.o: $(REPO_DIR)/ui/ra_ui.c $(REPO_DIR)/ui/ra_ui.h $(REPO_DIR)/ui/ra_theme.h $(REPO_DIR)/ui/ra_orient.h $(REPO_DIR)/core/readalong.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_ui.d -c $< -o $@

$(OBJ)/ui_ra_library.o: $(REPO_DIR)/ui/ra_library.c $(REPO_DIR)/ui/ra_library.h $(REPO_DIR)/ui/ra_theme.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_library.d -c $< -o $@

$(OBJ)/ui_ra_theme.o: $(REPO_DIR)/ui/ra_theme.c $(REPO_DIR)/ui/ra_theme.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_theme.d -c $< -o $@

$(OBJ)/ui_ra_figure.o: $(REPO_DIR)/ui/ra_figure.c $(REPO_DIR)/ui/ra_figure.h $(REPO_DIR)/ui/ra_theme.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_figure.d -c $< -o $@

$(OBJ)/ui_ra_inline_map.o: $(REPO_DIR)/ui/ra_inline_map.c $(REPO_DIR)/ui/ra_inline_map.h $(REPO_DIR)/core/readalong.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_inline_map.d -c $< -o $@

$(OBJ)/ui_ra_rich_map.o: $(REPO_DIR)/ui/ra_rich_map.c $(REPO_DIR)/ui/ra_rich_map.h $(REPO_DIR)/core/readalong.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_rich_map.d -c $< -o $@

$(OBJ)/ui_ra_rich.o: $(REPO_DIR)/ui/ra_rich.c $(REPO_DIR)/ui/ra_rich.h $(REPO_DIR)/ui/ra_rich_map.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_rich.d -c $< -o $@

$(OBJ)/ui_ra_inline.o: $(REPO_DIR)/ui/ra_inline.c $(REPO_DIR)/ui/ra_inline.h $(REPO_DIR)/ui/ra_inline_map.h $(REPO_DIR)/core/readalong.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_inline.d -c $< -o $@

$(OBJ)/ui_ra_widgets.o: $(REPO_DIR)/ui/ra_widgets.c $(REPO_DIR)/ui/ra_widgets.h $(REPO_DIR)/ui/ra_theme.h $(REPO_DIR)/ui/icons/ra_icons.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_widgets.d -c $< -o $@

$(OBJ)/ui_ra_setpanel.o: $(REPO_DIR)/ui/ra_setpanel.c $(REPO_DIR)/ui/ra_setpanel.h $(REPO_DIR)/ui/ra_widgets.h $(REPO_DIR)/ui/ra_ui.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_setpanel.d -c $< -o $@

$(OBJ)/ui_ra_shot.o: $(REPO_DIR)/ui/ra_shot.c $(REPO_DIR)/ui/ra_shot.h $(REPO_DIR)/ui/ra_present.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_shot.d -c $< -o $@

$(OBJ)/ui_ra_present.o: $(REPO_DIR)/ui/ra_present.c $(REPO_DIR)/ui/ra_present.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_present.d -c $< -o $@

$(OBJ)/ui_ra_orient.o: $(REPO_DIR)/ui/ra_orient.c $(REPO_DIR)/ui/ra_orient.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_orient.d -c $< -o $@

$(OBJ)/ui_ra_rotate.o: $(REPO_DIR)/ui/ra_rotate.c $(REPO_DIR)/ui/ra_rotate.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_rotate.d -c $< -o $@

$(OBJ)/ui_ra_transition.o: $(REPO_DIR)/ui/ra_transition.c $(REPO_DIR)/ui/ra_transition.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_transition.d -c $< -o $@

$(OBJ)/ui_ra_depth.o: $(REPO_DIR)/ui/ra_depth.c $(REPO_DIR)/ui/ra_depth.h $(REPO_DIR)/ui/ra_depth_assets.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_depth.d -c $< -o $@

$(OBJ)/ui_ra_comp.o: $(REPO_DIR)/ui/ra_comp.c $(REPO_DIR)/ui/ra_comp.h $(REPO_DIR)/ui/ra_depth.h $(REPO_DIR)/ui/ra_theme.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_comp.d -c $< -o $@

$(OBJ)/ui_ra_depth_assets.o: $(REPO_DIR)/ui/ra_depth_assets.c $(REPO_DIR)/ui/ra_depth_assets.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -c $< -o $@

$(OBJ)/ui_ra_search.o: $(REPO_DIR)/ui/ra_search.c $(REPO_DIR)/ui/ra_search.h $(REPO_DIR)/ui/ra_search_idx.h $(REPO_DIR)/ui/ra_widgets.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_search.d -c $< -o $@

$(OBJ)/ui_ra_search_idx.o: $(REPO_DIR)/ui/ra_search_idx.c $(REPO_DIR)/ui/ra_search_idx.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_search_idx.d -c $< -o $@

$(OBJ)/ui_ra_skin.o: $(REPO_DIR)/ui/ra_skin.c $(REPO_DIR)/ui/ra_skin.h $(REPO_DIR)/ui/ra_theme.h $(REPO_DIR)/ui/classic/ra_classic_assets.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -MMD -MP -MF $(DEPS)/ui_ra_skin.d -c $< -o $@

$(OBJ)/ui_ra_classic_assets.o: $(REPO_DIR)/ui/classic/ra_classic_assets.c $(REPO_DIR)/ui/classic/ra_classic_assets.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -c $< -o $@

$(OBJ)/ui_ra_icons.o: $(REPO_DIR)/ui/icons/ra_icons.c $(REPO_DIR)/ui/icons/ra_icons.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -c $< -o $@

$(OBJ)/font_%.o: $(REPO_DIR)/ui/fonts/%.c $(REPO_DIR)/ui/fonts/ra_fonts.h $(MOCK_DIR)/lv_conf.h
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(APP_CFLAGS) -Wno-unused-const-variable -c $< -o $@

lvgl-only: $(LVLIB)

-include $(wildcard $(DEPS)/*.d)

run: $(BIN)
	$(BIN) --package "$(PKG)"

$(BUILD)/test-contents: $(OBJ)/test_contents.o $(CORE_OBJS) $(UI_OBJS) $(LVLIB)
	$(CC) $^ -lm -o $@

$(BUILD)/test-transition: $(OBJ)/test_transition.o $(OBJ)/ui_ra_transition.o $(OBJ)/ui_ra_present.o $(OBJ)/ui_ra_depth.o $(OBJ)/ui_ra_depth_assets.o $(LVLIB)
	$(CC) $^ -lm -o $@

$(BUILD)/test-shots: $(OBJ)/test_shots.o $(OBJ)/ui_ra_shot.o $(UI_OBJS) $(CORE_OBJS) $(LVLIB)
	$(CC) $^ -lm -o $@

$(BUILD)/test-rotate: $(OBJ)/test_rotate.o $(OBJ)/ui_ra_rotate.o $(OBJ)/ui_ra_orient.o $(LVLIB)
	$(CC) $^ -lm -o $@

$(BUILD)/test-slides: $(OBJ)/test_slides.o $(OBJ)/ui_ra_transition.o $(OBJ)/ui_ra_present.o $(OBJ)/ui_ra_depth.o $(OBJ)/ui_ra_depth_assets.o $(LVLIB)
	$(CC) $^ -lm -o $@

# Optional full-book replay. Use an existing segmented package, never a device.
SPEED ?= 100
APP_DIR := $(REPO_DIR)/app
BOOK_FLAGS := $(APP_CFLAGS) -ffp-contract=off -I$(APP_DIR)/tests/stubs -I$(APP_DIR)/tests \
              -I$(APP_DIR) -I$(REPO_DIR)/third_party
BOOK_OBJS := $(addprefix $(OBJ)/book_,ra_audio.o ra_audio_out.o minimp3_impl.o ra_tempo.o ra_chapter.o ra_manifest.o)
$(OBJ)/book_ra_audio.o $(OBJ)/book_ra_audio_out.o: BOOK_FLAGS += -DRA_HOST_TEST -include host_hooks.h
$(OBJ)/book_%.o: $(APP_DIR)/%.c
	@mkdir -p $(dir $@) $(DEPS)
	$(CC) $(BOOK_FLAGS) -MMD -MP -MF $(DEPS)/book_$*.d -c $< -o $@
$(OBJ)/test_book.o: APP_CFLAGS := $(BOOK_FLAGS)
$(BUILD)/test-book: $(OBJ)/test_book.o $(BOOK_OBJS) $(CORE_OBJS) $(UI_OBJS) $(LVLIB)
	$(CC) $^ -lm -o $@

.PHONY: book-soak book-pages
book-soak: $(BUILD)/test-book
	@cd "$(PKG)" && "$(BUILD)/test-book" "$(SPEED)"

book-pages: $(BUILD)/test-book
	@cd "$(PKG)" && "$(BUILD)/test-book" pages

.PHONY: test-present
test-present: $(BUILD)/test-transition $(BUILD)/test-slides
	$(BUILD)/test-transition
	$(BUILD)/test-slides

selftest: $(BIN) $(BUILD)/test-contents $(BUILD)/test-transition $(BUILD)/test-slides $(BUILD)/test-shots $(BUILD)/test-rotate
	$(BUILD)/test-contents
	$(BUILD)/test-rotate
	$(BUILD)/test-transition
	$(BUILD)/test-slides
	@mkdir -p "$(SANDBOX)" "$(MOCK_DIR)/evidence/raw"
	$(BUILD)/test-shots "$(SANDBOX)/shots"
	$(BIN) --selftest --package "$(PKG)" --figures-package "$(FIGPKG)" --inline-package "$(INLPKG)" --rich-package "$(RICHPKG)" --home-snapshot "$(HOME565)" --evidence-dir "$(MOCK_DIR)/evidence/raw" --sandbox "$(SANDBOX)"

clean:
	rm -rf $(BUILD)

print-config:
	@echo "CC=$(CC)"; echo "LVGL_DIR=$(LVGL_DIR)"; echo "SDL_CFLAGS=$(SDL_CFLAGS_RA)"; \
	 echo "SDL_LIBS=$(SDL_LIBS)"; echo "SDLRENDER=$(SDLRENDER)"; echo "LV_SRCS=$(words $(LV_SRCS)) files"
