# Host tests for the embedded adapter's portable parts (M003-A).
# Independent of the ESP-IDF build and of the root Makefile.
#   make -C embedded test            build + run
#   make -C embedded test SAN=1      with ASan + UBSan
#   make -C embedded test CC=clang
#   make -C embedded size            code size of the portable embedded parts
CC      ?= cc
BUILD   ?= build
CFLAGS  ?= -O2 -g
WARN    := -std=c99 -pedantic -Wall -Wextra -Wconversion -Wshadow -Wcast-qual \
           -Wstrict-prototypes -Wmissing-prototypes -Werror
INC     := -I../include -I.
ROOT    := ..

ifeq ($(SAN),1)
CFLAGS += -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
endif

CORE_SRC := $(ROOT)/src/e9p_codec.c $(ROOT)/src/e9p_core.c
HDRS     := $(wildcard ../include/e9p/*.h net/*.h board/*.h tests/*.h)

.PHONY: test size clean
test: $(BUILD)/test_board $(BUILD)/test_net
	$(BUILD)/test_board
	$(BUILD)/test_net

$(BUILD)/test_board: tests/test_board.c board/e9p_board.c $(CORE_SRC) $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) -Wno-unused-function $(INC) tests/test_board.c board/e9p_board.c $(CORE_SRC) -o $@

$(BUILD)/test_net: tests/test_net.c net/e9p_net.c board/e9p_board.c $(CORE_SRC) $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) -Wno-unused-function $(INC) tests/test_net.c net/e9p_net.c board/e9p_board.c $(CORE_SRC) -o $@

size:
	@mkdir -p $(BUILD)
	$(CC) -Os $(WARN) $(INC) -c net/e9p_net.c -o $(BUILD)/size_net.o
	$(CC) -Os $(WARN) $(INC) -c board/e9p_board.c -o $(BUILD)/size_board.o
	size $(BUILD)/size_net.o $(BUILD)/size_board.o

clean:
	rm -rf $(BUILD)
