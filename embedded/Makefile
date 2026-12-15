# Host tests for the embedded adapter's portable parts (M003-A).
# Independent of the ESP-IDF build and of the root Makefile.
#   make -C embedded test            build + run
#   make -C embedded test SAN=1      with ASan + UBSan
#   make -C embedded test CC=clang
#   make -C embedded size            code size of the portable embedded parts
CC      ?= cc
CFLAGS  ?= -O2 -g
# One build directory per compiler, sanitizer setting and flags, so objects made
# with one configuration are never reused by another (make compares timestamps,
# not flags). Override BUILD only if you also keep it unique.
TAG     := $(shell printf '%s|%s|%s' '$(CC)' '$(SAN)' '$(CFLAGS)' | cksum | cut -d' ' -f1)
BUILD   ?= build/$(notdir $(firstword $(CC)))-san$(if $(SAN),$(SAN),0)-$(TAG)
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
test: $(BUILD)/test_board $(BUILD)/test_ws2812 $(BUILD)/test_led_adapter $(BUILD)/test_net $(BUILD)/host_server $(BUILD)/synth/e9p_synth_server
	$(BUILD)/test_board
	$(BUILD)/test_ws2812
	$(LEDRUN) $(BUILD)/test_led_adapter
	$(BUILD)/test_net
	tests/test_smoke.sh $(BUILD)/host_server $(BUILD)/synth/e9p_synth_server

$(BUILD)/test_board: tests/test_board.c board/e9p_board.c $(CORE_SRC) $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) -Wno-unused-function $(INC) tests/test_board.c board/e9p_board.c $(CORE_SRC) -o $@

$(BUILD)/test_ws2812: tests/test_ws2812.c board/e9p_ws2812.c board/e9p_board.c $(CORE_SRC) $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) -Wno-unused-function $(INC) tests/test_ws2812.c board/e9p_ws2812.c board/e9p_board.c $(CORE_SRC) -o $@

# The real ESP-IDF LED adapter, unchanged, against fake ESP-IDF headers and a
# fake RMT driver. Under ASan, stack-use-after-return detection is on so a
# payload pointer into a dead stack frame would be reported.
LED_SRC := esp32/components/e9p_led/e9p_led.c tests/fake_rmt.c board/e9p_ws2812.c board/e9p_board.c
LED_INC := -Itests/fake_idf -Iesp32/components/e9p_led/include -Itests
ifeq ($(SAN),1)
LEDRUN := ASAN_OPTIONS=detect_stack_use_after_return=1
endif
$(BUILD)/test_led_adapter: tests/test_led_adapter.c tests/fake_rmt.h $(LED_SRC) $(wildcard tests/fake_idf/*.h tests/fake_idf/driver/*.h) $(CORE_SRC) $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) -Wno-unused-function -DE9P_LED_TEST_HOOKS $(INC) $(LED_INC) tests/test_led_adapter.c $(LED_SRC) $(CORE_SRC) -o $@

$(BUILD)/test_net: tests/test_net.c net/e9p_net.c board/e9p_board.c $(CORE_SRC) $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) -Wno-unused-function $(INC) tests/test_net.c net/e9p_net.c board/e9p_board.c $(CORE_SRC) -o $@

$(BUILD)/host_server: tests/host_server.c net/e9p_net.c board/e9p_board.c $(CORE_SRC) $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) $(INC) tests/host_server.c net/e9p_net.c board/e9p_board.c $(CORE_SRC) -o $@

# The POSIX synthetic server, built by the root Makefile into our build tree
# (root files are not modified), as a second, independent peer for the smoke test.
$(BUILD)/synth/e9p_synth_server: $(wildcard ../src/*.c ../src/posix/*.c ../examples/*.c ../include/e9p/*.h)
	$(MAKE) -C .. BUILD=$(abspath $(BUILD))/synth CC='$(CC)' CFLAGS='$(CFLAGS)' $(abspath $(BUILD))/synth/e9p_synth_server

# Single suites, used by tests/mutants/run.sh
.PHONY: check-net check-board check-smoke
check-net: $(BUILD)/test_net
	$(BUILD)/test_net
check-board: $(BUILD)/test_board $(BUILD)/test_ws2812 $(BUILD)/test_led_adapter
	$(BUILD)/test_board
	$(BUILD)/test_ws2812
	$(LEDRUN) $(BUILD)/test_led_adapter
check-smoke: $(BUILD)/host_server $(BUILD)/synth/e9p_synth_server
	tests/test_smoke.sh $(BUILD)/host_server $(BUILD)/synth/e9p_synth_server

size:
	@mkdir -p $(BUILD)
	$(CC) -Os $(WARN) $(INC) -c net/e9p_net.c -o $(BUILD)/size_net.o
	$(CC) -Os $(WARN) $(INC) -c board/e9p_board.c -o $(BUILD)/size_board.o
	$(CC) -Os $(WARN) $(INC) -c board/e9p_ws2812.c -o $(BUILD)/size_ws2812.o
	size $(BUILD)/size_net.o $(BUILD)/size_board.o $(BUILD)/size_ws2812.o

clean:
	rm -rf build
