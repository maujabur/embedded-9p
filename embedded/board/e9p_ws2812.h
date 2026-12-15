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
 *    that is not on the allowed list, and a brightness cap of 0.
 *  - It caps every colour channel at `cap` and never sends more.
 *  - It spaces frames by at least `min_interval_ms` (E9P_BOARD_APPLY_RETRY
 *    when called too soon), which also guarantees the WS2812 reset (low) time.
 *  - A transmission that finished is "applied". It is NOT optical
 *    confirmation: a WS2812 has no read-back. e9p_ws2812_port() therefore
 *    gives the board NO confirm path (the `led` file stays '?').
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
} e9p_ws2812_cfg;

/* The hardware: send `n` bytes (3 for one LED) as a WS2812 frame and return
 * only when the transmission has COMPLETED. 0 = completed, negative = failed
 * or timed out. Must be bounded in time. */
typedef struct e9p_ws2812_hw {
    void *ctx;
    int (*transmit)(void *ctx, int gpio, const uint8_t *bytes, size_t n);
} e9p_ws2812_hw;

typedef struct e9p_ws2812 {
    e9p_ws2812_cfg cfg;
    e9p_ws2812_hw hw;
    uint64_t (*now_ms)(void *ctx);
    void *now_ctx;
    uint64_t last_ms;
    uint8_t have_last;
    uint32_t frames_sent, frames_failed;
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

/* Returns 0, or -1 for NULL arguments or an unusable order value. */
int e9p_ws2812_init(e9p_ws2812 *w, const e9p_ws2812_cfg *cfg,
                    const e9p_ws2812_hw *hw, uint64_t (*now_ms)(void *ctx),
                    void *now_ctx);

/* apply_led of an e9p_board_port: returns E9P_BOARD_APPLY_*. */
int e9p_ws2812_apply(void *ctx, int on);

/* Port for the board: apply = e9p_ws2812_apply, NO confirmation, no button.
 * `w` must outlive the port. The board's clock is passed through. */
e9p_board_port e9p_ws2812_port(e9p_ws2812 *w);

#ifdef __cplusplus
}
#endif

#endif /* E9P_WS2812_H */
