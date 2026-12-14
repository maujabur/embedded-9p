/* SPDX-License-Identifier: MIT */
/*
 * e9p_board.h - logical resource provider for the first ESP32 integration
 * (M003-A). Portable C: no ESP-IDF, no POSIX, no sockets, no heap.
 *
 *   /
 *   |-- version        0444  finite text: firmware, protocol and limits
 *   |-- status         0444  fixed-width text: uptime, LED state, counters
 *   `-- gpio/
 *       |-- led           0666  write "0"/"1" = REQUEST; read = OBSERVED
 *       |-- led_requested 0444  last accepted request ("?" before any)
 *       `-- button        0444  OBSERVED logical input
 *
 * "Logical" means no pin number appears here. A board port (e9p_board_port)
 * connects the logical names to hardware, and nothing in this stage maps them
 * to a GPIO (the pinout is unverified). The default port is a simulation.
 *
 * Accepted is not executed (AGENTS.md). A 9P write to `led` only records the
 * request, from inside a provider callback that must not block. The request
 * reaches the port, and the observed state is refreshed, in
 * e9p_board_poll(), which the application calls from its main loop, outside
 * any 9P callback. Reading `led` therefore returns what the port last
 * OBSERVED, which can differ from `led_requested` until the hardware
 * confirms, or forever if the port refuses (an interlock). The status file
 * shows request, observation and the number of refusals side by side.
 *
 * States are one character: '0', '1', or '?' (unknown: not yet observed, or
 * the port cannot observe). All state files are exactly 2 bytes ("X\n").
 */
#ifndef E9P_BOARD_H
#define E9P_BOARD_H

#include <stddef.h>
#include <stdint.h>

#include "e9p/e9p.h"

#ifdef __cplusplus
extern "C" {
#endif

#define E9P_BOARD_VERSION_MAX 192u
#define E9P_BOARD_STATUS_LEN 80u /* fixed width of the status text */

/* Hardware (or simulation) behind the logical names. Called ONLY from
 * e9p_board_poll(), never from a 9P callback. All members optional except
 * now_ms. */
typedef struct e9p_board_port {
    void *ctx;
    /* Drive the output. 0 = the port took the command; negative = refused
     * (interlock, fault). Taking the command is not confirmation. */
    int (*apply_led)(void *ctx, int on);
    /* Measured output state: 1, 0, or -1 unknown. NULL = unknown. */
    int (*observe_led)(void *ctx);
    /* Input state: 1, 0, or -1 unknown. NULL = unknown. */
    int (*observe_button)(void *ctx);
    uint64_t (*now_ms)(void *ctx);
} e9p_board_port;

/* Text published in /version. Copied at init; non-printable bytes become '?'. */
typedef struct e9p_board_info {
    const char *fw_version;  /* e.g. "m003a-0" */
    const char *sdk_version; /* e.g. "ESP-IDF v5.5.6" */
    uint32_t msize;
    uint16_t max_fids;
} e9p_board_info;

typedef struct e9p_board {
    e9p_board_port port;
    uint64_t t0_ms;
    int8_t req_led;      /* -1 none yet, else 0/1: last accepted request   */
    int8_t obs_led;      /* -1 unknown, else 0/1                           */
    int8_t obs_button;   /* -1 unknown, else 0/1                           */
    uint8_t apply_pending;
    uint32_t writes_ok, writes_bad, apply_refused;
    uint16_t version_len;
    char version_text[E9P_BOARD_VERSION_MAX];
} e9p_board;

/* The resource tree and callbacks; pass the e9p_board as the provider ctx. */
extern const e9p_provider e9p_board_provider;

/* Returns 0, or -1 for a NULL argument or a port without now_ms. */
int e9p_board_init(e9p_board *b, const e9p_board_port *port,
                   const e9p_board_info *info);

/* Main-loop hook: deliver a pending request to the port, then refresh the
 * observed LED and button. May touch hardware; never call it from a
 * provider callback. */
void e9p_board_poll(e9p_board *b);

/* Fill `out` (at least E9P_BOARD_STATUS_LEN bytes) with the status text and
 * return its length (always E9P_BOARD_STATUS_LEN). Exposed for tests. */
size_t e9p_board_status_text(const e9p_board *b, char *out);

/* ---- simulation port (no hardware) -------------------------------------- */

typedef struct e9p_board_sim {
    int led, button;                /* what the "hardware" does */
    uint64_t (*now_ms)(void *user); /* required */
    void *user;
    int refuse_led;                 /* test aid: interlock refuses the output */
    int stuck_led;                  /* test aid: output ignores commands      */
} e9p_board_sim;

/* Build a port backed by `sim`. The sim must outlive the port. */
e9p_board_port e9p_board_sim_port(e9p_board_sim *sim);

#ifdef __cplusplus
}
#endif

#endif /* E9P_BOARD_H */
