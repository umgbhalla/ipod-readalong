# Host stall test for the ReadAlong audio engine (S5).
#   make -C app test-host        (or: make -C app/tests test)
# Builds a fixture from fixture/src/narration.mp3 (looped to ~150 s) with
# tools/stream_prep.py: a realistic 1280-frame/segment package (~200 KB
# segments, 33.4 s each) and a 96-frame/segment package (many crossings).
# Needs python3 + ffmpeg (libmp3lame). Output goes to app/tests/build/.
REPO   := $(abspath ../..)
APP    := $(REPO)/app
BUILD  := build
CC     ?= cc
CFLAGS := -std=c11 -O2 -g -Wall -Wextra -Wno-unused-function -Istubs -I$(APP) -I$(REPO)/third_party
FFMPEG ?= ffmpeg
HOOKS  := -DRA_HOST_TEST -include host_hooks.h
DEPS   := test_audio_host.c host_hooks.h $(APP)/ra_audio.c $(APP)/ra_audio_out.c $(APP)/ra_audio.h $(APP)/ra_audio_out.h $(BUILD)/minimp3_impl.o $(BUILD)/ra_tempo.o

.PHONY: test fixture clean
test: $(BUILD)/test_audio_host $(BUILD)/test_audio_host_noprefetch $(BUILD)/test_tempo fixture
	./$(BUILD)/test_tempo
	@echo "=== baseline: old synchronous whole-segment reads (report only) ==="
	./$(BUILD)/test_audio_host_noprefetch $(abspath $(BUILD)/pkg_big) $(abspath $(BUILD)/pkg_small)
	@echo "=== S2 chunked prefetch (asserted) ==="
	./$(BUILD)/test_audio_host $(abspath $(BUILD)/pkg_big) $(abspath $(BUILD)/pkg_small)

fixture: $(BUILD)/pkg_big/stream.json $(BUILD)/pkg_small/stream.json

$(BUILD)/loop.wav: $(REPO)/fixture/src/narration.mp3
	@mkdir -p $(BUILD)
	$(FFMPEG) -v error -y -stream_loop 2 -i $< -t 150 -ac 1 -ar 22050 $@

$(BUILD)/pkg_big/stream.json: $(BUILD)/loop.wav $(REPO)/tools/stream_prep.py
	python3 $(REPO)/tools/stream_prep.py --audio $< --out-dir $(BUILD)/pkg_big/audio --frames-per-segment 1280 --metadata-out $@ --ffmpeg $(FFMPEG)

$(BUILD)/pkg_small/stream.json: $(BUILD)/loop.wav $(REPO)/tools/stream_prep.py
	python3 $(REPO)/tools/stream_prep.py --audio $< --out-dir $(BUILD)/pkg_small/audio --frames-per-segment 96 --metadata-out $@ --ffmpeg $(FFMPEG)

$(BUILD)/minimp3_impl.o: $(APP)/minimp3_impl.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/ra_tempo.o: $(APP)/ra_tempo.c $(APP)/ra_tempo.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/test_tempo: test_tempo.c $(BUILD)/ra_tempo.o
	$(CC) $(CFLAGS) $^ -lm -o $@

$(BUILD)/test_audio_host: $(DEPS)
	$(CC) $(CFLAGS) $(HOOKS) -c $(APP)/ra_audio.c -o $(BUILD)/ra_audio.o
	$(CC) $(CFLAGS) $(HOOKS) -c $(APP)/ra_audio_out.c -o $(BUILD)/ra_audio_out.o
	$(CC) $(CFLAGS) -c test_audio_host.c -o $(BUILD)/test_audio_host.o
	$(CC) -o $@ $(BUILD)/test_audio_host.o $(BUILD)/ra_audio.o $(BUILD)/ra_audio_out.o $(BUILD)/minimp3_impl.o $(BUILD)/ra_tempo.o

$(BUILD)/test_audio_host_noprefetch: $(DEPS)
	$(CC) $(CFLAGS) $(HOOKS) -DRA_SEG_PREFETCH=0 -c $(APP)/ra_audio.c -o $(BUILD)/ra_audio_np.o
	$(CC) $(CFLAGS) $(HOOKS) -c $(APP)/ra_audio_out.c -o $(BUILD)/ra_audio_out_np.o
	$(CC) $(CFLAGS) -DRA_SEG_PREFETCH=0 -c test_audio_host.c -o $(BUILD)/test_audio_host_np.o
	$(CC) -o $@ $(BUILD)/test_audio_host_np.o $(BUILD)/ra_audio_np.o $(BUILD)/ra_audio_out_np.o $(BUILD)/minimp3_impl.o $(BUILD)/ra_tempo.o

clean:
	rm -rf $(BUILD)
