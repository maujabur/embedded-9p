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

LIB_OBJ := $(BUILD)/e9p_codec.o $(BUILD)/e9p_core.o
HDRS    := $(wildcard include/e9p/*.h)

.PHONY: all test size clean
all: $(BUILD)/libe9p.a

$(BUILD)/%.o: src/%.c $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) $(INC) -c $< -o $@

$(BUILD)/libe9p.a: $(LIB_OBJ)
	$(AR) rcs $@ $^

$(BUILD)/test_%: tests/test_%.c $(BUILD)/libe9p.a
	$(CC) $(CFLAGS) $(WARN) -Wno-missing-prototypes $(INC) $< $(BUILD)/libe9p.a -o $@

test: $(BUILD)/test_codec $(BUILD)/test_core
	$(BUILD)/test_codec
	$(BUILD)/test_core

size:
	@mkdir -p $(BUILD)
	$(CC) -Os $(WARN) $(INC) -c src/e9p_codec.c -o $(BUILD)/size_codec.o
	$(CC) -Os $(WARN) $(INC) -c src/e9p_core.c -o $(BUILD)/size_core.o
	size $(BUILD)/size_codec.o $(BUILD)/size_core.o

clean:
	rm -rf $(BUILD)
