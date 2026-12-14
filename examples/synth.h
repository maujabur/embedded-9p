/* SPDX-License-Identifier: MIT */
/*
 * synth.h - synthetic resource provider used by the POSIX server and the
 * transport tests. Everything is simulated: "led" is a variable, not a pin.
 *
 *   /
 *   |-- version     0444  constant text                    (finite content)
 *   |-- status      0444  fixed-width text                 (instant state)
 *   |-- gpio/
 *   |   |-- led     0666  "0\n" / "1\n"                    (instant state)
 *   |   `-- button  0444  "0\n" / "1\n"; SIGUSR1 toggles it (instant state)
 *   |-- scratch     0666  16 KiB read/write buffer         (finite, mutable)
 *   |-- pattern     0444  1 MiB of deterministic bytes     (finite content)
 *   |-- sink        0222  write-only, discards data
 *   |-- secret      0600  no client may open it (permission test)
 *   `-- private/    0700  not searchable by clients
 *       `-- inside  0644
 */
#ifndef E9P_SYNTH_H
#define E9P_SYNTH_H

#include <signal.h>

#include "e9p/e9p.h"
#include "e9p/e9p_tcp.h"

#define SYNTH_SCRATCH_MAX 16384u
#define SYNTH_PATTERN_LEN (1024u * 1024u)

enum synth_id {
    SYNTH_ROOT, SYNTH_VERSION, SYNTH_STATUS, SYNTH_GPIO, SYNTH_LED,
    SYNTH_BUTTON, SYNTH_SCRATCH, SYNTH_PATTERN, SYNTH_SINK, SYNTH_SECRET,
    SYNTH_PRIVATE, SYNTH_INSIDE
};

typedef struct synth {
    e9p_tcp_server *srv; /* optional; status shows connection counts */
    unsigned led;
    volatile sig_atomic_t button; /* toggled by SIGUSR1 in the server */
    uint8_t scratch[SYNTH_SCRATCH_MAX];
    uint32_t scratch_len;
    uint64_t opens, clunks, reads, writes, sink_bytes;
    uint64_t t0_ms;
} synth;

extern const e9p_provider synth_provider;

void synth_init(synth *s);

/* Byte `off` of the "pattern" file. */
uint8_t synth_pattern_byte(uint64_t off);

#endif
