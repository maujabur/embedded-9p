# Host build for the portable core. No dependencies beyond a C99 compiler.
#   make test            build + run tests
#   make test SAN=1      same with ASan + UBSan
#   make CC=clang test
#   make size            code size of the codec object (host, -Os)
CC      ?= cc
BUILD   ?= build
CFLAGS  ?= -O2 -g
WARN    := -std=c99 -pedantic -Wall -Wextra -Wconversion -Wshadow -Wcast-qual \
           -Wstrict-prototypes -Wmissing-prototypes -Werror
INC     := -Iinclude

ifeq ($(SAN),1)
CFLAGS += -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
endif

LIB_SRC := src/e9p_codec.c

.PHONY: all test size clean
all: $(BUILD)/libe9p.a

$(BUILD)/%.o: src/%.c include/e9p/e9p_codec.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) $(INC) -c $< -o $@

$(BUILD)/libe9p.a: $(BUILD)/e9p_codec.o
	$(AR) rcs $@ $^

$(BUILD)/test_codec: tests/test_codec.c $(BUILD)/libe9p.a
	$(CC) $(CFLAGS) $(WARN) -Wno-missing-prototypes $(INC) $< $(BUILD)/libe9p.a -o $@

test: $(BUILD)/test_codec
	$(BUILD)/test_codec

size:
	@mkdir -p $(BUILD)
	$(CC) -Os $(WARN) $(INC) -c src/e9p_codec.c -o $(BUILD)/size.o
	size $(BUILD)/size.o

clean:
	rm -rf $(BUILD)
