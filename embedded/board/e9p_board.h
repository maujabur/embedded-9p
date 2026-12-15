/* SPDX-License-Identifier: MIT */
/*
 * e9p_board.h - logical resource provider for the embedded 9P server
 * (M003-A, LED layers M003-C). Portable C: no ESP-IDF, no POSIX, no sockets,
 * no heap.
 *
 *   /
 *   |-- version        0444  finite text: firmware, protocol and limits
 *   |-- status         0444  fixed-width text: uptime, LED layers, counters
 *   `-- gpio/
 *       |-- led            0666  write "0"/"1" = REQUEST; read = CONFIRMED state
 *       |-- led_requested  0444  last accepted request
 *       |-- led_applied    0444  last value the output port finished applying
 *       `-- button         0444  observed logical input
 *
 * THREE LAYERS, never merged (AGENTS.md: accepted is not executed):
 *
 *   requested  what the last accepted 9P write asked. Set in the callback;
 *              touches nothing.
 *   applied    the port took the command and FINISHED applying it (for the
 *              WS2812 port: the RMT transmission completed). It says "sent",
 *              not "lit". '?' before the first application and after a failed
 *              one (the output may be in any state).
 *   confirmed  what an INDEPENDENT physical measurement reports (a light
 *              sensor, a camera, an attested observation). It is what `led`
 *              returns. A port with no such path returns unknown ('?') forever:
 *              the onboard WS2812 has no read-back, so a completed
 *              transmission is never optical confirmation.
 *
 * The request reaches the port, and the layers are refreshed, in
 * e9p_board_poll(), which the application calls from its main loop, outside any
 * 9P callback. A confirmation is never read in the same poll that applied a
 * command, so a stale sensor value cannot pass for the new command.
 *
 * States are one character: '0', '1', or '?' (unknown). All state files are
 * exactly 2 bytes ("X\n"). No pin number appears here: a port binds the
 * logical names to hardware (embedded/board/e9p_ws2812.h is one).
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
#define E9P_BOARD_STATUS_LEN 90u /* fixed width of the status text */

/* Result of apply_led. */
#define E9P_BOARD_APPLY_OK 0       /* applied: the output finished the command */
#define E9P_BOARD_APPLY_RETRY 1    /* not now (rate limit): ask again next poll;
                                      not counted, the request stays pending  */
#define E9P_BOARD_APPLY_REFUSED (-1) /* refused BEFORE touching the output (an
                                      interlock); counted, not retried; the
                                      applied layer keeps its value           */
#define E9P_BOARD_APPLY_FAILED (-2)  /* tried and failed: the output may be in
                                      any state; counted, not retried; applied
                                      becomes unknown                         */

/* Hardware (or simulation) behind the logical names. Called ONLY from
 * e9p_board_poll(), never from a 9P callback. All members optional except
 * now_ms. */
typedef struct e9p_board_port {
    void *ctx;
    /* Drive the output; returns E9P_BOARD_APPLY_*. May block briefly (bounded
     * by the port), which is why it is never called from a 9P callback. */
    int (*apply_led)(void *ctx, int on);
    /* INDEPENDENT physical confirmation of the light: 1, 0, or -1 unknown.
     * NULL = unknown. It must not be derived from the command. */
    int (*confirm_led)(void *ctx);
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
    int8_t app_led;      /* -1 unknown, else 0/1: last completed application */
    int8_t conf_led;     /* -1 unknown, else 0/1: independent confirmation  */
    int8_t obs_button;   /* -1 unknown, else 0/1                           */
    uint8_t apply_pending;
    uint32_t writes_ok, writes_bad, apply_refused, apply_retries;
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
    int sensor;                     /* 1: an independent sensor sees `led`;
                                       0 (default): no confirmation path, as on
                                       the onboard WS2812 */
    int refuse_led;                 /* test aid: interlock refuses the output */
    int fail_led;                   /* test aid: the output attempt fails      */
    int stuck_led;                  /* test aid: output ignores commands       */
    int retry_n;                    /* test aid: next N applies answer RETRY   */
} e9p_board_sim;

/* Build a port backed by `sim`. The sim must outlive the port. */
e9p_board_port e9p_board_sim_port(e9p_board_sim *sim);

#ifdef __cplusplus
}
#endif

#endif /* E9P_BOARD_H */
