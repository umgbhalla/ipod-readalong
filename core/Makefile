CC ?= cc
CFLAGS = -std=c99 -Wall -Wextra -Werror -O2 -g
BUILD := build
TEST_BIN := $(BUILD)/test_engine

.PHONY: all test clean

all: $(TEST_BIN)

$(BUILD):
	mkdir -p $(BUILD)

$(TEST_BIN): tests/test_engine.c readalong.c readalong.h readalong_player.h | $(BUILD)
	$(CC) $(CFLAGS) -I. -o $@ tests/test_engine.c readalong.c

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf $(BUILD)
