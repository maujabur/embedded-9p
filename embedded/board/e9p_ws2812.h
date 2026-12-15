/* SPDX-License-Identifier: MIT */
/*
 * e9p_ws2812.h - policy and frame logic for ONE addressable WS2812-class LED
 * (M003-C). Portable C: no ESP-IDF, no heap, no dependency. The hardware
 * transmission (ESP-IDF RMT) is behind a one-function interface, so everything
 * that decides WHAT may be sent, and WHEN, is tested on the host.
 *
 * Reference for the bench unit: Waveshare ESP32-S3-Zero, one WS2812 RGB LED on
 * GPIO21 (https://www.waveshare.com/wiki/ESP32-S3-Zero), board identified by
 * 00i. The pin, the channel order, the "on" colour and the brightness cap are
 * CONFIGURATION (Kconfig in the ESP-IDF component), not code. The reference is
 * unverified on the unit until the first physical run.
 *
 * What this module guarantees, and what it cannot:
 *  - It refuses (E9P_BOARD_APPLY_REFUSED, before touching the output) a pin
 *    that is not on the allowed list, and "on" with a brightness cap of 0.
 *  - It caps every colour channel at `cap` and never sends more.
 *  - It spaces frames by at least `min_interval_ms`, counted from the observed
 *    completion of the previous one (E9P_BOARD_APPLY_RETRY when too soon).
 *  - SUBMISSION IS NON-BLOCKING AND ONE AT A TIME (M003-D). The frame lives in
 *    this object (persistent, exclusive), is written only while nothing is in
 *    flight, and is never written again once a transmission is pending or
 *    uncertain. Completion is learnt from a counter the hardware advances
 *    (an interrupt callback), polled without waiting. The completion of
 *    transmission #n can only finish application #n.
 *  - A transmission not seen complete `tx_timeout_ms` after submission, a
 *    submission error, a channel that cannot be created, or a completion count
 *    that does not match, ISOLATES the output PERMANENTLY (until reboot): every
 *    later request is refused without touching the hardware, the frame buffer
 *    is left as it was, and the state is visible (E9P_BOARD_OUT_ISOLATED, the
 *    `out=I` field of status, the event callback). No automatic recovery.
 *    A completion that arrives after isolation is counted
 *    (`late_completions`) and changes nothing.
 *  - A finished transmission is "applied". It is NOT optical confirmation: a
 *    WS2812 has no read-back. e9p_ws2812_port() gives the board NO confirm
 *    path (the `led` file stays '?').
 *  - Timing resolution: the timeout and completion are judged when the board
 *    polls (once per server loop iteration, at most 250 ms apart by default),
 *    so a timeout is detected between `tx_timeout_ms` and `tx_timeout_ms` plus
 *    one loop period after submission. A completion present when the board
 *    looks is accepted even if the loop looked late.
 */
#ifndef E9P_WS2812_H
#define E9P_WS2812_H

#include <stddef.h>
#include <stdint.h>

#include "board/e9p_board.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Byte order on the wire. Vendors and clones differ; WS2812B is GRB. */
typedef enum e9p_ws_order {
    E9P_WS_GRB = 0, E9P_WS_RGB, E9P_WS_RBG, E9P_WS_GBR, E9P_WS_BRG, E9P_WS_BGR
} e9p_ws_order;

typedef struct e9p_ws2812_cfg {
    int gpio;                  /* output pin, checked by e9p_ws2812_pin_allowed */
    e9p_ws_order order;
    uint8_t on_r, on_g, on_b;  /* colour of logical "on", before the cap        */
    uint8_t cap;               /* highest value any channel may take (0..255)   */
    uint32_t min_interval_ms;  /* minimum time between frames; raised to 1 ms if
                                  smaller (reset time is 50 us to 280 us,
                                  depending on the datasheet revision)          */
    uint32_t tx_timeout_ms;    /* submission to observed completion; raised to
                                  1 ms if smaller                               */
} e9p_ws2812_cfg;

