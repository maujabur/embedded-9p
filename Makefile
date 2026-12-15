# Host build for the portable core. No dependencies beyond a C99 compiler.
#   make test            build + run tests
#   make test SAN=1      same with ASan + UBSan
#   make CC=clang test
#   make size            code size of the codec object (host, -Os)
#   make server          build/e9p_synth_server (POSIX TCP + synthetic tree)
#   test_tcp_faults      e9p_tcp.c rebuilt with -DE9P_TCP_TEST_HOOKS (fault injection)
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

TCP_OBJ := $(BUILD)/e9p_tcp.o
EX_OBJ  := $(BUILD)/synth.o
.PHONY: all test size clean server errno_probe
all: $(BUILD)/libe9p.a
server: $(BUILD)/e9p_synth_server
errno_probe: $(BUILD)/errno_probe

$(BUILD)/%.o: src/%.c $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) $(INC) -c $< -o $@

$(BUILD)/e9p_tcp.o: src/posix/e9p_tcp.c $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) $(INC) -c $< -o $@
# Same source, with the private test seam (allocation/setsockopt/close hooks).
$(BUILD)/e9p_tcp_hooked.o: src/posix/e9p_tcp.c src/posix/e9p_tcp_hooks.h $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) $(INC) -DE9P_TCP_TEST_HOOKS -c $< -o $@
$(BUILD)/synth.o: examples/synth.c examples/synth.h $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) $(INC) -Iexamples -c $< -o $@
$(BUILD)/libe9p.a: $(LIB_OBJ)
	$(AR) rcs $@ $^
$(BUILD)/libe9p_tcp.a: $(TCP_OBJ)
	$(AR) rcs $@ $^
$(BUILD)/e9p_synth_server: examples/e9p_synth_server.c $(EX_OBJ) $(BUILD)/libe9p_tcp.a $(BUILD)/libe9p.a
	$(CC) $(CFLAGS) $(WARN) $(INC) -Iexamples $< $(EX_OBJ) $(BUILD)/libe9p_tcp.a $(BUILD)/libe9p.a -o $@
$(BUILD)/test_tcp: tests/test_tcp.c $(EX_OBJ) $(BUILD)/libe9p_tcp.a $(BUILD)/libe9p.a
	$(CC) $(CFLAGS) $(WARN) -Wno-missing-prototypes $(INC) -Iexamples $< $(EX_OBJ) $(BUILD)/libe9p_tcp.a $(BUILD)/libe9p.a -o $@

$(BUILD)/test_tcp_faults: tests/test_tcp_faults.c $(EX_OBJ) $(BUILD)/e9p_tcp_hooked.o $(BUILD)/libe9p.a src/posix/e9p_tcp_hooks.h
	$(CC) $(CFLAGS) $(WARN) -Wno-missing-prototypes $(INC) -Iexamples -Isrc/posix $< $(EX_OBJ) $(BUILD)/e9p_tcp_hooked.o $(BUILD)/libe9p.a -o $@

$(BUILD)/errno_probe: tests/errno_probe.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) $< -o $@

# Drives errno_probe's real fail() emitter with a chosen errno (tests/errno_emit.c).
$(BUILD)/errno_emit: tests/errno_emit.c tests/errno_probe.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) -Wno-missing-prototypes -Itests $< -o $@

# errno_probe whose close(2) always fails (tests/test_wdiag.sh, audit M002-H H5).
$(BUILD)/errno_probe_closefail: tests/errno_probe_closefail.c tests/errno_probe.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(WARN) -Wno-missing-prototypes -Itests $< -o $@

$(BUILD)/test_%: tests/test_%.c $(BUILD)/libe9p.a
	$(CC) $(CFLAGS) $(WARN) -Wno-missing-prototypes $(INC) $< $(BUILD)/libe9p.a -o $@

test: $(BUILD)/test_codec $(BUILD)/test_core $(BUILD)/test_tcp $(BUILD)/test_tcp_faults $(BUILD)/errno_probe $(BUILD)/errno_emit $(BUILD)/errno_probe_closefail $(BUILD)/e9p_synth_server
	$(BUILD)/test_codec
	$(BUILD)/test_core
	$(BUILD)/test_tcp
	$(BUILD)/test_tcp_faults
	tests/test_errno_oracle.sh $(BUILD)/errno_probe $(BUILD)/errno_emit
	tests/test_wdiag.sh $(BUILD)
	tests/test_script_guards.sh $(BUILD)
	tests/test_script_e2e.sh $(BUILD)

size:
	@mkdir -p $(BUILD)
	$(CC) -Os $(WARN) $(INC) -c src/e9p_codec.c -o $(BUILD)/size_codec.o
	$(CC) -Os $(WARN) $(INC) -c src/e9p_core.c -o $(BUILD)/size_core.o
	size $(BUILD)/size_codec.o $(BUILD)/size_core.o

clean:
	rm -rf $(BUILD)