/* The hardware. Neither call may block.
 *   submit:      start sending `n` bytes from `bytes` and return at once. The
 *                buffer stays valid and unchanged for as long as the hardware
 *                may use it (this module guarantees that). 0 = submitted;
 *                negative = not submitted, or unknown: the module isolates.
 *                Creating the channel lazily on the first call is allowed.
 *   completions: number of transmissions completed since start (advanced by
 *                the completion interrupt). */
typedef struct e9p_ws2812_hw {
    void *ctx;
    int (*submit)(void *ctx, int gpio, const uint8_t *bytes, size_t n);
    uint32_t (*completions)(void *ctx);
} e9p_ws2812_hw;

typedef enum e9p_ws_state {
    E9P_WS_IDLE = 0,   /* nothing in flight, usable          */
    E9P_WS_PENDING,    /* one transmission in flight         */
    E9P_WS_ISOLATED    /* unavailable until reboot           */
} e9p_ws_state;

typedef enum e9p_ws_event {
    E9P_WS_EV_ISOLATED_TIMEOUT = 1, /* no completion within tx_timeout_ms   */
    E9P_WS_EV_ISOLATED_SUBMIT,      /* submit failed (or channel creation)   */
    E9P_WS_EV_ISOLATED_COUNT,       /* completion counter out of step        */
    E9P_WS_EV_LATE_COMPLETION       /* a completion after isolation          */
} e9p_ws_event;

typedef struct e9p_ws2812 {
    e9p_ws2812_cfg cfg;
    e9p_ws2812_hw hw;
    uint64_t (*now_ms)(void *ctx);
    void *now_ctx;
    /* optional, called on the polling task, never from an interrupt */
    void (*on_event)(void *ctx, e9p_ws_event ev, uint32_t detail);
    void *event_ctx;
    e9p_ws_state state;
    uint8_t frame[3];          /* THE buffer the hardware reads; see above   */
    uint32_t submitted;        /* transmissions started                       */
    uint32_t seen;             /* completion count last observed             */
    uint64_t t_submit;
    uint64_t last_ms;
    uint8_t have_last;
    e9p_ws_event isolated_by;  /* 0 while not isolated                        */
    uint32_t frames_sent, frames_failed, late_completions;
} e9p_ws2812;

/* ESP32-S3 pins an application may use for this output: 1, 2, 4..18, 21,
 * 38..42, 47, 48. Refused: 0 (BOOT strapping), 3, 45, 46 (strapping), 19 and 20
 * (USB-Serial-JTAG, the console and flashing path), 22..25 (not present on the
 * chip), 26..32 (in-package flash
 * and PSRAM), 33..37 (reserved for PSRAM), 43 and 44 (UART0 console), and
 * anything outside 0..48. Source: ESP32-S3 pin usage as documented by
 * Espressif and by the Waveshare board page; chip-level, board-independent.
 * Returns 1 if allowed. */
int e9p_ws2812_pin_allowed(int gpio);

/* The three wire bytes for "on" or "off" under `cfg` (cap applied). */
void e9p_ws2812_frame(const e9p_ws2812_cfg *cfg, int on, uint8_t out[3]);

/* Returns 0, or -1 for NULL arguments, a missing hw call or an unusable
 * order value. Touches no hardware. */
int e9p_ws2812_init(e9p_ws2812 *w, const e9p_ws2812_cfg *cfg,
                    const e9p_ws2812_hw *hw, uint64_t (*now_ms)(void *ctx),
                    void *now_ctx);

/* The board port calls (ctx = e9p_ws2812 *). apply never returns OK: a started
 * frame is PENDING, and apply_poll reports its outcome (OK, PENDING, FAILED). */
int e9p_ws2812_apply(void *ctx, int on);
int e9p_ws2812_apply_poll(void *ctx);
int e9p_ws2812_output_state(void *ctx);

/* Port for the board: apply/apply_poll/output_state from this module, NO
 * confirmation, no button. `w` must outlive the port. */
e9p_board_port e9p_ws2812_port(e9p_ws2812 *w);

#ifdef __cplusplus
}
#endif

#endif /* E9P_WS2812_H */
